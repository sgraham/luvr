# D47 Ordering and sorting

Done 2026-12-10, all four [steps](#steps). Written the same day as an
open note, after D23 step 1 (`xs![i:j]`) made `xs![:].sort()` possible.
`MutSlice{T}.sort` was a stub, and `test/dict_collect_and_join.luv` failed
until it could sort `str`s.

`<`, `>`, `<=`, and `>=` work on numbers, `bool`, `codepoint`, and
pointers. On a struct or array they're "Can't order %s.", and `str` is a
struct. `min` and `max` only take numbers (`minmax_type`: "Can't take the
max of ..."). `==` and `!=` on a struct call its `$==`, and `!=` is `not`
of it.

## Proposal

**One protocol, `$<`, with the other orderings derived from it.** It has
the same shape as `$==`: `$<` takes `self` and another of the receiver's
type, and returns `bool`.

| Written | Called |
|---|---|
| `a < b` | `a.$<(b)` |
| `a > b` | `b.$<(a)` |
| `a <= b` | `not b.$<(a)` |
| `a >= b` | `not a.$<(b)` |

Sorting only needs `<`, as Python's `sort` only needs `__lt__`. The
derived forms assume a total order. A type whose order is partial, as
floats are with NaN, gets wrong answers for `<=` and `>=`, which is
accepted, since the alternative is four protocols that can disagree.

Both operands are evaluated left to right before the call, so swapping
them for `>` and `<=` only changes the call's argument order.

**No constraints in generic code.** A generic method's body is re-parsed
once per instance ([D21](D21-generics.md)), so in `MutSlice{T}.sort`,
`self[i] < self[j]` is the native compare for `T = int`, a `$<` call for
`T = str`, and an error in the instance for a type without `$<`.

Alternatives considered:

- A three-way `$cmp` returning an `int`, as in Rust's `Ord::cmp` and Go's
  `cmp.Compare`. It gives all four orderings from one call, and `str` can
  compute it with one `memcmp`. But it overlaps with `$==`, it's another
  convention for the sign of the result, and Python 3 dropped `__cmp__`
  for the separate methods. It can be added later if sorting strings turns
  out to need it.
- Four protocols (`$<`, `$<=`, `$>`, `$>=`), as Python has. More to write
  for every type, and they can disagree.

## `str`

`on str def bool $<(self, str other)` compares the bytes up to the shorter
length with `memcmp`, and if those are equal, the shorter string is less.
For UTF-8, byte order is code point order. Locale-aware or
case-insensitive orders are library functions, not `<`.

`memcmp` can't be passed a null pointer, even with a length of 0, and an
empty `str` is `{null, 0}`. `$==` returns before `memcmp` when the length
is 0, and `$<` does the same with the shorter length.

## Steps

Each is one crit piece.

1. **Declaring `$<`.** `OP(lt, "$<")` in `PROTOCOLS`, the vim syntax, and
   `misc/makedoc.py`. Its signature is checked beside `$==`'s: "$< must
   take self and another %s, and return bool." One error test for a wrong
   signature. Done 2026-12-10. `$==` and `$<` share one signature check.
2. **Calling `$<`.** In `binop_rest`, `<`, `>`, `<=`, and `>=` on a struct
   or array call `$<` as in the table, instead of "Can't order %s.". One
   without it is "%s has no $<.", as for `$==`, so arrays get that error
   until they're ordered (see Later). `eq_call` became `compare_call`,
   which takes the protocol's name. For `>` and `<=` the caller passes the
   operands swapped and copies the result back, as `contains_call` does
   for `in`. Tests: a small struct with `$<` used with all four
   operators, and the errors for a struct and an array without it. Done
   2026-12-10.
3. **`str`'s `$<`** in the prelude. Tests: equal strings, a prefix,
   empty strings, and multibyte characters. Done 2026-12-10.
4. **`MutSlice{T}.sort`.** Insertion sort to start, since it's short and
   has no edge cases. A faster sort waits for a backend to measure it on.
   `dict_collect_and_join` is re-enabled. Tests: sorting `int`s and
   `str`s. Done 2026-12-10, also testing an empty list, one element,
   duplicates, reversed input, and stability (a struct whose `$<` only
   compares one field). `List{T}.sort(*self)` forwards to `self![:].sort()`.

## Later

- `min` and `max` on structs, through `$<`. `min(a, b)` is `b < a ? b : a`
  and `max(a, b)` is `a < b ? b : a`, so both return the first of equal
  values.
- Elements that own storage, such as `List{int}`, can't be copied out to
  swap them ([D23](D23-arrays-lists.md) E1). Sorting them needs the
  `swap` from item 6g in [implementation steps](implementation-steps.md),
  which was deferred until sorting needed it.
- Sorting by a key or a comparison function. Function values exist
  ([D42](D42-function-pointers.md)), so this is `sort_by(def bool(T, T)
  less)` or similar, once there's a use.
- Ordering arrays and `List`s lexicographically.
