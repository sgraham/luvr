# Lesson 8: Leaving SSA

A machine has no phis, so before (or while) generating code, each phi has to
become copies. Lesson 3 showed the idea: a phi is a copy on each incoming
edge, done at the end of the predecessor, and a block's phis copy in
parallel. This lesson is the two things that make that harder than it
sounds, and how to deal with them:

- **Critical edges**, where there's no place to put an edge's copies.
- **Ordering**, where doing an edge's copies one at a time overwrites
  something that a later copy still needs.

`ssa.py --copies` does this translation and prints the result, and
`--check` runs it in `interp.py`. Two flags turn off each fix, so the
problems can be seen failing: `--no-split` and `--no-sequence`.

## The simple case

`either` from lesson 3:

```
; copies for the phis of either
; edge :3 -> :1: %16 := %3
; edge :2 -> :1: %16 := %10
func i32 @either
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = GT i64 %1 0
  BR %3 :2
:3
  %16 = ADD i32 %3 0
  JMP :1
:2
  %10 = GT i64 %2 0
  %16 = ADD i32 %10 0
:1
  RET i32 %16
```

`interp.py` doesn't mind a value being assigned twice, so a copy is written
as an instruction that doesn't change its operand (`ADD x 0`). In the code
generator, a copy is a `mov`, or nothing, if both values were given the same
register.

Each copy goes at the end of the predecessor, before its jump. Both
predecessors here have one successor, so the copies only run on the way to
`:1`.

## Critical edges

An edge is *critical* when the block it leaves has more than one successor,
and the block it enters has more than one predecessor. `both` from lesson
2 has one:

```
def int both(int a, int b):
    r = 0
    if a > 0 and b > 0:
        r = 1
    return r
```

```
; copies for the phis of both
; edge :0 -> :1 is critical, so it's split with a new block :6: %25 := %5
; edge :2 -> :1: %25 := %10
; edge :4 -> :5: %26 := 1
; edge :3 -> :5: %26 := 0
```

`%25` is the phi for the `and`'s temporary, in `:1`. The edge from `:0` to
`:1` is taken when `a > 0` is false. `:0` ends with `BR %5 :1`, so it has
two successors, `:1` and `:2`, and `:1` has two predecessors, `:0` and
`:2`.

- At the end of `:0`, the copy `%25 := %5` would also run on the way to
  `:2`.
- At the start of `:1`, it would also run when coming from `:2`, where
  `%25` should be `%10`.

Neither works, so the edge gets a block of its own. The `BR` is changed to
go to a new block `:6`, which holds the copy and jumps to `:1`:

```
:0
  ...
  %5 = GT i64 %1 0
  BR %5 :6
...
:6
  %25 = ADD i32 %5 0
  JMP :1
```

This is *splitting* the edge. In machine code it costs a jump on that path,
and the new block can go anywhere, such as the end of the function.

Here, the copy at the end of `:0` would actually be harmless: on the way to
`:2`, `%25` gets overwritten by `:2`'s own copy before anything reads it.
That's luck. Whether it's safe in general depends on whether anything
reads the phi's value on the other path, and finding out takes the
liveness from lesson 9.

### How common they are in luv

Across `test/`, about one in five edges that need copies is critical.
Almost all of them come from `and` and `or`: the left side's `BR` jumps
straight to the join when it decides the result. An `if` without an
`else` doesn't make one, because the parser puts an empty block on the
"false" path (`:1` in `clamp_add`), and that block is where the copy goes.

Loops mostly don't either. A loop's back edges come from a `JMP` at the end
of the body, or from a `continue`, so the block they leave has one
successor. Of 2,190 back edges in the tests, two come from a `BR`. Both are
comprehensions with an `if` filter, where a failed filter branches straight
back to the loop header.

## The lost-copy problem

An unsplit critical edge can give wrong results, not just wasted copies.
EaC (9.3.5) calls this the *lost-copy problem*. luv's loops test at the top,
which makes it hard to trigger from luv code, so
`examples/lost_copy.il` is EaC's example written as raw IL by hand: a loop
with its test at the bottom.

```
i = 0
loop:
    y = i
    i = i + 1
while i < 5
return y
```

It returns 4, the value of `i` before the last increment. After the SSA
pass:

```
:1
  %14 = PHI i64 [:0 0] [:1 %15]     ; y (not used)
  %15 = PHI i64 [:0 0] [:1 %7]      ; i
  %7 = ADD i64 %15 1
  %10 = GE i64 %7 5
  BR %10 :1
:2
  RET i64 %15
```

