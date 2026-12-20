# D50 Arenas in the compiler

Written 2026-12-19. **Not done**: pieces 1 and 2 were built and measured,
then dropped the same day. See "Outcome" below. The proposal after it is
kept as it was when it was tried.

## Outcome (2026-12-19)

Piece 1 (`os.c`, and one 2 TB reservation per `Ctx` handing out 4 GB
slices) and piece 2 (`vec_grow_` taking a slice for each `VEC`) were
written, passed the tests on macOS and Linux, and ran on the Windows VM.
To keep the slices bounded, nested functions were limited to a depth of
32. All of it was reverted.

Measured on the desktop against `71595e9`, with `il -q`:

| | Before | Slices | Slices, offset |
|---|---|---|---|
| dumbbench | 2.456 s | 3.532 s (+44%) | 2.526 s (+2.9%) |
| betterbench | 3.334 s | 3.527 s (+6%) | 3.382 s (+1.5%) |
| `longfunc` | 254.6 ms | 259.7 ms | |
| `test/add_int.luv` | 0.73 ms | 0.98 ms | |

`parse -q` didn't change on the large inputs, and went from 0.63 ms to
0.74 ms on the small test, which had 141 page faults instead of 108.

The large slowdown was cache aliasing. Every `VEC` started on a 4 GB
boundary, so all of them had the same low 12 address bits. In the SSA
pass on a small function, about ten arrays are read and written at small
offsets at once, and those lines all map to the same L1 cache sets, and
look alike to the CPU's store-to-load forwarding. `ssa_run` went from 12%
of dumbbench's profile to 26%, and `lookup_preds` from 2% to 6.7%.
Starting each slice at a different 64 byte line of its first page
("offset" above) fixed most of that.

What was left is the TLB. Misses on dumbbench went from 1.2M to 5.7M,
with or without the offset, since each small array had pages of its own,
where `malloc` puts several small arrays on one page. Sharing a first page
among small arrays would have fixed that, at the cost of most of the
simplicity that was the point.

Two alternatives were considered and not done:

- **Tracked `malloc` blocks**: a header on every allocation linking it
  into a list in `Ctx`, so that `ctx_free` frees everything. That only
  replaces the hand-written lists of `free` calls, and doesn't give
  pointers that stay valid or shorter lifetimes, which isn't worth the
  header and the list.
- **mimalloc heaps**, one per `Ctx`, freed at once with
  `mi_heap_destroy`. Worth revisiting if mimalloc is adopted for speed,
  but a dependency is too much for only this.

So allocation stays as it is: `VEC`s and tables from `malloc`, freed by
hand. LeakSanitizer in the nightly Linux fuzz run catches a missed free.

Measurements from this that apply elsewhere:

- On Linux, first touching memory is slow: 256 MB took 140 ms on the
  desktop, against 20 ms on the laptop, and 36 ms with
  `madvise(MADV_HUGEPAGE)`. `luv` asks for huge pages for the input
  buffer, which made `parse` 6 to 10% faster and `il` 3 to 6% faster on
  betterbench and dumbbench. Asking for them for every large compiler
  array as well helped `parse` slightly more, but cancelled the gain in
  `il` on dumbbench, so that wasn't kept.
- Committing 256 MB with `mprotect` took 53 ms in 4 KB steps, 3.3 ms in
  64 KB steps, and 0.2 ms in 1 MB steps.
- Reserving 1 TB, or 4,096 ranges of 4 GB, worked on macOS and Linux,
  under ASan too, and 2 TB worked on Windows.

## The proposal, as tried

Every allocation in the compiler is to belong to one of a few lifetimes,
so that nothing is freed by hand and nothing can leak. The backend will add
many allocations with lifetimes of their own (per function scratch for
selection and register allocation, and the object's sections, symbols,
and relocations), and those are to be written against this from the start.

Embedding isn't a goal yet. The memory comes from the OS directly, with
reserve and commit, and whatever is fastest on each platform is fine.
[D16](D16-errors.md)'s rule that all state is in the context still holds.

## What's allocated now

There are about 70 growable arrays (`VEC`) and 10 hash tables, each its
own `malloc`, grown by `realloc`, and freed one by one in `ctx_free`,
`parser_free`, `emit_parser_free`, and `il_free`.

| Owner | What | Lifetime |
|---|---|---|
| `Ctx` | names and their hash table, strings, symbols, data, relocations, aggregates, modules | the whole compile |
| `Module` | the struct itself, its file name, and its `globals` and `imports` tables | the whole compile |
| `Parser` | types, global constants, variables, and functions, methods and instances, and their hash tables | the whole compile |
| `Parser` | `assigned_log`, `pending_params`, `instance_args`, `sym_name`, `image`, `image_relocs`, and others | refilled for each declaration or statement |
| `IlFunc` | instructions, constants and their hash table, blocks, edges, preds, loops, slots, source positions | one `IlFunc` for each depth of nested function, reused for each function at that depth |
| `Ssa` | the output buffer, `map`, `blockvals`, and the worklist | reused for each function |

