# Unknown types and "isn't supported yet" (audit, 2026-12-08)

The goal is a parser with no `TY_UNKNOWN`: every expression has a real type
or is an error, and nothing is accepted by the checker only to fail later
with "This expression isn't supported yet." This is done before splitting
`parser.c` (implementation-steps item 8), so that the split doesn't have to
carry the leniency through its APIs.

## Method

A scratch copy of `parser.c` logged whenever one of these ran:

- an `error_at` with "supported yet",
- `emit_unsupported` or `exp_mark_unsupported`,
- `return ty_unknown;` or `e->type = ty_unknown;`,
- `type_is_unchecked` returning true.

There are 74 such sites. Every test in test/ was run with `luv parse` and
`luv il`, then small probe programs, and then the 5112 inputs of the nightly
fuzz corpus. 55 sites were reached by at least one of them. Sites are named
by function, since line numbers drift.

## A. Sources of unknown types

Everything that reached an unknown type came from one of these.

1. **`codept`.** `builtin_type` returns unknown for it. Every "no layout"
   guard that was reached, was reached through it: `il_type_of` ("an
   unknown type isn't supported yet."), a global ("This global isn't
   supported yet."), `new(codept)`, a struct field, `*codept` through
   `type_pointer_to`, and `sizeof(codept)`. Tests: `sizeof_basic` (il
   todo), `str_iterate` and `str_in_str` (disabled).
2. **`max()` and `min()`.** The callee is unknown, so the call result is
   too, and then `assignable`, `type_for_arith`, and emission all see it.
   Test: `generics.luv` (il todo).
3. **`typeof(x)`.** A parsed stub that returned unknown. Removed from the
   language (2026-12-08), keyword included. It may come back with
   `__debug__` and related features. Done.
4. **Methods on builtin types other than str** (`on int def ...`). The
   receiver is unknown, and emitting it errors with "Methods of builtin
   types aren't supported yet." Neither the prelude nor any test defines
   one, since `hash()` dispatches integers in the compiler. `on <builtin
   type>` is now an error for everything except str ("Methods can't be
   defined on int."), which removes the unknown receiver. Done.
5. **Builtin function names that aren't called.** `x = range`, `print len`,
   and `range > 3` all give an unknown type, since the builtins are only
   recognized when followed by `(`. This was the largest source in the
   corpus, mostly from mangled `range(...)`. It's now an error, "'range'
   must be called.", until function values of builtins are wanted. Done.
6. **An undefined name followed by `=`, anywhere.** `primary` gives an
   undefined name an unknown type when `=` follows, so that an assignment
   statement can declare it. It doesn't check that the name starts a
   statement, so `print a = 10`, `n = m = 3`, `*p = x` (with p undefined),
   `not a = 1`, and `for i = x` all carry the unknown type on until
   emission fails. Now only a statement's first name can be declared this
   way, and anywhere else it's "Undefined reference". Done.

## B. Gaps in valid code (the checker accepts, emission fails)

7. **`1 << n` with n not constant.** An untyped constant shifted by a
   runtime count failed with "an integer constant isn't supported yet.". The
   constant now gets the type a declaration would give it, so `1 << n` is
   an `int` (D27). Done.
8. **`==` on arrays.** `[2]int a == b` reached `emit_compare`'s fallback
   and then "This expression isn't supported yet.", and so did `a < b`.
   Arrays now go through `eq_call` as structs do, so `==` is "[2]int has no
   __eq__.", as for `List`, until there's a reason for element-wise
   comparison. Ordering is "Can't order [2]int.". Done.
9. **`null == null`.** Same path as 8. A named constant can be null
   (`NOTHING = null`), so `NOTHING == null` isn't necessarily a mistake.
   It's folded to `true`, as other comparisons of constants are. Done.
10. **`sizeof` and `alignof` of a constant.** `sizeof(32)` and
    `alignof(32)` were accepted, and then failed to emit. A constant now has
    the size of the type a declaration would give it, as in 7. Done.
11. **`"\(null)"`.** "Converting null to a str isn't supported yet." It
    now prints `null`, as a null pointer does. Done.
12. **`print "a\(x)" + "b"`.** `print` built an interpolated string
    directly into its output, and anything after the string was "This
    expression isn't supported yet." The special case is removed, so print
    always parses a normal expression. An interpolated string is built in a
    nested scratch scope and copied into print's, which is still freed at
    the end of the statement. Done.
13. **Dict comprehensions.** "Dict comprehensions aren't supported yet." is
    a planned feature (D45 Later), but the error is only reached when the
    key doesn't use a loop variable. `{x: x for x in xs}` fails first with
    "Undefined reference to 'x'.", because the key is parsed before the
    `for` is seen. Proposed: skim for `for` as `list_literal` does, so the
    intended error is reported.
14. **Foreign methods** (`on str foreign str f(self, ...)`). Any call is
    "This method call isn't supported yet.", which also comes before the
    argument check in `errors/foreign_memfn_mismatch` when it's emitted.
    This waits for `foreign` calls in general (implementation-steps item
    10), so it's a deliberate gap.

## C. Internal sentinels (not leniency, but they use `TY_UNKNOWN`)

- A list literal's element type before the first element, and a
  comprehension's before its element is parsed. `list_literal` starts with
  unknown, `type_list_elem` returns unknown for "not a List", and
  `list_element`, `list_literal`, and `comprehension` test for it. Every
  inferred list uses it.
- Placeholders that are always overwritten: `primary` starts every
  expression as unknown and unsupported, `declare_local` starts a local as
  unknown, `receiver` starts `self_type` as unknown, and `funcsig` gives a
  function's global unknown until its signature is parsed.
- A generic method's dependent `self` becomes unknown when referenced, so
  that it fails as not constant in an array size
  (`errors/generics_array_size_self`). This could be a direct error at the
  reference instead.

Removing `TY_UNKNOWN` needs a different "no type yet" for the first two,
such as a `ty_none` that no check accepts, or an explicit `bool` where it's
local to one function. The placeholders could ASSERT that they're
replaced.

## D. Reached only by code that's already an error

- `new(Stuff)` and `_alloc_uninit(Stuff, n)` in a default of Stuff's own
  fields reach `emit_alloc` before Stuff has a layout. The default isn't
  constant, so it's an error regardless.
- `In(.x=4)` in a default of In's own fields reaches "This struct literal
  isn't supported yet." (`emit_struct_literal_begin`). This should be an
  error about the struct not being complete yet.
- "Function types in foreign declarations aren't supported yet." is
  deliberate (D42). It could be reworded as permanent until foreign
  function values are designed.

## E. Not reached by tests, probes, or the fuzz corpus

- `binop_rest`'s final `else`: every binary operator is handled above it,
  and it's dead.
- `emit_deref`'s, `emit_array_literal_begin`'s, and `emit_index`'s "isn't
  supported yet" errors, and `emit_index`'s and `emit_new_given_value`'s
  unsupported marks: the "no layout" guards that A1 doesn't reach.
- `emit_field`'s fallback.
- Both "This capture isn't supported yet." errors in `emit_capture_block`.
  Globals and parameters are already errors, and nested captures work.
- "This constant isn't supported yet." in `image_add_const`: str and
  function-value defaults are constant data.
- `type_args` returning unknown, and the `type_is_unchecked` checks in
  `check_type_arg_count`, `type_args`, `binop_rest`'s constant folding,
  `struct_args`, `index_or_slice`, `primary`, and `simple_stat`'s return
  check.

Every other site was reached only through group A. After A is fixed, they
can be rerun with the same instrumentation to confirm that they're
unreachable too, and become ASSERTs or be deleted.

## Proposed pieces

Each is one crit review.

1. Remove `typeof` (A3).
2. `on <builtin type>` is an error, except str (A4).
3. Builtin function names must be called (A5).
4. Undefined names before `=` only at the start of a statement (A6).
5. `1 << n` and `sizeof`/`alignof` of untyped constants (B7, B10).
6. `==` on arrays and on `null` (B8, B9).
7. `"\(null)"` prints `null` (B11).
8. `print` with an interpolated string followed by more expression (B12).
9. Dict comprehensions reach their own error (B13).
10. The incomplete-struct errors in D.
11. `max()` and `min()` (A2). This needs a short design first: builtins like
    `len`, or generic prelude functions.
12. `codept` (A1). This needs a design first: its size, literals, iteration
    over a str, and printing. It re-enables `str_iterate` and `str_in_str`.
13. Rerun the instrumentation, then remove or ASSERT the sites in E and the
    ones that are no longer reachable.
14. Group C's sentinels move to a "no type yet" value, and then `TY_UNKNOWN`
    and `type_is_unchecked` are removed.

`List.sort` (for `dict_collect_and_join`) is separate, since it doesn't
involve unknown types.

The instrumentation script is small enough to recreate. It wraps each site
with a call that prints a tag to stderr, and `type_is_unchecked` with a
macro that prints its caller's line.