`y = i` made `y`'s value `%15`, the phi for `i`, so `return y` is
`RET %15`. The pass replaced the load directly, which is what EaC calls copy
folding. That's what extends `%15`'s life past the end of the loop.

`:1` jumps back to itself when `i < 5`, so the edge from `:1` to `:1` is
critical: `:1` has two successors (itself and `:2`) and two predecessors
(`:0` and itself).

```
misc/ssa/ssa.py --copies --check examples/lost_copy.il
misc/ssa/ssa.py --copies --no-split --check examples/lost_copy.il
```

Split, it returns 4. Without the split, the copy `%15 := %7` goes at the
end of `:1`, and runs on the last iteration too, on the way out to `:2`.
`RET %15` then returns the new `i`, 5:

```
check: raw gave 4 b''
       ssa gave 5 b''
```

The copy's destination was still needed on the other path. Splitting the
edge fixes it. EaC also gives a fix for when an edge can't be split: if a
copy's destination is still live where the copy goes, save it in a new
value first, and use that on the other path.

## Ordering: the swap problem

Lesson 3 showed that a block's phis read all their operands before any of
them is written. As copies done one at a time, that means finding an order
where no copy overwrites a value that a later copy still reads. The rule
the prototype uses (`sequence_copies` in `ssa.py`):

1. Any copy whose destination isn't read by another pending copy can be
   done now. Do it, and repeat.
2. If none can be done, every pending copy is in a cycle. Copy one
   destination to a temporary, change the copies that read it to read the
   temporary instead, and go back to 1.

For `alternate`, the back edge has `x := y` and `y := x`. Neither can be
done first, so:

```
  %40 = ADD i64 %36 0       ; temp := x
  %36 = ADD i64 %37 0       ; x := y
  %37 = ADD i64 %40 0       ; y := temp
```

`examples/swap.luv` is `alternate(2)`. With `--no-sequence`, each edge's
copies are done in the order the phis are listed, and it returns 2
instead of 1:

```
misc/ssa/ssa.py --copies --no-sequence --check examples/swap.luv
```

On x64, a two-register cycle can be one `xchg`. A longer cycle can be done
with a chain of `xchg`s, or with a spare register as the temporary.

## In the code generator

None of this needs new IL. It's how the code generator handles phis when it
gets to them. The copies are between registers (or stack slots, for values
that didn't get a register), and lesson 9's register choices decide how
many there are. A good allocator gives a phi and its operands the same
register wherever it can, and then the copy disappears, as `%4` and `%18`
did in lesson 1's x64.

## Exercises

Predict the copies, then run `misc/ssa/ssa.py --copies --func NAME`.

1. `first_multiple` (lesson 2). Is any edge with copies critical?

2. Sequence these parallel copies, using the rule above:

   ```
   a := b,  b := a,  c := a
   ```

3. `either` uses `or`, but none of its edges with copies is critical. Why
   not, when `both`'s `and` has one?

## Answers

<details>
<summary>1</summary>

No. The only phi is `i`'s, at the loop header `:1`. Its predecessors are
`:0`, which falls through into `:1` and has one successor, and `:4`, which
ends with `JMP :1`. `:2` also has two predecessors (the loop test and the
`break`), but `i` is the same on both, so `:2` has no phi and needs no
copies.
</details>

<details>
<summary>2</summary>

`a` is read by `b := a` and `c := a`. `b` is read by `a := b`. `c` isn't
read by anything, so `c := a` goes first. Then `a` and `b` read each
other, a cycle, so a temporary is needed:

```
c := a
t := a
a := b
b := t
```

Doing `c := a` first matters. If the cycle were broken first, `c` would
have to read the temporary instead of `a`, which also works, but needs
one more change to the pending copies.
</details>

<details>
<summary>3</summary>

`either`'s `BR %3 :2` goes to `:2`, where the right side is evaluated,
and falls into `:3` when the result is already known. `:3` is a block with
just `JMP :1`, so the "already true" path has a block of its own for its
copy. In `both`, the `BR` jumps straight to the join `:1` when the left
side is false, with no block in between. Whether there's a critical edge
depends on which way the `BR` goes, which depends on how the parser lays
out each operator.
</details>

## Reading

EaC 9.3.5 (p. 485), "Translation out of SSA Form": the naive translation,
critical edges, the lost-copy problem (Fig. 9.18), and the swap problem
(Fig. 9.19). Its "unified approach" at the end is more machinery than
luvr needs.
