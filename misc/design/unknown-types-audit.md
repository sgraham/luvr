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

1. **`codepoint`.** `builtin_type` returns unknown for it. Every "no layout"
   guard that was reached, was reached through it: `il_type_of` ("an
   unknown type isn't supported yet."), a global ("This global isn't
   supported yet."), `new(codepoint)`, a struct field, `*codepoint` through
   `type_pointer_to`, and `sizeof(codepoint)`. Tests: `sizeof_basic` (il
   todo), `str_iterate` and `str_in_str` (disabled).
   It's now a type of its own, with literals and str iteration (piece 12).
   Done.
2. **`max()` and `min()`.** The callee was unknown, so the call result was
   too. They're now builtins of two or more numbers (D7), each pair an IL
   `MAX`/`MIN`, with NaN winning for floats. Done.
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

7. **A function used in its own signature** (`def int f([f()]int x)`),
   found by the rerun in piece 13. A function's type is unknown until the
   end of its signature, so a call in an array size gave an unknown result.
   `luv parse` then reported "Array size must be a constant integer.", but
   `luv il` reached `il_type_of`'s "an unknown type isn't supported yet.".
   It accounted for every site that only the fuzz corpus reached. It's now
   "'f' can't be used in its own signature.", for top-level and nested
   functions. Done.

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
13. **Dict comprehensions.** "Dict comprehensions aren't supported yet." was
    only reached when the key didn't use a loop variable, since the key is
    parsed before the `for` is seen. The check is removed, so a `for` after
    the first pair is "Expected '}', found 'for'.", as any other unexpected
    token is. Dict comprehensions can still be added later (D45). Done.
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

- A struct used in its own field defaults: `new(Stuff)`,
  `_alloc_uninit(Stuff, n)`, `Stuff(...)`, and `sizeof(Stuff)` reached the
  "no layout" fallbacks, and then a misleading error. `check_complete` now
  reports "Stuff can't be used in its own definition, except as a pointer."
  at each use that needs the layout, including through arrays. Done.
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
12. `codepoint` (A1), in three parts. This is the minimum for code that walks a
    str's characters, and leaves the rest of UTF-8 handling until programs
    that handle text need it. Proposed 2026-12-08, for review.

    Other languages, for comparison:

    | | Type | Iterating a string | Printing one | Literals |
    |---|---|---|---|---|
    | Go | `rune`, an alias of `int32` | `for i, r := range s` decodes UTF-8, and an invalid byte is U+FFFD and advances one byte | prints the number unless formatted with `%c` | `'a'`, an untyped integer constant |
    | Rust | `char`, distinct, always a valid scalar value | not directly: `s.chars()` or `s.bytes()` | prints the character | `'a'` |
    | Odin | `rune`, distinct, i32-sized | `for r in s` decodes as Go does, and `for r, i in s` also gives the byte index | prints the character | `'a'` |
    | Zig | none, code points are `u21` | gives bytes, and `Utf8View` decodes | | `'a'`, a plain integer |
    | Swift | `Character`, a grapheme cluster | gives Characters | prints it | |
    | Python | none, a one-character `str` | gives one-character strs | prints it | |

    Swift's grapheme clusters (combining marks, emoji sequences, and flags
    as one Character) need Unicode's segmentation tables, which is much
    more than is wanted now. Go's alias makes a rune print as a number.
    Odin is closest to luv: a distinct type, Go's decoding, and printing
    the character.

    **12a. The type.** In two pieces: 12a1 is everything except printing,
    and 12a2 is printing.
    12a1 done 2026-12-08. Casting a constant to codepoint folds, range checked
    as u32, so codepoint constants and their folding in comparisons came with
    it rather than with 12b.
    12a2 done 2026-12-08, with `_append_codepoint` written in luv in the
    prelude rather than as a runtime function.
    - `codepoint` is 4 bytes, with `u32`'s layout and alignment. It's a new
      `TY_CODEPOINT` that `builtin_type` returns, so it's no longer unknown,
      and `sizeof(codepoint)` is 4. In the IL it's an `i32`, as `u32` is.
    - It's distinct from the integers (D27): `type_is_integer` is false for
      it, so there's no arithmetic, and it doesn't mix with integers in
      comparisons or assignments.
    - `==`, `!=`, `<`, `<=`, `>`, and `>=` compare code point values,
      unsigned, between two codepoints.
    - `cast` converts between `codepoint` and every integer type, as an
      integer conversion of its `u32` value. Casting an integer to codepoint
      doesn't check that it's a valid code point, as Go's `rune(n)`
      doesn't.
    - `print c`, `"\(c)"`, and `str(c)` give the character, encoded as
      UTF-8, through a new `StrBuilder._append_codepoint` in the prelude. A
      value that isn't a valid code point (above 0x10FFFF, or a surrogate)
      prints as U+FFFD. Until 12b, `_debug_str` gives the same, so a
      `List{codepoint}` prints as `[b, l, o, r, p]`.
    - `hash(c)` works as for integers.
    - Arithmetic isn't allowed for now, so `c - '0'` needs casts. If text
      code finds that painful, the loosening would be affine, as for
      pointers: `codepoint + int` and `codepoint - int` give a codepoint, and
      `codepoint - codepoint` gives an int, while `c * 2` stays an error.
    - `sizeof_basic` then passes in IL. A codepoint struct field, global, and
      `new(codepoint)` work like any 4-byte type, which removes the "no
      layout" reachability through A1.

    **12b. Literals.** In two pieces: 12b1 is the literals, and 12b2 is the
    debug form. 12b1 and 12b2 done 2026-12-08.
    - `'x'` is a `codepoint` constant. The `'` was left free for this in D13.
    - It holds exactly one code point, which can be multi-byte UTF-8, with
      the same escapes as strings (`\n \t \\ \0 \xHH \u{...}`), plus `\'`.
      `\u{...}` is already validated by the lexer. An empty literal, or more
      than one code point, is an error.
    - The constant is typed, not untyped as in Go, so `'a' + 1` is an error
      rather than an `int`, and `int n = 'a'` needs a cast.
    - A codepoint constant folds in comparisons, and works as a constant
      initializer and field default.
    - 12b2: `_debug_str` gives a value as its literal, as it does for a str
      (`["a", "b"]`), so a codepoint's debug form becomes `'b'`, and a
      `List{codepoint}` prints as `['b', 'l', 'o', 'r', 'p']`.

    **12c. Iterating a str.** In three pieces: 12c1 decodes valid UTF-8 and
    re-enables `str_iterate`, 12c2 is invalid sequences with tests of
    malformed input, and 12c3 is `str_in_str`. 12c1, 12c2, and 12c3 done
    2026-12-08, which finishes piece 12 and A1.
    12c2 follows Go: a str isn't required to be valid UTF-8, `\xHH` is a raw
    byte, and source files aren't validated (left to a formatter or lint).
    - `for c in s` gives each code point as a `codepoint`, decoding UTF-8 as
      Go does. A byte that doesn't start a valid sequence, including an
      overlong form or a surrogate, gives U+FFFD and advances one byte. A
      `str` should always be valid UTF-8 (D23), so that only matters for
      strs made from unchecked bytes.
    - In the prelude: `str.__iter__` returns a `StrIter` (`{str _s, int
      _i}`), and its `__next__(*self, *codepoint out)` decodes at `_i` and
      advances it, like `RangeIter`. Comprehensions over a str work through
      the same protocol.
    - `s[i]` and slices stay bytes (D23). Iterating the bytes would be a
      later `s.bytes()` giving a `Slice{u8}`, and a code point's byte index
      (Odin's `for r, i in s`) is left until something needs it.
    - `codepoint in str` is a type error, because `str.__contains__` takes a
      `str` (a substring), and a method can't be overloaded by argument
      type. `str(c) in s` is the way to write it. An implicit codepoint to
      str conversion was considered and rejected: it would allocate
      silently, it's an implicit conversion between unrelated types (D27),
      and limiting it to `in` would be a special case.
    - Two general ways to make `c in s` work, both later. (a) Protocol
      methods could be overloaded by parameter type, so a type could have
      a `__contains__` for each, and `in` would pick the one whose
      parameter accepts the left operand. (b) Python's `in` falls back to
      iterating when a type has no `__contains__`. The typed form: when the
      left operand doesn't fit `__contains__`'s parameter but does fit
      what `__iter__` gives, `in` iterates and compares with `==`. Once a
      str iterates as codepoints, `c in s` works with nothing specific to str
      or codepoint, and the same applies to any iterable. (b) is the better
      fit, as a small piece after 12c, or when something needs it.
    - Re-enables `str_iterate` (12c1, with the quoted list output from
      12b2), and `str_in_str` (12c3) with its loop changed to
      `print str(x) in "cdef"`.
13. Rerun the instrumentation, then remove or ASSERT the sites in E and the
    ones that are no longer reachable. Rerun 2026-12-08: of 70 sites, 13 are
    reached, all group C sentinels, the dependent `self` case, and the two
    deliberate foreign errors, once A7 is fixed. In three pieces:
    - 13a: A7. Done.
    - 13b: remove the unreachable `type_is_unchecked` branches in type
      checks and type construction, which changes no behaviour. Done.
    - 13c: the unreachable emission fallbacks and "isn't supported yet"
      errors become ASSERTs. Done. The `at` parameters that only served
      those errors were then removed from the emitters.
14. Group C's sentinels move to a "no type yet" value, and then `TY_UNKNOWN`
    and `type_is_unchecked` are removed. Done 2026-12-08, in two pieces:
    - 14a: a reference to a dependent parameter is the array size error
      itself, so field access never sees an unknown base.
    - 14b: `TY_UNKNOWN` becomes `TY_INVALID`, which no check accepts.
      `type_is_unchecked` becomes explicit `== TY_INVALID` tests in the
      list code, and `primary`'s placeholder replaces `emit_unsupported`.

`List.sort` (for `dict_collect_and_join`) is separate, since it doesn't
involve unknown types.

The instrumentation script is small enough to recreate. It wraps each site
with a call that prints a tag to stderr, and `type_is_unchecked` with a
macro that prints its caller's line.

## Remaining TY_INVALID uses (2026-12-08)

After piece 14 there are 18 uses of `ty_invalid`. Good enough for now, but
these are options for reducing them later, perhaps with the parser split.

1. Initial values that are always overwritten, which could be removed with no
   change in behaviour:
   - `declare_local`'s `l->type`;
   - `primary`'s starting `e->type`;
   - `list_literal`'s `e->type`;
   - `funcsig`'s `GlobalFunc.type` and parameter `t`;
   - `builtin_type`'s ASSERTed default.

   `TY_INVALID` would then only be what zeroed memory reads as.
2. "No expected type", which is really an optional type:
   - `literal_expected`, reset by `list_literal` and `dict_literal`;
   - `expr_expect` for a new name in `assign_rest`;
   - a call argument past the last parameter;
   - `type_list_elem`'s "not a List" result;
   - the list or comprehension element type, and dict K/V, before the
     first element.

   Options are an explicit flag, separate paths (an `expr_expect` only used
   when there's a type), or checking a call's argument count before parsing
   the extra arguments.
3. Real sentinels:
   - `TypeInfo.ptr`, for a pointer type that hasn't been created yet;
   - `check_not_in_own_signature`, for a function used before its
     signature ends.

   Removing these would need a separate flag, which doesn't seem worth it.
