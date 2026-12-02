# D22 Methods (`on`) and overloading

`on T def name(...)` defines a function looked up by (receiver type, method
name). The receiver's static type is known when `.name` is reached, so
lookup is one exact probe and nothing is ranked. This is overloading on the
first argument only, and it's kept to that.

Decided (2026-11-08):

- **Key.** A method on a generic type is keyed on the generic type itself:
  `on List{T} def len` is stored under (`List`, `len`). `xs.len()` with `xs`
  a `List{int}` probes (`List`, `len`) and instantiates it with `T = int`.
- **No specialization.** `on List{int}`, `on Pair{u8, B}` etc. are errors. The type
  arguments of a receiver are always new type parameters, so it doesn't
  matter whether their names match the struct definition, and the question
  of whether `T` refers to an existing type doesn't come up. Specialization
  is rarely needed for restricting methods to some types: a method body is
  only type-checked when it's instantiated, so `on List{T} def T sum(self)`
  works for numeric `T` and is an error only when called on `List{str}`.
  Type-specific operations like `decode_utf8` are free functions.
- **No methods on pointers** (`on *T`), because `.` auto-dereferences, so
  `p.f()` would be ambiguous. No methods on `[N]T` (would need a value
  parameter, [D21](D21-generics.md)) or `typeof(...)`.
- **Methods can only be defined in the receiver type's own module** (option
  (c) below). `on mod.Thing` is a syntax error. Dunder methods are
  therefore also only defined with the type, so a module can't change how
  another module's type prints. `memfn_on_basic_type.luv` (a method on
  `int` in user code) was removed.
- **No free-function overloading.** Methods on a generic struct cover
  "same code, many types", and methods on different types cover "different
  code per type". Method names don't enter
  module scope, so a free `free` and a method `Stuff.free` coexist
  (`memfn_shadow_foreign_name.luv`).
- **Static methods**: a method whose first parameter isn't a bare name has no
  `self`. `on List{T} def List{T} make(int cap)` is called as
  `List{int}.make(4)`. This is how a function that would have been a free
  generic function is written ([D21](D21-generics.md), 2026-11-13).
- **Operators** on structs map to dunder methods (`<` to `__lt__`) through
  the same lookup. That's a spelling for `<` on that type, not overloading.
- **Errors inside instantiations** must stay readable. Report the error in
  the generic body with the instantiating call site and type arguments, and
  avoid deep "instantiated from" chains.

Receiver grammar enforced by the parser:

```
receiver -> TypeName [ '{' TypeName { ',' TypeName } '}' ] | builtin
          | '[' ']' TypeName | '{' TypeName '}' TypeName
```

Options considered for where methods can be defined:

- (a) Methods on a struct only in its module. Methods on builtin types
  anywhere, visible only where the defining module is in scope.
- (b) Anywhere, one global key, an error when two conflicting definitions
  are visible.
- **(c) Only in the type's own module. Builtin types get methods only from
  the module that defines them.** Chosen.

D22a (open): what (c) means for builtin types. The "module that defines
builtin types" is a prelude module that's implicitly imported everywhere.
Builtin receivers (`on int`, `on str`) are accepted by
the parser but are a semantic error outside the prelude. The prelude is
ordinary luv code. What's special is only that it's the home module of the
builtin types, plus whatever intrinsics or `foreign` declarations it needs
for primitive operations. Other library modules can't add methods to `str`
either, and provide free functions instead. Lists and dicts are ordinary
generic structs in the prelude (`List{T}`, `Dict{K, V}`, see
[D23](D23-arrays-lists.md)), so only true primitives (`int`, `str`, ...) need the special
case.

Methods on primitives are one definition per type, because `on T` isn't a
receiver: `on int def int min(self, int b)`, `on u64 def u64 min(...)` and
so on, in the prelude. `a.min(b)` and `(3).min(b)` parse already. The
static form `int.min(a, b)` doesn't, because a builtin type can't start an
expression.

## When methods are typed

