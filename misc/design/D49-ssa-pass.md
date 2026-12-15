# D49 The SSA pass

Proposed 2026-12-14. The C version of the pass that
[D26](D26-il.md) "The SSA pass" outlines, and that `misc/ssa/ssa.py`
models. It's step 7 of "Toward the SSA pass" in
[implementation-steps.md](implementation-steps.md), and writes up R2 to R5
from there. R2 is already built (steps 4 to 6), so it's only summarized
here as what the pass is given. Folding, CSE, and immediate dominators
(lesson 7) come after steps 8 to 15, and aren't designed here, apart from
where they plug in. Neither is phi handling in the code generator (lessons
8 and 9).

[Open points](#open-points) lists what's still to be decided.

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
  through `IlFunc.next_phi`.
- A loop header gets a phi for each promoted slot in its loop's stored
  list, before anything in the header is walked. The back edge operands
  are filled in at the end of each block with a back edge. A phi anywhere
  else is made by a lookup, with all its operands known.
- `luv il` prints the final stage and `luv il --raw` the raw one.
  `interp.py` runs `PHI`, and `check_test.py` runs both stages.
  `ssa.py` numbers its output as the C pass does, so the two dumps can be
  diffed.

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
  includes escaped slots, which the pass skips.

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

A loop whose body always ends has no back edge, but its header still has
a loop index. The pass treats a block as a header only if its last
predecessor is a back edge, so that block is an ordinary one with one
predecessor and no phis.

## The final IlFunc

The pass changes the `IlFunc` in place, and the same struct is both
stages:

- `ins` is the final buffer.
- `IlBlock.start` is the index of the block's `BLOCK` in the final
  buffer. Each `BLOCK` is copied, so a block's body still goes from its
  `BLOCK` to the next one.
- `IlBlock.first_phi` is the block's first phi, or 0 if it has none.
- `next_phi`, indexed by an instruction's index in `ins`, is the next phi
  in the same block, or 0. Only the entries for `PHI`s are meaningful.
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
Its operands are in the order of its block's `preds`, the first two in
`a` and `b`, and the rest in `EXT`s after it, two to each. A phi always has
at least two operands, since a block with one predecessor asks it rather
than making a phi, and a header that's treated as one has a back edge as
well as its forward predecessor. The raw stage never has a `PHI`.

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
  VEC(u32) final_start;  // each block's start in out, until the walk ends
  VEC(Ref) last_phi;     // each block's last phi so far, to append to its chain
} Ssa;
```

One `Ssa` in `Ctx`. The pass never calls back into the parser, so it
always runs from start to end without another function's pass starting,
however functions nest. After the swap, `out` holds the raw buffer the
function had, so the two buffers take turns and both stay allocated for
the next function.

`map`, `final_start`, and `last_phi` are sized to the function and
overwritten before they're read, except `last_phi`, which is cleared.
`defs` and `def_map` are cleared for each function. In debug builds `map`
is zeroed too, so that a mapped operand can be ASSERTed nonzero.

Block starts are compared in raw positions throughout the walk (to tell
back edges apart), so the final ones are kept in `final_start` and written
to `IlBlock.start` when the walk ends.

## The walk

For each raw instruction, in order:

- `BLOCK b`: copy it, and record its final start. If `b` is a loop header
  with a back edge, make the header's phis (below).
- `SLOT k` of a promoted slot: nothing.
- `STORE ty v, addr` where `addr` is a `SLOT` of a promoted slot: set the
  slot's value in the current block to `map(v)`. Nothing is copied.
- `LOAD ty addr` where `addr` is a `SLOT` of a promoted slot: set
  `map[i]` to the lookup of the slot in the current block. Nothing is
  copied.
- Anything else: copy it with its operands mapped, and set `map[i]` to
  the copy's reference. This is where folding and CSE go later: either
  can set `map[i]` to an existing reference instead of copying.

Whether an address is a promoted slot's is two reads: the raw instruction
it refers to is a `SLOT`, and that slot isn't escaped. `escaped` is exact,
so there's no need to check the `LOAD`'s or `STORE`'s type.

Mapping operands goes by their kinds in `IL_OPS`: a `REF` with `REF_INS`
set is replaced by `map[index]`, and constants, blocks, slots, aggregates,
and numbers are copied as they are. An `EXT`'s operands are references,
except after a `COPY`, where `a` is an `AggId`.

When the walk reaches a `source_pos` entry's raw index, the entry is set
to the final buffer's length.

At the end of a block, if its terminator (`JMP` or `BR`) goes to a loop
header that's at or before it in raw order, that's a back edge. Each of the
header's phis gets its operand for this block: a lookup of its slot in
this block, which has now been walked to its end. The operand's position is
this block's position in the header's `preds`, found by searching them.
That's short unless a loop has thousands of `continue`s.

## The lookup

The value of slot `k` in block `b`, which is either the block being
walked (the value so far) or one already walked (the value at its end):

1. If the table has (b, k), that's the answer.
2. If `b` is the entry block, nothing has stored the slot, and the answer
   is a zero constant of the slot's type ([D48](D48-uninitialized-locals.md)'s
   R1, deferred).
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

The options, from R4, to be chosen in step 11:

- **A limit.** Recurse, count the depth, and report "function too large"
  past a limit that keeps the C stack use small, such as 4096 joins
  (256 KB if a frame is 64 bytes, to be measured). This only affects a program
  that reads a local after thousands of joins that didn't store or read
  it. That's generated code more than written code, and splitting the
  function avoids it.
- **An explicit stack.** A `VEC` of frames, each holding its block, the
  next predecessor to ask, and the first answer and whether any differed.
  No limit, but the lookup roughly doubles in length, and it's already
  the part of the pass that's hardest to read.
- **A large stack when linking.** Doesn't help when `libluvc` runs on a
  thread someone else made.

Recommended: the limit, with step 14's long-function bench input including
a shape that reaches it, so that the error is tested and its cost is
known. The explicit stack replaces it if real code hits the limit.

## Phis

### Making one

A phi is appended to the final buffer when it's made, followed by the
`EXT`s its block's predecessor count needs. It's added to the end of its
block's chain (`first_phi` if it's the first, otherwise `next_phi` of
`last_phi[b]`), and recorded in the table as (b, k).

A join's phi (lookup step 4) is made with all its operands, since every
predecessor of a block that isn't a header has already been walked.

### At a loop header

When the walk reaches a header with a back edge, before anything in the
header is walked, for each slot in its loop's stored list that isn't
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
| `:1` | copied. It's a header (last pred `:4` is later) | `%2` |
| | phi for `$1 last`: lookup in `:0` gives 0 | `%3 = PHI [:0 0] [:4 ?]` |
| | phi for `$0 i`: lookup in `:0` gives 0 | `%4 = PHI [:0 0] [:4 ?]` |
| `%8 LOAD i` | (`:1`, i) is `%4`, map[8] = `%4` | |
| `%9 LT %8 %1` | copied as `LT %4 %1` | `%5` |
| `BR %9 :2` | copied. `:2` is later, so not a back edge | `%6` |
| `:3` | copied | `%7` |
| `%13 LOAD i` | `:3` has none, one pred `:1` has `%4`. (`:3`, i) = `%4` | |
| `%15 STORE` | (`:3`, last) = `%4` | |
| `%17`, `%19` | both `%4`, from (`:3`, i) | |
| `%20 MUL` | `MUL %4 %4` | `%8` |
| `%21 GT` | `GT %8 %1` | `%9` |
| `BR %21 :4` | | `%10` |
| `:5` | copied | `%11` |
| `JMP :2` | forward | `%12` |
| `:4` | copied | `%13` |
| `%27 LOAD i` | from `:3`, `%4` | |
| `%28 ADD` | `ADD %4 1` | `%14` |
| `%30 STORE` | (`:4`, i) = `%14` | |
| `JMP :1` | `:1` is earlier, so a back edge from `:4`, which is `preds[1]` | `%15` |
| | `%3`'s operand: last in `:4`, from `:3`, is `%4` | `%3 = PHI [:0 0] [:4 %4]` |
| | `%4`'s operand: (`:4`, i) is `%14` | `%4 = PHI [:0 0] [:4 %14]` |
| `:2` | copied | `%16` |
| `%34 LOAD last` | two preds. `:1` has `%3`. `:5` asks `:3`, `%4`. They differ | `%17 = PHI [:1 %3] [:5 %4]` |
| `RET %34` | `RET %17` | `%18` |

And `luv il` would print:

```
func i64 @find
  ; promoted: $0 i, $1 last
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
- In the final dump, promoted slots aren't printed as `slot` lines. There's
  a `; promoted:` line instead, as `ssa.py` prints. Each block's phis are
  printed from its chain, right after the block's label, as
  `%n = PHI ty [:pred v] ...`, with the predecessors from the block's
  `preds`. The `; preds` and `loop header storing` annotations stay.
