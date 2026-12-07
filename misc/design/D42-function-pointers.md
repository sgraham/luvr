# D42 Function pointers

Written 2026-12-05 as a proposal for roadmap item 5 in
[implementation steps](implementation-steps.md). Most of it was decided the
same day ([Decisions](#decisions)), and the two-word representation, code
and an environment, on 2026-12-06. Type names ([below](#type-names)) are
tentative and not part of this item.

Functions aren't values yet. A function's name can only be called
(`check_function_called`: "A function can only be called."), and
[D18](D18-future-syntax.md) reserved `def(int) int` as the type syntax,
which this note changes to `def int(int)`, so that the return type comes
first, as in a definition.
Closures, nested functions with captures used as values, are roadmap item
7 and aren't implemented here, but the representation is chosen so that
they and bound methods fit in the same type later.

## Summary

- A function type is `def bool(int, str)`, written in type position. A
  value of it is two words: the address of the code, and an environment
  pointer that's passed in a scratch register on a call through the value.
  For a plain function the environment is null, and the function never
  reads the register. Later, closures and bound methods are values of the
  same type, with their capture block or receiver as the environment.
- A function's name used anywhere other than a call is its value:
  `handler = on_click`, `[3]def int(int) ops = [add, sub, neg]`,
  `apply(double, 5)`. There's no `&` on functions.
- A call through a value is a postfix `(` on any expression of function
  type: `ops[i](x)`, `self.handler(e)`.
- Function values can be null, since zero has to be a valid value of every
  type. A call through null traps in interp.py, and faults natively, as a
  null pointer dereference does.
- For now only functions that capture nothing can be values: top-level
  and nested luv functions without a `uses` list, and foreign functions.
  Foreign declarations can't have function types until the backend, since
  that needs a C-callable entry for luv functions.
- Function types are interned.
- The IL keeps one `CALL`, with either a symbol or a computed callee. What's
  missing is a function's address as an operand, an environment argument
  on calls, data relocations to function symbols, and interp.py support for
  calling through an address.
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
uses IntOp = def int(int)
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
  captures can't be a value."). Its capture block is in its parent's frame
  ([D12](D12-nested-functions.md)), and it's passed as a hidden first
  argument, not in the environment register. Closures (item 8) would lift
  this with the same type ([Closures later](#closures-later)).
- A foreign function is a value, `{cfn, FOREIGN}` ([Foreign
  code](#foreign-code)).
- Builtins (`len`, `range`, `new`, `str`) aren't functions, and stay
  call-only.
- A method named through its type (`Box.area`) is a value whose type has
  self as its first parameter, exactly as the method's `TYPE_FUNC` already
  does. So `on Box def f64 area(*self)` gives `f = Box.area` the type
  `def f64(*Box)`, called as `f(&box)`. The receiver is passed explicitly,
  without the address being taken for it as a method call does. It's
  allowed, but uncommon, so it's the last piece and can wait. A bound
  method (`box.area`) is a value of type `def f64()`, which waits for item
  7 ([Closures later](#closures-later)).
- A generic struct's method is a value through an instance,
  `List{int}.append`, as for `Box.area`, giving `def(*List{int}, int)`.
  `List.append` is already an error ("'List' needs type arguments."). A
  future generic function would need explicit type arguments to be a
  value, since there's no call to infer them from. Not in this proposal.

`Type.name` already parses as a static method call (`static_call`), and
reports "'area' isn't a static method of Box." for a method with self. So
piece 5 is only a change to `static_call`: allowing self, and allowing no
`(`.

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
- `==` and `!=` compare both words, against the same type or `null`. A
  value is null if its code is null. Nothing else (no ordering, no
  arithmetic, no `cast` to or from integers or pointers, for now).
- Dict keys need only a hash and `==`, not ordering. The hash would combine
  both words, which matches `==` between two values, but not `== null`,
  which only reads the code. A value with null code and a non-null
  environment would be `== null` without being equal to an all-zero null.
  None can be made now, but a foreign value holding a null C pointer
  could, so before function values are keys, either the environment is
  cleared whenever the code is null, or `==` treats two null codes as
  equal.
- Interpolation shows the code's address, or `null`, as for a pointer
  ([D35](D35-interpolation-formatting.md)). A name would be nicer, and the
  debug view could do that later from the symbol.

## Type names

Tentative (2026-12-05). Function pointers are implemented without these,
and both kinds are added later if they turn out to be needed. Two kinds of
named type, with different keywords so that the difference is visible:

```
struct Handle = u32           # a new type, distinct from u32
uses Handler = def(int)       # another name for def(int)
```

- **`struct Handle = u32`** is a new type with the same layout as `u32`.
  It's a struct in that it has none of `u32`'s operators or conversions,
  and gets methods with `on Handle`, including operators
  (`on Handle def Handle __add__(self, Handle o):`). That's right for
  handles and IDs, and means a units-style type (`Meters`) has to define
  its arithmetic. Go, Odin, and Nim distinct types keep the underlying
  operators instead, and Rust's wrapper structs don't.
- **`uses Handler = def(int)`** is the same type under another name, as
  C's `typedef`, C++'s `using`, D's `alias`, and Kotlin's `typealias`.
  `uses` is already a keyword for capture lists
  ([D12](D12-nested-functions.md)), where it only follows a nested
  function's parameters, so at the start of a statement it's free and
  doesn't add a keyword. It reads like C++'s `using Handler = ...`. Pascal
  and Delphi readers may expect it to import a unit. Aliases of function
  types are where the need first shows up, but nothing limits them to
  function types.
- Aliases are never required. Inline function types work everywhere a
  type does.
- If aliases are added, `uses` may become `using` in both places
  (`def nested() using outer, &other:`), which matches C++'s alias
  spelling exactly.

Other spellings considered: `alias`, which is a new keyword, Haskell's
`newtype`, Odin's and Nim's `distinct`, Scala's `opaque type`, and Go's
single `type` keyword with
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

- A function value is `{code, env}`: 16 bytes, aligned to 8, and all zero
  is null. It's an aggregate, as `str` is ([D31](D31-aggregates.md)), so
  it's passed and returned the way `str` is: in two registers on SysV and
  aarch64, and by pointer on Win64. It can go in locals, fields, arrays,
  Lists, and globals with no new layout rules.
- A plain function's value is `{f, null}`.
- Constant data ([D34](D34-constant-data.md)) has relocations to
  function symbols, for `[3]def int(int) OPS = [add, sub, neg]` and for
  global initializers. `IlReloc` has an `is_sym` flag, and a `DataId` or a
  `SymId` (decided 2026-12-06, 12 bytes, which can be packed later if
  there are many).

16 bytes doubles the size of a table of callbacks compared with C function
pointers, which was judged worth it to have one type for everything
callable from luv. One word was considered in two forms:

- **Code only**, as C, Zig, and Odin. Closures and bound methods would be a
  second, unrelated type, so that code that takes a callback has to pick
  one or take both, which is the problem C++ has with plain functions,
  member functions, and functors.
- **A pointer to a `{code, captures...}` record**, as Go. One type, but a
  plain function needs a static record, a call has an extra dependent
  load, and a bound method needs an allocation. A value never holds a C
  address, so a function pointer that C returns at run time would need a
  record allocated for it.

## The environment register

Following QBE's `env` parameter: the environment is passed in a scratch
register that isn't used by the C convention for arguments, so a function
that doesn't read it is unaffected, and nothing has to be dropped or
shifted.

- QBE uses `rax` on x64, `x9` on aarch64, and `t5` on rv64. `rax` holds the
  count of vector registers in a SysV variadic call, so QBE can't combine
  `env` with a variadic call. A different register avoids that. Provisional
  choices, like the context register's: `r10` on x64, which SysV names as
  the static chain register and GCC uses for nested functions, and is
  volatile on Win64 too. `x9` on aarch64, avoiding `x16` and `x17`, which
  veneers and PLT stubs can clobber, and `x18`, which is reserved on macOS
  and Windows.
- It has to be a scratch register. A callee-saved one would have to be
  saved and restored by every function that sets it.
- A call through a value sets the register to `env` and calls `code`.
  Plain luv functions and C functions never read it.
- A function that reads its environment (later, a closure or a bound
  method's thunk) reads the register at entry.

## IL

Decided: one `CALL` for both a symbol and a computed callee. [D26](D26-il.md)
already says that "the callee is a `KSYM` or a computed value", and every
consumer that cares about the difference (interp.py's dispatch, the
backend's choice of `call sym` or `call reg`, and finding address-taken
functions) already has to look at the operand. QBE and LLVM also have one
call. Splitting it later would be mechanical if the backend wants it.

Revised (2026-12-06): passing an environment is a separate op, `CALLENV`,
rather than an operand of every `CALL`, or an extra operand of a `CALL`
with a computed callee. Whether the callee is a symbol and whether there's
an environment are independent, so the op says which operands there are,
and the callee's kind doesn't:

| | no environment | environment |
|---|---|---|
| symbol | `CALL @f` (direct calls) | `CALLENV @h %block` (closures' direct calls, [later](#closures-later)) |
| computed | `CALL %p` (a `foreign R(...)` value, [later](#later)) | `CALLENV %code %env` (a `def` value) |

A separate `CALLI` for computed callees was rejected, since both later
cases would break it.

- **A function value.** Decided (2026-12-06): a function's name is always
  constant data, `{@f, env}`, as a string literal is, so it's a constant
  everywhere: globals, arrays, field defaults, and named constants. Each
  use is separate data, since a global's initializer data can become its
  storage. A closure's or bound method's environment is only known at run
  time, so those values would be built in a temporary instead.
- **An indirect call.** The code and environment are loaded from the
  value, and `CALLENV %code, n` has the environment as its first operand,
  as QBE's `call` takes `env` as a first argument. `ARGAGG`, `PARAMAGG`, and
  `RESULTAGG` don't change. Each call already carries its arguments' IL
  types and aggregates, so the ABI step that [D26](D26-il.md) plans can
  lower a call without knowing which function it calls. Reading the
  environment in a callee is a later instruction, like `CTX`, that isn't
  needed until closures.
- **interp.py.** `value_of` gives a function symbol a fake address (a
  range of its own, above data and below the heap, with one address per
  function). `CALLENV` with a computed callee maps the address back to the
  function, and raises `Trap` for null or for an address that isn't a
  function. The environment is carried but nothing reads it yet.
- **Address-taken functions.** The front end records per symbol when a
  function is used as a value, for the C entry below. Nothing uses the
  flag until the backend.

## Foreign code

Direct calls to and from foreign functions don't change.

- **Foreign functions as values** work now. The value is
  `{cfn, FOREIGN}`, where `FOREIGN` is a small constant that's never a
  valid capture block or receiver, and a call through it is the same as
  through any `def` value, since C preserves the context register and
  ignores the environment register. In interp.py the fake address maps
  back to the `RUNTIME` function, as a direct call's symbol does. The tag
  isn't needed until the conversion to `foreign` below, but setting it from
  the start means no value has to change meaning later. If variadic foreign
  declarations are added, a variadic function can't be a value, since `def`
  types aren't variadic.
- **Function types in foreign declarations** are an error for now
  ("Function types in foreign declarations aren't supported yet."). C
  calling luv needs the C entry below, which only the backend can make,
  and interp.py's foreign functions are Python, so there's nothing to call
  back from.

So `qsort` can't be declared yet. Other uses that would come up: `bsearch`,
`atexit`, thread start functions (`pthread_create`, `CreateThread`), signal
handlers, and callbacks into a host that embeds luv (window, input, and
audio callbacks). None of them matter before the backend runs foreign
code, since interp.py can't call C through a pointer anyway.

### Later

What makes C calling luv harder is the context register ([D26](D26-il.md)).
luv functions use the C convention with one callee-saved register reserved
for the context, so:

- **luv calling C through a value is free.** C preserves the context
  register and ignores the environment register, so `{cfn, ...}` can be
  called as any other `def` value.
- **C calling luv through a value needs a second entry.** C doesn't have
  the context in the register, and expects it preserved, so a luv function
  that C calls has an entry that saves the register, loads the context,
  calls the body, and restores the register.

Every luv function loading the context as its first instruction would
make every normal entry callable from C, and remove the distinction. But
each would also have to save and restore the register, which is the cost
the pinned register was chosen to avoid.

So the plan is two types:

- **`def R(...)`** holds anything luv can call: luv functions, foreign
  functions (`{cfn, FOREIGN}`, above), and closures and bound methods
  later.
- **`foreign R(...)`** is one word, an address that C can call: a foreign
  function, or a luv function's C entry. It's what goes in a C struct of
  callbacks or is passed to `qsort`. luv calls through it as a C call. In
  type position `foreign` isn't used for anything else. At the start of a
  statement it needs the same left-factoring as `def`.
- **A function's name** converts to either, since the compiler knows both
  entries. A luv function with captures can't convert to `foreign`.
- **`foreign` to `def`** gives `{p, FOREIGN}`.
- **`def` to `foreign`** converts with a builtin (something like
  `c_callable(f)`) at first, and maybe implicitly later, as the List to
  Slice conversion might be. It checks the environment: null is a plain
  luv function, giving its C entry, `FOREIGN` gives the code as is, and
  anything else (a closure or a bound method) traps.

`foreign qsort(*u8 base, u64 n, u64 size, foreign i32(*u8, *u8) cmp)` then
takes `cmp_ints` by name directly.

Finding a plain luv function's C entry at run time works if every luv
function that can be a value has its C entry at a fixed offset before the
normal one, so the conversion is `code - N`. The entry is roughly
`push ctx; load ctx; call body; pop ctx; ret`, with the context loaded
straight from thread-local storage by code the backend emits. That revises
D26, which has the context come from a runtime function so that the code
generator never emits TLS. A JIT has to deal with each platform's TLS and
register details anyway, so a call there doesn't make sense.

Saving the register and calling the body moves stack arguments from where
the body expects them, so the fixed-size entry only works for signatures
with every argument in registers. Decided (2026-12-06): `c_callable` is
limited to signatures that are register-only on every ABI, so that code
that compiles on one platform doesn't fail on another. The signature is
known statically, so anything else is a compile error at the conversion,
not a trap. Win64 is the tightest: four slots shared by integer and float
arguments, with a hidden result pointer taking one when the result isn't
1, 2, 4, or 8 bytes. SysV then adds that an aggregate over 16 bytes is
passed in memory, and that 16-byte aggregates take two of its six integer
registers. The simplest rule inside all of them is at most four
parameters, each a scalar or pointer, and a scalar, pointer, or no result.
Comparators, thread start functions, `atexit`, signal handlers, and window
procedures all fit.

Two ways to lift the limit later, without changing any source:

- An entry per signature that copies the stack arguments, found through a
  pointer stored in the word before the function (`*(code - 8)`) rather
  than at a fixed offset. That's custom argument copying per ABI for a rare
  case.
- Saving the register and C's return address on a separate stack in the
  context, and calling the body with its return address in the slot C's
  was in, so nothing moves. Unwinders can't find the return address
  (Win64's unwind codes can't describe it), and a `longjmp` across nested
  callbacks leaves the stack's depth wrong, so an outer entry returns
  through an inner one's address. Rejected.

C APIs with a `void*` for user data (`qsort_r`, `pthread_create`,
`CreateThread`) can call a method on an object with no closure at all:
`c_callable(Worker.run)` and `&worker` as the data. Plain `qsort` has no
such pointer, so a closure can't be converted for it without generating
code at run time, which isn't planned.

## Closures later

Whether closures and bound methods are values at all, without implicit
allocation, is in [D12](D12-nested-functions.md#closures-as-values),
and decides one word or two here. If they are, they're values of the same
`def` type, with a non-null environment, so code that takes a callback
takes all of them:

- **A closure** is `{f, &capture_block}`. D12 passes a nested function's
  block as a hidden first argument today. For the same code to work
  through a value and through a direct call, nested functions would take
  their block in the environment register instead, for direct calls too.
  The lifetime question, a block in the parent's frame outliving it, is
  item 8's, and is the same one `&local` has.
- **A bound method** `box.area` is `{thunk, &box}`, with a small thunk per
  method used this way, which moves the environment into the first
  argument and jumps to the method. That shifts every argument along, which
  is awkward with stack arguments, but bound methods are the uncommon case.

## Possible pieces

1. **Function types.** `def R(...)` in type position, and at the start of
   a statement. Interned function types, `type_str` (`def int(int)`),
   `null`, `==`, and `!=`. Locals, fields, and parameters of function type.
   The error for function types in foreign declarations. Tests:
   declarations in each position, nested types, the statement-start case,
   mismatched signatures. Done 2026-12-06, split for review as:
   - 1a. Interned function types (`type_func`), with no change in behavior.
     Parameter types are collected on a separate stack, since a parameter's
     type can be a function type with parameters of its own.
   - 1b. `def R(...)` in type position, other than at the start of a
     statement, and `type_str`. Checked only, with an error test for a
     mismatched signature.
   - 1c. Layout as a two-word aggregate, so that parameters, fields,
     locals, and returns of function type are emitted.
   - 1d. Function types as type arguments (`List{def int(int)}`), which
     need a spelling in instance symbol names.
   - 1e. `null`, `==`, and `!=`.
   - 1f. Declarations at the start of a statement (1f1 `func_head` split
     out of `funcsig`, 1f2 `def_stat`).
   - 1g. The error for function types in foreign declarations.

   Instance symbols spell function types with `~` for the space,
   `List{def~int(int)}`. All function types share one agg.

   Not in piece 1: a function type that's dependent in a generic struct
   (`def T(T)` as a field of `Box{T}`). Function types aren't marked
   dependent, so substitution would have to handle them first.
2. **Function names as values.** `check_function_called` removed. Values of
   top-level, imported, and capture-free nested functions, as `{f, null}`
   aggregates, and of foreign functions as `{cfn, FOREIGN}`. The errors for
   `&f` and nested functions with captures. The IL `KSYM` operand outside
   calls. Done 2026-12-06, split for review as:
   - 2a. Top-level and imported functions' names as values.
     `check_function_called` no longer applies to them. A name not followed
     by `(` is a temporary `{@f, 0}`, with `il_const_sym()` stored as the
     code. interp.py gives a function symbol a fake address when it's
     stored, which moves that part of piece 3 here, since
     `f = double; print(f == double)` needs it. Tests: assigning, passing,
     returning, and `==` against the same function, a different one, and
     `null`.
   - 2b. Nested functions without captures as values, and "A function with
     captures can't be a value." for one with a `uses` list. That's the
     last use of `check_function_called`, which is removed.
   - 2c. `&f` on a function's name is an error, with one error test.
   - 2c2. Assigning to an imported module's function (`mod.f = g`) is an
     error. A bare `f = g` still declares a local that shadows `f`, as for
     other globals.
   - 2d. Foreign functions as values, `{cfn, FOREIGN}` with `FOREIGN = 1`
     (decided), since a capture block or receiver is never at address 1.
     interp.py maps the fake address back to the `RUNTIME` function.

   The address-taken flag is left for the backend, which is the first thing
   that reads it.
3. **Calls through values.** Emission of postfix calls on function-typed
   expressions as a `CALLENV` of the code and environment, and
   interp.py's fake addresses with a trap for null. Printing the address.
   Done 2026-12-06, split for review as:
   - 3a. `CALLENV` in the IL, `il_call_env()`, and a unittest of its dump.
   - 3b1. "Can't call int." for a callee that isn't a function, which the
     check build accepted before.
   - 3b2. Calls through values in the front end and interp.py, and a trap
     for calling null. The code and environment are loaded before the
     arguments are evaluated. Tests: calls through a local, a parameter, a
     field, a list element, a call's result, and a nested function.
   - 3c. Aggregate arguments and results, and a foreign function, through
     values. Only tests.
   - 3d. Printing a function value, as a pointer is printed. Only `null`
     prints the same every time, since the fake addresses depend on how
     many functions there are.
4. **Constant data.** Relocations to function symbols, so that global
   tables and initializers of function values work. Done 2026-12-06,
   split for review as:
   - 4a. `IlReloc` to a `SymId`, its dump, and interp.py giving a function
     its fake address when its name is first found, since data can refer
     to a function dumped after it.
   - 4b. A function's name is constant data, replacing the temporary.
   - 4c. Only tests: a global, a top-level array, a field default, and a
     named constant of function type.
5. **Methods as values.** `Box.area` as a value of type `def f64(*Box)`.
   Deferred (2026-12-06) until bound methods, and maybe closures, are
   done (roadmap item 8), so that `Box.area` and `box.area` are designed
   together.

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
- Foreign functions are values. No function types in foreign
  declarations until the backend.
- Aliases are never required. `struct Handle = u32` and
  `uses Handler = def(int)` are tentative, and not implemented until
  needed.

2026-12-06:

- Two-word values, `{code, env}`, with the environment in a scratch
  register, since downward closures and likely bound methods are wanted
  ([D12](D12-nested-functions.md#closures-as-values)). Escaping closures
  are deferred.
- `c_callable` is limited to signatures that are register-only on every
  ABI ([Later](#later)).
- `uses` may become `using` if aliases are added.
- `FOREIGN = 1` for foreign function values.
- The address-taken flag, the `foreign R(...)` type, and `c_callable`
  wait until there's a native backend, which is the first thing that can
  use or test them. Function pointers may stop at piece 3 or 5 until then.
