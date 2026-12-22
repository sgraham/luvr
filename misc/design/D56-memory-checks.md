# D56 Finding uses of freed arena memory in debug builds (open)

Written 2026-12-22. Only a prototype has been built. Decided so far: nothing is
added to `interp.py`, so this waits for native code.

[D55](D55-attempted-real-code.md) 1 lists mistakes with arenas that give wrong
results without an error. This is about reporting them when a program runs, in
debug builds only, as AddressSanitizer (ASan) does for `malloc`.
[D23](D23-arrays-lists.md) step 12 and `misc/todo.txt` already plan to poison
memory for this.

## The idea

Shadow memory has a byte for each 8 bytes of the program's memory, which
records whether those bytes can be used. The runtime marks memory as usable
when it's allocated, and as poisoned when it's freed. Every load and store
checks the shadow first, and reports an error if the memory is poisoned.

So a mistake is reported when the freed memory is **used**, and not where the
mistake was made. The prototype's reports show both the use and where the
memory was freed.

## The four parts

The prototype is a copy of `interp.py`. These can be turned on separately, and
each adds to the ones before it:

- **P, poison.** Memory is poisoned at the end of a scratch body, when an arena
  is released, and when a `List` or `Dict` moves as it grows.
- **R, no early reuse.** The end of a scratch body leaves the arena's top where
  it is, so the next body gets new addresses. Once the arena has used 4 MB, the
  next outermost body to end goes back to the start. A released arena's
  addresses are reused only after 8 have been released.
- **M, always move.** A list always moves when it grows. Without this, a list at
  the top of its arena grows in place.
- **G, growth check.** It's an error for a list to grow while a different arena
  from the one that its storage is in is current. This doesn't use the shadow,
  and is the only part that reports the mistake where it's made.

## What was caught

Each of these was run as a program that makes the mistake, then uses the
result. "Now" is `interp.py` as it is, with its debug fill. "Garbage" is a wrong
result with no error.

| # | Mistake | Now | P | P+R | P+R+M | P+R+M+G |
|---|---|---|---|---|---|---|
| 1 | first `append` in a scratch body | garbage | garbage | **caught** | **caught** | **caught** |
| 2 | `append` that grows, in a scratch body | garbage | by luck | **caught** | **caught** | **at the `append`** |
| 3 | `+=` in a scratch body | garbage | garbage | **caught** | **caught** | **caught** |
| 4 | returning a new `str` from a scratch body | garbage | garbage | **caught** | **caught** | **caught** |
| 5 | a method that appends, called in a scratch body | unrelated error | unrelated error | **caught** | **caught** | **caught** |
| 6 | keeping a list, but not the text in it | garbage | garbage | **caught** | **caught** | **caught** |
| 7 | a `Slice` of a list that grows | garbage | **caught** | **caught** | **caught** | **caught** |
| 8 | a pointer into a list that grows | garbage | **caught** | **caught** | **caught** | **caught** |
| 9 | 7 or 8, with the list at the top of its arena | works | missed | missed | **caught** | **caught** |
| 10 | appending to a list while looping over it | garbage | **caught** | **caught** | **caught** | **caught** |
| 11 | using a `str` from a released arena | another `str` | another `str` | **caught** | **caught** | **caught** |

In all of these, `xs`, `s`, and `log` are from outside the body:

```
with Arena.scratch():           # 1 if xs is empty, 2 if it's full
    xs.append(1)
print xs

with Arena.scratch():           # 3
    s += "b"
print s

def str f():                    # 4
    with Arena.scratch():
        return "a" + "b"

with Arena.scratch():           # 5. add() appends to a list in log.
    log.add("one")
print log.lines

keep = Arena.current()          # 6
with Arena.scratch():
    name = "n$i"
    with keep:
        xs.append(name)         # xs's storage is in keep, but name's text isn't
print xs

ys = xs[:]                      # 7
p = &xs[0]                      # 8
xs.append(1)                    # moves the storage
print ys[0]
print *p

for x in xs:                    # 10
    xs.append(x + 10)

with a:                         # 11
    s = "a" + "b"
a.release()
print s                         # after another arena has reused the addresses
```

- **P isn't enough by itself.** `print` uses a scratch arena, so by the time
  that it reads the freed memory in 1 to 6, it has allocated its own text at the
  same addresses, and they aren't poisoned anymore. P does report 2, but by
  luck: `print`'s own `StrBuilder` had moved out of that memory.
- **5** traps with "the arena is full" now, because a length was read from freed
  memory. It's an error, but it says nothing about the cause.