- `interp.py` reads `PHI` lines. When it enters a block, it reads every
  phi's operand for the block it came from, then assigns them all, which
  is lesson 3's parallel copy.
- `check_test.py` runs each test's IL in both stages.
- `ssa.py` numbers its output as the pass does: instructions in the order
  they're appended, with each phi numbered when it's made. Then its output
  and `luv il`'s can be diffed exactly over the suite (step 13). Its
  lowering of phis to copies stays, for lesson 8.
- The unittests that build IL by hand don't go through `emit_func_end`,
  so their dumps are raw and don't change.

## Checks

In debug builds, at the end of the pass (step 15, and as the steps go):

- No `SLOT`, `LOAD`, or `STORE` of a promoted slot is left.
- Each `PHI` is in exactly one block's chain, and has as many operands as
  the block has predecessors, all nonzero.
- Each operand refers to an earlier instruction, except a header phi's
  back edge operands.
- Every block was reached by the walk, and is in `final_start`.

The fuzzer runs with the pass on.

## How the steps divide this up

- **8.** `ssa.c` with `Ssa` in `Ctx`, the walk with nothing promoted (every
  slot treated as escaped), the swap, `final_start`, and `source_pos`.
  `luv il --raw`, and `check_test.py` running both. The two dumps are the
  same apart from numbering.
- **9.** `PHI` in `IL_OPS`, the dump of a phi, and `interp.py` running it,
  tested with a hand-written dump.
- **10.** The ASSERTs for invariants 2 and 3.
- **11.** Promotion, the table, the lookup with its depth limit (or
  stack), and join phis, with `next_phi` and `first_phi`. Until step 12, a
  function with a loop header that has a back edge promotes nothing.
- **12.** Header phis and back edge filling.
- **13.** `ssa.py` renumbered, and the diff over the suite.
- **14.** The long-function bench input, including a shape for the depth
  limit.
- **15.** The checks above as a debug pass, and the fuzzer with the pass
  on.

## Open points

1. **The lookup's depth** ([Depth](#depth)). Recommended: a limit,
   reported as "function too large".
2. **Where the pass state lives.** `Ctx` is proposed, since it's shared by
   every module's parser and the pass doesn't nest. `Parser` would also
   work, as `il` is there.
3. **The final dump's slots.** Proposed: promoted slots are left out, with
   a `; promoted:` line, as `ssa.py` does. The alternative is printing
   every slot as now, which keeps slot lines identical between stages.
