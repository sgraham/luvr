# D42 Function pointers (decided)

Written 2026-12-05 as a proposal for roadmap item 5 in
[implementation steps](implementation-steps.md), and decided the same day.
Type names ([below](#type-names)) are tentative and not part of this item.

Functions aren't values yet. A function's name can only be called
(`check_function_called`: "A function can only be called."), and
[D18](D18-future-syntax.md) reserved `def(int) int` as the type syntax,
which this note changes to `def int(int)`, so that the return type comes
first, as in a definition.
Closures, nested functions with captures used as values, are roadmap item
7 and aren't part of this note, except to make sure nothing here gets in
their way.

## Summary

- A function type is `def bool(int, str)`, written in type position. A
  value of it is one word, the address of the code. There's no separate
  "pointer to function" type.
- A function's name used anywhere other than a call is its value:
  `handler = on_click`, `[3]def int(int) ops = [add, sub, neg]`,
  `apply(double, 5)`. There's no `&` on functions (decided).
- A call through a value is a postfix `(` on any expression of function
  type: `ops[i](x)`, `self.handler(e)`.
- Function values can be null, since zero has to be a valid value of every
  type. A call through null traps in interp.py, and faults natively, as a
  null pointer dereference does.
- Only luv functions that capture nothing can be values. That includes
  nested functions without a `uses` list. Foreign functions can't be
  values, and foreign declarations can't have function types, for now.
- Function types are interned (decided).
- The IL keeps one `CALL`, with either a symbol or a computed callee
  (decided). What's missing is a function's address as an operand, data
  relocations to function symbols, and interp.py support for calling
  through an address.
- Direct calls don't change at all, including calls to foreign functions.
  Everything here is about function values.

## Syntax

### The type

```
fn_type -> 'def' [type] '(' [type {',' type}] ')'
```

The return type comes first and is optional, as in a definition
(`def int f(int x)`, `def f(int x)`). After `def`, a `(` means there's no
return type, and anything else has to start one, since no type starts
with `(`. So it's LL(1):

```
def apply(def int(int) f, int x):     # f returns int
def each(def(int) f, List{int} xs):   # f returns nothing
```

It nests without any new rules: `[4]def int(int)`, `List{def bool(str)}`,
`*def int()`, and `def int(def int(int))` (a function taking a function).

Parameter names aren't part of the type, and aren't allowed in it. Go
allows `func(x int) int` for documentation.

A function returning a function reads poorly but parses, both as a
definition and as a type:

```
def def int(int) pick(bool double):   # pick returns a def int(int)
def def int(int)(bool) chooser        # chooser is a pointer to pick
```

That's where an alias helps (see [Type names](#type-names)):

```
alias IntOp = def int(int)
def IntOp pick(bool double):
```

### At the start of a statement

`def` at the start of a statement begins a nested function definition, so
a local declared with a function type would look ambiguous:

```
def int(int) f = double     # a declaration
def int f(int x):           # a definition
def(int) g = show           # a declaration
def g(int x):               # a definition
```

Neither the parser nor the lexer has a lookahead slot ([lookahead
audit](lookahead.md)), so this is left-factored, as `*` is for
[D37](D37-dereference.md). The statement consumes `def` and the optional
return type, which a definition parses at the same point today. Then the
next token decides: a name is a definition, and `(` is a function type,
since a definition can't have `(` there. That's the same token that already
separates `def int f(` from `def f(`. After the `(`, the parameter types
finish the function type, and the rest is the existing declaration path.
A declaration with inference (`f = double`) doesn't need any of this
([D6](D06-assignment-declares.md)), so the explicit form should be rare.

Banning inline function types only at the start of a statement, and
requiring inference or an alias there, would remove the left-factoring.
Aliases aren't required anywhere (decided), so this stays a possibility
rather than the plan.

### Values

A function's name not followed by `(` is a value of its function type.
`check_function_called` goes away. Today's rule that a function name
followed by `=` declares a local that shadows it doesn't change, since
that's an assignment target, not a value.

- Top-level functions, functions of an imported module (`util.helper`),
  and nested functions without captures are values.
- `&f` on a function's name is an error. `&` gives a `*T`, and a pointer
  to a function value is a different thing (`&fp` on a local of function
  type gives a `*def int(int)`).
- A nested function with a `uses` list is an error ("A function with
  captures can't be a value."), since its capture block is in its parent's
  frame ([D12](D12-nested-functions.md)). Closures (item 7) would lift this
  with a different, explicit kind of value.
- A foreign function is an error ("A foreign function can't be a value
  yet."). See [Foreign code](#foreign-code).
- Builtins (`len`, `range`, `new`, `str`) aren't functions, and stay
  call-only.
- A method named through its type (`Box.area`) is a value whose type has
  self as its first parameter, exactly as the method's `TYPE_FUNC` already
  does. So `on Box def f64 area(*self)` gives `f = Box.area` the type
  `def f64(*Box)`, called as `f(&box)`. The receiver is passed explicitly,
  without the address being taken for it as a method call does. It's
  allowed, but uncommon, so it's the last piece and can wait. A bound
  method (`box.area`) needs a closure, so it waits for item 7.
- Generic struct methods and a future generic function would need explicit
  instance arguments to be a value. Not in this proposal.

### Calls through a value

`postfix` already parses `(` after any expression, and `call_args` checks
the arguments against the callee's function type (count, types, and
constants that have to fit), not against a definition. So a call through a
value is checked with no new code. Only emission is missing: `postfix`
reports "This call isn't supported yet." for a callee that isn't
`EK_FUNC`, and that gate goes away.

Calls don't have named arguments yet ([D9](D09-calls.md) only has them in
struct literals). If they're added, they can't apply to a call through a
value, since parameter names aren't part of the type.

A field holding a function value is called as `self.handler(e)`. That
can't be confused with a method call, since a struct can't have a field
and a method with the same name ("'count' is already a field of Stuff.").

### Operations on function values

- Assignment, passing, and returning, between exactly the same function
  type. No conversions between different signatures.
- `null` is assignable to any function type.
- `==` and `!=` compare addresses, against the same type or `null`.
  Nothing else (no ordering, no arithmetic, no `cast` to or from integers
  or pointers, for now).
- Interpolation shows the address, or `null`, as for a pointer
  ([D35](D35-interpolation-formatting.md)). A name would be nicer, and the
  debug view could do that later from the symbol.

## Type names

Tentative (2026-12-05). Function pointers are implemented without these,
and both kinds are added later if they turn out to be needed. Two kinds of
named type, with different keywords so that the difference is visible:

```
struct Handle = u32           # a new type, distinct from u32
alias Handler = def(int)      # another name for def(int)
```

- **`struct Handle = u32`** is a new type with the same layout as `u32`.
  It's a struct in that it has none of `u32`'s operators or conversions,
  and gets methods with `on Handle`, including operators
  (`on Handle def Handle __add__(self, Handle o):`). That's right for
  handles and IDs, and means a units-style type (`Meters`) has to define
  its arithmetic. Go, Odin, and Nim distinct types keep the underlying
  operators instead, and Rust's wrapper structs don't.
- **`alias Handler = def(int)`** is the same type under another name, as
  C's `typedef`, D's `alias`, and Kotlin's `typealias`. Aliases of
  function types are where the need first shows up, but nothing limits
  them to function types.
- Aliases are never required. Inline function types work everywhere a
  type does.

Other spellings considered: Haskell's `newtype`, Odin's and Nim's
`distinct`, Scala's `opaque type`, and Go's single `type` keyword with
`type A B` for distinct and `type A = B` for an alias, which was thought to
be too subtle.

Details to decide then:

- How a `Handle` is made from a `u32` and back: `Handle(5)` as for a
  struct literal, `cast`, or a field.
- Whether untyped constants convert to a `Handle` directly, as Go allows.
- What an alias shows in error messages: the alias or the type it names.
  `int` shows as `int` ([D27](D27-numeric-types.md)), which suggests the
  alias, where it was written.
- Whether `struct Callback = def(int)` accepts a function's name directly,
  or needs `Callback(f)`.

## Types

Decided: function types are interned, so that `def int(int)` written in
two places, and a definition with that signature, have the same `TypeId`.
`TypeId` equality is assumed all over the checker, and comparing function
types structurally in `assignable()` would be a source of subtle bugs.

Today each function definition creates its own `TYPE_FUNC` entry. With
interning, a hash of (return type, parameter types) gives the `TypeId`, as
instances are found by their arguments. A definition's parameter types are
only known after its parameter list, so its type is interned at the end of
`funcsig`, by looking up the type that was just built and dropping it if
it already exists.

A method's `TYPE_FUNC` includes self as its first parameter, which is the
type of `Box.area` as a value, so it's interned in the same way.

## Storage

- A function value is a pointer: 8 bytes, aligned to 8, IL type `IT_I64`
  as pointers are ([D26](D26-il.md)), and zero is null. So it can go in
  locals, fields, arrays, Lists, and globals with no new layout rules.
- Constant data ([D34](D34-constant-data.md)) needs relocations to
  function symbols, for `[3]def int(int) OPS = [add, sub, neg]` and for
  global initializers. `IlReloc.target` is a `DataId` today. It becomes
  either a `DataId` or a `SymId`, with a tag bit or a separate kind field.

## IL

Decided: one `CALL`. [D26](D26-il.md) already says that "the callee is a
`KSYM` or a computed value", and every consumer that cares about the
difference (interp.py's dispatch, the backend's choice of `call sym` or
`call reg`, and finding address-taken functions) already has to look at
the operand. QBE and LLVM also have one call. Splitting it later would be
mechanical if the backend wants it.

- **A function's address as a value.** `il_const_sym()` already makes a
  `KSYM` reference. It's only been used as a `CALL`'s callee, but nothing
  in the IL stops it being stored, compared, or passed. `EK_FUNC` in
  `ExpDesc` already holds the symbol, so turning one into a value is
  `il_const_sym(sym)`.
- **An indirect call.** `CALL %v, n` with `%v` an ordinary value.
  `ARGAGG`, `PARAMAGG`, and `RESULTAGG` don't change. Each call already
  carries its arguments' IL types and aggregates, so the ABI step that
  [D26](D26-il.md) plans can lower a call without knowing which function
  it calls.
- **interp.py.** `value_of` gives a function symbol a fake address (a
  range of its own, above data and below the heap, with one address per
  function). `CALL` with a computed callee maps the address back to the
  function, and raises `Trap` for null or for an address that isn't a
  function.
- **Address-taken functions.** The front end records per symbol when a
  function is used as a value, for the C entry below. Nothing uses the
  flag until the backend.

## Foreign code

Direct calls to and from foreign functions don't change. For now, function
values and foreign code don't mix:

- A foreign function's name used as a value is an error.
- A function type in a foreign declaration's parameters or return type is
  an error ("Function types in foreign declarations aren't supported
  yet.").

So `qsort` can't be declared yet. Other uses that would come up: `bsearch`,
`atexit`, thread start functions (`pthread_create`, `CreateThread`), signal
handlers, and callbacks into a host that embeds luv (window, input, and
audio callbacks). None of them matter before the backend runs foreign
code, since interp.py can't call C through a pointer anyway.

### Later

The reason they don't mix is the context register ([D26](D26-il.md)). luv
functions use the C convention with one callee-saved register reserved for
the context, so:

- **luv calling C through a value is free.** C preserves the register.
- **C calling luv through a value needs a second entry.** C doesn't have
  the context in the register, and expects it preserved, so a luv function
  that C calls has an entry that saves the register, loads the context,
  calls the body, and restores the register.

So the address a value holds depends on who calls it. The plan is to keep
the two apart in the type:

- **`def R(...)`** holds only luv functions, at their normal entry. A call
  through it is a luv call.
- **`foreign R(...)`** holds an address that C can call: a foreign
  function, or a luv function's C entry. luv calls through it as a C call.
  In type position `foreign` isn't used for anything else. At the start of
  a statement it needs the same left-factoring as `def`.
- **A function's name** converts to either, since the compiler knows both
  entries.
- **`foreign` to `def`** never converts, since a C address has no luv
  entry.
- **`def` to `foreign`** converts with a builtin (something like
  `c_callable(f)`) at first, and maybe implicitly later, as the List to
  Slice conversion might be.

`foreign qsort(*u8 base, u64 n, u64 size, foreign i32(*u8, *u8) cmp)` then
takes `cmp_ints` by name directly.

The `def` to `foreign` conversion works if every luv function that can be
a value has its C entry at a fixed offset before the normal one, so the
conversion is `p ? p - N : 0`. The entry is roughly
`push ctx; load ctx; call body; pop ctx; ret`, with the context loaded
straight from thread-local storage by code the backend emits. That revises
D26, which has the context come from a runtime function so that the code
generator never emits TLS. A JIT has to deal with each platform's TLS and
register details anyway, so a call there doesn't make sense. One wrinkle:
pushing the register and calling the body moves stack arguments 16 bytes
from where the body expects them, so the fixed-size entry only works for
signatures with every argument in registers. Others need an entry that
copies them, which won't be at the fixed offset, so `c_callable` would be
an error for those signatures, or need a table.

## Closures later

Plain function values are one word and never carry a context. Closures
(item 7) would be a separate kind of value (code plus capture block, two
words), with their own type, and a plain function would convert to one by
a small thunk or a null block. Keeping `def(...)` one word means it stays
the same as a C function pointer, which is what foreign code needs, and
doesn't commit item 7 to anything.

## Possible pieces

1. **Function types.** `def R(...)` in type position, and at the start of
   a statement. Interned function types, `type_str` (`def int(int)`),
   `null`, `==`, and `!=`. Locals, fields, and parameters of function type.
   The error for function types in foreign declarations. Tests:
   declarations in each position, nested types, the statement-start case,
   mismatched signatures.
2. **Function names as values.** `check_function_called` removed. Values of
   top-level, imported, and capture-free nested functions. The errors for
   `&f`, foreign functions, and nested functions with captures. The IL
   `KSYM` operand outside calls, and the address-taken flag.
3. **Calls through values.** Emission of postfix calls on function-typed
   expressions as an indirect `CALL`, and interp.py's fake addresses with
   a trap for null. Printing the address.
4. **Constant data.** Relocations to function symbols, so that global
   tables and initializers of function values work.
5. **Methods as values.** `Box.area` as a value of type `def f64(*Box)`.
   Optional, and can wait.

Type names (`struct Handle = u32`, `alias`) wait until they're needed, and
`foreign` function values wait for the backend.

## Decisions

2026-12-05:

- `def int(int)` as the spelling, with no parameter names in the type.
- A function's name is its value, with no `&`.
- Function values are nullable.
- Function types are interned.
- One `CALL` in the IL.
- Interpolating a function value shows its address.
- Methods are values through their type (`Box.area`), as an optional last
  piece.
- No foreign function values, and no function types in foreign
  declarations, until the backend.
- Aliases are never required. `struct Handle = u32` and
  `alias Handler = def(int)` are tentative, and not implemented until
  needed.