- **9** works today, since the old addresses are still the list's. It's the
  same mistake as 7 and 8, and goes wrong once anything is allocated after the
  list. M finds it on every run.
- **G** only helps 2. In 1, the list has no storage yet, so there's no arena to
  compare with, and a `str` never grows from another arena, but is copied.

For example, the report for 5 is:

```
read of 16 bytes that was freed at the end of a 'with Arena.scratch()', print, or interpolation
  in prelude.Slice{str}.$str < prelude.List{str}.$str < main
  freed in prelude._ScratchScope.$exit < main
```

It shows that `main` printed a list in freed memory, and that a scratch body in
`main` freed it. It doesn't show `log.add("one")`, which is the mistake. Finding
that is up to the reader, unless the runtime also records where each block was
allocated, which wasn't tried.

## What wasn't caught

These were run with all four parts on, and nothing was reported:

| Mistake | Result |
|---|---|
| 1, but `xs` is never used again | nothing goes wrong in that run |
| 3, but `s` is used only after more than 4 MB of other scratch bodies | garbage, since the addresses are reused (R's limit) |
| `a@[2]` on a block of 2, which reads the next block | the next block's value |
| `return &x`, for a local `x` | garbage |

- The first two are limits of the method, and are acceptable (2026-12-22). A
  mistake is only found in a run that uses the memory, and soon enough.
- The third would need poisoned guard bytes between blocks. They'd be cheap, but
  wouldn't find much. Indexing with `[]` is already bounds checked, so only
  unchecked `@[]` would gain, and C code that writes past the end of a luv
  buffer, if that C is built with ASan. Left out for now.
- The fourth isn't arena memory. A function's frame could be poisoned when it
  returns, which finds a use right after the return. The next call reuses the
  same addresses, so later uses are missed, as with P without R. A compile error
  for a direct `return &x` would be simpler, and finds the obvious case without
  running anything.

An `append` in a scratch body to a list that has room isn't in either table. It
gives the right result, since nothing is allocated. It's still a risk, because
it becomes 2 once the list is full.

## False reports

None were found, with all four parts on:

- **luvformat:** all 26 of its tests pass, including formatting its own source.
- **The test suite:** 6 of the 974 tests fail. They read freed memory on
  purpose, to check the debug fill, or check that addresses are reused:
  `alloc_resize`, `arena_scratch`, `list_grow_in_place`, `str_clone`,
  `with_arena`, and `with_scratch`.

## How long to wait before reusing addresses

R has two limits: the 4 MB for a scratch arena, and the 8 for released arenas.
A stale pointer can't be found once its address is in use again, so they set how
long a mistake can still be found for. If each scratch body uses 1 KB, 4 MB is
about 4,000 bodies.

Both numbers are arbitrary, and were picked to fit `interp.py`'s 16 MB arenas. A
larger limit always finds more, and only costs memory, so it isn't something to
tune for each program. ASan has the same limit for `free`, and its default is
256 MB. Native arenas reserve 64 GB each, and memory that isn't in use can be
returned to the OS in large steps, so waiting mostly costs address space and the
limits can be much larger. That hasn't been tried.

## Options for native code

There's no code generator for this yet, so these are for later:

- **A. ASan's runtime.** `runtime.c` calls ASan's functions to poison memory,
  and generated code has ASan's usual check: shift the address, load the shadow
  byte, compare it, and branch to `__asan_report_load8`.
- **B. Our own shadow.** Arenas are reserved from one large range, with a shadow
  beside it. The check has to skip addresses outside the range.
- **C. Page protection, with no shadow.** Each scratch body gets its own pages,
  which are made inaccessible at the end, and so does each released arena.
  Generated code doesn't change.

| | A. ASan | B. Our own | C. Pages |
|---|---|---|---|
| Scratch bodies (1 to 6) and released arenas (11) | yes | yes | yes |
| Lists that move (7 to 10) | yes | yes | no, since the old block shares its pages |
| Checks C code's uses of arena memory | if it's built with ASan | no | yes |
| Checks C's heap | yes | no | no |
| Report | a message, with the use and where it was freed | whatever we write | only a fault, where the use is |
| luv lines in the report | needs debug info, which we don't write yet | the check can pass the IL's source position | needs debug info |
| Code generator work | a check before each access | a check before each access | none |
| Needs in the process | the ASan runtime | nothing | nothing |

B and C haven't been built, so those columns are from how they'd work. A was
tested with a C program that uses a copy of `runtime.c` with P and R, and a
separate file compiled without ASan, which stood in for generated code. It
reported 1 and 7 on macOS arm64, Linux x64, and Windows x64, with the 64 GB
arenas unchanged. ASan shows where memory was freed only with
`poison_history_size`, which was seen in LLVM 23.

### Costs

From small C loops over 32 KB, which is in the cache. The first group reads an
array in order. The second follows a chain of indexes, so each load waits for
the one before it.

| | macOS (laptop) | Linux | Windows (VM) |
|---|---|---|---|
| in order, no check | 0.25 ns | 0.20 ns | 0.10 ns |
| in order, A | 0.28 ns | 0.36 ns | 0.31 ns |
| in order, B | 0.38 ns | 0.42 ns | 0.62 ns |
| in order, A, checked once before the loop | 0.25 ns | 0.21 ns | 0.11 ns |
| chain, no check | 1.00 ns | 1.02 ns | 1.02 ns |
| chain, A | 1.59 ns | 1.13 ns | 1.12 ns |
| chain, B | 1.55 ns | 1.14 ns | 1.14 ns |
| scratch body, A, poisoned at the end | 26 ns | 24 ns | 25 ns |
| scratch body, C, one page protected at the end | 2,200 ns | 3,200 ns | 2,300 ns |

- **A and B** cost about the same for each check. B is slower in a simple loop,
  because it also has to test whether the address is in an arena. Most of ASan's
  other work is in `malloc`, which luv's arenas don't use.
- **C** costs a call to the kernel for each scratch body, and nothing for each
  load. It's cheaper than A for a body that does more than very roughly 10,000
  loads.
- **`print` and `${}`** don't need protecting with C, since luv code can't
  normally keep a pointer into the scratch memory that they use. They still
  have to avoid reusing the addresses of earlier bodies. Ten explicit bodies in
  a frame would then be about 30 us of its 16 ms.
- **Fewer checks** are possible with A or B. A list's block is freed all at
  once, so one check before a loop is enough, if nothing in the loop can free
  or move it. Addresses from a `SLOT` don't need a check at all, which is about
  a quarter of the accesses in luvformat (378 of 1,660).

C code that has already been tested with ASan elsewhere can be built without it,
and runs at full speed with any of the three.

## One debug mode

The aim is a single debug build, rather than a debug build and a slower "asan"
build. Two modes means that the slower one is used only once something already
looks wrong, and these mistakes don't always look wrong.

Either of these could be the one mode:

| | Pages only (C) | Shadow only (A) |
|---|---|---|
| Finds | 1 to 6, and 11 | 1 to 11 |
| Cost | each scratch body | each load and store |

What decides it is how much the checks slow down real luv code, which can't be
measured before there's a code generator. The loops above don't answer it. In
our favor, debug code won't be heavily optimized to begin with, so the checks
are a smaller part of the time. Against it, a game has to stay playable in a
debug build.

The fills are part of the same mode. 0xDD for freed memory isn't needed for luv
code with A, since reading it is reported first. 0xA5 for new memory is still
useful with either, since neither finds a read of memory that was never written.

## Recommendation

1. **When native code has arenas:** C, in every debug build. It needs no work in
   the code generator, and finds the scratch body mistakes, which were the
   original worry.
2. **Once the backend runs real programs:** add A's check to the code generator
   behind a temporary flag, and measure luvformat and something like a game with
   it.
   - If it's fast enough to leave on, it becomes the debug build, and C is
     removed.
   - If it isn't, C stays as the debug build, and A is a second mode for when
     it's needed. 7 to 10 are then only found with A.

So there's one mode to start with, and a second is only added if the measurement
shows that it's needed. A is preferred to B, since the check costs no more, and
the reports are already written. The reason to choose B would be not depending
on the ASan runtime.

Not in `interp.py` (decided 2026-12-22). It would be about 150 lines, but
`interp.py` is only there to test the compiler, and real programs won't run in
it. It wouldn't help much with the native version either. The prototype already
showed what the runtime has to do, and what's left is the checks in generated
code and how fast they are.

This is a debugging tool. It makes the mistakes in the first table visible, but
it doesn't prevent them, so it doesn't replace a compile-time rule if one turns
out to be needed ([D23](D23-arrays-lists.md) step 8's "Possible fixes").

## Open

- What's fast enough in step 2. Something like "luvformat takes less than 1.5
  times as long" should be picked before measuring.
- How a report from native code gets a luv line before there's debug info. The
  code generator could keep a table from code addresses to source positions.
- Whether to record where each block was allocated, so that a report can show
  the `append` or `+=` in 1 and 3 to 6.
- Whether a direct `return &x` of a local should be a compile error. It compiles
  today.

The prototype and its programs are in `scratch/shadow-memory/`, which isn't
committed. `run_cases.sh` runs them all, and `asan-runtime/costs.c` has the
loops.
