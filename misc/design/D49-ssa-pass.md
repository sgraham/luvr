# D49 The SSA pass

Decided 2026-12-14. The C version of the pass that
[D26](D26-il.md) "The SSA pass" outlines, and that `misc/ssa/ssa.py`
models. It's step 7 of "Toward the SSA pass" in
[implementation-steps.md](implementation-steps.md), and writes up R2 to R5
from there. R2 is already built (steps 4 to 6), so it's only summarized
here as what the pass is given. Folding, CSE, and immediate dominators
(lesson 7) come after steps 8 to 15, and aren't designed here, apart from
where they plug in. Neither is phi handling in the code generator (lessons
8 and 9).

[Decisions](#decisions-2026-12-14) has the answers to the first review.

## Summary

- `ssa_run()` in `src/ssa.c` runs in `emit_func_end`, after
  `il_func_end` and before `Ctx.on_func`. It walks the raw instructions
  once, in order, and appends the final ones to a second buffer, which is
  then swapped into `IlFunc.ins`.
- A slot is promoted exactly when it isn't `escaped`. Its `SLOT`, `LOAD`,
  and `STORE` instructions aren't copied. A store records the value, and a
  load is replaced by a lookup.
- Each block's value of each promoted slot is in one hash table keyed by
  (block, slot), reused for every function.
- Phis are ordinary instructions in the final buffer, appended when
  they're made. A block's phis are a chain from `IlBlock.first_phi`
  through each phi's `a` operand.
- A loop header gets a phi for each promoted slot in its loop's stored
  list, before anything in the header is walked. The back edge operands
  are filled in at the end of each block with a back edge. A phi anywhere
  else is made by a lookup, with all its operands known.
- `luv il` prints the final stage and `luv il --raw` the raw one.
  `interp.py` runs `PHI`, and `check_test.py` runs both stages. Debug
  checks at the end of the pass, rather than a diff against `ssa.py`,
  check what the suite's results can't.

## What the pass is given

From the front end (R2, steps 4 to 6):

- `IlSlot.escaped`, set when a slot's address is used for anything but a
  `LOAD` or `STORE` of the slot's type. Aggregates are escaped when
  they're made. A debug check at the end of each function compares the
  flags against a scan of the IL in both directions.
- `IlFunc.preds`, each block's predecessors, in the order their edges
  were emitted. Since the parser emits blocks in order, that's the order
  the walk reaches them, so a loop header's forward predecessor comes
  first and its back edges after it.
- `IlBlock.loop`, the index in `IlFunc.loops` of the loop a header block
  starts, and `IlLoop`'s stored list, the slots stored anywhere in the loop
  (including nested loops), in the order of their first stores. The list
  can include escaped slots, which the pass skips. A slot is added to the
  list when it's stored, and can be marked escaped later in the function
  (`x = 1` in the loop, then `&x` after it), so the front end doesn't know
  yet at the store. Taking escaped slots out when they're marked would mean
  searching every loop's list.

The pass relies on these, and ASSERTs each one where it uses it:

1. Blocks are walked in the order of their `BLOCK`s in `ins`, which isn't
   the order of their `BlockId`s (`:2` comes before `:1` in an `if`).
   Every predecessor of a block is before it, except a back edge, which
   comes from a block at or after a loop header.
2. The entry block has no predecessors, and every other block has at least
   one. The tests have no exceptions (2026-12-14, 75909 blocks), since
   unreachable statements are an error ([D48](D48-uninitialized-locals.md)
   "Unreachable blocks"). So step 10 is the ASSERT, and nothing is
   dropped.
3. A loop header has exactly one forward predecessor, the block it follows
   on from. `il_loop_begin` starts the header after its setup, and nothing
   else jumps forward to it. The tests have no exceptions (2245 headers).
   So a lookup that reaches a header for a slot the loop doesn't store
   asks that one block, and never makes a phi there.
4. A raw operand only refers to an earlier instruction, since there are no
   phis yet. So by the time an operand is mapped, its instruction has
   already been walked.
5. A block with a loop index has at least one back edge (below). With
   invariant 3, every `JMP` or `BR` to a header is a back edge, and a
   header's `preds[0]` is its forward predecessor.

These are only needed while SSA is built. A later pass on the final IL can
change the CFG, such as removing an empty block between an `if`'s join and
a loop's header, as long as it keeps `preds` and each phi's operands in the
same order.

A loop whose body always ends (`for: return 1`) has no back edge. The
front end clears its header's loop index in `il_func_end`, so the header is
an ordinary block, and the dump doesn't call it a loop. `IlLoop` records its
header, and after the predecessors are built, a header with only one
predecessor (its forward one, from invariant 3) has no back edge. That's one
compare per loop. Setting a flag in `il_jump` and `il_branch` when the
target had already started was measured first (2026-12-15), and cost about
2% in cycles on dumbbench's `luv il`. Then the pass never compares block
positions.

## The final IlFunc

The pass changes the `IlFunc` in place, and the same struct is both
stages:

- `ins` is the final buffer.
- `IlBlock.start` is the index of the block's `BLOCK` in the final
  buffer. Each `BLOCK` is copied, so a block's body still goes from its
  `BLOCK` to the next one.
- `IlBlock.first_phi` is the block's first phi, or 0 if it has none.
- `source_pos` entries point into the final buffer.
- `consts` keeps every raw constant at the same reference. The pass only
  adds to it (the zeros that a read before any store gives, and folding's
  results later).
- `is_ssa` is set, for the dump and for ASSERTs. It's false in the zero
  value, which is the raw stage.

Unchanged: `slots`, `blocks` apart from the above, `edges`, `preds`,
`loops`, and `loop_stores`. A promoted slot stays in the slot table, and
nothing refers to it any more.

The phi operation is `X(PHI, REF, REF, true)`, with its type the slot's.
`a` is the next phi in the same block, or 0 at the end of the chain. The
phi's operands, one for each predecessor in the order of its block's
`preds`, are in `b` and then in `EXT`s after it, two to each. So a phi with
n predecessors has n / 2 `EXT`s, rounded down. A phi always has
at least two operands, since a block with one predecessor asks it rather
than making a phi, and a header has a back edge as well as its forward
predecessor (invariant 5). The raw stage never has a `PHI`.

The final buffer can be longer than the raw one, since phis and their
`EXT`s are added. Past 8M instructions, it's "function too large", as for
the raw stage.

## The pass's state

```c
typedef struct SsaDef {
  BlockId block;
  SlotId slot;
  Ref value;
} SsaDef;

typedef struct Ssa {
  VEC(Ins) out;  // the final buffer, swapped with IlFunc.ins at the end
  // For each raw instruction that has a result, the final Ref that
  // replaces it.
  VEC(Ref) map;
  VEC(SsaDef) defs;
  HashTable def_map;  // tag from the hash of (block, slot), val an index in defs
  VEC(Ref) last_phi;  // each block's last phi so far, to append to its chain
} Ssa;
```

One `Ssa` in `Ctx`. The pass never calls back into the parser, so it
always runs from start to end without another function's pass starting,
however functions nest. After the swap, `out` holds the raw buffer the
function had, so the two buffers take turns and both stay allocated for
the next function.

`map` is sized to the raw function, and an entry is written before it's
read. `last_phi` is sized to the blocks and cleared. `defs` and `def_map`
are cleared for each function. In debug builds `map` is zeroed too, so
that a mapped operand can be ASSERTed nonzero. Step 14 replaces `defs` and
`def_map` with a dense array (see [Speed of the walk](#speed-of-the-walk)).

## The walk

For each raw instruction, in order:

- `BLOCK b`: copy it, and set `IlBlock.start` to the copy's index. If `b`
  is a loop header, make the header's phis (below).
- `SLOT k` of a promoted slot: nothing.
- `STORE ty v, addr` where `addr` is a `SLOT` of a promoted slot: set the
  slot's value in the current block to `v` mapped as any operand is (a
  constant as it is, `%j` as `map[j]`). Nothing is copied.
- `LOAD ty addr` where `addr` is a `SLOT` of a promoted slot: set
  `map[i]` to the lookup of the slot in the current block. Nothing is
  copied.
- Anything else: copy it with its operands mapped, and set `map[i]` to
  the copy's reference. This is where folding and CSE go later: either
  can set `map[i]` to an existing reference instead of copying.

### `map`

`map[i]` is what stands for raw instruction `i` in the final IL. Every raw
instruction that has a result and is used by another gets an entry when
the walk passes it:

- Copied (anything not about a promoted slot): `map[i]` is the copy's
  reference in the final buffer. This includes the `SLOT`, `LOAD`, and
  `STORE` of an escaped slot.
- A `LOAD` of a promoted slot: `map[i]` is the lookup's answer, which can be
  a constant, a phi, or any value made earlier, such as a `PARAM`'s copy.
- A `SLOT` of a promoted slot: no entry. Since the slot isn't escaped, its
  address is only ever the address of a `LOAD` or `STORE` of it, and those
  never read `map` for it.
- A `STORE` has no result, so no entry. Its value operand is mapped before
  it's recorded in the table, so the table only holds final references.

Copying an instruction maps its operands by their kinds in `IL_OPS`: a
`REF` with `REF_INS` set, raw `%j`, becomes `map[j]`. Constants, blocks,
slots, aggregates, and numbers are copied as they are, since constants
keep their references. An `EXT`'s operands are references, except after a
`COPY`, where `a` is an `AggId`.

Whether a `LOAD` or `STORE` is of a promoted slot is decided from the raw
buffer, which the walk is reading and which isn't changed until the swap.
Its address operand is a raw reference, `%j`. If raw instruction `j` is a
`SLOT k` and `slots[k].escaped` is false, it's a promoted slot. In `find`,
`%8 = LOAD i64 %7` has address `%7`, raw `%7` is `SLOT $0`, and `$0` (`i`)
isn't escaped, so `%8` is replaced by the lookup of `$0` in `:1`, which is
`%4`, and `map[8] = %4`. Then `%9 = LT i64 %8 %1` is copied, with `%8`
mapped to `%4` and `%1` to `%1` (the `PARAM`'s copy), as `%5 = LT i64 %4
%1`. `escaped` is exact, so the `LOAD`'s or `STORE`'s type doesn't need
checking.

When the walk reaches a `source_pos` entry's raw index, the entry is set
to the final buffer's length.

### Back edges

At the end of a block, if its terminator (`JMP` or `BR`) goes to a loop
header, that's a back edge (invariant 5). Each of the header's phis gets
its operand for this block, which is an ordinary lookup of its slot in this
block, now that it's been walked to its end. The operand's position is
this block's position in the header's `preds`, found by searching them.
That's short unless a loop has thousands of `continue`s.

## The lookup

The value of slot `k` in block `b`, which is either the block being
walked (the value so far) or one already walked (the value at its end):

1. If the table has (b, k), that's the answer.
2. If `b` is the entry block, nothing has stored the slot on this path,
   and the answer is `REF_UNDEF`, dumped as `undef`. That only happens for
   a header phi's operand when the slot is first stored inside the loop,
   such as a local whose first store is in the loop body. The parser's
   definite assignment check ([D48](D48-uninitialized-locals.md)) means
   no `LOAD` can get it: every read in the loop comes after a store in the
   same iteration, and a read after the loop is an error. The pass
   ASSERTs this at each `LOAD`.
3. If `b` has one forward predecessor, the answer is that block's. This
   includes a loop header, for a slot its loop doesn't store, since a back
   edge can only bring back what came in (and the header's own phis are
   already in the table at step 1).
4. Otherwise, ask each predecessor (all forward, since `b` isn't a
   header). If they all give the same reference, that's the answer.
   Otherwise, make a phi in `b` with those answers as its operands, and
   it's the answer.

The answer is put in the table as (b, k) before returning, so each block
on the way back records what it found and is only asked once. That's what
keeps the lookups linear over the function.

Comparing references is enough for "the same", since constants are
interned and every other value has one reference.

### Depth

A lookup recurses back through blocks that have no entry for the slot. In
a function that stores `x`, then has 100k `if`s that don't touch it, then
reads `x`, that's about 100k frames. A chain of blocks with one
predecessor can be a loop rather than recursion, so only joins need a
frame, but 100k `if`s are 100k joins.

Decided 2026-12-14: a limit of 4096, reported as "function too large".
Changed 2026-12-18 to an explicit stack, after measuring the recursive
lookup. Its frame was 128 bytes in the release build, and it took two
frames per join (the join, and the block with one predecessor before it).
On an 8 MB main thread stack, the release build overflowed between 30,000
and 40,000 joins, and the debug build (ASan, `-O0`, about 2.5 KB a frame)
between 1,500 and 1,700. So 4096 didn't fit in the debug build that the
tests and the fuzzer use. It also wouldn't fit on a thread that
`libluvc`'s caller made: a macOS secondary thread has 512 KB by default,
which is about 2,000 joins even in release.

The options were:

- **A limit.** Recurse, count the depth, and report "function too large"
  past a limit that keeps the C stack use small. This only affects a
  program that reads a local after thousands of joins that didn't store
  or read it. That's generated code more than written code, and splitting
  the function avoids it.
- **An explicit stack.** No limit, but the lookup is longer and harder to
  read than the recursive one.
- **A large stack when linking.** Doesn't help when `libluvc` runs on a
  thread someone else made.

The explicit stack is `Ssa.lookup_worklist`, with two kinds of item:

- **Discover** a block: walk up through blocks with one predecessor until
  a block has a value in the table, or is a join with no value. If a value
  is found, walk up again from the same start block to the block the
  value was found in, setting each block's value. If the walk stopped at
  a join, push a populate item holding the join and the start block, and
  then a discover item for each of the join's predecessors.
- **Populate** a join: by the time it's popped, every predecessor has a
  value in the table. If they're all the same reference, that's the join's
  value, otherwise a phi is made with them as its operands. Then the join's
  value is set, and so is every block from the start block up to the
  join.

The phi is only made once its operands are known, so a trivial phi is
never made. A join's populate item can't be reached again while it's
waiting on the stack, because that would need a path from one of the
join's predecessors back to itself, and the only cycles go through loop
headers, which the lookup doesn't go past.

`test/ssa_deep_lookup.luv` reads a local after 5,000 joins.

## Phis

### Making one

A phi is appended to the final buffer when it's made, followed by the
`EXT`s its block's predecessor count needs, and recorded in the table as
(b, k).

A join's phi (lookup step 4) is made whole, with all its operands. Every
predecessor of a block that isn't a header has already been walked, so
nothing is left to fill in later. Only a header's phis have operands
filled in afterwards, for their back edges.

### The chain of a block's phis

A block's phis aren't next to each other in the buffer, so each block has
a list of them, in the order they were made:

- `IlBlock.first_phi` is the first, or 0. It's part of the final IL.
- A phi's `a` operand is the next phi in the same block, or 0. Also part
  of the final IL.
- `Ssa.last_phi[b]` is the last phi in `b`'s chain so far. It's only used
  while the pass runs, so that a new phi goes on the end without walking
  the chain.

Adding phi `p` to block `b`: if `last_phi[b]` is 0, `first_phi = p`,
otherwise the `a` of `last_phi[b]` is set to `p`. Then `last_phi[b] = p`.
In `find`, `:1` gets `%3` then `%4`, so `:1.first_phi = %3`, `%3`'s `a` is
`%4`, and `%4`'s `a` is 0. `:2.first_phi = %17`.

The link is in `a` rather than in a parallel array indexed by instruction,
which would be 4 bytes for every final instruction, nearly all of them
unused. The cost is that a phi with an even number of predecessors needs
one more `EXT` than it would without the link, which is 8 bytes for each
phi with two predecessors, the most common kind. Phis are few next to all
instructions, so this is smaller overall, and it keeps the chain and the
operands in the same cache line for a phi with two or three predecessors.
Keeping the link in `a` rather than after the operands means following
the chain doesn't need the block's predecessor count.

The chain is read by the dump, to print each block's phis under its label,
by the back edge filling below, and later by the code generator, which
looks up the phis of a jump's target.

### At a loop header

When the walk reaches a header, before anything in the header is walked, for each slot in its loop's stored list that isn't
escaped:

- The operand for the forward predecessor (always `preds[0]`) is the
  lookup of the slot there.
- The back edge operands are left as 0, and filled in at the end of each
  back edge block, as in [The walk](#the-walk).
- (header, slot) is set to the phi.

So a header's phis are all at the start of its chain, in stored list
order, and they're the only phis it ever has (from invariant 3). Filling
in back edges walks the chain and the stored list together, skipping the
escaped slots.

A phi that nothing reads is still made, as `fib`'s `t` is in lesson 5. The
code generator works back from uses and never reaches it.

### Where they are in the buffer

A header's phis come right after its `BLOCK`. A join's phi is wherever
the walk was when a load needed it, which is either partway through its
own block or in a later block entirely, when a lookup from there reached
back to it. The dump prints each block's phis from its chain, right after
the block's label, so the dump reads as if they were at the start. A walk
over a block's body goes from its `BLOCK` to the next one and skips `PHI`
as it skips `EXT`.

Every operand refers to something earlier in the buffer, except a header
phi's back edge operands. A join's phi refers to its predecessors' values,
which were made before it, including any phis that the same lookup made
in earlier blocks on its way back.

## Two examples

The final IL here is worked out by hand from the rules above, in the C
pass's numbering. `ssa.py`'s output for these is the same apart from its
numbers.

### A loop with a break: `find`

```
def int find(int n):
    i = 0
    last = 0
    for i < n:
        last = i
        if i * i > n:
            break
        i += 1
    return last
```

The raw IL, from `luv il` now:

```
func i64 @find
  slot $0 i64 i
  slot $1 i64 last
:0
  %1 = PARAM i64 0
  ;     i = 0
  %2 = SLOT $0
  STORE i64 0 %2
  ;     last = 0
  %4 = SLOT $1
  STORE i64 0 %4
:1  ; preds :0 :4, loop header storing $1 $0
  ;     for i < n:
  %7 = SLOT $0
  %8 = LOAD i64 %7
  %9 = LT i64 %8 %1
  BR %9 :2
:3  ; preds :1
  ;         last = i
  %12 = SLOT $0
  %13 = LOAD i64 %12
  %14 = SLOT $1
  STORE i64 %13 %14
  ;         if i * i > n:
  %16 = SLOT $0
  %17 = LOAD i64 %16
  %18 = SLOT $0
  %19 = LOAD i64 %18
  %20 = MUL i64 %17 %19
  %21 = GT i64 %20 %1
  BR %21 :4
:5  ; preds :3
  ;             break
  JMP :2
:4  ; preds :3
  ;         i += 1
  %26 = SLOT $0
  %27 = LOAD i64 %26
  %28 = ADD i64 %27 1
  %29 = SLOT $0
  STORE i64 %28 %29
  JMP :1
:2  ; preds :1 :5
  ;     return last
  %33 = SLOT $1
  %34 = LOAD i64 %33
  RET i64 %34
```

The walk, with raw references on the left and final ones on the right:

| Raw | What happens | Final |
|---|---|---|
| `:0` | copied | `%0` |
| `%1 PARAM` | copied, map[1] = `%1` | `%1` |
| `%3 STORE` | (`:0`, i) = 0 | |
| `%5 STORE` | (`:0`, last) = 0 | |
| `:1` | copied. It's a header | `%2` |
| | phi for `$1 last`: lookup in `:0` gives 0 | `%3 = PHI [:0 0] [:4 ?]` |
| | phi for `$0 i`: lookup in `:0` gives 0 | `%4 = PHI [:0 0] [:4 ?]` |
| `%8 LOAD i` | (`:1`, i) is `%4`, map[8] = `%4` | |
| `%9 LT %8 %1` | copied as `LT %4 %1` | `%5` |
| `BR %9 :2` | copied. `:2` isn't a header, so not a back edge | `%6` |
| `:3` | copied | `%7` |
| `%13 LOAD i` | `:3` has none, one pred `:1` has `%4`. (`:3`, i) = `%4` | |
| `%15 STORE` | (`:3`, last) = `%4` | |
| `%17`, `%19` | both `%4`, from (`:3`, i) | |
| `%20 MUL` | `MUL %4 %4` | `%8` |
| `%21 GT` | `GT %8 %1` | `%9` |
| `BR %21 :4` | | `%10` |
| `:5` | copied | `%11` |
| `JMP :2` | not to a header | `%12` |
| `:4` | copied | `%13` |
| `%27 LOAD i` | from `:3`, `%4` | |
| `%28 ADD` | `ADD %4 1` | `%14` |
| `%30 STORE` | (`:4`, i) = `%14` | |
| `JMP :1` | `:1` is a header, so a back edge from `:4`, which is `preds[1]` | `%15` |
| | `%3`'s operand: lookup of last in `:4`. `:4` has none, its pred `:3` has `%4`. (`:4`, last) = `%4` | `%3 = PHI [:0 0] [:4 %4]` |
| | `%4`'s operand: lookup of i in `:4`, which has `%14` | `%4 = PHI [:0 0] [:4 %14]` |
| `:2` | copied | `%16` |
| `%34 LOAD last` | two preds. `:1` has `%3`. `:5` asks `:3`, `%4`. They differ | `%17 = PHI [:1 %3] [:5 %4]` |
| `RET %34` | `RET %17` | `%18` |

And `luv il` would print:

```
func i64 @find
  ; slot promoted: $0 i64 i
  ; slot promoted: $1 i64 last
:0
  %1 = PARAM i64 0
  ;     i = 0
  ;     last = 0
:1  ; preds :0 :4, loop header storing $1 $0
  %3 = PHI i64 [:0 0] [:4 %4]
  %4 = PHI i64 [:0 0] [:4 %14]
  ;     for i < n:
  %5 = LT i64 %4 %1
  BR %5 :2
:3  ; preds :1
  ;         last = i
  ;         if i * i > n:
  %8 = MUL i64 %4 %4
  %9 = GT i64 %8 %1
  BR %9 :4
:5  ; preds :3
  ;             break
  JMP :2
:4  ; preds :3
  ;         i += 1
  %14 = ADD i64 %4 1
  JMP :1
:2  ; preds :1 :5
  %17 = PHI i64 [:1 %3] [:5 %4]
  ;     return last
  RET i64 %17
```

`return last`'s source position is raw `%33`. When the walk reaches it,
the final buffer's length is 17, and the phi made by the load is `%17`, so
the comment is printed after the phi, as it's before `RET`.

### A phi made from a later block: `pick`

```
def int pick(int a, bool c, bool d):
    x = a
    if c:
        x = 1
    y = 0
    if d:
        y = x
    return y
```

`:3` is the join after `if c`, but nothing in `:3` reads `x`. The first
read is `y = x` in `:5`, whose lookup goes back through `:3`, finds `1`
from `:2` and `a` from `:1`, and makes the phi in `:3` then. In the final
buffer:

```
%8   BLOCK :3
%9   BR %3 :4
%10  BLOCK :5
%11  PHI i64 [:2 1] [:1 %1]     ; in :3's chain, but in :5's range
%12  JMP :6
%13  BLOCK :4
%14  BLOCK :6
%15  PHI i64 [:5 %11] [:4 0]
%16  RET i64 %15
```

The dump prints `%11` under `:3`, and nothing under `:5` except the `JMP`:

```
:3  ; preds :2 :1
  %11 = PHI i64 [:2 1] [:1 %1]
  ;     y = 0
  ;     if d:
  BR %3 :4
:5  ; preds :3
  ;         y = x
  JMP :6
```

This is R3's catch: the block a phi is in isn't the range of the buffer
it's in. A layout pass that moves every phi to right after its `BLOCK`
would fix that, at the cost of another copy of each function. That's left
until it's shown to make debugging harder.

## Dump, interpreter, and tests

- `luv il` prints the final stage, and `luv il --raw` the raw stage, by
  not running the pass. The flag goes through `Ctx`, so that
  `emit_func_end` skips `ssa_run`.
- In the final dump, a promoted slot's line is a comment,
  `; slot promoted: $0 i64 i`, so it's still shown but `interp.py` skips
  it. `ssa.py` prints the same. Each block's phis are
  printed from its chain, right after the block's label, as
  `%n = PHI ty [:pred v] ...`, with the predecessors from the block's
  `preds`. The `; preds` and `loop header storing` annotations stay.
- `interp.py` reads `PHI` lines. When it enters a block, it reads every
  phi's operand for the block it came from, then assigns them all, which
  is lesson 3's parallel copy.
- `check_test.py` runs each test's IL in both stages.
- `ssa.py` stays as the lessons' prototype, and its lowering of phis to
  copies stays, for lesson 8. Diffing its output against `luv il`'s over
  the suite was step 13, which was skipped (see [Checks](#checks)).
- The unittests that build IL by hand don't go through `emit_func_end`,
  so their dumps are raw and don't change.

## Checks

In debug builds, at the end of the pass (step 15, and as the steps go):

- No `SLOT`, `LOAD`, or `STORE` of a promoted slot is left.
- Each `PHI` is in exactly one block's chain, and has as many operands as
  the block has predecessors, all nonzero.
- A join's phi has at least two different operands, since a phi whose
  operands are all the same isn't made.
- Each operand refers to an earlier instruction, except a header phi's
  back edge operands.
- Every block was reached by the walk, so its `start` is a `BLOCK` in the
  final buffer.

The fuzzer runs with the pass on.

Decided 2026-12-18: these checks replace step 13, the exact diff of
`luv il` against `ssa.py` over the suite. The suite already runs every
test's IL in both stages, so a pass that computes a wrong value fails
there. The diff would only have added differences that still compute the
right values, such as extra phis. It would have needed `ssa.py` to model
the final buffer's numbering, including each instruction's `EXT`s, and
every change to the C pass, including folding and CSE, to be made in
`ssa.py` too. Checks in the debug build run on every test and every fuzz
input without a second implementation. For folding and CSE, the stronger
check is comparing the raw and final IL's results on fuzz inputs, which
checks the pass against the raw IL rather than against a model.

## Speed of the walk

Step 8's pass, which copies every instruction and promotes nothing, was
measured on the desktop (2026-12-16) with `luv il -q`. It added 17% in
instructions and 12% in cycles on dumbbench, and 15% and 14% on
betterbench. `ssa_run` was 10.6% of dumbbench's cycles, behind only
`intern` and `lex_next`. Most of that is one more read and write of every
instruction, but two things in the loop are avoidable, and both are to be
done in step 14, when the pass is complete and can be measured as a whole.

- **Operand kinds.** The hottest instruction in the loop is the branch on
  `il_op_operands[op][0] == OPND_REF`. It depends on the op, so it
  mispredicts often. The kind is checked only because a `BLOCK` or `SLOT`
  operand can have bit 23 set, which would look like `REF_INS`. Blocks and
  slots are to be limited to `REF_INS` (8M), as instructions are, with
  "function too large" past it. Then every operand with bit 23 set is an
  instruction reference, and mapping an operand doesn't need its kind:
  `(x & REF_INS) ? map[x & ~REF_INS] : x`, which can compile to a
  conditional move. `AGG` and `NUM` operands need the same bound: an
  `AggId` comes from `Ctx.aggs`, which has no limit yet, and a `NUM` is a
  count of parameters or of a call's arguments, which are already fewer
  than the instructions.
- **Reloads.** Because the loop stores through `out` and `map`, the
  compiler can't assume those stores leave `IlFunc` and `Ssa` unchanged.
  So it reloads `func->ins.num`, `func->source_pos.num` and `.items`,
  `ssa->out.num`, and `ssa->map.items` on every iteration. Copying them
  into locals before the loop, and writing `out` through a local pointer
  and count after reserving it, avoids that and also removes `vec_push`'s
  capacity check. The next `source_pos` entry's raw index can be kept in a
  local, set to `UINT32_MAX` once there are no more, so each iteration
  only compares two registers.

After step 11 (2026-12-18), on the desktop with fixed clocks, the pass's
cost in `luv il -q` was:

| Input | `--no-ssa` | With the pass | Pass |
|---|---|---|---|
| betterbench | 2.724 s | 3.227 s | +18.5% |
| dumbbench | 1.946 s | 2.234 s | +14.8% |
| `da_deep` | 86.1 ms | 89.3 ms | +3.7% |
| `ssa_joins` | 294.3 ms | 493.6 ms | +68% |

`ssa_joins` is generated by `~/luvr/scratch/inputs/gen_ssa_joins.py` on
the desktop: 12,000 functions with no loops, each with 8 locals and 24
`if`/`else` statements that store some and read others, so every read
goes through the lookup. The script is `~/luvr/scratch/ssa_bench.sh`.
Betterbench's functions with loops promote nothing until step 12, so its
cost was mostly the copy walk, spread over the operand mapping above. On
`ssa_joins`, `ssa_run` (with the lookup inlined) was 25% of the samples,
`def_map_set` 7%, and `hashtable_insert` 3.5%. The explicit stack took
6% more instructions over the whole of `ssa_joins` than the recursive
lookup did. Part of that is probably that every load pushes and pops a
worklist item, even when its value is in its own block.

After step 12 (2026-12-18, `dbc8c82`), with every function promoting, the
same measurements were (the pass's cost is relative to `--no-ssa`):

| Input | `--no-ssa` | Step 11 | Step 12 | Pass, step 11 to 12 |
|---|---|---|---|---|
| betterbench | 2.750 s | 3.226 s | 3.768 s | +17% to +37% |
| dumbbench | 1.979 s | 2.267 s | 2.500 s | +15% to +26% |
| `da_deep` | 88.7 ms | 89.7 ms | 90.7 ms | about +2% |
| `ssa_joins` | 303.7 ms | 493.9 ms | 506.4 ms | +63% to +67% |

In instructions, betterbench was 14.1 G without the pass, 16.6 G with
step 11's, and 19.9 G with step 12's. The script is
`~/luvr/scratch/ssa_bench2.sh` on the desktop, which times `parse`,
`il --no-ssa`, and `il` for one build and `il` for another.

About half of betterbench's increase was clearing `def_map`. `memset` went
from 1.3% of the samples to 8.3%, mostly from `hashtable_clear` at the end
of `ssa_run`. The table only grows, so after one large function, every
function after it clears the whole table. Counted with an instrumented
build:

| Input | Functions | Largest table | Most entries | Slots cleared | Entries |
|---|---|---|---|---|---|
| betterbench | 175,886 | 16,384 slots | 6,629 | 2.65 G | 15.1 M |
| dumbbench | 1,250,046 | 256 | 102 | 320 M | 10.0 M |
| `ssa_joins` | 12,046 | 2,048 | 657 | 24.6 M | 7.6 M |

That's about 21 GB of `memset` on betterbench to empty 15 M entries.
`IlFunc.const_map` is cleared the same way for every function (in
`il_func_begin`), so it may have the same problem on a smaller scale.
Possible fixes, to be chosen in step 14 along with whatever else its
profile shows:

- **Clear only the entries used.** `defs` lists every entry, and each
  slot's `val` is its index in `defs`. With linear probing and no
  deletion, the entries can be emptied in reverse order of insertion, each
  found by its key and `val`. A later entry's probe only passes through
  slots that earlier entries filled, so those are still there when it's
  found. The cost is a probe for each entry rather than the table's size,
  and a `memset` is still cheaper when the table is mostly full.
- **Free the table when it's grown past a limit**, and start again at the
  initial size for the next function. This avoids keeping a large table
  after one large function, at the cost of an allocation and of growing
  again for each function that needs a large table.
- **Shrink it** to fit the last function's entries when it's much larger
  than they needed, which is the same idea with a reallocation rather
  than a free.

The rest of the increase was promotion itself: `lookup_preds` (no longer
inlined into `ssa_run`) was 4.7% of the samples, and `def_map_set` with
`hashtable_insert` about 3.8%.

### Step 14's inputs, before any changes (2026-12-18, `506bc6c`)

`bench/gen_longfunc.py 200000` makes `longfunc.luv`: one function of
200,000 statements (6.5 MB, about 2M IL instructions, 175k blocks), with
64 locals read and stored at random among ifs, if/elses, nested loops,
breaks, and continues. `bench/gen_ssa_joins.py 12000` makes
`ssa_joins.luv`. On the desktop, with `~/luvr/scratch/ssa_profile.sh`:

| Input | `parse -q` | `il --no-ssa` | `il` | Pass |
|---|---|---|---|---|
| betterbench | 1.721 s | 2.735 s | 3.756 s | +37% |
| dumbbench | 1.141 s | 1.976 s | 2.495 s | +26% |
| `ssa_joins` | 198.8 ms | 301.7 ms | 499.9 ms | +66% |
| `longfunc` | 46.3 ms | 89.4 ms | 1.249 s | 14 times |

The pass's share of each profile, by symbol (`ssa_run` is mostly the copy
walk, and the lookup is `lookup_preds`, `def_map_set`, and
`hashtable_insert`):

| Input | Copy walk | Lookup | Clearing `def_map` |
|---|---|---|---|
| betterbench | 9.0% | 7.9% | 8.6% (`memset`) |
| dumbbench | 11.4% | 7.4% | small |
| `ssa_joins` | 5.9% | 27.6% | small |
| `longfunc` | 1.3% | 38.7% | 3.0% |

`longfunc` also spent 0.5 s of its 1.25 s in the kernel, and its peak
memory was 543 MB against 33 MB without the pass. Its `def_map` had 8.7M
entries, about 50 for each block, in a table of 33.5M slots (268 MB), plus
`defs` (105 MB). The lookup records an entry in every block it passes
through, for each slot, so a function with many blocks and many live
locals approaches an entry for every (block, slot) pair, which is what
keeps the lookups linear.

What that suggests, roughly in order of what it gains on ordinary code:

1. **Clearing `def_map`** (above). About 8% of betterbench, and the
   simplest change.
2. **The copy walk** (the two changes above). 9 to 11% on betterbench and
   dumbbench.
3. **The table's representation.** On `ssa_joins` and `longfunc`, most
   of the pass is hashing and inserting (block, slot) pairs. Decided
   below: a dense array replaces the hash table.
4. **Fewer entries.** Blocks with one predecessor could be left out of
   the table, with the walk passing through them again on a later
   lookup. That trades repeated walking for fewer entries, and needs
   measuring.

Decided 2026-12-18: step 15's checks come before any of these, so that
the changes are made with the checks running.

### 14a: the baseline for step 14's changes (2026-12-19, `afeec0d`)

Measured the same way, on main after the ssa branch was merged, with the
nesting limit:

| Input | `parse -q` | `il --no-ssa` | `il` | Pass |
|---|---|---|---|---|
| betterbench | 1.725 s | 2.731 s | 3.766 s | +38% |
| dumbbench | 1.151 s | 2.027 s | 2.514 s | +24% |
| `ssa_joins` | 213.3 ms | 303.9 ms | 503.4 ms | +66% |
| `longfunc` | 48.8 ms | 90.2 ms | 1.254 s | 14 times |

In instructions, `il --no-ssa` against `il`:

| Input | `--no-ssa` | With the pass | Pass |
|---|---|---|---|
| betterbench | 14.23 G | 19.91 G | +40% |
| dumbbench | 15.87 G | 21.63 G | +36% |
| `ssa_joins` | 2.98 G | 5.19 G | +74% |
| `longfunc` | 0.63 G | 2.92 G | 4.6 times |

The pass's share of each profile, as in the table above:

| Input | Copy walk | Lookup | Clearing `def_map` |
|---|---|---|---|
| betterbench | 9.9% | 8.1% | 8.0% (`memset`) |
| dumbbench | 11.2% | 7.1% | small |
| `ssa_joins` | 5.2% | 27.6% | small |
| `longfunc` | 1.0% | 39.2% | 3.0% |

These are within a few percent of the first profile. The largest change is
dumbbench's `il --no-ssa`, 2.6% slower than 1.976 s, and `parse` of
`ssa_joins`, 7% slower than 198.8 ms. `longfunc` still spends about 0.5 s
of its 1.25 s in the kernel.

### 14b: the dense array (2026-12-19)

Measured the same way as 14a, with the dense array in place of `def_map`
(before the size limit was added):

| Input | `il --no-ssa` | 14a `il` | 14b `il` | Pass, 14a to 14b |
|---|---|---|---|---|
| betterbench | 2.736 s | 3.766 s | 3.349 s | +38% to +22% |
| dumbbench | 2.037 s | 2.514 s | 2.419 s | +24% to +19% |
| `ssa_joins` | 303.9 ms | 503.4 ms | 417.9 ms | +66% to +38% |
| `longfunc` | 89.7 ms | 1.254 s | 250.8 ms | 14 times to 2.8 times |

In instructions with the pass, betterbench went from 19.91 G to 18.04 G,
dumbbench from 21.63 G to 20.38 G, `ssa_joins` from 5.19 G to 4.09 G, and
`longfunc` from 2.92 G to 1.29 G. `memset` and `hashtable_insert` are no
longer in betterbench's profile. `lookup_preds` is 3.6% of betterbench and
11.7% of `ssa_joins`, and `ssa_run`, which is mostly the copy walk, is
10.6% and 12.1% of betterbench and dumbbench. `longfunc`'s time in the
kernel went from 0.5 s to 65 ms, and its profile is now 28% `lookup_preds`
and 4.6% `memset`.

### 14d: mapping operands without their kind (2026-12-19)

`il` with the pass, for 14b, for 14d (`c869cdd`), and for 14d with the
slot helpers returning a row (the change after it):

| Input | 14b | 14d | 14d and helpers |
|---|---|---|---|
| betterbench | 3.349 s | 3.345 s | 3.355 s |
| dumbbench | 2.419 s | 2.431 s | 2.444 s |
| `ssa_joins` | 417.9 ms | 420.9 ms | 423.5 ms |
| `longfunc` | 250.8 ms | 253.6 ms | 253.1 ms |

14d took 0.8% fewer instructions on betterbench and 0.6% fewer on
dumbbench, and neither change made a difference in time beyond noise. The
compiler still branches on bit 23 for each operand, since it can't load
`map[x & ~REF_INS]` before knowing the index is in range. Indexing `map`
at 0 when the bit isn't set makes the load safe, and gives two `cmov`s:
betterbench was 3.318 s with that, and the other inputs didn't change.

Branch misses over the whole of `il` show why: betterbench has about 136M
in every build (133M with the `cmov`s), and dumbbench about 3.9M, so the
operand branch was never a large source of mispredictions after step 8's
profile. What's left of `ssa_run` is mostly the copy itself, and the
reloads of `ssa->map.items` and `ssa->out.num` for each instruction, which
the disassembly shows. Those are 14e.

### 14e, part 1: locals for the walk (2026-12-19)

`map`, the raw instructions, and the source positions were copied to
locals before the walk, with the next source position's raw index in a
local. `ssa->out` was left as it was. Against HEAD (`8389457`), measured
back to back:

| Input | HEAD | Locals |
|---|---|---|
| betterbench | 3.343 s | 3.327 s |
| dumbbench | 2.458 s | 2.464 s |
| `ssa_joins` | 423.7 ms | 421.7 ms |
| `longfunc` | 252.9 ms | 253.4 ms |

Instructions went down 0.4%, and time didn't change beyond noise. On
dumbbench, `ssa_run`'s samples are spread out, with no line over 6%. The
largest is the check whether a SLOT's slot is promoted, which loads
`slot_to_promoted_slot.items` from `Ssa` first. Reloads of `ssa->out.num`
are about 4% of `ssa_run`, and loads of spilled locals from the stack
about 10%. So writing `out` through locals (part 2) would gain a few
percent of `ssa_run`, which is under 1% of `il`.

### Decided: a dense array for each block's values (2026-12-18)

The values are in one array with an entry for each (promoted slot, block)
pair, replacing `def_map` and `defs`:

- Promoted slots are numbered 0 to P - 1 at the start of each function,
  from `escaped`, with an array from slot to that number. Escaped slots
  and aggregates take no space.
- The entry for slot `k` in block `b` is at `k * num_blocks + b`, so a
  slot's blocks are next to each other. The lookup walks back through one
  slot's blocks, so that keeps its reads close together. An entry is a
  `Ref`, and 0 is no entry.
- Before the walk, if P times the number of blocks is more than 64M
  entries (256 MB), the function is "Function too large.". Both numbers
  are known before the walk, so it never fails partway through.
- The allocation is kept between functions and grown when needed, and
  only the current function's entries are cleared. That's proportional to
  the function, so one large function doesn't make every later one slow,
  as it does with the hash table.

Blocks times promoted slots per function, from the raw IL of the bench
inputs:

| Input | Median | 99.9th percentile | Largest |
|---|---|---|---|
| betterbench | 66 | 8,496 | 25,908 (254 blocks, 102 slots) |
| dumbbench | 10 | 10 | 407 |
| `ssa_joins` | 657 | 657 | 657 |
| `longfunc` | | | 12.2M (174,420 blocks, 70 slots) |

So the largest betterbench function needs 100 KB, the median one 264
bytes, and `longfunc` 49 MB, against 373 MB for its hash table and
`defs`. Each get and set becomes an index and a load or store, with no
hashing, probing, or growth. The array also replaces the options for
clearing `def_map` listed with step 12's numbers.

The array is larger than the hash table when a function has many slots
that each live in only a few blocks, since it has an entry for every
pair. None of the inputs come close, and the limit bounds it. These were
considered and not done:

- **Keeping the hash table for functions over a limit.** Two versions of
  the table to maintain, for functions that no input has.
- **Generation stamps**, a function number in the top 8 bits of each
  entry so that entries from earlier functions count as empty, and
  nothing is cleared. That only helps a table that keeps its high
  watermark. The array's clearing is already proportional to the
  function.
- **Chunks**, a top level indexed by (slot, block / 64) pointing to
  chunks of 64 entries allocated when first written. Memory would follow
  the entries used, and the limit could be much higher, at the cost of a
  second dependent load for each access. It's the next step if real code
  reaches the limit.

The aim is a simpler table that's faster on ordinary functions.
`longfunc` is a check that very large functions don't fall over, not a
case to tune for.

## How the steps divide this up

- **7b.** `IlLoop.header`, and `il_func_end` clearing the header's loop
  index when it has only one predecessor. Raw dumps of such loops lose
  their `loop header` annotation.
- **8.** `ssa.c` with `Ssa` in `Ctx`, the walk with nothing promoted (every
  slot treated as escaped), the swap, block starts, and `source_pos`.
  `luv il --raw`, and `check_test.py` running both. The two dumps are the
  same apart from numbering.
- **9.** `PHI` in `IL_OPS`, the dump of a phi, and `interp.py` running it,
  tested with a hand-written dump.
- **10.** The ASSERTs for invariants 2 and 3.
- **11.** Promotion, the table, the lookup with its explicit stack, and
  join phis, with their chains from `first_phi`. Until step 12, a function
  with a loop header promotes nothing. Done 2026-12-18.
- **12.** Header phis and back edge filling, in three pieces. Done
  2026-12-18 (`dbc8c82`):
  - **12a.** Header phis: at a header's `BLOCK`, a phi for each promoted
    slot in its loop's stored list, with the lookup in `preds[0]` as its
    first operand and 0 for the others, and (header, slot) set to it. The
    lookup's first walk continues up from a header without a value
    through `preds[0]`, as from a block with one predecessor (lookup step
    3). The other two walks don't need to change, since they stop at a
    block the first walk reached and step through `preds_first`, which
    is a header's `preds[0]`. The temporary condition from step 11 is
    removed. Tests with loops fail until 12b, since their back edge
    operands are 0.
  - **12b.** Back edge filling: at the end of a block whose `JMP` or `BR`
    goes to a header, each header phi gets the lookup of its slot in this
    block, at this block's position in the header's `preds`, walking the
    phi chain and the stored list together and skipping escaped slots.
  - **12c.** Tests for loop shapes the suite may not cover: several
    `continue`s (several back edges), nested loops, a slot only stored on
    a path that ends in `break` (a trivial header phi, which is kept), an
    escaped slot in the stored list, a read inside a loop of a slot the
    loop doesn't store, and a back edge lookup that goes through a join
    in the loop body.
- **13.** Skipped (see [Checks](#checks)). It was `ssa.py` renumbered,
  and the diff over the suite.
- **14.** The long-function bench input (done 2026-12-18,
  `bench/gen_longfunc.py`), then, after step 15, the changes in [Speed
  of the walk](#speed-of-the-walk), in these pieces (planned
  2026-12-19). Each piece is measured on the desktop with
  `~/luvr/scratch/ssa_profile.sh`, and its numbers are added to Speed of
  the walk.
  - **14a.** A new baseline of betterbench, dumbbench, `ssa_joins`, and
    `longfunc`, at `afeec0d` (main after the ssa branch was merged, with
    the nesting limit). The numbers in Speed of the walk are from before
    those changes.
  - **14b.** The dense array, as decided in Speed of the walk. Promoted
    slots are numbered 0 to P - 1 at the start of `ssa_run`, with an
    array from `SlotId` to that number. Before the walk, a function with
    P times the number of blocks over 64M is "Function too large.". The
    values are in one `Ref` array, at `k * num_blocks + b`, which is kept
    between functions and grown when needed. Only the P times
    `num_blocks` entries of the current function are cleared.
    `def_map_get` and `def_map_set` become an index and a load or store,
    and `def_map`, `defs`, and `SsaDef` are removed. This also removes the
    cost of clearing the hash table, 8.6% of betterbench in step 14's
    first profile.
  - **14c.** Blocks and slots are limited to `REF_INS` (2^23) instead of
    2^24, with "Function too large." past it, as instructions are.
    `il_agg_add` checks the same bound on `AggId`. This is only to allow
    14d: a `BLOCK` or `SLOT` operand of 2^23 or more has bit 23 set, so it
    would look like an instruction reference, and `remap_operand` checks
    the operand's kind to tell them apart. With the bound, every operand
    with bit 23 set is an instruction reference. `NUM` operands are
    counts of parameters or arguments, which are already fewer than the
    instructions. Nothing changes for real code, and there's no test,
    since reaching the limit takes 8M blocks or slots.
  - **14d.** `remap_operand` maps any operand without its kind:
    `(x & REF_INS) ? map[x & ~REF_INS] : x`, which can compile to a
    conditional move instead of the branch on `il_op_operands[op][k]`
    that mispredicts.
  - **14e.** The reloads in the walk. `func->ins.num`, `ssa->map.items`,
    and the `source_pos` cursor are copied into locals before the loop,
    and the next `source_pos` entry's raw index is kept in a local, set to
    `UINT32_MAX` once there are no more. Writing `out` through a local
    pointer and count, after reserving it, needs one more decision:
    `create_phi` appends to `ssa->out` in the middle of the walk, both at
    a loop header and from a lookup at a join. Either the local pointer
    and count are written back before each call that can make a phi and
    reloaded after it, or phis are reserved some other way. That's
    decided at the start of this piece. Part 1, the locals other than
    `out`, was done 2026-12-19 and made no difference in time. Part 2,
    `out`, was skipped, since its reloads were about 4% of `ssa_run`
    (see "14e, part 1" above).
  - **14f.** Optional: before the lookup pushes its first worklist item,
    it checks whether the slot already has a value in the current block.
    The explicit stack took 6% more instructions than the recursive
    lookup on `ssa_joins`, probably because every load pushes and pops
    an item even when its value is in its own block. With the dense
    array, the check is one load.
  - **14g.** Only if the profile after 14b shows it: `IlFunc.const_map`
    is cleared in full by `il_reset` for every function, and never
    shrinks, so it may have the same problem as `def_map` had. The fix
    would be one of the options listed after step 12's numbers.

  Item 4 of the list after step 14's first profile, leaving blocks with
  one predecessor out of the table, is only revisited if `longfunc` is
  still slow after 14b.

  Step 14 was stopped after part 1 of 14e (2026-12-19). 14b was the only
  piece that made the pass faster. 14c, 14d, and 14e made the walk
  simpler without changing its time, and 14f and 14g weren't done, since
  neither shows in the profiles after 14b. The pass then cost about 22%
  of `il` on betterbench and 19% on dumbbench, most of it the second walk
  over every instruction. Reducing that further would take a different
  structure, not more tuning of the walk.
- **15.** The checks above as a debug pass, and the fuzzer with the pass
  on. Done before step 14's speed changes.

## Decisions (2026-12-14)

1. **The lookup's depth** ([Depth](#depth)): a limit of 4096, reported as
   "function too large". Changed 2026-12-18 to an explicit stack.
2. **Where the pass state lives:** `Ctx`, since it's shared by every
   module's parser and the pass doesn't nest.
3. **The final dump's slots:** a promoted slot is a comment line,
   `; slot promoted: $0 i64 i`, in place of its `slot` line.
4. **Loops with no back edge** aren't loops: the front end clears the
   header's loop index (step 7b).
5. **Each block's values** (2026-12-18): a dense array of (promoted
   slot, block) replaces the hash table, with "Function too large." past
   64M entries. See [Speed of the walk](#speed-of-the-walk).
