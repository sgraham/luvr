# D51 The C runtime

Done 2026-12-19. The plan for [D25](D25-backend.md) bring-up step 3, and
what was built. The runtime is tested from `unittest.c` until native code
calls it (bring-up step 7).

The runtime is the C code that luv programs call through the prelude's
`foreign` declarations, and that sets up a thread's context. Today it only
exists in Python, in `misc/interp.py`. Native code needs it in C, and step
3 writes it before there's a code generator, so that it's tested on its own
from `unittest.c`, and so that the backend's first `print` has something to
call.

## What it provides

The functions declared `foreign` in `src/prelude.luv`, with the behavior
of `interp.py`'s versions:

- **Arenas.** `luv_arena_new`, `luv_arena_release`, `luv_scratch_arena`,
  `luv_arena_reset_top`, and `luv_alloc_resize`.
- **Formatting.** `luv_format_i64`, `luv_format_u64`, `luv_format_f64`,
  `luv_format_f32`, `luv_format_bool`, `luv_format_ptr`,
  `luv_format_quoted`, `luv_format_quoted_codepoint`, and
  `luv_write_stdout`.
- **Dicts.** `luv_dict_find`, `luv_dict_insert`, and `luv_dict_next`.
  `interp.py`'s comments already have these in C.

And two things that aren't `foreign` functions:

- **The context.** A thread's context is the current arena, which emitted
  code reads and writes at offset 0 (`emit_arena_get_current`), and the
  two scratch arenas, which only the runtime uses. The runtime makes a
  context with all three arenas new, as `context_init` does in `interp.py`.
- **A way for runtime functions to find the context.** See "Setting up
  the context" below.

## Decisions (2026-12-19)

1. **It's `src/runtime.c`, with `src/runtime.h`.** It doesn't include
   `luvr.h`, and nothing in the compiler includes `runtime.h`. The build
   keeps it out of `libluvc` (D25 Decisions 4). `unittest` and the `luv`
   driver both link it from the first piece, since `luv run` will need it
   (bring-up step 6), and linking it early finds symbol clashes with the
   compiler early.
2. **The C library is used as little as possible, and never allocates.**
   No `malloc`, `calloc`, `realloc`, or `free`, and nothing that allocates
   for us, such as stdio streams. Memory comes from the OS:
   `VirtualAlloc` and `VirtualFree` on Windows, and `mmap`, `mprotect`,
   and `munmap` elsewhere. Output is `WriteFile` on Windows and `write`
   elsewhere, not `fwrite`, so that there's no stdio buffer. `string.h`'s
   `mem*` functions are fine, and the prelude keeps calling `memchr`,
   `memcmp`, and `memcpy` from the C library.
3. **Every failure takes one path.** `interp.py` distinguishes `Error`
   (a negative count, a full arena) from `Trap` (a released arena, a
   scratch arena released). The C runtime writes the message to stderr,
   with the OS's write, and then traps.
4. **Debug checks are `LUV_RT_DEBUG`.** The runtime doesn't see the
   compiler's `BUILD_DEBUG`. `gen_ninja.py` defines `LUV_RT_DEBUG=1` in
   debug builds for now. With it set, the runtime matches `interp.py`:
   newly committed memory is filled with `0xA5`, memory that's released,
   reset, or left behind by `luv_alloc_resize` is filled with `0xDD`, and
   the released-arena check runs. Without it, none of that is done.
5. **Float formatting is shared with the compiler, then replaced.**
   `float_as_str_precise_slow` moves from `ctx.c` to a file that both the
   compiler and the runtime build, and the runtime's `luv_format_f64` and
   `luv_format_f32` call it. It uses `snprintf` and `strtod`, which don't
   allocate at the precisions it asks for. zmij replaces it later
   (`misc/todo.txt`), which also removes its dependence on the C locale's
   decimal point.

## Setting up the context

