# Cheat sheet: working through a function by hand

There are several related graphs and tables, and it's easy to mix them up
partway. This is the order to fill them in, one table at a time, each
using only the ones before it. The example is `first_multiple` from
[lesson 2](02-dominance.md).

## Terms

| Term | Meaning | How to find it |
|---|---|---|
| successors of B | blocks B can go to next | from how B ends: `JMP :x` is `:x`, `BR c :x` is `:x` and the next block, `RET` is none, no terminator is the next block |
| predecessors of B | blocks that can go to B | every block that has B as a successor |
| back edge | an edge to a block that's earlier in the order | a successor that's earlier than the block |
| loop header | the target of a back edge | |
| A dominates B | every path from the entry to B goes through A | A is B, or an ancestor of B in the dominator tree |
| A strictly dominates B | A dominates B, and A isn't B | |
| idom(B) | B's closest strict dominator | the meeting point of walking up the tree from each forward predecessor (below) |
| dominator tree | each block's parent is its idom | |
| DF(A), the dominance frontier | blocks where A's dominance stops: A dominates one of their predecessors but doesn't strictly dominate them | the join walk (below) |

## 1. Blocks, in order, with successors

Write the blocks in the order the dump has them, not by label number.

| Block | Successors |
|---|---|
| `:0` | `:1` |
| `:1` | `:2`, `:3` |
| `:3` | `:4`, `:5` |
| `:5` | `:2` |
| `:4` | `:1` (back edge) |
| `:2` | none |

## 2. Predecessors

Turn the successor lists around. Mark the back edges.

| Block | Predecessors |
|---|---|
| `:0` | none |
| `:1` | `:0`, `:4` (back) |
| `:3` | `:1` |
| `:5` | `:3` |
| `:4` | `:3` |
| `:2` | `:1`, `:5` |

## 3. Immediate dominators, top to bottom

Go down the table in order. Ignore back edge predecessors.

- One forward predecessor: that's the idom.
- Several: start a finger at each predecessor. Repeatedly move whichever
  finger is latest in the order up to its idom (already filled in, since
  it's earlier), until all the fingers are on the same block. That block
  is the idom.

| Block | Forward predecessors | idom |
|---|---|---|
| `:1` | `:0` | `:0` |
| `:3` | `:1` | `:1` |
| `:5` | `:3` | `:3` |
| `:4` | `:3` | `:3` |
| `:2` | `:1`, `:5` | fingers at `:1` and `:5`. `:5` moves to `:3`, then `:1`. They meet: `:1` |

## 4. Dominator tree

Draw each block under its idom.

```
:0
└── :1
    ├── :3
    │   ├── :5
    │   └── :4
    └── :2
```

## 5. Dominance frontiers, by the join walk

Only blocks with two or more predecessors (joins) appear in any frontier.
For each join J, and each predecessor P of J (back edges included this
time): walk up the dominator tree from P, adding J to the frontier of each
block visited, and stop when the walk reaches idom(J), without adding to
that one.

- `:1` (preds `:0`, `:4`, idom `:0`):
  - from `:0`: that's idom(`:1`), so stop at once.
  - from `:4`: add `:1` to DF(`:4`). Up to `:3`: add to DF(`:3`). Up to
    `:1`: add to DF(`:1`). Up to `:0`: stop.
- `:2` (preds `:1`, `:5`, idom `:1`):
  - from `:1`: stop at once.
  - from `:5`: add `:2` to DF(`:5`). Up to `:3`: add to DF(`:3`). Up to
    `:1`: stop.

| Block | DF |
|---|---|
| `:0` | none |
| `:1` | `:1` |
| `:3` | `:1`, `:2` |
| `:5` | `:2` |
| `:4` | `:1` |
| `:2` | none |

## 6. Phis for one variable

List the blocks that store the variable. Put a phi in each block of their
frontiers. A phi is itself a new store, so add its block to the list and
repeat until nothing new is added.

For `i` in `first_multiple`, stored in `:0` and `:4`: DF(`:0`) is empty,
DF(`:4`) is `:1`, so a phi in `:1`. Then `:1` is a store too, and DF(`:1`)
is `:1`, which already has one. Done: one phi, in `:1`.
