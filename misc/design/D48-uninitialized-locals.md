# D48 Uninitialized locals

Opened 2026-12-13, decided 2026-12-17. Found while reading Braun et al.'s SSA construction for
the SSA lessons. Declarations without a value in loops are
[decided](#declarations-in-loops). What a read of a local gives when its
declaration was skipped is [open](#open-reading-a-skipped-declaration),
and deferred. Nested `def`s in loops, and calls to a `def` that was
skipped, are also [open](#open-nested-functions). Both are
[decided](#decided-definite-assignment-in-the-parser) (2026-12-17): a
definite assignment error, checked by the parser. Block scope was
[considered again](#rejected-block-scope-instead) after the check was
implemented and measured, and rejected.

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
(`for i in range(3): last = i * 10` then `print last`). Considered again
and [rejected](#rejected-block-scope-instead) on 2026-12-17.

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

## Decided: definite assignment in the parser

Decided 2026-12-17, for both open questions above, with a `for`'s loop
variables not initialized by its header (below). It's option B,
checked from the syntax as the parser goes, and the same for every kind
of local.

**The rule.** A local is definitely assigned at a point if every path
from the start of the function to that point declares it or assigns it.
Reading it, taking its address, assigning to a field of it, an augmented
assignment to it, or capturing it with `uses` where it isn't definitely
assigned is an error. A plain `x = value` assigns it. Every declaration
initializes, so a declaration is an assignment.

- After an `if`, a local is definitely assigned if it was definitely
  assigned at the end of every branch that falls through. A missing
  `else` falls through without assigning anything. A branch that ends
  (`return`, `break`, `continue`) doesn't count.
- After a loop, only what was definitely assigned before it counts, since
  the body can run zero times.
- A `with` body runs once, so it's the same as straight-line code.
- A call to a nested `def` needs the `def` itself, and every local it
  captures, to be definitely assigned at the call.

So the common style of assigning in each branch is accepted:

```
if c:
    xs = something()
else:
    xs = other()
print xs
```

The rule only looks at the syntax, so whether a program compiles doesn't
depend on any IL pass, on folding, or on the build type. An `if DEBUG:`
counts as possibly taken and possibly not, whatever `DEBUG` is set to.

**What it rejects.** Run over the prelude, every test, the docs, and both
bench inputs, only one pattern was rejected: a local assigned inside a
loop and used after it.

- `test/for_is_not_scope.luv`: `for x in range(3): i = x` then `print i`.
- `test/for_break.luv`, and `test/dict_iter_break.luv`, which reads the
  loop variable after a `break`.
- `doc/front_end_design.luv` (two places), including the manual's
  example of function scope, `for i in range(3): last = i * 10` then
  `print last`.
- `test/read_skipped_decl.luv`, both functions, as intended.

Each is fixed by assigning the local before the loop. A `for:` loop could
be more precise, by counting what was assigned at every `break`, since
that's the only way out of it, but that isn't wanted (2026-12-17).

**Implementation.** In a prototype:

- `Local` has an `assigned` bit, set by a declaration or a plain
  assignment. The parser keeps one log of locals whose bit was set, each
  logged when its bit goes from 0 to 1.
- At the end of each `if` branch, the bits set in that branch are cleared
  before the next branch is parsed. A branch that ends drops its part of
  the log, and a branch that falls through keeps it.
- At the join, each local in the kept parts is counted, using a stamp and
  a count on `Local` so that nothing has to be cleared. Those counted once
  for each branch that falls through are assigned, and are kept in the
  log for the enclosing branch.
- After a loop, everything the loop set is cleared and dropped from the
  log.
- A nested function's entries are dropped from the log when it ends.

The work is proportional to the locals first assigned inside compound
statements, times the number of joins each survives. A function has at
most 1024 locals (`MAX_LOCALS`).

**Cost.** Measured on the desktop with fixed clocks, prototype against
its base (`d2b38d7`):

| Input | instructions | cycles | time (`luv il -q`) |
|---|---|---|---|
| dumbbench, `il -q` | +1.1% | within noise | 2.248 s, 2.235 s (σ 0.03) |
| dumbbench, `parse -q` | +2.3% | within noise | |
| betterbench, `il -q` | +0.8% | +0.1% | 3.149 s, 3.154 s (σ 0.01) |
| betterbench, `parse -q` | +1.6% | +2.4% | |
| wide, `il -q` | +0.9% | +6.3% | 348 ms, 367 ms (+5.6%) |
| deep, `il -q` | +44% | +36% | 73.5 ms, 89.3 ms (+21%) |
| deep, `parse -q` | +61% | +54% | |

The last two are generated worst cases:

- **wide** is 300 functions of 100 `if`s, each assigning the same 30
  locals in both branches. After the first `if`, they're all assigned,
  so the rest log nothing.
- **deep** is 300 functions with 40 nested `if`s whose `else` branches
  return, and 500 locals assigned at the innermost level. All 500 survive
  each of the 40 joins, so each function does about 20000 log steps.

In deep, each join has only one branch that falls through, which is also
the shape of guard clauses. In that case the survivors are exactly what
that branch assigned, and nothing has to be counted. Recording that the
branch's assignments now belong to its parent, rather than moving each
one, would make such a join constant time. That hasn't been tried.

**What follows from it.**

- The SSA pass's lookup can't reach the entry block without a
  definition, so D49's lookup step 2 becomes an ASSERT.
- A read of a skipped declaration doesn't need a value, so options A to
  A3 aren't needed.
- Of the options for [nested functions](#open-nested-functions), this is
  the static check. A `def` in a loop still takes its captures again on
  each iteration. That part is unchanged.

**Option: a `for`'s header initializes its loop variables.** The header
declares the loop variables, and the header always runs, even when the
body runs zero times. If the header also initialized them before the first
iteration, to zero or their type's defaults as `T name` does, they'd be
definitely assigned after the loop. `dict_iter_break.luv` and both
`print i` lines in `doc/front_end_design.luv` would be accepted, and only
assignments in a loop's body (`last`, `for_is_not_scope.luv`, and
`for_break.luv`) would still be rejected.

The question is whether `for i in xs` reads more like `int i` (declared,
with no value of its own, so a read after an empty loop is an error) or
more like `int i = 0` (always has a value). Against initializing: after an
empty loop, the variable is silently zero, so a search loop that doesn't
handle "not found" uses 0 rather than failing to compile. A `for *p in xs`
loop variable would be a null pointer. For it: it's consistent with a
declaration without a value meaning zero, and it's defined rather than
stale. The cost is one store before the loop, which is free for a promoted
slot, since it's the zero constant in the header's phi.

**Decided.** A local assigned in a loop and used after it is an error,
and a `for`'s header doesn't initialize its loop variables, so a loop
variable used after its loop is an error too. Loosening either later
breaks no programs, while tightening would. A `for:` loop keeps the simple
rule (only what was assigned before the loop counts). The tests and docs
listed above change to assign before the loop, and
`test/read_skipped_decl.luv` becomes an error test.

## Rejected: block scope instead

Considered 2026-12-17, after definite assignment was implemented. With
names scoped to the suite that declares them, a declaration always runs
before every use that can see it, so there's nothing to check and the
check costs nothing. Go, Rust, Zig, and Swift work this way, with `if`
and `match` as expressions to choose a value.

**Cost of the check.** The implementation, measured against the commit
before it (`aee8cce`) on the desktop with fixed clocks, `luv il -q`:

| Input | time before | time after |
|---|---|---|
| dumbbench | 1.955 s | 2.029 s (+3.8%) |
| betterbench | 2.685 s | 2.738 s (+2.0%) |
| deep | 69.3 ms | 84.2 ms (+21.5%) |

Logging an assignment only when it's inside an `if` or a loop, since
nothing outside them is ever taken back out of the log, brings these to
−0.2%, +1.0%, and +23.4%. Moving the join stamp and count off `Local`
made no measurable difference. deep is the generated worst case above.

**What block scope would reject in luv code.** A scratch parser that
reported every use of a local outside the suite that declared it was run
over every test, the docs, and both bench inputs. Apart from the definite
assignment tests, which are written around exactly these patterns, the
only real case was `test/with_nested_function.luv`, which sets `r` in a
`with` body and returns it after. The tests are small front end tests,
though, not applications, so this says little about how often real code
would need rewriting.

**`with`.** A `with` body is an indented suite only because the cleanup
needs an extent ([D38](D38-defer.md)). Its body runs once, with no
branches, so definite assignment never rejects anything there, and a
`with` could be left out of block scope. But `with x:` looks like `if`,
`for`, and `def`, and it would be strange for it to be the only one that
isn't a scope. Making it a scope loses Python's
`with open(p) as f: data = f.read()`. Turning cleanup back into a
declaration or `defer` that lasts to the end of the enclosing block
([D38](D38-defer.md) options B and C) would fit block scope, since the
languages with block-scoped cleanup also have block-scoped names. D38
moved away from those because, with function scope, their extent ends at
a dedent that belongs to something else. That would reopen D38.

**How often function scope is used, in Python.** Python scopes names to
the function, as luv does. In the Python 3.14 standard library, not
counting tests, a script counted the compound statements where a name
first set inside the statement is read after it:

| Statement | total | a new name is read after it |
|---|---|---|
| `with` | 707 | 110 (15.6%) |
| `if` | 18963 | 1531 (8.1%) |
| `for` | 2676 | 156 (5.8%) |
| `while` | 820 | 75 (9.1%) |
| `try` | 2842 | 723 (25.4%) |

The check is approximate: it counts any read on a later line, so a name
set again in a sibling branch counts too. About two thirds of a sample of
the `with` cases were real:

- Reading something before closing it: `with os.scandir(src) as itr:
  entries = list(itr)` in shutil, and `pl = plistlib.load(f)` in
  platform.
- Copying shared state under a lock, then working outside it:
  `with self._lock: events = self._queue[:]` in sched.
- A process's results: `stdout, stderr = process.communicate(...)` in
  subprocess.
- The `as` value read after `$exit`, when it's only complete then:
  `with captured_stderr() as output:`, then `output.getvalue()`.

Of the 1531 `if` statements, 1105 have a name read after them that's set
in every branch that falls through, so definite assignment accepts them
and block scope wouldn't. That's about ten times as many as the `with`
cases. So most of what block scope would cost is the
`if c: xs = a() else: xs = b()` style, not `with`. An `if` expression
covers the simple cases. Branches with several statements, a copy made
under a lock, and an `as` value used after `$exit` need a declaration
with a placeholder value before the block, since a declaration without a
value is an error.

**Decided.** Definite assignment stays. Block scope would push luv
toward being Go or Rust with Python's syntax, rather than a close cousin
of Python. Definite assignment may already do some of that, and it's
still not certain that it's better than an occasional unexpected zero
(options A to A3).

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