luv code has the context in the context register ([D26](D26-il.md) "The
context register"), `r15` on x64. C can't read that register, so the
runtime also keeps the context in a global of its own:

```c
typedef struct LuvContext {
  LuvArenaState* arena;       // the current arena, at offset 0
  LuvArenaState* scratch[2];
} LuvContext;

LuvContext* luv_context;
```

luv has no threads, so it's a plain global, not a thread-local. When
threads are added, it becomes a thread-local, and so does the free list
of released arenas.

**Making it.** `LuvContext* luv_context_init(void)` makes three new
arenas, puts them in the runtime's one `LuvContext`, which is a static,
sets `luv_context` to it, and returns it. The context isn't in an arena,
since luv code can release the arena that's current when `main` starts.
This is the entry code that D25 Decisions 4 gives to the runtime.
Whatever starts a luv program calls it once, before any luv code runs:

- **`unittest`** calls it, then calls runtime functions directly.
- **`luv run`** (bring-up step 6) loads the program, calls it, then calls
  the program's `main`.
- **An executable from `luv build`** gets a C `main` from the runtime,
  which calls it, then calls the program's `main`. The program's `main`
  and C's `main` can't both be called `main`, so one of them is renamed,
  which is decided with the `.obj` writer (bring-up step 4).

**From C into luv.** The program's `main` is called from C, so it's
called through its C entry ([D42](D42-function-pointers.md)), which every
luv function that C can call has. The C entry saves `r15`, loads it from
`luv_context`, calls the body, and restores `r15`:

```
main_c_entry:
    push r15
    mov  r15, [rip + luv_context]
    call main
    pop  r15
    ret
```

With a global, that load is an ordinary RIP-relative load of an external
data symbol, with one relocation, in the `.obj` and in the JIT. That's
simpler than the thread-local read that D42 expected the C entry to emit,
which is different for each object format.

**From luv into the runtime.** A `foreign` call is an ordinary C call.
`r15` is callee-saved, so the runtime preserves it without knowing about
it. A runtime function that needs the context, such as
`luv_alloc_resize` for the current arena, reads `luv_context`. The
current arena in it is always up to date, because `with` stores it there
through `r15` (`emit_arena_set_current`), and `r15` and `luv_context`
point at the same `LuvContext`.

## Arenas

The same design as `interp.py`'s, with native sizes:

- An arena is one reserved range of addresses, with its `_ArenaState` at
  the start of the range ([D23](D23-arrays-lists.md) step 8). Native
  arenas reserve 64 GB, as D23 decided. The range is committed in 64 KB
  steps as the arena grows, which is what `interp.py` does, so that the
  same tests reach the slow path.
- Released ranges go on a free list in the runtime, and keep what they
  had committed, as `interp.py`'s do.
- Committing is explicit on every platform (`VirtualAlloc` with
  `MEM_COMMIT`, or `mprotect`), so that writing past `_end` faults the
  same way everywhere. [D50](D50-compiler-arenas.md) measured 64 KB steps
  at 3.3 ms for 256 MB on Linux, which is small next to what a program
  that allocates 256 MB will do with it.

The free list and `luv_context` are the runtime's only global state.

## The layouts

The runtime's structs have to match the prelude's: `_ArenaState`'s five
fields, `_DictTable`'s header with `_count` first (the rest of the table
is the runtime's own, as `interp.py`'s comment describes), and
`_DictEntry`'s `_hash` first. The context's current arena has to be at
offset 0. `interp.py` writes these offsets by hand.

Decided 2026-12-19: `runtime.c` has `static_assert`s on its structs' sizes
and offsets, with the numbers written out, as `interp.py` has. The
prelude's side is printed by `test/runtime_layout.luv`, whose expected
output has the same numbers. The unittest doesn't check them against each
other, since that would need the parser linked into `unittest`, and a way
to get field offsets out of the compiler. Once programs run natively
(bring-up step 7), every arena and dict test checks them too.

## Testing before there's native code

Each piece's tests call the runtime's functions directly from
`unittest.c`, with a context made by the runtime, and check what
`interp.py` would give: the addresses and fields of a new arena, growing
in place at the top, moving otherwise, the fills in debug builds, a
dict's order and probing, and each formatter's text. The formatters can
also be checked against `interp.py` on the same values by a small script,
if the cases in `unittest.c` aren't enough.

The failure path ends the process, so `unittest.c` can't call it and
continue. The failures are tested once programs run natively, through the
existing tests that expect a trap (such as `test/arena_release_twice.luv`).
Until then, they're only reviewed.

## Pieces

1. `runtime.c`, `runtime.h`, and the build: the OS layer (reserve,
   commit, release, write, and fail), `luv_context_init`, and
   `luv_arena_new` and `luv_arena_release` with the debug fill and the
   released-arena check. Done 2026-12-19, in three parts (1a to 1c).
2. The rest of the arenas: `luv_scratch_arena`, `luv_arena_reset_top`,
   and `luv_alloc_resize`, with the allocation, bump, and commit helpers
   they share. Done 2026-12-19, in two parts (2a and 2b).
3. The layout checks. Done 2026-12-19.
4. `luv_write_stdout`, and the integer, bool, pointer, and quoted
   formatting. Done 2026-12-19, in two parts (4a and 4b). The quoted
   formatting has its own UTF-8 decoder, a fourth copy after `lex.c`, the
   prelude's `_utf8_decode`, and `interp.py`. Moving the prelude's decoder
   into the runtime instead was considered and not done, since iterating
   over a `str` would then call into the runtime for every code point.
5. Dicts. Done 2026-12-19.
6. Float formatting: the shared file, then `luv_format_f64` and
   `luv_format_f32`. Done 2026-12-19.

