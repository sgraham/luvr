# D43 Ownership and how far it spreads

Written 2026-12-06, before starting `Dict{K, V}` (item 7 in
[implementation steps](implementation-steps.md)).

**Decided (2026-12-06): prototype A (E1) on the `own` branch.** If it gets
stuck or the code it asks for is too ugly, main goes on to the backend (E)
and the branch is dropped. C (a reference `Dict`, as Go's maps are) is the
fallback for Dict if E1 is dropped.
It revisits [D23](D23-arrays-lists.md)'s phase 2 (`own`, `move()`,
`copy()`), which was planned as a follow-on to value lists when the goal was
to get lists and arrays working, and whose cost to code outside the
containers was only covered by one paragraph ("Effects on code that doesn't
use containers").

The question is whether phase 2 is worth what it adds to the language, and if
not, what to do about `Dict` instead. The options at the end include not
doing `Dict` yet and starting the backend.

## Where things are now

Lists are in what D23 calls C mode: `List{T}` is a plain struct
`{*T _data, int _len, int _cap}`, and a copy of it is a copy of the header,
which shares `_data`. There's no `own`, `move()`, or `copy()`.

What already can't change a copy:

- A by-value parameter can't be the receiver of a method that changes it
  (`xs.append(1)` on a parameter is "Can't call a method on a non-lvalue.").
- A captured copy (`uses xs`) is immutable. `uses &xs` shares the original.

What does, today, with no error (checked 2026-12-06 with interp.py):

```
xs = [1]
ys = xs
ys.append(2)        # ys grows into a new block. xs still points at the old one.
print(xs)           # [-2459565876494606883], interp.py's 0xDD fill

grid = [[1], [2]]
for row in grid:
    row.append(0)   # appends to a copy of each row's header
print(grid)         # [[-2459565876494606883], [-2459565876494606883]]
```

interp.py fills a block that's been grown out of with 0xDD, so a stale copy
reads obviously wrong numbers. Natively, it would read the old values,
which look plausible.

A copied list goes stale, but each copy is still a consistent list. A
copied `Dict` header is worse. Its count, tombstones, and mask describe a
table that the other copy also changes, so two copies that are both
changed give wrong counts, missing keys, and eventually a lookup of a
missing key that never ends, because neither copy grew the table when it
filled. That's D23's "Dicts" paragraph.

## What phase 2 asks of a user

Under D23's E1, a type is owning if it has an `own` field or contains an
owning type. A value of an owning type can't be copied from an lvalue. The
user's tools are `move(x)` (copy, then zero the source), `copy(x)` (which
calls a `__copy__` the user writes), `&x` for functions that read or change
it, and `for *x in xs` for loops that change elements. Implicit moves out
of locals and parameters are a later option (D23 step 11).

The spread is the part D23 only touched on. `List` is owning, so every
struct with a `List` field is owning, and so is every struct, array, or
list that contains one. Three programs show what that means in practice.

### Word counting

```
Dict{str, int} counts
for w in words:
    counts[w] += 1
for k, v in counts:
    print("\(k): \(v)")
```

No copies, so nothing changes under any option. A function that builds and
returns a dict (`return counts`, a local) is allowed, and one that reads it
takes `*Dict{str, int}`. Most dict uses look like this, and this is why the
hazard is easy to underestimate. The trouble is in the programs below,
where the containers are inside other types.

### Entities

```
struct Item:
    str name
    int weight

struct Entity:
    str name
    Vec2 pos
    List{Item} inventory
```

`Entity` is owning because of `inventory`. Under E1:

| What the user writes | C mode (today) | E1 |
|---|---|---|
| `e = entities[i]` to look at one | stale copy if `entities[i]` grows later | error: use `e = &entities[i]` |
| `for e in entities: print(e.name)` | fine | error (D23 9e): `for *e in entities` |
| `spawn = template` | shares `inventory`, both go stale on growth | error: `spawn = copy(template)`, and `Entity` needs a hand-written `__copy__` |
| `entities.append(e)` | shares with `e` | error: `entities.append(move(e))` |
| `def Entity make(...)`, `return e` | fine | fine (a local) |
| `return self.player` from a getter | shares | error: return `*Entity` |
| sorting `entities` by swapping | fine | needs `swap()` |

The table's last column is the spread: none of these lines mentions a list,
but all of them change because `Entity` has one. Adding `inventory` to an
`Entity` that didn't have it makes every existing line in the middle
column an error, possibly in files that never touch `inventory`.

`__copy__` for `Entity` is three lines, and has to be kept in step with the
struct's fields by hand, because D23 doesn't generate it:

