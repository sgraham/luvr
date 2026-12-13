# Lesson 2: Control flow graphs and dominance

Lesson 1 found where a phi goes by asking predecessors, one load at a time.
This lesson is the vocabulary that the construction algorithms (lessons 4
and 5), CSE (lesson 7), and the code generator use instead: predecessors,
back edges, and above all dominance. It ends with how the SSA pass can
find every block's dominator in one forward walk, and why that only works
because luv has no `goto`.

## Blocks and edges in the IL

A *basic block* is a sequence of instructions that's only entered at the
top and only left at the bottom. In the IL, a block starts at `BLOCK` (the
`:n` lines) and ends at the next one. Its edges to other blocks come from
how it ends:

| Block ends with | Successors |
|---|---|
| `JMP :b` | `:b` |
| `BR c :b` | `:b` (when `c` is zero) and the next block (when it isn't) |
| `RET` | none |
| nothing, the next `BLOCK` follows | the next block |

The *predecessors* of a block are the blocks that have it as a successor.
The *entry* is the first block, `:0`, which has no predecessors.

The block numbers are assigned in the order the parser creates them, which
isn't the order they're in. In `clamp_add` the order was `:0 :2 :1 :3`.
Everything below that talks about order means the order in the dump, which
is source order.

## first_multiple

```
def int first_multiple(int n, int k):
    i = 1
    for i < n:
        if i % k == 0:
            break
        i += 1
    return i
```

```
func i64 @first_multiple
  slot $0 i64 i
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  ;     i = 1
  %3 = SLOT $0
  STORE i64 1 %3
:1
  ;     for i < n:
  %6 = SLOT $0
  %7 = LOAD i64 %6
  %8 = LT i64 %7 %1
  BR %8 :2
:3
  ;         if i % k == 0:
  %11 = SLOT $0
  %12 = LOAD i64 %11
  %13 = REM i64 %12 %2
  %14 = EQ i64 %13 0
  BR %14 :4
:5
  ;             break
  JMP :2
:4
  ;         i += 1
  %19 = SLOT $0
  %20 = LOAD i64 %19
  %21 = ADD i64 %20 1
  %22 = SLOT $0
  STORE i64 %21 %22
  JMP :1
:2
  ;     return i
  %26 = SLOT $0
  %27 = LOAD i64 %26
  RET i64 %27
```

The order is `:0 :1 :3 :5 :4 :2`. Applying the table:

| Block | Ends with | Successors | Predecessors |
|---|---|---|---|
| `:0` | falls through | `:1` | none |
| `:1` | `BR %8 :2` | `:2`, `:3` | `:0`, `:4` |
| `:3` | `BR %14 :4` | `:4`, `:5` | `:1` |
| `:5` | `JMP :2` | `:2` | `:3` |
| `:4` | `JMP :1` | `:1` | `:3` |
| `:2` | `RET` | none | `:1`, `:5` |

![first_multiple's CFG](fig/02-first-cfg.svg)

`:2` has two predecessors because there are two ways out of the loop: the
condition failing in `:1`, and the `break` in `:5`.

## Back edges and loop headers

An edge from a block to a block that's earlier in the order is a *back
edge*, and its target is a *loop header*. Here that's `:4` to `:1`. A
`continue` would add another back edge to the same header.

[D26](../design/D26-il.md) ("Blocks and control flow") relies on two rules
that hold because luv only has structured control flow:

1. Blocks are in source order.
2. Every predecessor of a block comes before it, except for the back edges
   of a loop, which go to a block flagged as a loop header.

So a block's predecessors are split into *forward predecessors*, which are
earlier in the order, and back edge predecessors, which are later. Only a
loop header has the second kind. The rest of this lesson depends on rule
2.

## Dominance

Block `A` *dominates* block `B` if every path from the entry to `B` goes
through `A`. A block dominates itself. `A` *strictly dominates* `B` if it
dominates `B` and isn't `B`.

In `first_multiple`:

- `:0` dominates everything, since every path starts there.
- `:1` dominates everything but `:0`. Each of the other blocks is only
  reached from the loop, and the loop is only entered through `:1`.
- `:3` dominates `:5` and `:4`, but not `:2`. The path `:0 :1 :2` reaches
  `:2` without going through `:3`.
- `:5` dominates only itself. `:2` can be reached without it.

Dominance is about all paths, not about whether `A` is earlier, or whether
`A` *can* come before `B`. `:3` is before `:2` in the order, and some paths
to `:2` go through `:3`, but not all of them.

The *immediate dominator* of `B` (`idom(B)`) is its closest strict
dominator: the one that every other strict dominator of `B` also
dominates. Every block except the entry has exactly one. Drawing an edge
from each block's immediate dominator to the block gives a tree, the
*dominator tree*:

![first_multiple's dominator tree](fig/02-first-domtree.svg)

`A` dominates `B` exactly when `A` is `B` or an ancestor of `B` in the
tree. The tree says nothing about how control flows, only about which
blocks must be passed through. `:2` is a child of `:1`, not of `:5`, even
though `:5` jumps to it.

## What dominance is used for

**SSA's basic rule.** In SSA, a value's definition dominates every use of
it. If it didn't, there'd be a path to the use that skipped the definition,
and the value would be undefined on that path. For `first_multiple` the
SSA form has `%7 = PHI i64 [:0 1] [:4 %21]` in `:1`, and `RET i64 %7` in
`:2`. That's valid because `:1` dominates `:2`. A phi's operands are the
exception. Each one only has to be available at the end of its
predecessor, so `%21`, in `:4`, needs to dominate `:4`, not `:1`.

**CSE.** If `i % k` was computed in `:3` and again in `:2`, the second
couldn't reuse the first, because `:3` doesn't dominate `:2`. On the path
`:0 :1 :2`, it was never computed. If it was computed in `:1`, it could be
reused anywhere `:1` dominates. "Is there an earlier equal instruction"
always means "earlier in a dominating block".

**Where phis go.** In lesson 1, a phi was needed where two different
values of a variable first meet. Dominance makes "first meet" precise. A
store in block `A` is the only value of the variable everywhere `A`
dominates, until another store. Where `A`'s dominance ends, values from
other paths can arrive too. Those places are `A`'s *dominance frontier*:
the blocks that `A` doesn't strictly dominate but that have a predecessor
that `A` dominates.

In `first_multiple`, `i` is stored in `:0` and `:4`. `:4`'s only
successor is `:1`, which `:4` doesn't dominate, so `:1` is in the
dominance frontier of `:4`, and `i` needs a phi there. `:2` is in the
dominance frontier of `:5` and of `:3`, but neither stores `i`, so nothing
new arrives at `:2` that wasn't already the value in `:1`. It needs no phi,
even though it has two predecessors.

Lesson 4 is the classic construction, which places phis in exactly this
way, plus one more step (a phi is itself a new definition, so it can need
phis in its own frontier).

## Finding dominators in one forward walk

For any CFG, the dominators of `B` are `B` plus the dominators that all of
`B`'s predecessors have in common. That's circular when there are loops,
so general compilers iterate it until nothing changes. Cooper, Harvey, and
Kennedy's algorithm (in the reading) is a fast form of that iteration.

### From sets to one immediate dominator

The iteration is easiest to see with sets:

```
dom[entry] = {entry}
dom[n] = {n} ∪ (the intersection of dom[p] for each predecessor p of n)
```

For `first_multiple`, that gives:

| Block | `dom` |
|---|---|
| `:0` | `{:0}` |
| `:1` | `{:0 :1}` (the back edge from `:4` adds nothing, see below) |
| `:3` | `{:0 :1 :3}` |
| `:5` | `{:0 :1 :3 :5}` |
| `:4` | `{:0 :1 :3 :4}` |
| `:2` | `{:2}` ∪ (`{:0 :1}` ∩ `{:0 :1 :3 :5}`) = `{:0 :1 :2}` |

Each of these sets is a chain. Of any two blocks in one, one dominates the
other: `:0` dominates `:1`, which dominates `:3`, and so on. That's always
true, because every path to `n` passes through all of its dominators, and
if one path went through `a` before `b` and another went through `b`
before `a`, the two could be spliced into a path that skips one of them.

So a block's set is the block followed by its immediate dominator, then
that block's immediate dominator, and so on up to the entry. Storing
`idom[n]` stores the whole set, as a linked list that `idom[idom[n]]`
and so on walks. A set is named by its lowest block, the one every other
block in it dominates.

The intersection of two of these sets is also a chain, ending at the
entry, and its lowest block is where walking up from both meet. That's
what `common` (Cooper, Harvey, and Kennedy's `intersect`) finds. Its
result is one block, but that block names the whole intersected set. For
`:2`, the walk from `:5` goes up to `:3`, then `:1`, and meets the walk
from `:1`, so the intersection is the chain named by `:1`, which is
`{:0 :1}`. Adding `:2` at the bottom means making `:1` its parent, so
`idom[:2]` is `:1`.

Note that the walk starts at the predecessors themselves, not at their
immediate dominators, since a block is in its own set. If `:5` were `:2`'s
only predecessor, `idom[:2]` would be `:5`.

With rule 2, one walk in order is enough:

```python
# Returns the immediate dominator of each block. blocks is in the dump's
# order, and preds has each block's predecessors.
def find_idoms(blocks, preds):
    order = {b: n for n, b in enumerate(blocks)}
    idom = {blocks[0]: None}

    # The nearest common dominator of a and b. Dominators are always
    # earlier in the order, so the later of the two moves up the tree until
    # they meet.
    def common(a, b):
        while a != b:
            while order[a] > order[b]:
                a = idom[a]
            while order[b] > order[a]:
                b = idom[b]
        return a

    for b in blocks[1:]:
        fwd = [p for p in preds[b] if order[p] < order[b]]
        d = fwd[0]
        for p in fwd[1:]:
            d = common(d, p)
        idom[b] = d
    return idom
```

For `:2` in `first_multiple`, the forward predecessors are `:1` and `:5`.
`common(:1, :5)` moves `:5` up to `:3`, then to `:1`, where they meet, so
`idom(:2)` is `:1`.

Two things make this exact rather than a first guess:

- **Forward predecessors are already done.** They're earlier in the order,
  so their immediate dominators were found before `B` is reached. That's
  rule 2.
- **Back edges can be ignored.** A back edge comes from inside a loop, to
  its header. The loop can only be entered through its header, so the
  header dominates the back edge's source, and so does everything that
  dominates the header. Including that predecessor can't remove anything
  from what the forward predecessors have in common.

The second point is where `goto` would break things. With `goto`, a loop
can be entered in the middle, a back edge's source isn't necessarily
dominated by the header, and the walk has to be repeated until nothing
changes. Graphs where every loop has a single entry are called
*reducible*. Structured control flow always gives a reducible graph, and
luv relies on it.

A block that nothing jumps to or falls into, like code after a `return`,
has no forward predecessors. It's unreachable, so it has no dominator, and
the SSA pass skips it.

## Summary

- A block's edges come from how it ends. Its predecessors come from every
  other block's edges.
- In luv's IL, every predecessor is earlier in the order, except back
  edges, which go to loop headers.
- `A` dominates `B` if every path to `B` goes through `A`. The immediate
  dominators form a tree.
- A value's definition must dominate its uses. A reused computation must be
  in a dominating block. A variable's phis go where the dominance of the
  blocks that store it ends, its dominance frontiers.
- Because back edges can be ignored and forward predecessors come first,
  one walk in order finds every immediate dominator. That needs control
  flow without `goto`.

## Exercises

1. Here's a loop with `continue`. Give each block's predecessors, mark the
   back edges, and draw the dominator tree.

   ```
   def int count_odd(int n):
       count = 0
       i = 0
       for i < n:
           i += 1
           if i % 2 == 0:
               continue
           count += 1
       return count
   ```

   ```
   func i64 @count_odd
     slot $0 i64 count
     slot $1 i64 i
   :0
     %1 = PARAM i64 0
     ;     count = 0
     %2 = SLOT $0
     STORE i64 0 %2
     ;     i = 0
     %4 = SLOT $1
     STORE i64 0 %4
   :1
     ;     for i < n:
     %7 = SLOT $1
     %8 = LOAD i64 %7
     %9 = LT i64 %8 %1
     BR %9 :2
   :3
     ;         i += 1
     %12 = SLOT $1
     %13 = LOAD i64 %12
     %14 = ADD i64 %13 1
     %15 = SLOT $1
     STORE i64 %14 %15
     ;         if i % 2 == 0:
     %17 = SLOT $1
     %18 = LOAD i64 %17
     %19 = REM i64 %18 2
     %20 = EQ i64 %19 0
     BR %20 :4
   :5
     ;             continue
     JMP :1
   :4
     ;         count += 1
     %25 = SLOT $0
     %26 = LOAD i64 %25
     %27 = ADD i64 %26 1
     %28 = SLOT $0
     STORE i64 %27 %28
     JMP :1
   :2
     ;     return count
     %32 = SLOT $0
     %33 = LOAD i64 %32
     RET i64 %33
   ```

2. Continuing with `count_odd`: which blocks store `count`, and which store
   `i`? Where do the phis go, and what are their operands? One of them has
   an operand that might look odd at first.

3. `and` is compiled with a temporary slot, `$1` below, that's stored on
   each path and loaded after they join. Give the predecessors and
   immediate dominators, then place the phis for `$1` and for `r`.

   ```
   def int both(int a, int b):
       r = 0
       if a > 0 and b > 0:
           r = 1
       return r
   ```

   ```
   func i64 @both
     slot $0 i64 r
     slot $1 i32
   :0
     %1 = PARAM i64 0
     %2 = PARAM i64 1
     ;     r = 0
     %3 = SLOT $0
     STORE i64 0 %3
     ;     if a > 0 and b > 0:
     %5 = GT i64 %1 0
     %6 = SLOT $1
     STORE i32 %5 %6
     BR %5 :1
   :2
     %10 = GT i64 %2 0
     %11 = SLOT $1
     STORE i32 %10 %11
   :1
     %14 = SLOT $1
     %15 = LOAD i32 %14
     BR %15 :3
   :4
     ;         r = 1
     %18 = SLOT $0
     STORE i64 1 %18
     JMP :5
   :3
   :5
     ;     return r
     %23 = SLOT $0
     %24 = LOAD i64 %23
     RET i64 %24
   ```

4. In `find_idoms`, suppose `:5` were printed before `:3` in
   `first_multiple`, with the same edges. What goes wrong? Which of
   D26's rules has been broken?

5. In lesson 1's backwards lookup, a block with one predecessor asks that
   predecessor. In this lesson's terms, what's the relationship between a
   block with exactly one predecessor and that predecessor?

## Reading

*Engineering a Compiler* (Cooper and Torczon, 3rd ed.):

- 9.2.1 (p. 452), dominance as an iterative data-flow problem, with full
  `DOM` sets.
- 9.5.2 (p. 508), the same calculation storing only `IDOM`, which is this
  lesson's `find_idoms`. It's the book's version of the Cooper, Harvey, and
  Kennedy paper. It repeats the walk until nothing changes, because it
  handles any CFG.
- 9.5.1 (p. 505), reducibility, for why luv's CFGs only need one walk.
- 9.3.2 (p. 472), dominator trees and dominance frontiers, including the
  join walk from [the cheat sheet](cheatsheet.md).

## Answers

<details>
<summary>1</summary>

The order is `:0 :1 :3 :5 :4 :2`.

| Block | Successors | Predecessors |
|---|---|---|
| `:0` | `:1` | none |
| `:1` | `:2`, `:3` | `:0`, `:5`, `:4` |
| `:3` | `:4`, `:5` | `:1` |
| `:5` | `:1` | `:3` |
| `:4` | `:1` | `:3` |
| `:2` | none | `:1` |

Both `:5` to `:1` (the `continue`) and `:4` to `:1` (the end of the body)
are back edges. `:1` is the only loop header.

The immediate dominators are `:1` for `:3` and `:2`, `:3` for `:5` and
`:4`, and `:0` for `:1`:

```
:0
└── :1
    ├── :3
    │   ├── :5
    │   └── :4
    └── :2
```

`:1`'s back edge predecessors were never needed. Its only forward
predecessor is `:0`.
</details>

<details>
<summary>2</summary>

`i` is stored in `:0` and `:3`. `count` is stored in `:0` and `:4`. The
dominance frontier of `:3` is `{:1}` (through both `:5` and `:4`), and the
dominance frontier of `:4` is `{:1}`. So both phis are in `:1`, with an
operand for each of its three predecessors, in the order `:0 :5 :4`:

```
:1
  %8 = PHI i64 [:0 0] [:5 %14] [:4 %14]     ; i
  %34 = PHI i64 [:0 0] [:5 %34] [:4 %27]    ; count
```

The odd one is `[:5 %34]`. Coming back to the header through the
`continue`, `count` hasn't changed since the header, so its value along
that edge is the phi itself. That's normal for a variable that a loop only
sometimes changes.

`i` has the same value, `%14`, along both back edges. It still needs a
phi, because the value from `:0` is different.
</details>

<details>
<summary>3</summary>

The order is `:0 :2 :1 :4 :3 :5`.

| Block | Successors | Predecessors | idom |
|---|---|---|---|
| `:0` | `:1`, `:2` | none | none |
| `:2` | `:1` | `:0` | `:0` |
| `:1` | `:3`, `:4` | `:0`, `:2` | `:0` |
| `:4` | `:5` | `:1` | `:1` |
| `:3` | `:5` | `:1` | `:1` |
| `:5` | none | `:4`, `:3` | `:1` |

`$1` is stored in `:0` and `:2`. The dominance frontier of `:2` is `{:1}`,
so the phi for `$1` is in `:1`: `%15 = PHI i32 [:0 %5] [:2 %10]`. Along
the edge from `:0`, `%5` is always `0`, since that edge is only taken when
`a > 0` is false. The phi doesn't know that, but folding could use it.

`r` is stored in `:0` and `:4`. The dominance frontier of `:4` is `{:5}`,
so the phi for `r` is in `:5`: `%24 = PHI i64 [:4 1] [:3 0]`.

There are no loops, so there are no back edges, and `:1`'s idom comes from
`common(:0, :2)`, which is `:0`.
</details>

<details>
<summary>4</summary>

`:5` would be visited before `:3`, its only predecessor. `:3` would look
like a later block, so `:3` to `:5` would be treated as a back edge, and
`:5` would have no forward predecessors. `fwd[0]` fails, or if that's
guarded, `:5` looks unreachable. Rule 2 is broken. `:3` is a predecessor of
`:5`, it comes after it, and the edge isn't a back edge to a loop header.
</details>

<details>
<summary>5</summary>

If `B` has exactly one predecessor `P`, every path to `B` goes through
`P`, so `P` dominates `B`. It's also the immediate dominator, since any
other strict dominator of `B` has to dominate `P` too. In the backwards
lookup, a block with one predecessor asks its immediate dominator. A block
with several predecessors asks all of them, and lesson 4 shows that this
is the only place a phi can be needed.
</details>
