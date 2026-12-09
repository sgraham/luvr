# D21 Generics

Scope: template-style generics only. Structs take type parameters, and
methods use their receiver's (see the 2026-11-13 revision). No constraints, no value parameters (`Array{int, 4}`), no
specialization. Each distinct instantiation is monomorphized once, on first
use. A method body is skipped at the definition, so errors in it are only
reported when it's instantiated. Each instantiation rewinds the lexer to
the method and re-parses it with the type parameters bound, using the same
rewind as [D10](D10-comprehensions.md). Struct bodies are never re-parsed
(see "Implementation" below).

## Implementation (proposed 2026-11-28)

Generics were waiting on methods and arenas. Methods are done. Arenas
aren't, but everything that allocates can go through one prelude function
that leaks for now (see "Allocation before arenas"), so the compiler side
of generics (instantiation, generics from other modules, `[]T`) can be
worked out first, and allocation fixed later in one place.

**Types are instantiated by substitution, not by re-parsing.** A generic
struct's body is parsed once, at its definition, with each type parameter
as a type of its own (`TYPE_PARAM`, with its index 0-25 in the parameter
list, not its letter, so `on List{E}` and `struct List{T}` agree). A
`{...}` list sets `Parser.type_args[letter]` to the `TYPE_PARAM` of each
letter's position, and `type()` returns `type_args[letter]` for a type
parameter. Later, instantiating a method body sets the same table to the
type arguments instead. Field
types that use parameters are recorded as written, e.g. `*T`, `[4]A` or
`List{Pair{K, V}}`. A type made of parameters is *dependent*: a
`TYPE_PARAM`, or a pointer, array or instance whose parts include one.
Dependent types have no layout.

`Pair{int, str}` is then a lookup in a table of instances, keyed by the
generic struct and its argument TypeIds, like `array_types`. A miss creates
a new `TYPE_STRUCT` whose fields are the generic's fields with each type
substituted: `TYPE_PARAM` i becomes argument i, and pointers, arrays and
instances are rebuilt from their substituted parts (which can create more
instances). The layout, agg and image are computed as for a struct
definition. The instance gets a `generic` field pointing at the struct it
came from, and its arguments, so `type_str()` can print `Pair{int, str}`
and receivers can be matched.

Reasons to prefer this to re-parsing the struct body:

- A type is needed wherever it's written, which is usually in the middle of
  a function (`Pair{int, str} p = ...`). Re-parsing the body there would
  see that function's locals through `Name.binding`, and a generic from
  another module would need the module switch, which [D24](D24-modules.md) only allows
  at top level. Substitution reads nothing from the source, so it works
  anywhere, and a generic from another module is no different from a local
  one, because `Parser.types` is shared by every module.
- Instances are interned, so `Pair{int, str}` is the same TypeId
  everywhere, and type checks stay index comparisons.
- The `struct_args` workaround for generic literals arriving as
  `ty_unknown` goes away, as does `GK_TYPE` binding generic structs to
  `TY_UNKNOWN`, and the generic field case in `type_has_layout()`.

Details:

- The instance is added to the table before its fields are substituted, so
  `struct Node{T}: *Node{T} next` finds itself.
