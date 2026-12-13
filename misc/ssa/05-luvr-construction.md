# Lesson 5: How luvr's pass builds SSA

This is the algorithm the C pass will use. It's lesson 1's backwards
lookup, done for every load in one forward walk over the function, plus a
way of handling loops. Everything here can be run: `ssa.py` in this
directory is a working model of the pass, and `--trace` prints each step,
so you don't have to simulate it by hand.

```
misc/ssa/ssa.py --trace file.luv           # trace every function in file.luv
misc/ssa/ssa.py --trace --func f file.luv  # only f
misc/ssa/ssa.py --raw --func f file.luv    # the raw IL as well
misc/ssa/ssa.py --check file.luv           # also run both in interp.py and compare
```

It uses `out/md/luv` to compile a `.luv` file, so build with `m d` first.
New values, phis included, get numbers past the end of the function's raw
numbers, so they won't match the numbers in lessons 1 to 3.

## The walk

The pass goes through the blocks in order, and through each block's
instructions in order. For each block it keeps the current value of each
promoted slot. For each instruction:

- `STORE` to a promoted slot: record the stored value as the slot's
  current value in this block. Nothing is output.
- `LOAD` from a promoted slot: look up the slot's current value in this
  block (below), and use that wherever the load's result was used. Nothing
  is output.
- `SLOT` of a promoted slot: dropped, since nothing uses it any more.
- Anything else: output, with its operands replaced where they referred
  to a load that was replaced.

The lookup is lesson 1's:

1. If this block has a current value for the slot, that's the answer.
2. Otherwise, if this is the first block, nothing has stored the slot yet,
   so the answer is zero. luv locals start at zero.
3. Otherwise, if the block has one predecessor, ask it. Its answer is the
   value at its end, since it's already been walked.
4. Otherwise ask each predecessor. If they all give the same value, that's
   the answer. If not, make a phi in this block with their answers as
   operands. The phi is the answer.

Whatever the answer is, it's recorded as the block's current value, so the
next load of the same slot in this block finds it at step 1.

## A join: clamp_add

```
def int clamp_add(int a, int b, int hi):
    x = a + b
    if x > hi:
        x = hi
    return x * 2
```

The trace:

```
; clamp_add
  promoting $0 x
  :0
    store %4 to $0 x
    %8 = load of $0 x:
      :0 has %4
    %8 is %4
  :2, preds :0, idom :0
    store %3 to $0 x
  :1, preds :0, idom :0
  :3, preds :2 :1, idom :0
    %18 = load of $0 x:
      :3 has nothing yet, asking its predecessors :2 :1
        :2 has %3
        :1 has nothing yet, asking its predecessor :0
          :0 has %4
      different, so a phi in :3: %20 = PHI i64 [:2 %3] [:1 %4]
    %18 is %20
```

- In `:0`, the store records `%4` as `x`. The load at `%8` finds it (step
  1), so every use of `%8` becomes `%4`.
- In `:2`, the store records `%3`.
- `:1` has no instructions.
- In `:3`, the load has nothing in `:3`, which has two predecessors (step
  4). `:2` has `%3`. `:1` has nothing, and one predecessor, so it asks `:0`
  (step 3), which has `%4`. They differ, so there's a phi.

The result is lesson 1's, with the phi numbered `%20`:

```
:3
  %20 = PHI i64 [:2 %3] [:1 %4]
  %19 = MUL i64 %20 2
  RET i64 %19
```

## A join with no phi

`first_multiple` from lesson 2 exits its loop two ways, so `:2` has two
predecessors. Neither path changes `i` after the loop header, so both
answers are the header's phi, and step 4 finds they're the same:

```
  :2, preds :1 :5, idom :1
    %27 = load of $0 i:
      :2 has nothing yet, asking its predecessors :1 :5
        :1 has %28
        :5 has nothing yet, asking its predecessor :3
          :3 has %28
      all the same, so :2 gets %28
```

## Loops

The lookup only asks blocks that have already been walked. That's always
true of forward predecessors, but not of a loop header's back edge
predecessors, which come later. When the walk reaches a loop header, it
can't know what the end of the loop will have stored.

There are two ways of dealing with this.

