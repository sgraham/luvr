# D42 Function pointers (open)

Written 2026-12-05 as a proposal for roadmap item 5 in
[implementation steps](implementation-steps.md). Nothing here is decided.
The questions at the end are the ones that need a decision before
starting.

Functions aren't values yet. A function's name can only be called
(`check_function_called`: "A function can only be called."), and
[D18](D18-future-syntax.md) reserved `def(int) int` as the type syntax,
which this note changes to `def int(int)`, so that the return type comes
first, as in a definition.
Closures, nested functions with captures used as values, are roadmap item
7 and aren't part of this note, except to make sure nothing here gets in
their way.

## Summary of the proposal

- A function type is `def bool(int, str)`, written in type position. A
  value of it is one word, the address of the code. There's no separate
  "pointer to function" type.
- A function's name used anywhere other than a call is its value:
  `handler = on_click`, `[3]def int(int) ops = [add, sub, neg]`,
  `apply(double, 5)`.
- A call through a value is a postfix `(` on any expression of function
  type: `ops[i](x)`, `self.handler(e)`.
- Function values can be null, since zero has to be a valid value of every
  type. A call through null traps in interp.py, and faults natively, as a
  null pointer dereference does.
- Only functions that capture nothing can be values. That includes nested
  functions without a `uses` list.
- The IL already allows a computed callee in `CALL`. What's missing is a
  function's address as an operand, data relocations to function symbols,
  and interp.py support for calling through an address.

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

Parameter names aren't part of the type, so the proposal is to not allow
them. Go allows `func(x int) int` for documentation. Allowing them later
is backward compatible, so leaving them out first costs nothing.

A function returning a function reads poorly but parses, both as a
definition and as a type:

```
def def int(int) pick(bool double):   # pick returns a def int(int)
def def int(int)(bool) chooser        # chooser is a pointer to pick
```

That's the case that would make a type alias attractive (something like
`type Handler = def int(int)`). luv has no type aliases, and this note
doesn't propose one, but it's worth knowing that function types are where
the need would first show up.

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
finish the function type, and the rest is the existing declaration path. A declaration with inference (`f =
double`) doesn't need any of this ([D6](D06-assignment-declares.md)), so
the explicit form should be rare.

### Values

A function's name not followed by `(` is a value of its function type.
`check_function_called` goes away. Today's rule that a function name
followed by `=` declares a local that shadows it doesn't change, since
that's an assignment target, not a value.

- Top-level functions, functions of an imported module (`util.helper`),
  and nested functions without captures are values.
