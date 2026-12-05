# D35 Interpolation formatting (open)

Written 2026-11-26 to collect a discussion. Decided: "`print` and a scratch
arena" (2026-12-04), and "`__str__` and the debug view" (2026-12-05). The
rest is open.

[D13](D13-literals.md) decided `\(expr)` interpolation and deferred format
specs, noting that a spec after a depth-0 `:` could be lexed without
conflict. This note covers three extensions: a format spec, a debug view
with `=`, and how floats are formatted generally.

## Syntax

```
"\(x)"              # as now: the default format
"\(x, 08x)"         # x formatted with the spec 08x
"\(x=)"             # x=4: a label, then the debug view
"\(a + b = )"       # a + b = 7: the label's spacing is copied from the source
"\(x=, 08x)"        # x=000000ff: the label, then the spec instead of the debug view
```

The combined form follows Python's `f"{x=:08x}"`: with a spec, the value
after the label is formatted with the spec, not the debug view.

### Parsing `=`

A single `=` can't occur inside an expression. Assignment isn't an
expression ([D8](D08-expressions.md)), `==` is a separate token, and
designators (`.a=`, [D9](D09-calls.md)) are only inside call parentheses.
So `subexpr` stops at the `=`, and the interpolation accepts an optional
`TK_ASSIGN` before `STRING_MID`/`STRING_END` or the spec. The
name-then-`=` rule that declares a local ([D6](D06-assignment-declares.md))
is only checked at the start of a statement, so it doesn't apply.

The label is the source bytes from the expression's first token up to and
including the `=` and any spaces after it, as in Python, where `{x=}` gives
`x=4` and `{x = }` gives `x = 4` (decided 2026-11-26). A formatter that
changed spacing inside `\( )` would change the program's output, so it has
to leave the inside of a `\(...=)` alone.

### Parsing the spec

A comma at the interpolation's own bracket depth can't be part of the
expression. There are no tuples, and every other comma in an expression is
inside a call, a literal, or a comprehension, all of which are bracketed.
So the grammar is unambiguous:

```
interp -> expr ['='] [',' SPEC]
```

The spec itself can't be lexed as ordinary tokens. `08x` is a malformed
number, `.2f` lexes as the float `.2` followed by `f`, and `>10` is an
operator. Options:

| | Spec read by the string reader | Spec as a string literal |
|---|---|---|
| Looks like | `\(x, 08x)` | `\(x, "08x")` |
| Lexer | On `,` at `interp_stack[interp_sp-1] + 1`, the string reader resumes in a spec mode and reads raw bytes up to the closing `)`, returning `TK_STRING_SPEC`. The `)` then resumes the string as usual | No change |
| Cost | One more compare per `,` while `interp_sp` is non-zero, the same test that `)` already does. Nothing when not inside an interpolation | None |
| Limits | A spec can't contain `)` | None, but nested quotes inside a string are hard to read |

Spaces at either end of the spec are trimmed, so `\(x,08d)` and
`\(x, 08d )` are the same. That can't lose anything in Python's grammar: a
space is only meaningful as a fill character, which comes before an align
character, and space is already the default fill.

The first option isn't really a new lexer mode. It's the existing string
reader with a flag, entered at the same point as `)` re-enters it. The
concern raised is whether it's confusing to have a few bytes after a comma
that aren't tokens. Leaning: the first option, and measure the `,` compare
on betterbench (strings with interpolations are rare there).

`:` would parse as well as `,` would, since a depth-0 `:` can't occur in an
expression either (slices and dict literals are bracketed). `,` was
preferred because `:` makes Python-style specs busy (`{x:>10:...}`).

Python's nested replacement fields in specs (`{x:{width}}`) aren't
supported. A `\(` inside a spec could be added later.

## `__format__`

The text after the comma is passed to a `__format__` method, as in Python,
so luv only defines spec rules for the builtin types.

Unlike Python, the spec is always a literal in the source, so:

- For builtin types, the compiler parses and checks the spec, and emits a
  call with the width, precision, fill and flags already decoded. The
  runtime never parses a spec, and `\(n, 08q)` on an `int` is a compile
  error.
- For user types, `__format__` receives the spec as a `str`. It's only
  checked when it runs.

The signature should write to a sink rather than return a `str`, so that
`print` still allocates nothing (but see "`print` and a scratch arena",
which makes `print` allocate only in memory it gives back, so that
`__str__` can return a `str`):

