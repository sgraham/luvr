# Lesson 7: Folding and CSE

The SSA pass copies each instruction it doesn't remove. While it does, it
can do two cheap improvements, because every operand is now a value that
never changes:

- **Folding**: if an instruction's result can be worked out at compile
  time, use that instead of the instruction.
- **CSE** (common subexpression elimination): if an equal instruction has
  already been output somewhere that's always run first, use its result
  instead.

Both are in D26 ("The SSA pass"), and both are in the prototype as
`--fold` and `--cse`.

## Folding

`--fold` folds an instruction when:

- All its operands are constants. `MUL i64 4 2` is `8`. The arithmetic is
  `interp.py`'s own, so it wraps at 32 or 64 bits exactly as it would at run
  time. A division by zero isn't folded, so that it still fails when the
  program runs.
- It's an identity: `x + 0`, `x - 0`, `x * 1`, `x | 0`, `x ^ 0`, a shift by
  0, `x & x`, and `x | x` are all `x`.

```
def int consts(int a):
    k = 4
    m = k * 2
    return a * m + 0
```

```
; consts
  :0
    %6 = MUL i64 4 2 folds to 8
    %12 = ADD i64 %11 0 folds to %11

func i64 @consts
:0
  %1 = PARAM i64 0
  %11 = MUL i64 %1 8
  RET i64 %11
```

(This trace and the next were run with `--fold --cse`, and the lines about
loads and stores are left out.)

Promotion is what makes this work. In the raw IL, `m` is
`LOAD i64 (SLOT $1)`, which can't be folded, since it's a read of memory.
After promotion, `k`'s load is the constant `4`, so `k * 2` has two
constant operands, and `m`'s load is `8`.

The fast tier doesn't fold branches. A `BR` on a constant would remove a
CFG edge, which changes predecessors and phis that have already been made.
That's for the optimizing tier.

## CSE

Two instructions compute the same value if they have the same operation,
the same type, and the same operands, and the operation is *pure*: its
result depends only on its operands. Arithmetic, compares, extensions,
conversions, and `SLOT` are pure. `LOAD`, `CALL`, and `ALLOC` aren't.

The pass keeps a table of the pure instructions it has output so far, by
(operation, type, operands). Before outputting one, it looks for an equal
one. That's EaC's value numbering (8.4.1), except that SSA makes it simpler.
Value numbering inside one block has to notice when a variable is assigned
again between the two computations. In SSA, an operand never changes, so if
the operands are the same values, the results are the same value.

### Only where it dominates

A match from another block can only be used if that block dominates the
current one. Otherwise there's a path where it never ran.

```
def int where(int a, int b, bool c):
    r = 0
    if c:
        r = a * b
    s = a * b
    return r + s
```

```
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = PARAM i32 2
  BR %3 :1
:2
  %8 = MUL i64 %1 %2
  JMP :3
:1
:3
  %22 = PHI i64 [:2 %8] [:1 0]
  %14 = MUL i64 %1 %2
  %21 = ADD i64 %22 %14
  RET i64 %21
```

`%14` is the same computation as `%8`, but `%8` is in `:2`, which doesn't
dominate `:3`. When `c` is false, `%8` was never computed. So `%14` stays.

The check is lesson 2's: walk up from the current block through its
immediate dominators, and see whether the match's block is on the way.
EaC's version of this (10.5.2, "Dominator-Based Value Numbering") walks
the dominator tree and keeps a table per block. The pass gets the same
result by walking blocks in order and checking dominance on each match.

### Repeated addresses

The most common CSE in luvr's IL is `SLOT`. The front end emits a new
`SLOT $k` for every use of a slot's address, and for slots that aren't
promoted, those are all the same value:

```
; main
  not promoting $0 pt: it's an aggregate
  :0
    %3 = SLOT $0 is the same as %1 in :0, which dominates :0
    %5 = SLOT $0 is the same as %1 in :0, which dominates :0
```

### Loads aren't matched

```
struct Point:
    int x
    int y

def int area(*Point p, int scale):
    w = p.x * scale
    h = p.x * scale
    return w * h
```

```
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = LOAD i64 %1
  %4 = MUL i64 %3 %2
  %7 = LOAD i64 %1
  %8 = MUL i64 %7 %2
  %15 = MUL i64 %4 %8
  RET i64 %15
```

`%7` loads from the same address as `%3`, with nothing in between, but
it's still loaded again, and so `%8` isn't a match for `%4` either (its
operand is `%7`, not `%3`). Two loads of one address only give the same
value if nothing could have written to that memory in between: no store
that might point to it, and no call. Knowing that means knowing which
pointers might point at the same memory (*alias analysis*), and the fast
tier doesn't do it (D26). It's one of the optimizing tier's passes, as
load and store forwarding (D25).

## What isn't done

- **Commutative operations aren't normalized.** `a * b` and `b * a` are
  different keys, so they don't match. Sorting the operands of `ADD`,
  `MUL`, `AND`, `OR`, `XOR`, and `EQ`/`NE` before the lookup would fix it.
- **Phis aren't matched.** Two phis in the same block with the same
  operands are the same value. EaC's DVNT checks for this. It's rare in
  luvr's IL.
- **Nothing is moved.** A computation that's in both arms of an `if`
  isn't moved up into the block before, and one inside a loop that's the
  same every iteration isn't moved out of it. Those are optimizing-tier
  passes too.

## Try it

`misc/ssa/ssa.py --fold --cse --trace file.luv`, and `--check` to make sure
the result still runs the same. Across `test/`, the SSA pass with folding
and CSE removes about half of all `SLOT`, `LOAD`, and `STORE`
instructions, and every test still gives the same result.

## Exercises

Predict what folds and what's matched, then run them with
`--fold --cse --trace`.

1. ```
   def int twice(int a, int b):
       x = a + b
       y = b + a
       return x * y
   ```

2. ```
   def int loop_inv(int n, int k):
       total = 0
       i = 0
       for i < n:
           total += k * 3
           i += 1
       return total + k * 3
   ```

   Is `k * 3` after the loop matched with the one inside it?

3. ```
   def int shifty(int a):
       b = a << 0
       c = b * 1 + 0
       return c - a
   ```

   What's left, and why isn't `c - a` folded to 0?

## Answers

<details>
<summary>1</summary>

Nothing is matched. `a + b` and `b + a` have their operands in a different
order, and the prototype doesn't sort them. With commutative operations
normalized, `y` would be `x`.
</details>

<details>
<summary>2</summary>

No. The `k * 3` in the loop body is in a block that doesn't dominate the
exit block: when `n` is 0, the body never runs. So the one after the loop
is computed again. The one in the body is also computed on every
iteration, though its value never changes. Moving it out of the loop is
loop-invariant code motion, an optimizing-tier pass.
</details>

<details>
<summary>3</summary>

`a << 0` folds to `a`, `b * 1` to `a`, and `+ 0` to `a`, so `c` is `a`.
`c - a` becomes `SUB i64 %1 %1`, which isn't folded, because `x - x`
isn't one of the identities the prototype knows. It would be easy to add.
The general point is that a folder only knows the rules someone wrote
down.
</details>

## Reading

EaC 8.4.1 (p. 395), local value numbering, for how the table works
inside one block. 10.5.2 (p. 544), dominator-based value numbering, is
this lesson's CSE on SSA.