Noted 2026-11-25 ([D34](D34-constant-data.md) step 6b). A field of a
parameter is immutable when the parameter is a known struct, but `self`
has no type until methods are typed, so a field of a parameter whose type
isn't known is still assignable (`self.length = self.length + 1` in
`manual_list_int.luv` and three other method tests). This is the
`through_pointer` case in postfix field access. Since `xyz.f(5)` is
`Xyz.f(&xyz, 5)`, `self` will be a `*T`, so its fields are assignable
through the pointer, and the unknown-type case can be removed.

## The type of self

Decided 2026-11-26. `self` is a pointer for receivers that can be modified
in place, and a value for those that can't:

- Structs (and List, Dict, and other containers): `*T`, since `xyz.f(5)` is
  `Xyz.f(&xyz, 5)`. Methods can assign to fields, and large structs aren't
  copied for each call.
- Numbers, `bool`, and `str`: `T`. A pointer can't be used to modify them, so
  it would only add a store and loads. A value receiver also means that
  rvalues like `(a + b).min(c)` and `"\n".join(parts)` don't need a
  temporary.

The rule is by type, so there's no syntax for choosing a value receiver.
Since methods on builtin types are only defined in the prelude, user code
only ever sees `*T`. The case that loses something is a small read-only user
struct (such as a `Vec2`), which would be slightly cheaper by value. That's
left to optimization (or builtin SIMD types) rather than a language choice.

## Fields and methods share names

Decided 2026-11-26. A method can't have the same name as a field of its
receiver, and it's an error at the method's definition. Struct definitions
come before their methods, so it's one field lookup. Keeping fields and
methods in separate namespaces (`s.len` the field, `s.len()` the method) was
considered, but it's mostly useful for getters, which the `_field`
convention already covers. It would also make a function-pointer field
uncallable as `s.f()`, and it's confusing to read.

## Receivers that can't be modified

Decided 2026-11-26. A method can only be called on an assignable value
or through a pointer. Calling one on a parameter or a constant is an error,
in the same way that assigning to them is, because `self` is a pointer and
the method could modify them through it. The workaround is an explicit copy
(`copy = stuff`, then `copy.f()`), or taking a `*T` parameter.