```
def __format__(self, *Writer w, str spec)
```

`Writer` would be a prelude struct. The `print` path passes one that writes
to stdout. Interpolation outside `print` passes one that appends to an
arena string. The same writer would be used by `__str__`, which would then
have the same signature without the spec.

The builtin spec grammar would be a subset of Python's
`[[fill]align][sign][#][0][width][.precision][type]`, with types `d x X o b`
for integers, `e f g` for floats, and `s` for `str`. Nothing has been
decided about which subset.

## `print` and a scratch arena

Decided 2026-12-04, with [D23](D23-arrays-lists.md) step 7d. It was
raised 2026-12-03, as one scratch arena in the context, with a mark and
reset of its top around each `print`.

### Two scratch arenas

An arena's state (`_ArenaState`: its top, committed end, and reserved
range) is a header at the start of the arena's own range, and an `Arena`
is a pointer to it ([D23](D23-arrays-lists.md) step 8, "Decided
(2026-12-04, revised)"). The managers that make an arena current for a
body keep the arena to restore either in themselves, when each `with` gets
a new one, or in the `with`'s R ([D38](D38-defer.md)'s amendment).

The context keeps two scratch arenas. A `with Arena.scratch() as tmp:`
body runs in one of them. The manager's `__enter__` picks the one that
isn't the current arena, saves its top and the current arena in the
manager, and makes it current. `__exit__` puts the scratch arena's top
back, filling what was above it in a debug runtime, and restores the
saved arena. `tmp` is the scratch arena, so `with tmp:` from inside
another arena's body allocates in it again. `release()` on a scratch
arena traps.

```
keep = Arena.current()
with Arena.scratch():
    parts = [str(x) for x in items]     # in the scratch arena
    with keep:                          # in the arena that was current
        result = ", ".join(parts)
```

The scratch arena has to be a different arena from the one that results
go in. Marking and resetting the current arena was considered first, but
in luv the current arena is also where a function's results go, so
nothing built from the temporaries could be kept: a result made inside the
body is above the mark and is reset with it, and after the body the
temporaries are gone. Systems that pass arenas as parameters have the
same problem when a function's scratch arena is the arena its caller
passed for the result, and avoid it with two scratch arenas per thread,
with each caller naming the arenas that a scratch arena mustn't be. In
luv that's always only the current arena, so nothing has to be named.
Two are enough, because nested scratch bodies alternate between them.
A nested one in the same arena marks above everything that's in use, so
the resets are always in stack order.

### Interpolation and `print`

Interpolation and `print` are lowered the same way. Each enters an
`Arena.scratch()` manager, builds its text in a `StrBuilder` there, and
calls any `__str__` there. At the end, interpolation copies the text
into the outer arena with `_str_dup`, and `print` writes it with one
call to `luv_write_stdout`:

```
label = "item: \(thing) \(n)"
=>
tmp = Arena.scratch()                   # a hidden slot
with tmp:
    StrBuilder b
    b.append("item: ")
    b.append(thing.__str__())
    b.append(" ")
    b._append_i64(n)
    label = b._dup_out_of(&tmp)         # _str_dup in tmp's saved arena

print "item: \(thing) \(n)"
=>
with Arena.scratch():
    StrBuilder b
    ...                                 # the same appends
    b.append("\n")
    luv_write_stdout(b._data, b._len)
```

- Everything that `__str__` allocates and everything the builder leaves
  behind as it grows is in the scratch arena, so the outer arena gets
  exactly the bytes of the result. That costs a copy of the result.
  Building in the outer arena would leave the builder's old blocks there,
  since `__str__`'s allocations would keep it from being at the top.
- `_str_dup` allocates exactly the length with `luv_alloc_resize`, so the
  copy ends at the top of the outer arena, and a `+=` on it right after
  grows in place. `finish` isn't needed, and `print` doesn't call it
  either, since the reset gives everything back.
- An interpolation inside a `__str__` enters its own scratch manager,
  which is in the other scratch arena, and copies its result into the
  first one.
- `print` writes once per line, and the `luv_print_*` functions are
  removed. It allocates only in memory that it gives back.
