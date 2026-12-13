# D48 Uninitialized locals

Open 2026-12-13. Found while reading Braun et al.'s SSA construction for
the SSA lessons. To be decided when the SSA pass is written, since the
answer changes what the lookup returns when it finds no store.

Locals are function-scoped ([Function scope](../../doc/front_end_design.luv)):
a local is visible from its declaration to the end of the function,
including after the block that declared it. A declaration without a value
is documented as "zero, or has its type's defaults", and the front end
implements that as an ordinary assignment at the point of declaration
(`emit.c`, the zero `ExpDesc` passed to `emit_assign`, or
`emit_agg_init` for aggregates). That point doesn't have to run before
every use.

## The bug: a declaration that doesn't dominate its use

```
def f(bool c):
    if c:
        int x = 5
    print x

def int main():
    f(true)
    f(false)
    return 0
```

The IL for `f`:

```
func @f
  slot $0 i64 x
  ...
:0
  %1 = PARAM i32 0
  ;     if c:
  BR %1 :1
:2
  ;         int x = 5
  %4 = SLOT $0
  STORE i64 5 %4
  JMP :3
:1
:3
  ;     print x
  ...
  %16 = SLOT $0
  %17 = LOAD i64 %16
```

When `c` is false, nothing stores `$0` before the load. `misc/interp.py`
prints `5` and `5`: the second call reads the first call's value from the
reused stack memory. A native backend would read whatever was left in the
stack slot or register.

The same happens with no value at all (`if c: int x`), since the zeroing
store is also inside the `if`.

## What SSA construction does with it

Braun's lookup walks back through predecessors for the most recent store.
At `:3` it asks both predecessors. `:2` answers `5`. `:1` has one
predecessor, `:0`, which is the entry block and has no store, so the
answer is undefined. The result is `phi(5, undef)`.

The lookup needs some answer at the entry block. Whatever is chosen here
is also what the language means by reading a local that was never
assigned.

## Options

**A. Zero from function entry.** Every local is zero when the function
starts, and the declaration's position only affects visibility. The SSA
lookup returns the constant zero at the entry block, so promoted slots
cost nothing. Slots that aren't promoted (aggregates, and scalars whose
address is taken) are zeroed in the entry block. `f(false)` prints `0`.

**B. Compile error (definite assignment, as in Java and C#).** Reading a
local that isn't assigned on every path to the read is an error. This
needs a flow analysis in the front end, or in the checking build, and
the error wouldn't be found until that analysis exists. The SSA lookup
would assert at the entry block for anything that isn't a parameter.

**C. Block scoping.** `x` isn't visible after the `if`. This is a
language change that conflicts with the Python-like function scoping
in the manual (`for i in range(3): last = i * 10` then `print last`).

## Declarations in loops

A related question, about what a declaration without a value means when
it runs more than once:

```
for i in range(3):
    int x
    x += 1
    print x
```

This prints `1`, `1`, `1` now, because `int x` is a statement that stores
zero each time it runs. With function scoping, it reads as if the
declaration should happen once, and that `int x = 0` would be the way to
ask for a reset on each iteration.

If declarations without a value are hoisted, as option A suggests:

- The loop prints `1`, `2`, `3`, the same as with `int x` written at the
  top of the function.
- `int x = 0` still stores zero on each iteration, since it's an
  assignment.
- A scalar `int x` emits no IL. The SSA lookup's zero at the entry block
  provides the value, and for unpromoted scalars, the entry block zeroing
  does.
- Aggregate declarations move their `ZERO` (or image copy) to the entry
  block. That's not more work, but it does run for declarations on paths
  that aren't taken.

Keeping the current statement meaning with option A is also possible:
`int x` still stores zero where it is, and the entry zeroing only matters
for paths that skip the declaration.

## Unreachable blocks

The lookup can also reach a block with no predecessors that isn't the
entry. The front end accepts code after an infinite loop:

```
def int main():
    int y = 1
    for:
        y += 1
    if false:
        y = 7
    return y
```

Everything after `JMP :1` has no predecessors. Braun's lookup makes a
phi with no operands there, and trivial phi removal turns it into undef.
Code after `break` and `return` is a parse error, so this is the only
known source. `if false:` isn't one, since its body has a predecessor
through `BR 0`.

Either drop unreachable blocks before construction, or treat any block
without predecessors the same way as the entry block. This doesn't depend
on the choice above, since the code never runs.

## Not affected

`ZERO` stays in the IL whatever is decided. It's only emitted for
aggregates (structs, arrays, list and dict headers, and `null` function
values), and aggregates aren't promoted, so the SSA lookup never sees
them.