For a parameter this is only a language rule, because parameters are
immutable. Every target ABI gives the callee its own copy of a by-value
aggregate (a pointer to a caller-made copy on Win64 and AAPCS64, stack memory
on SysV, or the callee's slot for one passed in registers), so passing its
address as self would be safe. For constant data it would be unsound.
Copying into a temporary for each call would hide the cost. Whether
parameters should be mutable like locals, which would remove the parameter
case, is an open question.

Possible relaxation: methods are defined before use, so whether a method
modifies self (assigns through it, takes `&self`, passes it as a `*T`, or
calls a method that does) is known at every call. Read-only methods could
then be called on parameters and constants. The cost is that changing a
method's body to modify self would break its callers without any change to
its signature. It's left until the restriction is shown to be a problem
(getters on parameters, like `r.width()` in `def int area(Rect r)`).

Open (2026-12-02): a read-only pointer type, such as `*const T` or a
different sigil, to consider later. Places it would help:

- `&s[i]` on a `str`, and `&s[i]` on a `Slice{T}`, are errors because `&`
  always gives a writable pointer. They could give a read-only one. Now the
  unchecked way in is `&s._data[i]`, which is writable.
- `self` could be read-only for methods that don't write it, which makes
  the relaxation above part of the method's type rather than inferred from
  its body. Those methods, and protocols like `__len__` and `__iter__`,
  could then be called on parameters and constants.
- A large struct parameter could be passed as a read-only pointer to the
  caller's value, without the ABI's copy, because the callee can't write
  through it.

It costs a second pointer type in signatures, conversions from `*T` to
the read-only pointer (implicit) and back (not allowed, or explicit), and
deciding whether a read-only pointer to a struct makes its pointer fields
read-only too.

## Which methods can modify self

Open (2026-12-02). Work on [D23](D23-arrays-lists.md) step 5c is paused
until this is decided.

### The problem

"The type of self" makes `self` a `*T` for every struct, and "Receivers
that can't be modified" then requires the receiver to be assignable. D23
5a2b5b applied the same rule to protocols that the compiler calls, for
`len` and `for`. Together they rule out things that should obviously work:

```
def int total(Slice{int} s):
    int sum = 0
    for x in s:          # Can't iterate over a non-lvalue.
        sum += x
    return sum

def int count(Stack s):
    return len(s)        # Can't take the len of a non-lvalue.
```

The rule treats "self is a pointer" as "the method might modify the
receiver". Most methods only read `self`: getters, `__len__`, `__iter__`,
`contains`, `__repr__`. They can't be called on a parameter or a constant,
so a prelude `Slice.__iter__` would fail for the main use of a `Slice`,
which is as a parameter. That pushed D23 towards building `len`, indexing,
and `for` into the compiler, and it would push every read-only protocol the
same way.

The fix is to know which methods modify `self`. The options below differ
in how that's known.

### Proposal: `self` is a value, `*self` is a pointer

The spelling of `self` follows ordinary parameters:

```
on Stack def int __len__(self):       # like `Stack s`: a read-only value
    return len(self.items)

on Stack def push(*self, int x):      # like `*Stack s`: can modify it
    self.items.append(x)
```

- `self` means the method gets the receiver as a value. Like a by-value
  parameter, it's immutable. `self.x = 1`, `&self`, and calling a `*self`
  method on `self` are errors, with the same errors as for a parameter.
  Writing through a pointer field is allowed (`self._data[i] = v`), as it
  is for a parameter ([D23](D23-arrays-lists.md) step 5b, decision B).
- `*self` means the method gets a pointer to the receiver, which is what
  every struct method gets now. The receiver has to be assignable, or be
  reached through a pointer, as "Receivers that can't be modified" says.
- A `self` method can be called on anything: a parameter, a constant, a
  call's result, or a literal.
- Builtin receivers already take `self` by value ("The type of self"), so
  `on int def int min(self, int b)` keeps its meaning. `*self` on a
  builtin receiver is an error, because there's nothing in a number or a
  `str` that a method could modify. It becomes one rule for every receiver
  type, instead of one by type.

This answers "why is a read-only pointer only available on self?": it
isn't a read-only pointer. `self` is a by-value parameter, and the language
only promises value semantics. How it's passed is up to the compiler, the
same as for any other parameter.

**Passing a value self.** Decided (2026-12-02): a value `self` is passed
as a pointer to the receiver, not a copy. Parameters are immutable, so the
callee can't write through it. If the callee writes to the caller's object
some other way, such as through a global or a pointer argument, whether
`self` sees the change is unspecified, as Ada does for by-reference types,
and it isn't worth worrying about. It's close to a C++ `const&`, but luv's
pointers already read like references because `.` auto-dereferences them.
Other large by-value parameters could later be passed the same way.

**Protocols.** Each protocol fixes which form it takes, and
`check_for_special_methods` checks it at the definition:

| Method | self |
|---|---|
| `__len__`, `__iter__`, `__repr__`, `__eq__`, `__lt__`, `__contains__`, `__hash__` | `self` |
| `__next__` | `*self` |

`__next__` advances the iterator, which is the loop's own temporary or an
assignable iterator, so `*self` costs nothing there. With `__iter__` taking
a value, `for x in s` works on a parameter, and D23 5c can go back to
D33's plan: `SliceIter{T}` in the prelude, with `__iter__` on `Slice`,
`MutSlice`, and `List`. A loop built into the compiler for these types is
then only a speed question, to be measured when there's a backend.

**The prelude.** The methods that write `self` become `*self`:
`List._grow`, `List.append`, `RangeIter.__next__`, and later `pop`,
`insert`, `clear`, and the `Dict` writers. `Range.__iter__` stays `self`.

**Errors in a `self` method**, worded like the parameter errors:
- `self.n = 1` and `self.n += 1`: the existing parameter error, naming
  `self`.
- `self.push(1)`, where `push` takes `*self`: "Can't call a method on a
  non-lvalue.", from `check_modified_in_place`.
- `&self`: "Can't take the address of non-lvalue."

These need no new mechanism, because a value `self` gets `SH_PARAM`, the
same shape as any parameter.

**What changes for existing code.** Every method in the tests and the
prelude that writes `self` needs `*self`. That's mechanical, and the errors
above point at each one. D23 5a2b5b's checks stay, but only apply to
`*self` protocols, which leaves `__next__`, and there the receiver is
already the loop's temporary or an assignable iterator.

### Alternatives

- **`mut self`.** The same as the proposal with a keyword instead of `*`.
  It's less consistent with parameters, and adds a word that means nothing
  anywhere else.
- **Inferring it from the body.** "Receivers that can't be modified"
  already describes this. Changing a method's body would break callers
  without its signature changing, and generic methods are instantiated
  after their bodies are skipped, which complicates it.
- **A general read-only pointer, `*const T`.** It also covers `&s[i]` on
  a `str` or `Slice` (see the note above), but it's a second pointer type
  everywhere: in signatures, in conversions, and in whether it's deep or
  shallow. `self` doesn't need it, so it can be decided separately.
- **Mutable parameters**, with an implicit copy on the first write. It
  fixes parameters but not constants, and `append` on a by-value `List`
  parameter would then change only the callee's copy, without an error.

### Decided and open

- **`self` is the default** (decided 2026-12-02). It's more to change now,
  but read-only is the better default, and it makes a method that modifies
  its receiver say so with `*self`.
- **The lifetime of an rvalue receiver.** This was listed as open, but it
  doesn't need a rule. A `self` method called on a call's result or a
  literal, such as `len(Stack.make(3))`, gets a pointer to a temporary
  slot, and slots live as long as the function, which is longer than the
  call. The method can't keep a pointer into its own `self` past the call
  either, because `&self` and `&self.x` are errors, as for any parameter.
  A pointer *field* of `self`, such as a `Slice`'s `_data`, points into
  storage that `self` doesn't own, so the temporary going away doesn't
  matter. `len(&Stack.make(3))` is an error now ("Can't take the address
  of non-lvalue."), and there's no reason to write it once `self` is a
  value. If [D23](D23-arrays-lists.md) step 5e allows `&` of an rvalue as
  an argument, its temporary is a slot too, so the same reasoning holds.
- **`*self` methods can't be called on a value `self` or a by-value
  parameter** (decided 2026-12-02), with no copy made to allow it. The cost
  is that `*self` spreads, like `const` does in C++ the other way around:
  a method that calls a `*self` method on `self` has to be `*self` too, and
  then it can't be called on parameters or constants. The cases where that
  hurts:
  - A cache filled in by a getter, such as a lazily computed hash. The
    getter has to be `*self`, so it can't be called on a parameter. The
    way out is to take a `*T`, or to compute it eagerly.
  - A method written as `*self` that didn't need to be, called from a
    `self` method. The error at the call says which method it is, and the
    fix is to make it `self`.
  - Methods that change `self` and then restore it. Rare, and `*self` is
    the honest signature for them anyway.
  None of these come up in the prelude so far, where the writers are
  `append`, `_grow`, `__next__`, and later `pop`, `insert`, `clear`, and
  the `Dict` writers, and nothing that reads calls them.

  The plan is to live with the spreading, or with two versions of a
  method, and see how often it hurts. This is the same concern that kept
  `const` out of luv, and `Slice`/`MutSlice` are already part of the way
  there. If an escape hatch is needed, the leaning is a form of `cast` that
  turns `self` into a `*T`, like C++'s `const_cast`, rather than C++'s
  `mutable` fields. A value `self` is a pointer underneath, so the cast is
  free, and it's visible where the rules are broken. Writing through it
  modifies the caller's object, even when that's a by-value parameter in
  the caller, and faults if the receiver is constant data, which is the
  mess the caller of `cast` takes on.
- **Generic methods pick one form in their definition** (decided
  2026-12-02). The signature is written once, in the generic definition,
  and every instance shares it, so `self` or `*self` can't depend on `T`.
  `on List{T} def T sum(self)` only reads, so it's `self` for every `T`. A
  type that needed both would have two methods, which doesn't come up for
  anything planned.

### Implementation steps (proposed 2026-12-02)

How `self` works now: `funcsig` gives a bare first parameter of a method
the type `p->self_type`, which is `*T` for a struct and `str` for `str`
(`Method.has_self`). `method_call` and `protocol_call` check the receiver
whenever the first parameter's type is a pointer, and `emit_self_arg`
passes the receiver's address.

The plan is for a value `self` to be typed as `T` with the shape of a
by-value parameter (`SH_PARAM`), but emitted from a pointer parameter, as
an `EK_ADDR` with offset 0. Field reads, `&self` errors, assignment errors
(`immutable_error`), and the receiver check on calls inside the method then
come from the existing parameter rules, with nothing new for each of them.

1. **Parse `*self`**, with the same meaning as bare `self` now. Nothing
   else changes. A few lines in `funcsig`, and a test that uses it.
2. **Convert the writers to `*self`**, still with no change in meaning.
   That's the prelude (`List._grow`, `List.append`, `RangeIter.__next__`)
   and the tests that write through `self` or call a mutator on one of its
   fields. About 14 files assign through `self` directly (found by grep),
   plus the ones that call `self.items.append(...)` and the like. They can
   be found exactly by building step 3 in scratch and listing its errors.
   Test and prelude changes only.
3. **Bare `self` becomes a value.** `Method` records which form it has. A
   value `self` is typed `T` and gets `SH_PARAM`. Its IL parameter is a
   pointer (`PARAM i64`), and a use of it is `EK_ADDR` at that pointer. The
   function type's first parameter is `T`, so `emit_self_arg` checks the
   method's form, not whether the parameter's type is a pointer. `str`
   and the numeric receivers are unchanged. Probably 30 to 50 lines in
   `funcsig`, the local for `self`, and `emit_self_arg`. Tests: one error
   test for assigning a field of a value `self`, and one for calling a
   `*self` method on it. Both should be the existing parameter errors.
4. **Only `*self` methods check the receiver.** `method_call` checks the
   receiver only for `*self`. `method_on_param.luv` and
   `method_on_const.luv` keep their errors, since their methods write and
   become `*self` in step 2. A new test calls a getter on a parameter and
   on a constant.
5. **Protocols.** `protocol_call` checks the receiver only for a `*self`
   method, which leaves no check for `__len__` and `__iter__`.
   `check_for_special_methods` requires `*self` for `__next__` and `self`
   for `__len__` and `__iter__`, with one error test each (or one message
   shared by all). `errors/len_param.luv` and `errors/for_iter_make_param.luv`
   become passing tests (`len(s)` and `for x in s` on a by-value
   parameter). `errors/for_iter_param.luv` stays an error, because
   `__next__` advances its receiver in place.
6. **D23 notes.** What was decided for D23 5a and 5b mostly stays:
   - `len`, indexing, and bounds checks of `List`, `Slice`, `MutSlice`, and
     `str` stay built in. The reason was speed without an inliner, and
     that hasn't changed.
   - `len` through pointers (5a2b4) stays, because it's consistent with `.`.
   - Decision B (a parameter's own bytes are immutable, but what it points
     to isn't) stays, and a value `self` follows it.
   - 5a2b5b's receiver check becomes `*self`-only (step 5).
   - D23 5c goes back to [D33](D33-iteration.md)'s plan: `SliceIter{T}` in
     the prelude, `__iter__(self)` on `Slice`, `MutSlice`, and `List`, and
     `__next__(*self, *T out)`. Fixed arrays have no methods, so `for`
     over an array iterates `a[:]`. A loop built into the compiler for
     these types is a later speed question.

Cost: steps 1, 4, and 5 are small. Step 2 is mechanical but touches the
most files. Step 3 is the only one with real code, mostly around how
`self` is declared and emitted, plus making sure generic methods
(instantiated later through `p->self_type`) and nested functions that
capture `self` go through the same path. Compile speed shouldn't change:
there's one more flag test per method call.