- "Can't contain itself" is checked by substitution: a substituted field
  whose type has no layout yet is an instance (or a struct being defined)
  that contains itself by value, and is reported as "'Wrapper' can't
  contain itself.", at the type argument. For example, `struct Wrapper:
  Box{Wrapper} b`, where `Box{T}` holds a `T`, is found while `Wrapper` is
  being defined, when `Box{Wrapper}` is instantiated and its field of type
  `Wrapper` has no layout yet. `Box{T}` holding a `*T` is fine, because a
  pointer has a layout. Nesting different generics, as in
  `List{Pair{int, str}}`, is ordinary instantiation and has no cycle.
  Implemented (2c) with `Parser.incomplete`, a stack of the struct being
  defined and the instances being filled in, rather than by a missing
  layout, because a field whose type is `ty_unknown` (`List{[]int}`) has
  no layout either. Once `ty_unknown` is gone, a concrete field without a
  layout can only be something incomplete, so the stack and the `known`
  flags in `fill_instance_fields()` can be replaced by "a concrete field
  without a layout can't contain itself".
- A generic that contains itself directly (`struct Node{T}: Node{T}
  next`, or `[2]Node{T}`) can also be reported at its definition, like the
  existing check for structs, without waiting for an instance.
- Two generics that contain each other by value (`Tree{T}` holding a
  `Node{T}` that holds a `Tree{T}`) would have infinite size, so they're
  always an error. Currently they can't even be written, because types
  have to be defined before they're used. If forward references are added
  ([D11](D11-forward-refs.md)'s lazy skim), the same substitution check finds them: instantiating
  `Tree{int}` instantiates `Node{int}`, whose field `Tree{int}` is still
  being substituted and has no layout. Through pointers, as in a tree whose
  nodes point back at it, they're fine, because the instance is in the
  table before its fields are substituted.
- Field defaults in generic structs are rejected. Fields are still zeroed,
  as in every struct. A default of type `T`
  would only be useful with specialization, which is ruled out. A default
  of a concrete type in a generic struct (`int hits = 100`) could be allowed
  later, by storing its `ConstValue` and applying it to each instance's
  image.
- `type()` returns the instance for `Name{args}` when no argument is
  dependent, and a dependent instance otherwise.

**Dependent types are lenient, like `ty_unknown`.** There are no
constraints, so a generic body can do anything with a `T` that some type
argument allows (`a < b` in a sort), and it's only checked when it's
instantiated. Everywhere that checks pass for `TY_UNKNOWN` (24 places in
parser.c now) also has to pass for dependent types. The top bit of
`TypeId.u` marks dependent types, so the test is
`t.u == TY_UNKNOWN || (t.u & TY_DEPENDENT)` with no load, and
`type_info()` masks the bit off. The checks move into one helper, e.g.
`type_is_unchecked()`. If the masking turns out to be noisy, a flag in
`TypeInfo` is the alternative.

`TY_UNKNOWN` itself is a placeholder for what isn't typed yet, and is removed
once the whole language is typed (see
[unknown-types-audit](unknown-types-audit.md)).

Superseded (2026-11-28): method bodies are skipped at the definition (see
"Methods of generic structs"), so no expression has a dependent type, and
dependent types only occur in signatures and generic struct fields. They
don't need to be lenient, and `type_is_unchecked()` goes back to comparing
with `TY_UNKNOWN` (step 4g). It's removed with `TY_UNKNOWN`. Dependent
types, `TY_DEPENDENT` and dependent instances are still needed for the
signatures and fields.
Array sizes in signatures and fields are the only expressions that are
parsed in a generic definition. A type parameter in one is an error
("Array sizes can't depend on type parameters."). A parameter with a
dependent type, such as `self`, is an error for not being constant where
it's referenced. `TY_UNKNOWN` and `type_is_unchecked()` were removed
2026-12-08. `TY_INVALID` is only a "no type yet" placeholder that no check
accepts.

**Methods of generic structs.** A method on `on Pair{A, B}` is recorded
under the generic struct, with its signature as dependent types (`A`, and
`self` as a dependent `*Pair{A, B}`), and the offset of its body.

- A call site knows the receiver's instance, so it finds the method under
  `instance->generic`, and gets the parameter and return types by
  substituting the instance's arguments into the signature. The call is
  emitted against the instance's symbol without the body existing yet, as
  the earlier "When instantiation happens" note describes.
- A second table, keyed by method and receiver instance, maps to the
  instance's symbol. A miss creates the symbol and queues the body (the
  method, the receiver instance).
- The queue is drained after each top-level item, by `parse_module()`. Each
  entry switches to the defining module ([D24](D24-modules.md)), sets
  `Parser.type_args[i]` to the instance's arguments, rewinds the lexer to
  the method's signature, and parses the method as usual. `type()` returns
  `type_args[i]` for a `TYPE_PARAM` while instantiating, so the body is
  ordinary concrete code. Instances found while draining are queued too.
- At the definition, both builds skip the body by scanning tokens to its
  `DEDENT`, as the comprehension element is skipped, so that `luv parse`
  and `luv il` report the same errors. Parsing the body there would emit
  code for types without layouts in the emitting build. Errors in the
  signature, such as an undefined type parameter, are still reported at
  the definition. Errors in a body, including syntax errors and undefined
  names, are only found when it's instantiated, and a method that's never
  used isn't checked, as in C++ templates.
- Because the body isn't parsed at the definition, its re-parse sees every
  global of the defining module that's defined by the end of the top-level
  item that first uses it, including ones defined after the method. So
  whether a body that uses a later global is accepted depends on where the
  method is first used. Globals of an imported module are all defined by
  the time anything uses them. Functions, structs, methods and typed
  globals defined later are a subset of what [D11](D11-forward-refs.md)'s
  skim would find for the whole module, so a body that uses them and is
  accepted now stays accepted if the skim is added, which is accepted for
  now (2026-11-28). Untyped globals and constants (`x = 1`, `MAX = 3`)
  aren't found by the skim, so global variables and constants defined
  after the method are hidden while instantiating it (step 4i). It sees
  them as the in-order parse would have: a use is "Undefined reference",
  and `global x` is "Undefined global". Typed
  globals are hidden too, which is stricter than the skim but simpler.
- An error in an instantiated body is at the right line, in the defining
  module, but the same body is parsed once per instance, so the error
  doesn't say which instance or which use of it caused it. Most errors
  name the concrete types ("Can't assign str to int."), which usually
  makes the instance clear, so nothing is added at first. If it's
  confusing in practice, errors can add the bindings while instantiating
  (`(A = int, B = str)`), or the use that caused the instantiation.
- Symbols print with their arguments, e.g. `@mod.Pair{int,str}.swap`,
  without spaces so that interp.py can read them as one token, and with
  struct names in the arguments qualified by their module (step 5a). This
  is how symbols are named everywhere, with backends that can't take them
  escaping on output ([D40](D40-mangling.md)).

**Generics from other modules.** With substitution for types and the
module switch for method bodies, nothing extra is needed while there's one
front end for the whole program: the instance tables are shared, so each
instantiation is made once no matter how many modules use it. When there
are separate units ([D36](D36-compilation-units.md)), which unit owns each instantiation is still
open. Substitution means an instance's layout depends only on the generic
and its arguments, as D36 needs for identical copies.

**Allocation before arenas.** Everything that allocates (`new(...)`,
list storage and growth, list literals) goes through allocation builtins
(`_alloc_uninit(T, n)`, `_alloc_zeroed`, `_alloc_resize`) that call the runtime, which
never frees for now. When arenas exist, what the compiler emits for them
changes, and the code that calls them stays the same. Leaking is fine for
tests and small programs. These were a prelude `_alloc` that called
`malloc` until 2026-11-30. [D23](D23-arrays-lists.md)'s "Implementation"
has why they're builtins.

**Performance.** The worry is that generics make compilation slow, either
for code that doesn't use them or in proportion to how much they're used,
as C++ templates do. If that can't be fixed, the fallback is a few fixed
builtin collections that the compiler implements directly.

Where the costs are:

- Every check that passes for unchecked types gets a second test for the
  dependent bit. These are on the hot path for all code. Piece 1a is
  meant to have identical output, so it should be benchmarked on its own,
  as should `type_info()` masking the bit.
- A type with arguments is a hash lookup per use. Substitution happens once
  per distinct instance, which is small next to the uses.
- Method bodies are re-parsed once per distinct instance (method, receiver
  instance), not per use. So the cost grows with the number of distinct
  element types and the size of the generic code, and the prelude's `List`
  methods cost the same whether a program has one list or thousands. The
  risky shape is many distinct instances of large generic code, which is
  what makes C++ slow. Not having free generic functions and inference
  removes most of the ways C++ multiplies instances.
- Generic definitions and instances are their own `TypeKind`s
  (`TYPE_GENERIC`, `TYPE_INSTANCE`), so their extra fields share space
  with an ordinary struct's, and `TypeInfo` stays 32 bytes.
  `type_is_struct()` accepts `TYPE_STRUCT` and `TYPE_INSTANCE`, which are
  adjacent, with one range compare. A 40-byte `TypeInfo` with separate
  fields was also measured, with no difference in cycles.
- Typing `[]T` will make code that's unchecked now (lists are `ty_unknown`)
  go through real checks, which costs something, but that's the cost of
  checking lists at all, not of generics.

What betterbench covers: it has lists, dicts and comprehensions (`[]int
xs = [...]`), which are `ty_unknown` today, and no generic structs or
methods. So it measures the cost of the lenient checks for code that
doesn't use generics, which is the most important number, but nothing
about instantiation. To measure that:

- `gen_betterbench.py` adds generic structs with a few parameters and
  their instances in locals, parameters, fields and literals, at the rate
  realistic code might use them. Later, generic methods called through
  instances, and lists becoming `List{T}` instances once `[]T` is typed.
- A separate stress input with many distinct instances (e.g. 1000
  `Box{X}` for 1000 structs, then methods on them) to find the cost per
  instance, and check it's linear.
- The goal for code that doesn't use generics is no change beyond noise in
  instructions on both inputs. Per-piece checks follow the usual process
  on the desktop, with callgrind for anything unclear.

**Steps.** The first goal is generic struct types with fields, and
nothing about methods. Methods of generic structs keep reporting "Methods
of generic and builtin types aren't supported yet." when emitted, and
their bodies are parsed as now, with type parameters as dependent types
instead of `ty_unknown`. Each piece is one review, and the letters are
the order inside it.

1. Dependent types, with no visible change.
   - a. `type_is_unchecked()` replaces the `TY_UNKNOWN` comparisons in
     checks. A pure refactor, with identical output.
   - b. `TY_DEPENDENT`, the 26 `TYPE_PARAM` types, and
     `Parser.type_args[letter]`, set by struct lists and receiver lists.
     `type()` returns the `TYPE_PARAM` for a type parameter instead of
     `ty_unknown`.
   - c. Pointers and arrays of dependent types are created (and are
     dependent) instead of collapsing to `ty_unknown`. `type_has_layout()`
     is false for them, so a generic struct still has no layout.
2. Instances in the checking build.
   - a. A generic struct is declared with its own TypeId and its number of
     parameters, not `TY_UNKNOWN`. Errors, one test each: a generic struct
     without type arguments, type arguments on a struct that isn't
     generic, and the wrong number of type arguments. Field defaults in a
     generic struct are rejected here too.
   - b. The instance table, creation and substitution, and `type_str()`
     printing `Pair{int, str}`. Instances with dependent arguments are
     interned too, but have no fields substituted and no layout. `type()`,
     `qualified_type_rest()` and the expression forms in `postfix()`
     (`Pair{int, str}(...)`, `sizeof(Pair{int, int})`) return the instance.
     Field reads, writes and literals are now type checked, so a test that
     assigns a `str` to `Pair{int, str}.first` gets its error.
   - c. "Can't contain itself", at the definition and through a type
     argument, a test for each.
   - d. Remove the workarounds: `struct_args`'s `has_fields`, and the
     generic field case in `type_has_layout()`'s comment.
   - e. `mod.Pair{int, str}` from another module, which should need only a
     test.
3. Instances in the emitting build (`luv il`).
   - a. Locals, literals, field reads and writes, and passing and returning
     instances by value. These probably need nothing new beyond the agg
     each instance gets, since an instance is an ordinary `TYPE_STRUCT`.
     Test: `generic_pair.luv`, with `Pair{int, str}`.
   - b. Nested instances (`Pair{int, Pair{u8, str}}`), `[4]T` and `*T`
     fields (pointing at a local, since there was no `_alloc` yet), and
     `sizeof`/`alignof`/`offsetof` of instances.
   - c. An instance of a generic from another module, run with luv il.
   - d. Images for instances whose fields are structs with defaults (or
     arrays of them), as for struct definitions. The image is built after
     the end of `p->image` (`image_begin()`/`image_end()`), because an
     instance can be made while a struct body is building its own. Test:
     `generics_instance_image.luv`.

After that, roughly in order:

4. Methods of generic structs in the checking build. Each letter is one
   review.
   - a. Skipping bodies. Methods with type parameters, on generic receivers
     and on the builtin receivers `[]T` and `{K}V`, have their bodies
     skipped in both builds by `skip_suite()`, which scans tokens to the
     `DEDENT` that closes the body, or to the `NEWLINE` of a one-line suite.
     Nothing is recorded yet. `generics_param_lenient.luv` and
     `generics_param_lenient_ptr.luv` no longer check anything and are
     removed, as is `errors/generics_dependent_type_str.luv`, whose error
     is in a body and would print concrete types once instantiated.
   - b. Recording. `receiver()` returns the generic struct instead of
     `ty_unknown`, and `self` is a pointer to the dependent instance made
     from the receiver's list (`*Pair{A, B}`). `declare_method()` records
     the method under the generic, with its dependent signature. The
     signature checks (duplicate methods, a field with the same name,
     `__iter__`/`__next__` signatures) are the same as for other structs. Generic methods get `FUNC_NO_SYM`, so a
     call to one in the emitting build reports the existing "This method
     call isn't supported yet." The `SH_PARAM` case for an untyped `self`
     in postfix's field access is removed. Builtin receivers keep returning
     `ty_unknown` until `List{T}`. Tests: a duplicate method on a generic,
     and a method with the same name as one of its fields.
   - c. One lookup, as a refactor with identical output: `method_materialize()`
     returns the `Method` to call, and postfix `.`, `static_call()` and
     `for`'s `__iter__`/`__next__` lookup all use it.
   - d. Finding methods of instances. For an instance, `method_materialize()`
     finds the method under `Inst.generic`. This removes postfix's "method
     calls on instances aren't checked" condition and `static_call()`'s
     `!type_is_instance` exclusion. Unknown methods, calling a static
     method on a value (or the reverse), and the number of arguments are
     now checked. The parameter and result types are still the generic's
     dependent ones, so they pass as unchecked types do. Tests: an unknown
     method on an instance, a static method called on a value, and too
     many arguments.
   - e. Substitution. `substitute_func_type()` creates a new function type
     (function types aren't marked dependent, so it's separate from
     `substitute_types()`), and `method_materialize()` substitutes the
     instance's arguments into the signature at every call. The call sites
     are given a copy of the `Method` with the instance as its receiver and
     the concrete type, so `method_call()` and `static_call()` don't
     change. Tests: an argument of the wrong type, a result assigned to the
     wrong type, and `for` over a generic iterator.
   - f. A table keyed by (method index, instance), which holds e's
     substituted type so it's made once per instance instead of once per
     call. Identical output. It's where g's queue entries and step 5's
     symbols are kept. `method_materialize()`'s comment gets the second reason
     it returns a copy: a pointer into this table could dangle if the table
     grows while `ForIter` holds it across a loop body.
   - g. Dependent types are no longer lenient. After a, no expression can
     have a dependent type, because they only occur in signatures and in
     generic struct fields. `type_is_unchecked()` goes back to comparing
     with `TY_UNKNOWN`, with a debug `ASSERT` that it's never given a
     dependent type. Benchmark it, since it's on the hot path.
   - h. Instantiating bodies, in four reviews:
     - h1. `toplevel_stat()`'s `on` case moves into `method_def()`, which
       instantiation re-enters. Identical output.
     - h2. Within one module. A method records a `LexPos` mark at its `on`
       and whether it has a body. `method_instances` is also the queue: an
       entry is added once, on a miss, and `Parser.num_instantiated` is a
       cursor that `parse_module()` advances after each `toplevel_stat()`,
       skipping methods without bodies. `instantiate_method()` saves
       `ls.pos`, sets `p->instantiating` and `p->inst_args`, rewinds to
       the mark, calls `method_def()`, and rewinds back. While
       instantiating, `type_param()` binds each letter to its argument, so
       `receiver()`'s `self_struct` is the instance and the body is concrete
       code. `funcsig()` doesn't declare the method again, and `funcdef()`
       parses the body instead of skipping it. Calls in the body add
       entries, which the same loop drains, and a recursive call finds its
       own. The emitting build doesn't reach instantiation yet, because a
       call on an instance is still an error (`FUNC_NO_SYM`) before the
       queue is drained. Tests: an error in a body (one instance that's fine
       and one that isn't), and "Missing return" with a concrete instance
       in the message. `generics.luv` calls methods of `mod.luv`'s generics,
       so it fails until h3.
     - h3. The module switch. `Method` records its module, and
       `instantiate_method()` saves and restores `p->mod` and `ls.src` as
       `parse_import()` does. That's a few dozen bytes copied per (method,
       instance), and no tables are rebuilt, because globals are found
       through `p->mod->globals` and there are no locals at top level.
       Test: an error in an imported generic's method body, reported in
       the defining module's file.
     - h4. Mostly tests: a method that calls another method on `self`, a
       recursive method, a nested function in a generic method that uses
       `T`, and an instance made only inside an instantiated body whose
       methods are then instantiated too.
   - i. Hiding later globals. `Parser.global_vars` and
     `Parser.global_consts` are shared by every module and only appended
     to, so their indices are in definition order. The method records
     `global_vars.num` and `global_consts.num` at its definition. While
     instantiating, a `GK_VAR` or `GK_CONST` at or past those marks is
     treated as `GK_NONE`, in `global_info()` and in the `global`
     statement's lookup. A module's imports and the prelude are parsed
     before its first top-level item, so their indices are always below
     the marks. Outside instantiation the cost is one predictable branch
     per global lookup, which is benchmarked with the piece. The hiding is
     done before `global_info()` falls back to the prelude, so a hidden
     name resolves to the prelude's global, as it did at the definition.
     Tests: a use of a later constant, a use of a later global, and
     `global x` for a later global are errors.
5. Emitting instantiated methods.
   - a. Symbols. An entry gets its `SymId` when it's added to f's table,
     because the call is emitted before the body. `Sym.receiver` is a
     `NameId`, so the instance is interned as a name for the dump and `Sym`
     doesn't change. The name comes from its own function rather than
     `type_str()`, which keeps its spaces for errors. It has no spaces, and
     the struct names in its arguments are qualified by their module (other
     than the root's), because two modules can each define a `Box`:
     `@Pair{int,mod.Box}.swap`, where the symbol's module prefix is the
     generic's module. The dump separates operands with spaces rather than
     `,`, so commas in symbols don't matter. These are the real symbol names, not only
     interp.py's ([D40](D40-mangling.md)). Backends that can't take them
     (MASM, C source) escape them on output.
   - b. `emit_func_begin()` takes the symbol and type from the entry being
     instantiated instead of `method_find()`, and "Methods of generic and
     builtin types aren't supported yet." is only for builtin receivers.
     Instantiated functions are printed in the order the queue is drained,
     after the top-level item that first used them. These are the first
     calls to functions that come later in the IL. interp.py reads every
     function before running, and QBE, LLVM and object files allow it. A
     backend that writes machine code directly needs fixups for forward
     calls, as D11's mutual recursion would too. Tests (luv il):
     `Pair{A, B}` methods used with two instances, a static `new`
     returning an instance by value (`RESULTAGG`), a method calling another
     method and a recursive one, and `generics_self_field_assign.luv`.
6. Methods from another module. The module switch is in 4h3, so this is
   tests: a body that calls a private helper of its module and uses a
   global whose name the importer also defines, an instance whose argument
   is the importer's struct (`mod.Box{Thing}`), and an instance used by two
   modules that is emitted once.
   After step 6, pause for a refactor: the find-or-insert loops over a
   `HashTable` keyed by two values (`array_types`, `instances`,
   `method_index`, `method_instances`, and IL constants in il.c) are
   nearly the same, and could share a helper or a macro.
7. The allocation builtins, and the runtime's allocator in interp.py
   ([D23](D23-arrays-lists.md) step 1).
8. `List{T}` in the prelude (`{_data, _len, _cap}`), with `append` and
   growth as luv code. Then literals, `len()`, indexing and `for x in xs`,
   which the compiler knows about. Lists are values, and there's no `[]T`
   shorthand (2026-12-01). The steps are in [D23](D23-arrays-lists.md)'s
   implementation section.
9. Comprehensions that produce lists, and the `compr_*` tests. In pieces in
   [D23](D23-arrays-lists.md) step 6.

Open:

- Whether an instance can be named before the generic struct's definition
  in the same module. Structs are only defined at top level, and a type is
  declared by its definition, so currently no type can be used before it's
  defined. Generics don't change that.

**When instantiation happens (2026-11-12, not implemented).** Re-parsing a
body where it's first used, in the middle of another function, would see
that function's locals through `Name.binding`, and its `func_depth`,
`type_params` and return type state. Saving and restoring all of that
means a full parser snapshot, and any field later added to `Parser` could
break it. Instead, instantiations are queued (the body's offset and the
type arguments) and done after the current top-level item ends. The parser
state is then nearly empty (no locals, `func_depth` 0, `type_params` 0), so
an instantiation needs a lexer checkpoint, the type parameters bound to the
arguments, and a flag so the function isn't declared a second time. The
call site already knows the return type from the signature, so the call
can be emitted before the body. Instantiations found while instantiating
are added to the queue. A `static_assert` on `sizeof(Parser)` next to this
code would force a decision about each new parser field. The parser doesn't
need any of this until there's type checking or codegen.

Open: this isn't enough for a generic defined in another module. The
imported module is finished before the importer starts, so its globals
are no longer bound (`Name.global` is per file and cleared in
`parse_end()`). Re-parsing its body in the importer would resolve names
against the importer's globals: a private helper of the defining module
would be undefined, and a name both modules define would bind to the wrong
one. The body needs the defining module's global scope. Either the
definition parse records what each non-local name resolved to and the
instantiation uses that, or globals become per-module tables that can be
switched to, which ties in with replacing `Name.global` with real global
records. Within one module, deferring is enough: globals can't be
redefined, and a name defined after the generic but before the
instantiation was already reported as undefined by the definition parse.

Resolved by [D24](D24-modules.md) (2026-11-13): an instantiation is parsed by the same Parser,
re-pointed at the defining module, so it sees that module's globals.

**Decided (2026-11-08, provisional): `{}`.** The user expects to revisit it
after writing code that uses generics.

```
struct Pair{A, B}:
    A first
    B second

