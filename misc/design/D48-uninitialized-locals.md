# D48 Uninitialized locals

Open 2026-12-13. Found while reading Braun et al.'s SSA construction for
the SSA lessons. Declarations without a value in loops are
[decided](#declarations-in-loops). What a read of a local gives when its
declaration was skipped is [open](#open-reading-a-skipped-declaration),
and deferred. Nested `def`s in loops, and calls to a `def` that was
skipped, are also [open](#open-nested-functions).

Locals are function-scoped ([Function scope](../../doc/front_end_design.luv)):
a local is visible from its declaration to the end of the function,
including after the block that declared it. A declaration without a value
is documented as "zero, or has its type's defaults", and the front end
implements that as an ordinary assignment at the point of declaration
(`emit_local_init` in `emit.c`, with `emit_agg_init` for aggregates).
That point doesn't have to run before every use.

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

Only locals declared inside a nested block (`if`, `with`, and so on) can
be read this way. A declaration at the top level of the function body
runs before everything after it. Temporaries are always written before
they're read.

## What SSA construction does with it

Braun's lookup walks back through predecessors for the most recent store.
At `:3` it asks both predecessors. `:2` answers `5`. `:1` has one
predecessor, `:0`, which is the entry block and has no store, so the
answer is undefined. The result is `phi(5, undef)`.

The IL has to mean the same thing with and without the SSA pass, so
whatever the lookup returns at the entry block has to match what
`interp.py` and a backend do for the IL as the front end emitted it. If
the IL guarantees every read is preceded by a store, the lookup asserts
instead.

## Declarations in loops

Decided 2026-12-13, done 2026-12-14: **a declaration without a value
(`Type name`) is an error anywhere inside a loop body,** including inside
an `if` or `with` nested in the loop, since those also run more than
once. A nested `def` in a loop isn't in the loop. `Type name = value` and
`name = value` are still allowed.

```
for i in range(3):
    int x
    x += 1
    print x
```

This prints `1`, `1`, `1` now, because `int x` is a statement that stores
zero each time it runs. With function scoping, it could just as well be
read as one declaration for the whole function, which would print `1`,
`2`, `3`. `int x = 0` says which is meant.

On 2026-12-13, every `.luv` file in `test/`, `doc/`, and `bench/`, and the
prelude, had only two declarations without a value nested inside any
block. Both were aggregates:

- `test/list_elements.luv:41`, in a `for`: `List{int} row` then
  `nested.append(move(row))`. This depends on `row` being empty on each
  iteration, and will be `List{int} row = []`.
- `doc/front_end_design.luv`, in a `with Arena.new_scoped():`, which
  isn't affected.

With this rule, a declaration without a value runs at most once. It
doesn't fix the stale read, which also happens with a value
(`if c: int x = 5`).

## Open: reading a skipped declaration

Deferred 2026-12-13. Nothing that slows down every function is wanted for
what's uncommon and usually a bug. Until it's decided, such a read is
unspecified: `interp.py` reads whatever is in the slot, and the SSA
pass's lookup gives zero at the entry block, so the two can differ on a
program that does this. The options below are kept for when it's
revisited.

**A. Every slot is zero at function entry, as a rule of the IL.**
`interp.py` zeroes each frame's slots on entry, and the SSA lookup returns
zero at the entry block. `f(false)` prints `0`. A declaration without a
value that's outside a loop always finds its slot already zero, so it
could emit nothing. Two problems:

1. A type whose default isn't all zeros gets zeros, not its defaults,
   when its declaration was skipped. A struct with a field that defaults
   to 1, or a non-zero sentinel, would silently have 0. An error would be
   better.
2. It's a cost on every call of every function, not only those with
   nested declarations. Promoted slots are free, since their zero is an
   SSA constant, but a backend has to clear every slot that isn't
   promoted (aggregates, and scalars whose address is taken), even when
   the code initializes it anyway, so a large local array is zeroed
   twice. Removing the redundant zeroing is a dead store elimination that
   doesn't exist yet.

**A2. A per-slot flag instead of all slots.** `slot $0 i64 x zeroed`, set
only for locals declared inside a nested block. `interp.py` and a backend
initialize flagged slots on entry, and the lookup returns zero for a
flagged slot and asserts for any other. This limits problem 2 to the
nested case. The flag could also name the type's image
(`slot $0 #3 p init @.dat5`), which gives defaults rather than zeros and
fixes problem 1, at the cost of an image copy on every call of a function
that has one.

**A3. Explicit stores in the entry block.** The same as A2, but as IL
instructions rather than a flag, so the IL needs no new rule and the
lookup always asserts. The front end is single-pass and `:0` has already
been emitted when it reaches a nested declaration, so this needs a way
to add to `:0` later, or an entry block that's emitted last and jumped
to.

**B. Compile error (definite assignment, as in Java and C#).** Reading a
local that isn't assigned on every path to the read is an error, and the
lookup asserts. Needs a flow analysis on every compile, which is slower.
A narrower check could cover only problem 1, for example an error for a
local of a type with non-zero defaults that's declared in a nested block
and used after it, with A or A2 for everything else.

**C. Block scoping.** `x` isn't visible after the `if`. This conflicts
with function scoping, which the manual relies on
(`for i in range(3): last = i * 10` then `print last`).

**Runtime check.** Python raises `UnboundLocalError` (a `NameError`) when
a local is read before it's assigned, because an unassigned local is an
empty slot it checks on every read. luvr would need a flag per local or a
reserved value, and integers don't have one to spare.

## Open: nested functions

Found 2026-12-14, and to be considered later. A nested `def` has the same
two problems as a variable declaration, because its capture block is
filled where the `def` is, each time that statement runs.

**In a loop.** `uses n` copies `n` when the `def` runs, so a `def` in a
loop takes its captures again on each iteration:

```
def int main():
    n = 0
    for i in range(3):
        n = i * 10
        def g() uses n:
            print n
        n += 1
        g()
    n = 99
    g()
    return 0
```

This prints `0`, `10`, `20`, then `20`. Read as a declaration, `g` could
just as well have captured `0` once. It's the same question as `int x` in
a loop: whether the `def` is a declaration or a statement that runs each
time. A `def` in a loop isn't an error now, and the declaration rule
doesn't apply inside it, since its body isn't in the loop.

**Skipped.** The name `g` is function-scoped, so it can be called after
an `if` that didn't run its `def`:

```
def f(bool c):
    n = 7
    if c:
        def g() uses n:
            print n
    g()

def int main():
    f(true)
    f(false)
    return 0
```

`interp.py` prints `7` and `7`. The second call passes a capture block
that nothing filled in that call, so it reads what the first call left
there. Unlike a stale `int`, the capture block can hold addresses (`uses
&n`), so a native backend could read or write through a stale pointer.

Options, not explored yet:

- `def` only at the top level of a function body, not in a loop or other
  nested block. Every `def` then runs once, before any call to it. It
  doesn't help when `def g() uses x` captures an `x` that was itself
  declared in a skipped block, which is the variable case again.
- Only `&` captures. The capture block holds only addresses of the
  enclosing function's slots, which are the same wherever the `def` is,
  so it could be filled at the call rather than at the `def`, and the
  `def` would be a pure declaration with nothing to run. A value capture
  would be written as a local copy before the `def`.
- A static check, shared with the variable case if one is added there.

## Unreachable blocks

The lookup could reach a block with no predecessors that isn't the entry,
where Braun's lookup makes a phi with no operands. The front end used to
accept code after an infinite loop:

```
def int main():
    int y = 1
    for:
        y += 1
    if false:
        y = 7
    return y
```

Since 2026-12-14, a statement after any statement that always ends is an
error, as code after `break` and `return` already was. That's after a
`return`, `break`, or `continue`, an `if` whose branches all end, a `with`
whose body always ends, and a `for:` without a `break`. The same check
found that code after such a compound statement was emitted into the block
after its jump, so that a block's last instruction wasn't its terminator.

`if false:` isn't a source of unreachable blocks, since its body has a
predecessor through `BR 0`. The suite has no unreachable blocks now. If
some do turn up, the SSA pass drops the blocks that aren't reachable from
the entry before construction, as `misc/ssa/ssa.py` does
(`reachable_labels`), so lookups still can't reach one.