A few others: name copies made by `lex_intern_copy` (`Ctx.name_bufs`),
`prelude_globals`, and the debug escape check's array in `il.c`. Source
files are read by `luv.c` and owned by it, through `Ctx.user`.

Freeing by hand has gone wrong twice: the SSA worklist and
`Parser.assigned_log` were leaked, and only LeakSanitizer on Linux found
them.

### What allocation costs now

Allocation isn't visible in the profiles of `il -q` on the desktop.
`malloc` and `realloc` don't appear at all, and `memmove`, which includes
`realloc`'s copies, is 0.4% of betterbench and 1.2% of dumbbench. The
kernel is 3 to 5% of the samples, and `il`'s system time is 0.25 s of
3.33 s on betterbench and 0.37 s of 2.46 s on dumbbench. Most of that is
already in `parse` (0.20 s and 0.28 s), so it's mostly reading the input
and the page faults of first touching memory. Peak memory is 263 MB on
betterbench and 422 MB on dumbbench, for inputs of 191 MB and 208 MB.

So this is about simplicity and correctness, not speed. It shouldn't be
slower, and the copies when an array grows go away. If allocation does
show up in a profile later, trying a faster `malloc`, such as mimalloc,
is a smaller experiment than changing how memory is owned.

## Proposal

All the memory comes from one range of address space, reserved from the
OS when the `Ctx` is made, and committed as it's used.

There are two kinds of storage on top of that.

### Reserved arrays

Each `VEC` gets its own range of address space, large enough for the most
it can ever hold. Growing it doesn't copy its contents, and a pointer into
it stays valid when it grows.

- The range is 4 GB (decided 2026-12-19), since indices are `u32` and
  most elements are 4 to 16 bytes. 70 arrays at 4 GB is 280 GB of address
  space, and each `IlFunc` adds 40 GB.
- A zeroed `VEC` is still empty and valid. Its first push takes its
  range.
- `vec_push` keeps its capacity check. The slow path commits more of the
  range, where the platform needs that (below), instead of calling
  `realloc`. Going past the range is "Program too large.", which replaces
  `vec_grow_`'s current `UINT32_MAX` check.
- `vec_swap`, as the SSA pass uses it, swaps the ranges, and needs nothing
  new.
- Per function arrays keep their pages between functions, as they keep
  their capacity now. After a function like `longfunc`, that's hundreds
  of MB that stay committed until the compile ends, which is fine while
  the compiler only runs for one compile.

A bump arena for growable arrays was considered instead. Growing an array
that isn't the last thing in the arena means copying it and leaving the
old copy behind, which is the cost this avoids.

### Starting up

A range for each `VEC` is a lot of ranges, so the cost is at the start
instead of spread out. Measured with 100 ranges of 4 GB each:

| | macOS (laptop) | Linux (desktop) |
|---|---|---|
| reserving | 394 µs | 148 µs |
| committing and touching the first 64 KB of each | 350 µs | 770 µs |
| releasing | 328 µs | 604 µs |

`luv il -q` of a small test (`test/add_int.luv`) takes 0.54 ms on the
desktop, so reserving and committing each range separately would make a
small compile three times as slow. Instead:

- **One reservation for everything.** `Ctx` reserves one large range at
  `ctx_init`, and each `VEC`'s first push takes the next 4 GB of it. Then
  there's one call to reserve, and one to release, in `ctx_free`, so
  there's no need for a list of ranges either.
- **On macOS and Linux, nothing is committed explicitly** in release
  builds. The range is mapped readable and writable with `MAP_NORESERVE`,
  and the kernel provides each page when it's first touched, as it does
  for `malloc`'s memory. There are no calls after the first, at the cost
  of not faulting on an access past an array's end (see "ASan" below).