- The pieces' expressions are evaluated in the scratch arena too, so
  anything they allocate is freed at the end, not only the text. `print
  resize(b, 5, 30) == b` resizes in the scratch arena, where `b` isn't at
  the top, and `_arena_get_current()` in a piece is the scratch arena.
  It's the same kind of mistake as the ones in
  [D23](D23-arrays-lists.md) step 8's misuse list.
- An interpolation of only builtin types (`"\(n) items"`) has nothing to
  contain, and could build in the outer arena with no copy. That's left
  until a measurement shows it's worth a second lowering.

### `__str__`

`__str__` returns a `str` in the current arena, and can be written
without thinking about arenas:

```
def str __str__(self):
    parts = [str(x) for x in self.items]
    return ", ".join(parts)
```

Called from interpolation or `print`, its garbage is in the scratch arena,
and is given back when the interpolation or `print` ends. Called directly,
it leaves its garbage in the caller's arena, as any function that
allocates does. A `__str__` doesn't need `Arena.scratch()` itself, which
is mostly for code that wants to give back its own temporaries.

`__str__` can't keep the `str` it returns, since it may be in a scratch
arena. A `__str__` that caches its text keeps its own copy in an arena of
its own, and returns `_str_dup` of it each time. That needs a long-lived
arena, which is [D23](D23-arrays-lists.md) step 7g's question.

Passing an `*Arena` explicitly, so that `__str__` is given the arena its
`str` goes in, was the alternative (2026-12-03). It puts the lifetime in
the signature, but says the same thing as the current arena does, and
every `__str__` would have to take the parameter.

## `__str__` and the debug view

Decided 2026-12-05, for roadmap item 4 in
[implementation steps](implementation-steps.md).

There are two views of a value. `__str__` is the display text, and the
debug view (below) is the unambiguous text for developers. There's no
third method like Python's `__repr__`, which would mostly overlap the debug
view. Until the debug view exists, only `__str__` is implemented.

- `\(x)`, `print x`, and `str(x)` use `__str__`. `str(x)` is the same as
  `"\(x)"`.
- A struct without `__str__` is an error. A view generated from a struct's
  fields needs tables or code for every type, so it will be opt-in, per
  type or with a global flag, rather than a default.
- A `__str__` that converts `self` to a `str` calls itself until the stack
  overflows. It isn't checked, as other accidental recursion isn't.
- A pointer is shown as its address (`0x7ffd5c3a1e40`), or `null`. It's
  never followed, so values can't form cycles, and nothing has to guard
  against them. The pointee is shown with `"\(*p)"`.
- Containers show each element's debug view: `[1, 2]`, `["a, b", "c"]`.
  Until the debug view exists, the prelude's containers use a
  prelude-only `_debug_str(x)`, which is a `str` quoted and escaped as a
  luv literal, and `"\(x)"` for every other type. A struct in a list is
  shown with its `__str__`, so one whose text contains `", "` is
  ambiguous there until it has a debug view. When the debug view exists,
  `_debug_str` becomes it, and the containers don't change. A fixed array
  is shown through its `Slice`, since arrays can't have methods. An element
  type without `__str__` is reported where the container is converted,
  rather than in the prelude.
