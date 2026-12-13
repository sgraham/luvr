# Lesson 9: Liveness and registers

The last lesson is about what the code generator does with SSA: deciding
which register each value goes in. It's background for the design note
that bring-up step 5 starts with (D25, "Bring-up"), not a finished design.
It covers:

- **Liveness**: which values are still needed at each point.
- **Why SSA makes register assignment easier**: a result that applies
  only to SSA.
- **The backward pass** that D25 plans, and the part of it that's still
  open: joins and loops.

`ssa.py --live` prints which values are live after each instruction.

## Liveness

A value is *live* at a point if it has been computed and something later,
on some path, still uses it. Two values that are live at the same point
can't be in the same register. The most values live at any one point is
the fewest registers the function can use without keeping something in
memory.

Here's `sum_below` from lesson 1:

```
; liveness of sum_below
:0  live in: nothing
  %1 = PARAM i64 0                live: %1
  live out: %1
:1  live in: %1
  %28 = PHI i64 [:0 0] [:3 %16]
  %29 = PHI i64 [:0 0] [:3 %21]
                                  live: %1 %28 %29
  %9 = LT i64 %29 %1              live: %1 %9 %28 %29
  BR %9 :2                        live: %1 %28 %29
  live out: %1 %28 %29
:3  live in: %1 %28 %29
  %16 = ADD i64 %28 %29           live: %1 %16 %29
  %21 = ADD i64 %29 1             live: %1 %16 %21
  JMP :1                          live: %1 %16 %21
  live out: %1 %16 %21
:2  live in: %28
  RET i64 %28                     live: nothing
  live out: nothing
; at most 4 values are live at once
```

`%28` is `total`, `%29` is `i`, `%16` is the new `total`, `%21` the new
`i`, and `%1` is `n`. Reading it:

- `%1` (`n`) is live everywhere in the loop, because every iteration's
  test uses it.
- After `%16 = ADD %28 %29`, `%28` isn't live any more, because nothing
  after uses it. That's the old `total`'s last use. So `%16` can go in the
  register `%28` was in.
- `%16` and `%21` are live out of `:3` because they're the back edge
  operands of the phis. A phi operand is used at the end of its
  predecessor (lesson 3), not in the phi's block.
- `%28` and `%29` are live in to `:3` but aren't live out of it. `:3`
  replaces them with `%16` and `%21`, and the phis bring those back around
  as the next `%28` and `%29`.

Most of the time 4 values are live, so `sum_below` needs 4 registers.
Lesson 1's exercise 5 used `rcx` (`n`), `rdx` (`i`), `rax` (`total`), and
the flags for `%9`.

### How it's computed

Liveness flows backwards: a value is live before an instruction if it's
live after it, or the instruction uses it, unless the instruction defines
it. So, for each block, start from what's live at its end and walk back to
its start. What's live at a block's end is what's live at the start of
each successor, plus the phi operands for that edge. Loops make this
circular (the end of `:3` depends on the start of `:1`, which depends on
the end of `:3`), so it's repeated until nothing changes, like the
dominator sets in lesson 2. That's `liveness()` in `ssa.py`, and EaC 9.2.2.

In SSA there's no "unless it's reassigned" case to track, because each
value is defined once. A value is live from its definition to its last
use, along every path between them.

## Why SSA helps: assigning registers in order

In general, deciding whether a function's values fit in k registers is a
graph-coloring problem, and it's hard: values are nodes, values live at the
same time are joined by an edge, and each register is a color. EaC's
global allocator (13.4) builds that graph and colors it with heuristics.

On SSA, it's easier. Because each value's definition dominates its uses,
a simple method always succeeds with as many registers as the most values
live at once (EaC 13.5.3, "Allocation Based on SSA Names", from Hack et al.
2006):

1. Go through the blocks in an order where each block comes after its
   dominators. Source order is one, for luv.
2. In each block, go through the instructions in order. When a value is
   defined, give it any register that isn't held by a live value. When a
   value's last use passes, its register is free again.
3. Give each phi a register at the start of its block, the same way.
4. Afterwards, each phi becomes copies on its incoming edges (lesson 8),
   from wherever its operands ended up to wherever the phi did.

Step 2 never runs out of registers, as long as no point has more live
values than there are registers. The reason is dominance: every value live
at a definition was defined earlier, in this block or a dominating one,
and has already been given a register. So there's never a value whose
register isn't known yet competing for a register.

What's left is:

- **Spilling**: if some point has more live values than registers, some
  values have to live in memory for part of their lives, until the count
  fits. A common choice is the value whose next use is furthest away. EaC
  13.3.2 describes this, inside one block.
- **Copies**: step 4 can leave many copies. Choosing a phi's register to
  match its operands (*coalescing*) removes them. In `sum_below`, putting
  `%16` in `%28`'s register and `%21` in `%29`'s leaves no copies on the
  back edge at all.

## The backward pass

D25 plans one pass, backwards over each function, that does instruction
selection, register assignment, and encoding together, as LuaJIT's
assembler does for its traces. Backwards has two advantages:

- **The last use is seen first.** Going backwards, the first time a value
  is seen is its last use, so that's where it's given a register. Where it
  was defined is where the register becomes free. No separate liveness
  pass is needed for straight-line code.
- **Each instruction sees how its result is used.** By the time `%9 =
  LT %29 %1` is reached, its only use, `BR %9 :2`, has been seen. So the
  compare can set the flags and the branch can use them, without the 0 or 1
  ever being put in a register. That's why `%9` was "the flags" above.

Within one block this is simple. Between blocks it isn't, and that's the
open design question (D26, "What's likely to change" 7):

- **Joins.** Walking backwards, a block is reached after its successors.
  At the end of `:2` in `clamp_add`, `:3` has already decided which
  register it wants `%20` in, so `:2` puts `%3` there (or copies it). That
  works, because when there's no loop, every successor is later in the
  order, so it's been done first.
- **Loops.** A back edge goes to an earlier block, which a backward walk
  hasn't reached yet. At the end of `sum_below`'s `:3`, the backward pass
  has to decide where `%16` and `%21` go, but `:1`, which decides where its
  phis want them, isn't done yet. And `%1` (`n`) is live around the whole
  loop, but the backward pass first sees it at a use inside the loop, with
  no idea that it has to survive the back edge.

Some ways of dealing with loops, which the design note will choose between:

- Before the backward pass, find what's live at each loop header (one
  liveness pass, as above), and decide registers for those values first.
  Then a back edge knows where everything has to be.
- Give values live across a loop's back edge a fixed home (a register for
  the whole loop, or a stack slot), and only use the backward pass's free
  choice for values that live inside one iteration.
- D25's fallback: a liveness pass, then an ordinary forward pass that
  assigns registers in order as above, with phis handled as copies.

D25 notes that TPDE's design (one pass that selects, allocates, and
encodes, given loop and liveness information found first) is evidence for
the first approach.

## Exercises

Run `misc/ssa/ssa.py --live --func NAME` on each.

1. `clamp_add` (lesson 1). What's the most live at once? Where is it?

2. In `fib` (lesson 3), which value is live everywhere from the start of
   the loop to its end, but never changes? Why can't it share a register
   with anything in the loop?

3. In `clamp_add`, `%20 = PHI i64 [:2 %3] [:1 %4]`. If `%20` is given the
   same register as `%4`, which edge needs a copy? If it's given the same
   register as `%3`?

## Answers

<details>
<summary>1</summary>

3, in `:0`, after the three `PARAM`s and again after `%9 = GT`. After
`%4 = ADD %1 %2`, `%1` and `%2` are dead, so only `%3` and `%4` are live:

```
  %3 = PARAM i64 2                live: %1 %2 %3
  %4 = ADD i64 %1 %2              live: %3 %4
  %9 = GT i64 %4 %3               live: %3 %4 %9
```

With `%9` in the flags, 2 registers are enough after the parameters.
</details>

<details>
<summary>2</summary>

`%1`, `n`. It's used by the loop test on every iteration, so it's live
at every point in the loop, including at the definition of every value
in the loop. A value whose register it shared would overwrite it.
</details>

<details>
<summary>3</summary>

In the same register as `%4`, the edge from `:1` needs nothing and the
edge from `:2` needs a copy of `%3`, which is lesson 1's
`mov rax, r8`. In the same register as `%3`, the edge from `:2` needs
nothing, and the edge from `:1` needs a copy of `%4`. Either way one edge
has a copy, since `%3` and `%4` are both live in `:0` and can't share.
</details>

## Reading

EaC 9.2.2 (p. 456), live-variable analysis. 13.2 (p. 665), live ranges,
interference, and spilling. 13.3.2 (p. 677), a bottom-up allocator inside
one block, which spills the value whose next use is furthest away. 13.5.3,
"Allocation Based on SSA Names" (p. 704), on why SSA's interference graphs
are easy to color.