List{List{int}} xs = ...
p = Pair{int, str}(.first=1, .second="x")
on Pair{A, B} def A first(self): ...
```

Generic functions (`def T max{T}(...)`, `max{u64}(a, b)`, `f = max{int}`)
were in the original decision, and were removed on 2026-11-13.

Why it's LL(1): a `{` can't otherwise follow a name, a field or a type,
because dict literals only appear at the start of an expression, and `{` can't
start a type. So `{` after `TYPENAME`, `name.TypeName`, a NAME or an
lvalue always opens type arguments. That holds in type position (`type()`)
and in expression position (`postfix()`, where `SH_TYPE`, `SH_NAME` and
`SH_LVALUE` can be followed by type arguments). Explicit call-site type
arguments are decided in `postfix()`, so there's no precedence problem. `{`
already counts as a bracket in the lexer, so long argument lists can wrap
across lines. `}}` is two tokens, so nesting needs no special case. Type
arguments are types only, never expressions.

**Revised (2026-11-12): type parameters are single capital letters.** A
type parameter is exactly one capital letter, `[A-Z]`, and a single capital
letter is always a type parameter. Struct names need at least two letters
(`Elem`, not `T`). The syntax above is unchanged.

- Every type parameter is still declared in a `{...}` list: on the struct
  (`struct Map{K, V}:`), on the function (`def T max{T}`), or on a method's
  receiver (`on List{T} def ...`). The list gives the order of explicit
  type arguments (`Map{str, int}`, `max{u64}(...)`). A single capital that
  isn't declared by an enclosing list is an error ("Undefined type parameter
  'U'."), including in a body. A nested function sees its enclosing
  function's parameters.
- Binding is single-pass. Struct fields and function parameters and bodies
  all come after the list that declares their type parameters. Only a
  function's return type comes first. Because a type parameter is known from
  its spelling, the return type doesn't need resolving where it's parsed.
  The parser records each one used in a 26-bit mask (bit `c - 'A'`), and
  checks the mask against the declared parameters once the list (and the
  receiver, for a method) has been parsed.
- Type parameters and real types can't be confused, so "Undefined type"
  never needs to know about generics. Generic code is also easy to spot
  when reading. The cost is losing descriptive parameter names (`Elem`,
  `Key`), which would be checked as real types instead.
- The lexer classifies a name once per distinct identifier ([D4](D04-types-vs-values.md)), so telling
  `T` from `Tree` costs nothing at each use.
- Single capitals are currently `TK_TYPENAME`, not constants, so no constant
  spellings are lost. No test here or in luv60 has a single-letter struct.

**Revised (2026-11-13): no free generic functions.** A method is a free
function with nicer syntax and a namespace, nothing more: `xyz.f(5)` is
`Xyz.f(&xyz, 5)`, and `Xyz{int}.f` is a nicer spelling of a mangled
`Xyz$int$_f`. So a method on a generic struct already is a generic
function, and instantiating its body is the same work as instantiating a
free generic function. What this revision restricts is where type
arguments come from.

- Type parameters are only declared by a struct's list
  (`struct Pair{A, B}`) or a method's receiver (`on List{T}`). Functions
  and methods have no list of their own. A method's type parameters are
  exactly its receiver's: `on List{T} def append{T}(...)` would be a
  redundant second list, and `on List{T} def map{U}(...)` adds a parameter
  the receiver can't supply, which makes it a free generic function again.
- So type arguments are never inferred from function arguments. In
  `xs.append(1)`, `T` is read off the declared type of `xs` (`List{int}`,
  or `*List{int}` for `[]int`), which is a one-sided structural match. In
  `List{int}.make(5)` they're written on the type. This removes inference
  across arguments, literals taking their type from the other arguments
  (`max(x, 1)`), and the error for mismatched concrete types.
- Type arguments only follow a type: `{` after a name or a value in
  `postfix()` is an error, so `max{u64}(...)` and `f = max{int}` are gone.
- A method's return type comes after its receiver, so type parameters are
  always declared before they're used, and the 26-bit return type mask
  described above isn't needed.
- Instantiation is unchanged: method bodies are still re-parsed per
  instantiation, queued to the end of the current top-level item, and the
  cross-module problem is still open. It matters early, because the most
  used generic methods are in the prelude (`[]T` is `*List{T}`).
- Lost: functions with no natural receiver. `max`/`min` can be builtins,
  or methods on the builtin types in the prelude (`a.min(b)`, [D22a](D22-methods.md)).
  `sort(xs)` becomes `xs.sort()`, `make{T}(n)` becomes `List{T}.make(n)`,
  and comprehensions cover most of `map`/`filter`. `swap{T}(*T, *T)` and
  helpers that span two generic types (`zip` over `List{A}` and `List{B}`)
  have no good form, and need concrete versions.
- Adding free generic functions back later doesn't break any code. The
  next step would be free generic functions that always take explicit type
  arguments (`swap{int}(&a, &b)`), which still needs no inference, but
  brings back `{` after a name in `postfix()`. Inference would come after
  that, if it's needed.

Rules in the prototype (the parts about function lists, the return type
mask and call-site inference are superseded by the 2026-11-13 revision):

- Type parameters (`struct Pair{A, B}`, `def T max{T}`) must be single
  capital letters (see the revision above). Builtins, longer type names and
  `mod.Type` are rejected.
- Generic function parameters come after the function name, matching
  structs. The return type can use `T` before `{T}` declares it, and is
  checked after the list with the mask described above.
- `foreign` functions can't be generic.
- Type arguments can't be given twice (`List{int}{str}`), and can't follow
  a call or other value (`f(){int}`).
- No trailing comma ([D19a](D19-formatter-syntax.md)) and no empty `{}`.
- Default at call sites: type arguments are inferred from the arguments.
  Literals take their type from the other arguments (`max(x, 1)`).
  Different concrete types (`u32` and `u64`) are an error, fixed by `cast`,
  a literal suffix, or explicit `max{u64}(...)`.
- Open semantic questions: what `on Pair{A, B}` binds, whether `on
  Pair{int, int}` (specialization) is allowed, and whether a type argument
  can be inferred from the expected type (`List{int} xs = make()`), which a
  single pass does know first.
- Open (2026-11-12, mostly moot since 2026-11-13, when functions lost
  their own lists): an error for unused type parameters. In a function's
  own list (`def f{T}()` with no `T` in the return type, parameters or
  body), every instantiation is the same code and `T` can't be inferred, so
  it's probably a leftover. It would be checked at `func_close()` with a
  mask of the parameters used, next to the declared mask. A use in a nested
  function counts for the enclosing one, and a use only in the return type
  (`def List{T} make{T}(int n)`) counts. A method's receiver list is exempt,
  because it mirrors the struct's and most methods don't need every
  parameter. A struct's list is exempt too, because an unused parameter
  makes a tag type: `struct Id{T}: int value` gives `Id{User}` and
  `Id{Order}` as distinct types with the same layout.
- Not covered by tests yet (2026-11-12), since type parameters became their
  own token (`TK_TYPEPARAM`): `mod.T` is rejected ("Expected type name after
  module name, found type parameter 'T'."). `T{int}` as a type is an error,
  but `T{int}(...)` in an expression is still accepted by postfix.
  `on List{Elem}` reports "Methods can't be defined for specific type
  arguments."

Known wart: braces now mean both generics and dicts. `{K}V` inside type
arguments reads badly: `List{{str}int}`. The user's inclination is to later
replace both `[]T` and `{K}V` with more verbose generic synonyms (e.g.
`Slice{T}`, `Dict{K, V}`), which would remove the overlap. Superseded
(2026-11-12): `[]T` and `{K}V` are kept as synonyms for `*List{T}` and
`*Dict{K, V}`, pointers to ordinary prelude structs, so user code rarely
needs to nest them inside `{}`. See [D23](D23-arrays-lists.md).
Superseded again (2026-12-01): D23 dropped `[]T` and `{K}V`, so the overlap
is gone. See "Revisited: `[]` for type arguments" below.

Options explored:

- **`<>`** (`List<int>`, `struct Pair<A, B>`, `def T max<T>`). Usually
  rejected because `<` is ambiguous with less-than, but [D4](D04-types-vs-values.md) fixes most of
  it. In type position there's no ambiguity. In expression position, `<`
  after `SH_TYPE` is currently always an error (types can't be compared), so
  it can open type arguments. `Color.RED < x` and `MAX < x` stay
  comparisons because their shape isn't `SH_TYPE`. The `,` ambiguity in
  `g(a < b, c > (d))` doesn't arise either, because the type-argument list
  is already open before the `,`. Costs:
  - `List<List<int>>` lexes `>>` as SHR. Fixable in the parser: where a
    `>` is expected and the token is SHR, rewrite it in place to GT with
    offset+1 instead of calling `lex_next()`. `>=` and `>>=` can't validly
    follow a type-argument list.
  - `<` isn't a lexer bracket, so newlines inside `<...>` are layout tokens
    and long argument lists can't wrap.
  - **Explicit call-site type arguments don't work.** In `max<int>(a, b)`,
    `max` is a NAME, so `<` can't be decided from one token. Deciding after
    parsing the operand (as `sizeof_operand` does) works for acceptance, but
    the `<` is reached inside the high-priority operand: in `a + f < b`, `b`
    would be parsed and emitted before the `+`, which breaks single-pass
    emit. Knowing which names are generic functions (C++) needs symbol
    information from imports, which breaks [section 9](formatter.md)'s one-file formatter.
    So `<>` means inference only, with non-inferable cases as static methods
    (`List<int>.new()`), or Rust-like `max.<int>(a, b)` (LL(1) since `.` `<`
    is otherwise unused, but ugly).
- **`[]`** (`List[int]`, `max[int](a, b)`), the earlier [D18](D18-future-syntax.md) plan. LL(1)
  everywhere: after `SH_TYPE`, `[` is currently an error, and for function
  calls the decision is made inside the brackets with the `sizeof_operand`
  first-token rule, with no precedence issue. Rejected for looks:
  `List[[]int]`, `Map[str, [4]u8]`.
- **`'`** (`List'int`, `Pair'(int, str)`, `max'u64(a, b)`) and **`!`**
  (`List!int`, `Pair!(A, B)`, as in D). Both characters are otherwise
  unused (strings are `"` only, and a lone `!` is an error). LL(1). Short for
  one argument, but several arguments need a grouping form, and then struct
  literals read badly (`Pair'(int, str)(1, "x")`). `'` also confuses most
  editors' highlighting until luv has its own syntax definition.
- Placement of function type parameters: `def T max{T}(...)` (chosen,
  matches structs) vs. `def{T} T max(...)`, which declares `T` before the
  return type uses it. Structs could likewise be `struct{A, B} Pair:`.
  Both are LL(1) (`def {` and `struct {` are otherwise errors).
- Inference only (no explicit call-site syntax at all) was considered
  acceptable and doesn't block adding explicit syntax later. `{}` makes the
  question moot since explicit arguments come for free.
- **Implicit `$T` parameters** (2026-11-12): `def $T max($T a, $T b)`, with
  the sigil marking a type parameter and the first use declaring it, and no
  `{T}` list on functions. Single-pass and LL(1) (`$T` is one token). It was
  rejected because explicit type arguments would then need an order taken
  from first appearance, which silently changes if parameters are reordered,
  and because structs would still need a list. It's also noisier. `'T` was
  considered for the same idea and is worse, because an unpaired `'`
  confuses editors and other tooling.
- **Alphabetical order for explicit type arguments** (2026-11-12): with
  single-letter parameters, `Pair{int, str}` could bind `A`, `B` in
  alphabetical order, so no lists are needed at all. Rejected as too subtle.
  `{K, V}` only works by accident of the alphabet, and something like
  `{V, K}` couldn't be written.

## Revisited: `[]` for type arguments (2026-12-01)

[D23](D23-arrays-lists.md) dropped the `[]T` and `{K}V` shorthands (E1,
2026-12-01). Lists and dicts are now written `List{T}` and `Dict{K, V}`.
That removes most of the reasons `[]` lost to `{}`:

- The "rejected for looks" example `List[[]int]` can't be written any
  more. `Dict[str, [4]u8]` is still possible, but only when an array is a
  type argument.
- The wart of braces meaning both generics and dicts (`List{{str}int}`) is
  gone with either syntax.
- Explicit call-site arguments were never a problem for `[]`, only for
  `<>`. If free generic functions come back, `max[int](a, b)` is decided
  inside the brackets by the first token, using the same type-or-value rule
  as `sizeof`. It's a type name, so it's a type argument, not an index.

With `[]`, the examples would be:

```
struct Pair[A, B]:
    A first
    B second

on List[T] def append(self, T x):
    ...

List[List[int]] grid
Dict[str, List[int]] index
Dict[str, [4]u8] colors
[4]List[int] buckets
p = Pair[int, str](1, "x")
```

It's still LL(1). After `SH_TYPE`, `[` is otherwise an error, and indexing
only follows values. Newlines inside `[...]` are ignored, the same as
inside `{...}`. `{` would then only mean dict and set literals, and never
appear in types. In types, `[` would mean both an array size (`[4]int`) and
type arguments (`List[int]`), so `List[[4]int]` is possible.

It matches Python's annotations (`list[int]`, `dict[str, list[int]]`),
Python 3.12's `class Pair[A, B]`, and Mojo's `List[Int]`.

The change itself is mechanical but broad. It touches the ~19 places the
parser expects `TK_LBRACE` for type arguments, the error messages that
mention `{`, ~72 tests (~280 lines), the prelude, `doc/`, and the examples in
this note and [D18](D18-future-syntax.md). A script can do most of it, but it
has to skip dict literals and `\(...)` interpolation.

Not done for now (user, 2026-12-01). `{}` stays, and the decision is to
write more code with it first and see how it goes. Familiarity with
`list[int]` isn't much of a draw (Python 2 and `std::vector<>` are the
background), and generic functions might come back. If it's revisited, it's
cheapest to do before lists, comprehensions and dicts spread `List{...}`
through more tests and docs.