- A `str` is quoted with `"`, and only `"`, `\`, control characters
  (C0, DEL, and C1), and invalid UTF-8 are escaped. `\(` needs nothing of
  its own, since its `\` is escaped. `\n`, `\t`, and `\r` have their
  names, other C0 characters, DEL, and invalid bytes are `\xNN`, and C1
  characters are `\u{NN}`. Printable non-ASCII text is left as it is.

### Other languages

Checked 2026-12-05, from memory rather than sources:

- Python has `__str__` and `__repr__`. `str` falls back to `repr`, and the
  default `repr` is `<Foo object at 0x...>`, which is rarely useful.
  Containers always show elements with `repr`. PEP 3140 proposed `str` for
  elements, and was rejected because `["a, b"]` and `["a", "b"]` would look
  the same. The goal that `eval(repr(x)) == x` holds for few types.
  Python 2 escaped all non-ASCII text in `repr`, which PEP 3138 changed to
  only non-printable characters. Cycles need `reprlib.recursive_repr`.
- Haskell has only `Show`, which is a `repr`, so there's no way to display
  a string without quotes through it.
- Java and C# have only `toString`, so a list of strings is ambiguous
  (`[a, b]`).
- Rust has `Display` and `Debug`. `Debug` is opt-in with
  `#[derive(Debug)]`. `Vec` deliberately has no `Display`, so containers
  are printed with `{:?}`. Both write to a `Formatter` rather than
  returning a `String`.
- Go has `String()`, `%#v`, and reflection for `%v`. A `String()` on a
  pointer receiver isn't used for a value, and a `String()` that formats
  its receiver with `%v` recurses forever. A pointer to a struct is shown
  as `&{1 2}` at the top level, and as an address when nested.
- Swift has `description` and `debugDescription`, which falls back to
  `description`. Arrays show elements with `debugDescription`.
- C++23 quotes and escapes strings in formatted ranges.

## The debug view

`\(x=)` shows a debug view of the value. For scalars that's the obvious
form (`x = 4`, `s = "a\n"` with quotes and escapes, `f = 0.1`). For
structs, the compiler can generate it field by field, recursively, without
any user code:

```
p = Point{x=1, y=2}
```

A user method overrides the generated one. Pointers are shown as addresses
and not followed, which avoids cycles. Lists and dicts show their elements,
with a limit to be decided.

An embedder that hosts the JIT might want the debug view as structure
rather than text, for example to show it as a tree. So the debug view
should be produced as a sequence of calls on a sink, not as a string:

```
begin_struct(name) field(name) int(v) float(v) str(v) pointer(v) ... end_struct()
begin_list(len) ... end_list()
```

This works like Rust's `Debug` with `Formatter::debug_struct`, or a serde
`Serializer`. The text for `\(x=)` is produced by one built-in sink, and an
embedder supplies another, for example as a struct of function pointers
with the C ABI. Nothing is allocated in between, and the generated code for
a struct is the same whichever sink it's given.

Open: the name of the overriding method (`__debug__`?), and how a type or
a build opts in to the generated view. `print` of a struct with no
`__str__` is an error, rather than the debug view (2026-12-05).

## Float formatting

Decided 2026-11-26. `print`, `\(f)`, error messages and IL dumps all format
an f64 as Python's `repr()` does: the shortest digits that read back as the
same value, in fixed notation for decimal exponents from -4 to 15 and with an
exponent otherwise. So `0.1`, `300.0`, `0.0001`, `10000000000.0`, `1e-05`,
`1e+16`, `5e-324`, `inf`, `-inf`, `nan` and `-0.0`. An integral value always
has a `.0`, so it can't be mistaken for an integer in output, in errors, or
in the IL, which needs it to tell constants apart.

Python has no f32. An f32 gets the shortest digits that read back as the
same f32 (`0.1`, not the f64 `0.10000000149011612`), laid out the same way,
except that the exponent is used from `1e7` rather than `1e16`. An f32 only
has about 7 significant digits, so a fixed `123456789.0` would print as
`123456790.0` (the f32 is 123456792), padded with zeros that look like
digits that aren't there. f32 `16777216` is the unlucky case that's exact
but prints as `1.6777216e+07`.

The test interpreter uses `repr()` for f64. `float_as_str_precise_slow` in
ctx.c finds the shortest digits by trying each precision with `%.*e` and
reading back with `strtod`, plus the next digits up for the lopsided
interval of a power of two.

The C runtime will use zmij (MIT or Boost, `zmij.c` and `zmij-c.h`, about
3,000 lines and 17 KB of tables), a fast shortest-digits library, and the
compiler will share it in place of the slow helper. Its output is the same
format except that it leaves off the `.0` and writes NaN with its sign bit as
`-nan`, so those two are fixed up after it. The helper agreed with zmij and
those two fix-ups on 7.2 million f64 and f32 values, including every power
of two and its neighbours (checked 2026-11-26, not committed). zmij also has
correctly rounded fixed precision (`zmij_write_fixed`, which matched macOS
`printf("%.*f")` on a million values), `%e` and `%g`, which covers the float
specs above without libc.

Libraries considered (checked 2026-11-26): zmij, Schubfach and Ryu gave the
same digits on 2 million values. Only their layout differs. Schubfach is
C++ only and f64 only, and always uses an exponent (`3.e+02`). Ryu is C,
but its public functions always use an exponent (`3E2`). Teju Jagua returns
only digits and an exponent, which would suit doing the layout ourselves,
but it only handles positive finite values and needs a more involved build.
Dragonbox is C++.