- A nested function with a `uses` list is an error ("A function with
  captures can't be a value."), since its capture block is in its parent's
  frame ([D12](D12-nested-functions.md)). Closures (item 7) would lift this
  with a different, explicit kind of value.
- Builtins (`len`, `range`, `new`, `str`) aren't functions, and stay
  call-only.
- Methods aren't values in this proposal. `Point.area` as a value of type
  `def f64(Point)` (an unbound method) would be easy to add later. A bound
  method (`p.area`) needs a closure, so it waits for item 7.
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
- Interpolation shows the address, as for a pointer
  ([D35](D35-interpolation-formatting.md)). A name would be nicer, and the
  debug view could do that later from the symbol.

## Types

Today each function definition creates its own `TYPE_FUNC` entry, and
nothing compares two of them. With values, `def int(int)` written in two
places, and a definition with that signature, all have to be the same
type for assignment to work. Two ways to get that:

| | Intern function types | Compare structurally |
|---|---|---|
| How | A hash of (return type, parameter types) to `TypeId`, as instances are found by their arguments | `assignable()` compares return and parameter types when both are `TYPE_FUNC` |
| `TypeId` equality | Works everywhere, as for other types | Has to be avoided for function types |
| Cost | A lookup per definition and per written type. Parameter types of a definition are only known after its parameter list, which is parsed while the type is being built | Nothing up front, and a loop per comparison |

Leaning: intern. `TypeId` equality is assumed all over the checker, and
structural comparison would be a source of subtle bugs. The definition's
type can be interned at the end of `funcsig`, after the parameters, by
looking up the type that was just built and dropping it if it already
exists.

What has to be decided for methods: a method's `TYPE_FUNC` includes self
as its first parameter. If unbound methods become values later, that's
exactly the type they'd have, so nothing needs to change now.

## Storage

- A function value is a pointer: 8 bytes, aligned to 8, IL type `IT_I64`
  as pointers are ([D26](D26-il.md)), and zero is null. So it can go in
  locals, fields, arrays, Lists, and globals with no new layout rules.
- Constant data ([D34](D34-constant-data.md)) needs relocations to
  function symbols, for `[3]def int(int) OPS = [add, sub, neg]` and for
  global initializers. `IlReloc.target` is a `DataId` today. It becomes
  either a `DataId` or a `SymId`, with a tag bit or a separate kind field.

## IL

[D26](D26-il.md) already says that "the callee is a `KSYM` or a computed
value". So:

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
  function, the runtime function, or the foreign function, and raises
  `Trap` for null or for an address that isn't a function.
- **Address-taken functions.** [D26](D26-il.md)'s context register section
  says a function whose address is taken gets a second entry point for C.
  The front end records that per symbol when a function is used as a
  value. Nothing uses the flag until the backend.

## Foreign code

luv functions use the C convention, with one callee-saved register
reserved for the context ([D26](D26-il.md)). That's what decides how
function values work with C:

- **luv calling C through a value is free.** C preserves the register, so
  a `def` value can hold a `foreign` function, and calls through it need
  nothing special.
- **C calling luv through a value needs the second entry.** C doesn't have
  the context in the register, so a callback handed to C (`qsort`'s
  comparator, a host's event handler) has to be the entry that loads it.

So the address a value holds depends on who calls it. The proposal is to
mark it in the type, in foreign declarations only:

```
foreign qsort(*u8 base, u64 n, u64 size, foreign def i32(*u8, *u8) cmp)
```

- A `def(...)` value holds the normal entry of a luv function, or a
  foreign function's address. Calls through it are luv calls.
- A `foreign def(...)` value holds an address that C can call: the second
  entry of a luv function, or a foreign function's address.
- A function's name converts to either, since the compiler knows which
  entry to take. A `foreign def` value converts to a `def` value, since C
  functions are callable from luv. A `def` value doesn't convert to
  `foreign def`, since nothing at run time says which entry it holds.

The alternative is one function type whose values always hold the entry
that C can call. That's simpler to explain, but every indirect call
between luv functions would then pay for loading the context, which is a
call into the runtime for thread-local storage. Placing the C entry at a
fixed offset from the normal one would let a `def` value convert at run
time, but only for luv functions, not for foreign functions held in a
`def`.

None of this is needed until the backend runs foreign code. In this step,
`foreign def` would only parse and type check.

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
   Tests: declarations in each position, nested types, the
   statement-start case, mismatched signatures.
2. **Function names as values.** `check_function_called` removed. Values of
   top-level, imported, and capture-free nested functions. The error for
   nested functions with captures. The IL `KSYM` operand outside calls, and
   the address-taken flag.
3. **Calls through values.** Emission of postfix calls on function-typed
   expressions as an indirect `CALL`, and interp.py's fake addresses with
   a trap for null. Printing the address.
4. **Constant data.** Relocations to function symbols, so that global
   tables and initializers of function values work.
5. **`foreign def`** in foreign declarations, parsed and checked only.

## Questions

1. `def int(int)` as the spelling, with the return type first as in a
   definition (2026-12-05, replacing D18's `def(int) int`). The
   alternative would be a separate keyword, but `def` matches definitions
   and doesn't add a keyword.
2. Parameter names in function types: not allowed (proposed), or allowed
   and ignored as in Go.
3. Nullable function values (proposed, and needed for zero
   initialization), or non-null with a separate optional form.
4. Interning function types (leaning) or comparing them structurally.
5. Unbound methods (`Point.area`) as values now, or later.
6. `foreign def` for callbacks to C, or one function type that always
   holds the C entry.
7. Whether function types are the time to add type aliases.