```
on Entity def Entity __copy__(self):
    return Entity(.name=self.name, .pos=self.pos, .inventory=copy(self.inventory))
```

### A tree

```
struct Node:
    str name
    List{Node} children

def Node leaf(str name):
    return Node(.name=name)

root = leaf("root")
child = leaf("a")
child.children.append(leaf("a1"))
root.children.append(move(child))   # C mode: append(child), and child shares
for *c in root.children:            # C mode: for c in root.children
    walk(c)
```

Trees are where E1 earns something: under C mode, appending `child` and
then changing `child` instead of `root.children[0]` is a classic mistake,
and E1 makes it an error. But it's also where the most `move()` and `*`
appear, since every node is owning.

### What the three show

- Code that uses a container directly, as a local, is unaffected.
- Code that puts containers inside its own types pays everywhere those
  types are used, including code that doesn't care about the container.
- What E1 catches is real (shared growth, a getter's copy that's then
  changed, the dict corruption above). For lists the symptom is stale
  values, and for dicts it's corruption and hangs, but both are wrong
  programs, and neither mistake is obvious when writing it. The difference
  is only in how far from the cause the symptom appears.

## Options

### A. E1 as designed

`own` fields, `move()`, `copy()` and hand-written `__copy__`, loop
variables over owning elements are an error, and implicit moves maybe
later. D23 steps 9a–9g, then Dict. About seven review-sized steps before
Dict, each split into pieces, plus `for *x in xs`, which doesn't exist
yet.

- Catches every lvalue copy, for lists and dicts, at compile time.
- Spreads to every type that contains a container, as above.
- Adds four concepts to the language (owning types, `move`, `copy`, and
  `__copy__`), and the rule that a struct can stop being copyable when a
  field is added.

### B. E1, with the spread reduced

The same checks, with the parts users see cut down:

- `__copy__` is generated when every field is copyable, so `copy(e)` works
  for `Entity` without writing anything. Hand-written only for containers.
- Implicit moves out of locals and parameters from the start, with the
  "'x' was moved" error, so `entities.append(e)` and `return e` don't need
  `move()`.
- `for x in xs` over owning elements gives `x` as a read-only view (as a
  parameter is), instead of an error, so loops that only read don't need
  `*`.

What's left for users: `e = entities[i]` and `spawn = template` are still
errors that need `&` or `copy()`, and adding a list field still changes
what's allowed far away. It's less to write, but the same number of rules,
plus implicit moves, which are a rule of their own (a moved local can't be
used).

### C. Lists stay C mode, and `Dict` is a reference

`Dict{K, V}` is a struct with one pointer, to a header block in an arena
holding the count, tombstones, mask, and a pointer to the slots. Copies of
a `Dict` share that header, so they're the same dict, as Python's dicts and
Go's maps are. Every invariant is behind the shared pointer, so no copy can
be inconsistent. The header block never moves. Growing replaces only the
slots, and updates the header's pointer to them, which every copy sees.

- Nothing spreads. A struct with a `Dict` field copies freely, and the
  copies share the dict, which is what a Python user expects.
- Lists keep today's hazard: a copy goes stale when the other grows. The
  symptom is wrong values rather than corruption, and interp.py's fill
  makes it visible in tests. A debug native build could poison grown-out-of blocks
  the same way (D23 step 12).
- One more load per dict operation, to reach the header, and one more small
  allocation per dict, for the header. The header can't share a block with
  the slots, because the slots move when they grow.
- The zero `Dict` has a null block, so it needs one on the first insert.
  That leaves the case Go's nil maps have: `d2 = d` while `d` is still
  empty, then an insert into `d2`, allocates a block only `d2` has. Ways
  to close it: a `Dict` literal or `Dict{str, int}()` allocates, and the
  zero value can only be read (an insert into a null dict traps, as Go's
  nil map write panics); or accept that copies only share once something's
  been inserted. Field defaults can't be allocated (D34), so a struct with
  a `Dict` field would start with the null one.
- Lists and dicts then behave differently on copy: a copied list is a
  snapshot that goes stale, a copied dict is the same dict. That has to be
  documented, and is the main cost to the language. Python users already
  expect sharing for both, so the list half is the surprising one.
- Smaller than A: Dict itself, plus the null-dict rule. `own` stays
  available later if lists turn out to need it.

### D. Both C mode, and live with Dict's hazard