**Braun et al.: incomplete phis.** A block is *sealed* once all its
predecessors have been walked. A lookup that reaches an unsealed block
(only ever a loop header) can't ask all its predecessors, so it makes a
phi with the back edge operands left empty, and carries on. When the loop's
last block is done, the header is sealed, and the empty operands are filled
in by asking the back edge predecessors. Then each of these phis is
checked. If the loop never changed the variable, the phi is trivial
(lesson 3), `PHI [:0 %3] [:3 itself]`, so it's removed and every use of it
is replaced by `%3`. That last step needs a list of each value's uses, so
that they can be found and changed.

**luvr: the loop's stored slots.** The front end already knows, for each
loop, which slots are stored anywhere inside it (D26, "Slots"). Only those
can have a different value coming around the back edge. So, at a loop
header:

- Make a phi for each slot the loop stores, before walking anything in the
  header. Fill in the operands from the forward predecessors right away.
  Leave the back edge operands empty.
- When a block with a back edge to the header has been walked, fill in that
  edge's operands, by looking up each slot at the end of that block.
- A slot the loop doesn't store gets no phi. A lookup that reaches the
  header asks only its forward predecessors, since the back edge can only
  bring back what came in.

There's never a phi that has to be removed again, so there's no need for
use lists. Here's `scaled_sum`, where `m` is read in the loop but not
stored:

```
def int scaled_sum(int n, int k):
    m = k * 2
    total = 0
    i = 0
    for i < n:
        total += m
        i += 1
    return total
```

```
  :1, preds :0 :3, idom :0
    loop header, back edges from :3, stored in the loop: $1 total, $2 i
      $1 total from :0:
        :0 has 0
    phi for $1 total: %32 = PHI i64 [:0 0] [:3 ?]
      $2 i from :0:
        :0 has 0
    phi for $2 i: %33 = PHI i64 [:0 0] [:3 ?]
    %12 = load of $2 i:
      :1 has %33
    %12 is %33
  :3, preds :1, idom :1
    %17 = load of $1 total:
      :3 has nothing yet, asking its predecessor :1
        :1 has %32
    %17 is %32
    %19 = load of $0 m:
      :3 has nothing yet, asking its predecessor :1
        :1 has nothing yet, asking its predecessor :0
          :0 has %3
    %19 is %3
    store %20 to $1 total
    %24 = load of $2 i:
      :3 has nothing yet, asking its predecessor :1
        :1 has %33
    %24 is %33
    store %25 to $2 i
    back edge to :1, $1 total:
      :3 has %20
    now %32 = PHI i64 [:0 0] [:3 %20]
    back edge to :1, $2 i:
      :3 has %25
    now %33 = PHI i64 [:0 0] [:3 %25]
```

The `?`s are the empty back edge operands, filled in at the end of `:3`.
The load of `m` goes through `:1` to `:0` without making a phi, because
`m` isn't in the loop's stored list. Braun et al. would have made an
incomplete phi for `m` in `:1` here, and removed it when `:1` was sealed.

## Two back edges, and a phi that's its own operand

`count_odd` from lesson 2 has a `continue`, so its header has two back
edges, from `:5` (the `continue`) and `:4` (the end of the body):

```
  :5, preds :3, idom :3
    back edge to :1, $1 i:
      :5 has nothing yet, asking its predecessor :3
        :3 has %14
    now %34 = PHI i64 [:0 0] [:5 %14] [:4 ?]
    back edge to :1, $0 count:
      :5 has nothing yet, asking its predecessor :3
        :3 has nothing yet, asking its predecessor :1
          :1 has %35
    now %35 = PHI i64 [:0 0] [:5 %35] [:4 ?]
```

Coming back through the `continue`, `count` hasn't been stored, so the
lookup goes all the way back to the header and finds the header's own phi.
That's lesson 2's exercise 2, found mechanically.

## Phis that nothing uses

`fib` stores `t` inside its loop, so `t` gets a header phi, even though
every read of `t` comes after `t = a + b` in the same iteration:

```
    loop header, back edges from :3, stored in the loop: $3 t, $0 a, $1 b, $2 i
      $3 t from :0:
        :0 is the start of the function, and nothing stored $3 t, so it's zero
    phi for $3 t: %38 = PHI i64 [:0 0] [:3 ?]
```