- **In debug builds, and on Windows,** the range is reserved with no
  access, and committed as arrays grow, in fixed steps of 64 KB, which
  is a multiple of the page size on all three (4 KB on Linux and Windows,
  16 KB on Apple's arm64). Stepping by a page would be too many calls:
  committing 256 MB 4 KB at a time took 53 ms on Linux, against 3.3 ms in
  64 KB steps and 0.2 ms in 1 MB steps. A debug build faults on any
  access past what's committed.

Even with no calls, each `VEC` that's used touches at least one page of
its own, where `malloc` would put small arrays on shared pages. That's
about 70 page faults at 1 to 2 µs each, 70 to 150 µs, on a small compile.
This is measured in piece 2, with the small test and with the test suite.

### Huge pages on Linux

Touching memory for the first time is expensive on Linux: touching 256 MB
took 140 ms on the desktop, against 20 ms on the laptop. That's 65,536
faults of 4 KB pages, and is probably most of `il`'s system time.
With `madvise(MADV_HUGEPAGE)`, which the desktop allows (`[madvise]` in
`/sys/kernel/mm/transparent_hugepage/enabled`), the same 256 MB took 36
ms.

A huge page is 2 MB, and is all allocated and cleared on its first touch,
so it can't be used for every `VEC`: 70 of them would be 140 MB for a
small compile. An array is advised when it grows past 2 MB, which only the
large ones do. That's measured in its own piece, after piece 2.

### Bump arenas

For everything that doesn't grow once it's made: `Module`s, file names,
the name copies from `lex_intern_copy`, and `prelude_globals`. Each arena
is a 4 GB slice of the same reservation, like a `VEC`'s.

- Allocating is an add and a compare, and commits more when it passes the
  end, as a `VEC` does.
- `Ctx.perm` lasts for the whole compile.
- A scratch arena with a mark and reset, for temporaries that last for one
  call, such as the debug checks' arrays. Nested functions begin and end
  inside the function that encloses them, so marks taken at function
  boundaries nest properly.

### Hash tables

Each hash table's slots get their own 4 GB slice too. When a table grows,
the new slot array goes just after the old one in its slice, and the
entries are rehashed into it. The old array's pages are left as they are.
Since tables double, that's less than the final table's size, and the
table needs no allocation or free.

That also covers `IlFunc.const_map`, which is cleared for every function
and reused: it keeps its last array, as it keeps its capacity now.

Otherwise, the hash table design doesn't change. Making a table large from
the start, so that it never grows, doesn't work with pages that are only
provided when touched, because hashing spreads the entries over every
page of the table.

### ASan

The new risk with arenas is using memory after it's been reset: a pointer
kept into the scratch arena after its mark is reset, or reading a per
function array past `num` after it's cleared for the next function. Page
faults don't catch either, since those pages are still committed. ASan
builds poison memory with `ASAN_POISON_MEMORY_REGION`:

- the scratch arena from the mark to its end, when it's reset
- a `VEC`'s elements from `num` to what's been used, when `num` goes down
  (`vec_clear`, and setting `num` directly), with each push unpoisoning
  its element

That's more than ASan checks now: it doesn't catch a read past `num` in a
`malloc`ed array, as long as it's within `cap`. An access past an array's
committed end faults in debug builds. LeakSanitizer doesn't see this
memory, but there's nothing to leak, since all of it is released at once.

### Releasing

`ctx_free` releases the one reservation, which also covers the error
path, after the `longjmp` to the handler. `parser_free`,
`emit_parser_free`, `il_free`, `hashtable_free`, and `namemap_free` go
away, along with their lists of `free` calls.

### Platforms

The compiler runs on macOS, Linux, and Windows as hosts, and the three
work the same way. The calls are in one file, `src/os.c`.

- macOS and Linux reserve with `mmap`, commit with `mprotect` in debug
  builds, and release with `munmap`.
- Windows reserves with `VirtualAlloc(MEM_RESERVE)`, commits with
  `VirtualAlloc(MEM_COMMIT)`, and releases with `VirtualFree(MEM_RELEASE)`.
  Committed memory counts against the system's commit limit (memory plus
  the page file) as soon as it's committed, rather than when it's first
  touched, so it commits in steps in release builds too. Reservations are
  rounded to 64 KB, which the steps already are.

64-bit Windows allows 128 TB of user address space. Whether a single
reservation of a few hundred GB works there is checked on the VM in piece
1. It worked on macOS and Linux: 4,096 reservations of 4 GB each (16 TB)
succeeded on both, under ASan too.

## Pieces

1. `os.c`: reserve, commit, and release, the reservation in `Ctx`, and
   unittests. Checked on the Windows VM too.
2. `vec_grow_` takes slices of the reservation, and every `free` of a
   `VEC`'s items is removed. Measured on the desktop: the small test, the
   test suite, and the bench inputs.
3. Hash table slots in their own slices, and the bump arenas: `Ctx.perm`
   for `Module`s, file names, name copies, and `prelude_globals`.
4. The scratch arena, and ASan poisoning for it and for `VEC`s.
5. Huge pages for large arrays on Linux, measured.

## Questions

- **The input file.** Reading it with `mmap` instead of `fread` would
  avoid a copy of every source file. Earlier tries were slower on small
  inputs, so it's benched both ways before choosing. `luv.c` owns that,
  not the compiler, so it's separate from these pieces.