Dict is a value with its header inline, as D23 phase 1 accepts. Tests and
the prelude avoid copies by hand. A debug build could catch some of it
(an insert that finds the table fuller than its count says, or a probe
that's gone through every slot, traps instead of looping), which turns
hangs into traps but doesn't make copies correct.

- Nothing to add to the language.
- The failure is the worst kind: a hang or a trap in `d[k]`, far from the
  `b = a` that caused it.

### E. No Dict yet

Skip item 7, and start the backend (item 10) with what the front end has. A
list of pairs, or a sorted list with binary search, stands in for a dict
in tests and examples until ownership is decided with more experience of
real programs. Closures (item 8) don't depend on it either.

- Defers the decision until there's more code to judge it against, and a
  native backend to measure the extra load in C.
- The backend is the next big piece anyway, and nothing in it depends on
  `Dict`. The front-end firsts that D23 expected Dict to bring (`==` and
  hashing on a type parameter, indexing a user type, two loop variables)
  wait with it.

### F. Views, with costs only at stores

This extends the rule that parameters and captures already follow, instead
of making types owning everywhere they're used. The aim is that code using
containers as temporaries (locals, comprehensions, and passing them to
functions) is unchanged, and the cost only appears when a container is put
somewhere permanent, such as a field of a user's struct.

A type is owning, as in E1, if it is a `List` or `Dict` or contains one.
Every place that holds a value of an owning type is either an owner or a
view:

- Owners are struct fields, list and array elements, globals, the target of
  a `*T`, and locals initialized from an rvalue (a literal, a
  comprehension, a struct literal, or a call's result).
- Views are by-value parameters (as now), captures (as now), loop
  variables, and locals initialized from an lvalue (`ys = xs`,
  `e = entities[i]`).

There are two rules:

1. A view is immutable, as a parameter is now ("Function parameters are
   immutable."). It can't be assigned to, have its fields assigned, or be
   the receiver of a method that takes `*self`, and neither can anything
   inside it.
2. Storing a value of an owning type into an owner from an lvalue needs
   `move(x)` or `copy(x)`. Stores are assignment to an owner, a struct
   literal's field, `return`, and an argument to an `own` parameter (below).
   Returning a local and storing an rvalue need neither.

`move(x)` is D23's: copy, then zero the source, so a later use of `x` sees
an empty container rather than one that shares. `copy(x)` calls
`__copy__`, which is generated for a struct when every field can be copied
or has a `__copy__`, and is written by hand only for the containers.

#### `own` parameters

Because a by-value parameter is a view, the callee can't store it. A
function that does, such as `append`, marks the parameter `own`:

```
on _List{T} def append(*self, own T x):
    ...
    self._data[self._len] = x    # x is an owner, so this is a move
```

A caller passes an rvalue or `move(x)` to an `own` parameter. For a `T`
that isn't owning, `own` changes nothing, so `xs.append(n)` on a
`List{int}` is the same as now. In user code, `own` is only needed by
functions that take a container (or a struct containing one) and keep it,
such as a constructor-like function that stores an argument in a field.

#### Why `Dict` can stay a value

The corruption described above needs two copies that both change the
table. Under F only one of them can change it, because every other copy
is a view. A view of a dict can be stale: its count may be out of date,
or it may point at slots the owner has since grown out of. But a lookup
through it still ends, because the owner keeps the shared slots under
the load limit for their mask, and slots it has grown out of are no
longer changed. So `Dict` can be a value with its header inline, without
C's reference header, extra load, or null-dict rule.

#### The examples under F

Local lists, the two failures from "Where things are now":

```
xs = [1]
ys = xs             # ys is a view
ys.append(2)        # error: ys is a view

grid = [[1], [2]]
for row in grid:
    row.append(0)   # error: row is a view
for *row in grid:
    row.append(0)   # fine
```

Word counting is unchanged. `counts` is an owner, `return counts` returns
a local, and a function that reads it can take `Dict{str, int}` by value
(a view) or `*Dict{str, int}`.

Entities:

| What the user writes | C mode (today) | E1 | F |
|---|---|---|---|
| `e = entities[i]` to look at one | stale copy if `entities[i]` grows later | error: use `e = &entities[i]` | fine, `e` is a view |
| `for e in entities: print(e.name)` | fine | error: `for *e in entities` | fine, `e` is a view |
| `e.pos = p` on that `e` | changes a copy | error | error: `e` is a view, use `&entities[i]` |
| `spawn = template` | shares `inventory` | error: `copy(template)`, hand-written `__copy__` | fine as a view. To change or store it: `spawn = copy(template)`, generated `__copy__` |
| `entities.append(e)` | shares with `e` | error: `move(e)` | error: `move(e)`, or fine if `e` is an rvalue, `entities.append(make(...))` |
| `Entity(.name=n, .inventory=inv)` | shares with `inv` | error: `move(inv)` | error: `move(inv)`, or fine if `inv` is an rvalue (a literal or comprehension) |
| `def Entity make(...)`, `return e` | fine | fine (a local) | fine (a local) |
| `return self.player` from a getter | shares | error: return `*Entity` | error: return `*Entity`, or `copy(self.player)` |
| sorting `entities` by swapping | fine | needs `swap()` | needs `swap()` or `move()`, since `tmp = entities[i]` is a view |

The spread isn't gone: adding `inventory` to `Entity` still changes the
rows that store an `Entity` or change a copy of one. The rows that only
read one are unchanged.

The tree:

```
root = leaf("root")
child = leaf("a")                   # an owner, initialized from a call
child.children.append(leaf("a1"))   # an rvalue to an own parameter
root.children.append(move(child))   # an lvalue to an own parameter
for c in root.children:             # c is a view
    walk(c)                         # walk(Node n) reads it
```

The classic mistake (changing `child` after appending it) can't happen,
because `child` is empty after the move.

#### What F doesn't catch

A view that's read after its owner grows:

```
v = xs
xs.append(1)
print(v[0])         # reads the block xs grew out of
```

This is iterator invalidation, and `for x in xs: xs.append(x)` is the same
case. Go's slices and C++'s vectors have it too. Catching it at compile
time needs a borrow checker, which this doesn't try to be. A debug build
that poisons grown-out-of blocks (D23 step 12) makes it visible. Element
pointers (`&xs[i]`) have the same problem under every option.

#### Summary

- Code that uses containers as temporaries is unchanged, except that a
  copy can't be changed, which is the mistake.
- `move()`, `copy()`, and `own` appear only where an owning value is
  stored.
- New concepts: views (which generalize the parameter rule), `own`
  parameters, `move`, `copy`, and generated `__copy__`. That's about as
  many as B, but they apply in fewer places.
- Dict is a value, and copies of it are either the one owner or views.
- Owner or view is decided once per local, at its declaration, so a
  single pass is enough and no flow analysis is needed. `move()` zeroes
  the source instead of making a later use an error, for the same reason.

#### Open questions for F

- Whether a view's non-container fields could be changed
  (`spawn.pos.x += 1`). It's safe, since the view's bytes are its own, and
  it would reduce the spread further. But then a view is no longer simply
  immutable like a parameter, and rule 1 becomes "nothing inside it that's
  a container can be changed".
- Generic bodies. `_List{T}` code that copies a `T` out of `_data` (a
  `get` returning `T`, or `tmp = self._data[i]` while sorting) is a view
  or a store from an lvalue when `T` is owning. Either those bodies are
  checked per instance, and only fail for owning `T`, or the prelude is
  written to avoid them (return `*T`, use `swap()`).
- Whether a local view can be reassigned. Saying no keeps it the same as
  a parameter.
- Whether `own` is worth allowing outside the prelude, or user code that
  stores an argument should take `*T` and `copy()` from it.

## Comparison

| | A | B | C | D | E | F |
|---|---|---|---|---|---|---|
| Dict copies | error | error | shared, coherent | corrupt | no Dict | views, read-only |
| List copies | error | error | stale | stale | stale | views, read-only |
| Spreads to user types | yes | yes, less to write | no | no | no | only at stores and changed copies |
| New concepts | own, move, copy, `__copy__` | the same, plus implicit moves | null-dict rule | none | none | views, `own` parameters, move, copy, generated `__copy__` |
| Work before Dict | 9a–9g and `for *x` | more than A | Dict only | Dict only | none | views, `own`, move, copy, and `for *x` |

## Notes for deciding

- The loop variable case (`for row in grid: row.append(0)` changing a
  copy) is a mistake under every option except A, B, and F. It could be
  fixed on its own, as parameters are, by making a by-value loop variable
  unable to be the receiver of a method that changes it. That's small, and
  is independent of the rest. It's also the first piece of F.
- C and E don't rule out A later. If real programs show lists being copied
  by mistake often, `own` can still be added, and C's `Dict` would become
  a value then, or stay a reference.
- E1's decision was "for now" (2026-12-01). D23's "full Java mode" is C's
  reference dict applied to lists, and was set aside because of null
  lists and two allocations and two loads per list. For dicts alone that
  matters less: a lookup already hashes and probes, so one more load is a
  smaller share of it, and a dict is usually made once and used many
  times.