Nothing ever uses `%38`. This is lesson 4's minimal-SSA dead phi, and the
one case where the stored lists make a phi that the lookup alone wouldn't
have. The code generator works backwards from uses, so it never reaches
`%38`, and it costs one IL instruction. Its `[:0 0]` operand is step 2:
nothing had stored `t` before the loop.

## What else the pass does

- **Unreachable blocks are dropped.** A block that no path from the entry
  reaches has no forward predecessors, and lookups there would have no
  answer. Nothing reachable can use a value from one, so the pass leaves
  it out. The trace says "unreachable, dropped" when this happens.
- **Some slots aren't promoted.** Lesson 6.
- **Folding and CSE** happen as each instruction is copied. Lesson 7.

## Details for the C pass

The prototype has some conveniences that the C pass won't:

- It works out each loop's stored slots, and which slots escape, by looking
  at the whole function first. The C pass gets both from the front end.
- It keeps each block's phis in a list of their own. A phi at a loop
  header is made before the header's instructions, so it can be output
  first. But a phi at an ordinary join is made by a load partway through
  the block, after some of the block's instructions have already been
  output. The C pass has to put those phis somewhere that ends up at the
  start of the block. This isn't decided yet.

## Try it

`ssa.py --check` runs every function of the original and the SSA version in
`interp.py` and compares the results. It passes on every test in `test/`
that runs. It's worth running it with `--trace` on anything you write that
makes you wonder what happens.

## Exercises

These are "predict, then run". For each, write down where you think the
phis go and what their operands are, then check with
`misc/ssa/ssa.py --trace --func NAME file.luv`.

1. A nested loop. Which slots are in each loop's stored list? Which of the
   phis does nothing use?

   ```
   def int grid(int n):
       total = 0
       i = 0
       for i < n:
           j = 0
           for j < n:
               total += 1
               j += 1
           i += 1
       return total
   ```

2. A loop that exits through a `break`. Is there a phi outside the loop?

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

3. In `scaled_sum`, what would Braun et al.'s method create for `m`, and
   when would it be removed?

## Answers

<details>
<summary>1</summary>

The outer loop stores `j`, `total`, and `i` (the inner loop's stores
count, since it's inside). The inner loop stores `total` and `j`. So the
outer header gets three phis and the inner header two:

```
:1
  %41 = PHI i64 [:0 0] [:5 %45]     ; j
  %42 = PHI i64 [:0 0] [:5 %44]     ; total
  %43 = PHI i64 [:0 0] [:5 %34]     ; i
  %9 = LT i64 %43 %1
  BR %9 :2
:3
:4
  %44 = PHI i64 [:3 %42] [:6 %22]   ; total
  %45 = PHI i64 [:3 0] [:6 %27]     ; j
  %17 = LT i64 %45 %1
  BR %17 :5
```

`%41`, the outer header's phi for `j`, is never used. `j = 0` comes before
every read of `j` in the outer loop's body, like `t` in `fib`.
</details>

<details>
<summary>2</summary>

Yes. The exit block `:2` has two predecessors: the header, when `i < n`
fails, and the `break`. `last` is the header's phi on the first path, and
`i`'s value on the second (from `last = i`, after the header). Those
differ, so `:2` gets a phi, made by the load in `return last`:

```
:2
  %37 = PHI i64 [:1 %35] [:5 %36]
  RET i64 %37
```

That's the kind of phi that's made partway through a walk (here at the
start of `:2`, but it could have been further down), described in
"Details for the C pass".
</details>

<details>
<summary>3</summary>

When the load of `m` in `:3` asks `:1`, `:1` isn't sealed yet, because its
back edge predecessor `:3` is the block being walked. So Braun et al. make
an incomplete phi for `m` in `:1`, fill in `[:0 %3]` from the forward
predecessor, and use the phi as `m`'s value in `:3`. When `:3` is done,
`:1` is sealed, and the back edge operand is looked up at the end of `:3`.
`:3` never stored `m`, so the answer is the phi itself, giving
`PHI [:0 %3] [:3 itself]`. That's trivial, so it's removed, and the use in
`:3` is changed to `%3`.
</details>

## Reading

Braun et al., "Simple and Efficient Construction of Static Single
Assignment Form" (CC 2013), sections 2.1 to 2.3, if you want the original.
It's short, and its Algorithms 1 to 4 are the lookup, sealing, and trivial
phi removal described above. EaC doesn't cover this method.
