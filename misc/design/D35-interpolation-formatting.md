# D35 Interpolation formatting (open)

Written 2026-11-26 to collect a discussion. Decided: "`print` and a scratch
arena" (2026-12-04), and "`$str` and the debug view" (2026-12-05). Under
review: "`$name` and `${expr}`" (2026-12-21), which would replace `\(expr)`.
The rest is open.

[D13](D13-literals.md) decided `\(expr)` interpolation and deferred format
specs. This note covers a different syntax for interpolation, raw strings,
a format spec, a debug view with `=`, and how floats are formatted
generally.

## `$name` and `${expr}`

Proposed 2026-12-21, under review. Nothing here is implemented, and `\(x)`
is still the syntax in the compiler. The sections below that were decided
earlier are written with `\(x)`, and mean the same with either syntax.

```
"my name is $name."         # a name
"${p.x} ${stuff()}"         # any other expression
"${ms}ms"                   # a name followed by an identifier character
"costs \$5"                 # a literal $
```

This is roughly what Dart and Kotlin do. The common case is shorter than
`\(name)`, and there's no prefix to forget, as there is with Python's
f-strings.

### Rules

- After `$` there has to be a name or a `{`. Anything else is an error, such
  as `"$5"`, `"US$"`, and `"$(name)"`.
- The name is as long as possible, and has to be an ordinary name. Keywords
  (`"$str"`, `"$true"`) and type names are errors.
- It's an error for the name to be followed directly by `[`, `(`, or a `.`
  and the start of an identifier (agreed 2026-12-21). `"$p.name"` would
  otherwise be `p` followed by `.name`, which for a pointer prints an
  address. The cost is that `"$file.txt"` has to be `"${file}.txt"`.
  `"$name."` at the end of a sentence is fine.
- `\$` is a literal `$`, in codepoint literals too, since they have the same
  escapes.
- `{` and `}` aren't special in a string, other than in `${`.
- As with `\( )`, a newline isn't allowed inside `${ }`, and strings can be
  nested in it.

`"$n_$name"` looks up `n_`, and `"$ns"` looks up `ns`. Both are errors unless
that name happens to exist, in which case the wrong value is printed. An
error for a name that ends in `_` would catch some of the first kind, but
not `"$base_name"`, and none of the second. Leaning: no rule, since it's
uncommon and is usually reported as an undefined name anyway.

### Drawbacks

- A string has two special characters, `\` and `$`, rather than only `\`.
  That's worst for shell commands, regular expressions, and generated code.
  Names are resolved when compiling, so an accidental expansion is nearly
  always an error, unlike in a shell. No string in `test/`, `doc/`, or the
  prelude has a literal `$` now.
- The quoted form of a `str` ("`$str` and the debug view") has to escape `$`
  to stay a valid literal, so `["costs $5"]` is shown as `["costs \$5"]`.

### Lexing

The tokens are the same as for `\( )`, so the parser doesn't change:
`"a $x b"` is `STRING_BEGIN NAME STRING_END`.

- For `$name`, two values of `LexPos.pending_dedents` (renamed to `pending`)
  mark that the name is next, and then that the rest of the string is next.
  Dedents are never pending inside a string. `lex_next` already tests the
  field, so other tokens don't need another check.
- For `${`, the bracket depth is pushed on `interp_stack` as it is now. The
  test for the end of the expression moves from `)` to `}`, which is rarer.
- `lex_rewind` restores the top of `interp_stack` when the mark's token is
  `STRING_BEGIN` or `STRING_MID`. It mustn't do that for `$name`, since
  nothing was pushed.
- The scan of a string's content should use a stop-character bit in
  `cclass`, rather than comparing each byte with each special character.

A prototype passed all of the tests once their strings were converted. It
didn't have specs, `=`, or `"""`. Measured with `luv parse` on the desktop,
compared to 9aa082c:

| Input | Instructions | Cycles |
|---|---|---|
| dumbbench | -1.0% | no clear change |
| betterbench | -0.04% | +0.6% |
| short strings with two interpolations each | -2.5% | -7% |
| only long strings | -22% | +15% |
| only long strings, with the `cclass` bit | -33% | -30% |

Two identical builds differed by up to 2.9% in cycles on dumbbench. The
`cclass` bit helps `\(` about as much.

### Formats chosen at run time

A `.format()` with a template that isn't known when compiling can't be an
extension of interpolation, since names are resolved when compiling. It
could be a library function that takes a `Dict{str, str}` and uses the same
`$name` and `${name}`, without expressions, as Python's `string.Template`
(PEP 292) does. A raw string is the natural way to write the template.

## Raw strings

Proposed 2026-12-21, not scheduled. `"""..."""` is a raw string that can
contain newlines. It has no escapes and no interpolation, and its type is
`str`. It doesn't depend on `$name`, so it can be done before or after it.

`"""` is always a syntax error now (an empty string followed by the start of
another), so there's no conflict. There's no interpolation because in Kotlin,
which has it in raw strings, a literal `$` has to be written `${'$'}`, and a
prefix for changing the number of `$`s was added later.

### What's in the string

- The string ends at the first `"""` after the opening one.
- If there are only spaces between the opening `"""` and the end of its line,
  those spaces and the newline aren't part of the string.
- If there are only spaces between the start of a line and the closing `"""`,
  those spaces and the newline before them aren't part of the string.
- Everything else is kept as it's written, including spaces at the start and
  end of lines.

So these are all the same string, `"  stuff  "`:

```
x = """  stuff  """
x = """
  stuff  
"""
x = """
  stuff  
    """
```

The two delimiters are checked separately, so other combinations also have a
meaning. `\n` is a newline in the source here:

| Source | String |
|---|---|
| `""""""` | empty |
| `"""   """` | three spaces, since neither delimiter has a line of its own |
| `"""\n"""` and `"""\n\n"""` | empty |
| `"""\n\n\n"""` | one newline |
| `"""\na\n\n"""` | `a` and a newline. A blank line is needed for the string to end with a newline |
| `"""a\n  b\n  """` | `a`, a newline, and `  b` |
| `""""a" b"""` | `"a" b` |
| `"""a""""` | an error, since the fourth `"` starts another string |

- A string that ends with `"`, or contains `"""`, can't be written on its own
  this way. A closing `"""` on its own line allows the first. The second
  needs an ordinary string, or `+`. `+` on constants isn't folded (`AB = "x"
  + "y"` is "Expected a constant expression."), so it can't be used in a
  constant. That's left as it is for now.
- Tabs are kept in the string, but only spaces count for whether a delimiter
  is on its own line.
- A carriage return is an error, as it is outside of strings. Otherwise the
  string's value would depend on how the file was checked out.
- A newline is an error if the raw string is inside an interpolation, as any
  other newline there is.

### Indentation is kept

Decided 2026-12-21. The indentation of the closing `"""` doesn't affect the
other lines. In an indented function, lines either start at the left margin or
have their indentation in the string.

Swift removes the closing delimiter's indentation from every line, and it's an
error for a line to have less. C# does the same, and Java removes the smallest
indentation (both from memory). The only reason to is so that the text can be
indented with the code around it. It would mean that a string with more than
one line has to be copied, rather than being a slice of the source. If it's
wanted for some strings, a library function can do it at run time.

### Lexing

A raw string is a `TK_STRING`, so the parser and the grammar don't change.
The content is contiguous in the source, so it's never copied.

**Token.** The content of a string without escapes is found now from `loc +
1` and `v.len`. That isn't true for a raw string, and `loc` should stay at the
opening quote for errors. `Token.v` is already 8 bytes, because of `i` and
`f`, and `len` only uses 4 of them. So `len` can be replaced with a slice, and
`Token` doesn't get larger than its 16 bytes:

```
struct {
  u32 start;  // offset in the source buffer
  u32 len;
} slice;      // kind=STRING* and flags !TF_ESCAPED
```

It's used for every string without escapes, so that `lex_str` doesn't need a
case for raw strings. Only `lex_string` and `lex_str` use `v.len`.

The alternative is to keep `len`, and add a `TF_RAW` flag. `lex_str` would then
find the start of a raw string again, by skipping the opening `"""` and the
rest of its line if that's blank. That has the same result, but the rule for
the opening line is in two places.

**Recognizing it.** `case '"'` in `lex_next` checks whether `p[1]` and `p[2]`
are also `"`, which is safe because of `LEX_PADDING`. That's one more compare
for an ordinary string that isn't empty, and nothing for other tokens.
`lex_string` doesn't change otherwise. A `"` that ends a string after an
interpolation isn't seen by `lex_next`, so it can't be mistaken for the start
of a raw string.

**Scanning.** `lex_raw_string` uses `memchr` to find each `"`, then trims the
delimiter lines:

```
const u8* s = open + 3;
const u8* end = s;
for (;;) {
  end = memchr(end, '"', src.end - end);
  if (!end) {
    lex_error(ls, open, "Unterminated string.");
  }
  if (end[1] == '"' && end[2] == '"') {
    break;
  }
  ++end;
}
const u8* next = end + 3;  // where lexing continues

const u8* q = s;
while (*q == ' ') {
  ++q;
}
if (*q == '\n') {
  s = q + 1;
}
q = end;
while (q > s && q[-1] == ' ') {
  --q;
}
if (q[-1] == '\n') {
  end = q > s ? q - 1 : s;
}
```

`q[-1]` in the last test can be the newline that ended the opening line, when
there's nothing between the delimiters. The content is empty then, which is
why `end` can't be moved before `s`. The trimming was checked against the
table above in a separate program.

The checks for a carriage return, and for a newline when `interp_sp` isn't 0,
are each a `memchr` from `open` to `next`.

**Layout.** `lex_next` continues on the line with the closing `"""`, and
`lex_layout` only looks at the indentation after the next newline that it's
given. So the lines of the string and the indentation of the closing `"""`
don't affect blocks, and the rest of the statement can follow the string.
`lex_mark` and `lex_rewind` don't need changes, since there's no new state.
Lines and columns in errors are worked out from `loc`, so they don't change
either.

### Tools

Two tools read source by line. `misc/makedoc.py` would take a line of a raw
string that starts with `#` or `def` for documentation or a definition, which
only matters for `doc/*.luv` and the prelude. A formatter has to copy raw
strings exactly, including spaces at the ends of lines.

## Steps

Proposed 2026-12-21, for `$name`, `${expr}`, and `"""`. `=` and specs aren't
included. The tests pass after each step. `$` is accepted along with `\(`
from step 4 until step 6, so that the change to the lexer can be reviewed
separately from the converted tests.

1. **Scan strings with a `cclass` bit.** `lex_string` stops at `"`, `\`, a
   newline, a carriage return, and NUL by testing one bit. A carriage return
   in a string becomes an error (decided 2026-12-21), and also in a codepoint
   literal. Both are accepted now by mistake. Tests for both errors.
2. **Give `Token` a slice.** `v.len` is replaced with `start` and `len`. No
   change in behavior.
3. **Raw strings.** `lex_raw_string`, with tests for the table, the errors, a
   statement and a block after a multi-line string, and the line number of an
   error after one. `"""` is added to `fuzz_dict` in `misc/gen_ninja.py`, and a
   `luvRawString` region to `misc/vim/syntax/luv.vim`. The region isn't
   `oneline`, and is defined after `luvString` so that it has priority. The
   indent script already leaves a line alone if it starts in a group whose name
   ends in `String`.
4. **Accept `$name`, `${expr}`, and `\$`.** `$` gets the `cclass` bit,
   `pending_dedents` becomes `pending`, and `lex_rewind` doesn't restore
   `interp_stack` for a name. `rt_format_quoted_char` in `src/runtime.c` and
   `quoted_char` in `misc/interp.py` escape `$` in a `str`, but not in a
   codepoint. Tests cover each rule and error, and a comprehension whose
   element starts with `"$name`, which is rewound. The fuzzer's dictionary and
   the vim syntax get the new forms.
5. **Convert the source.** A script changes the prelude, the tests, the code in
   `doc/*.luv`, and `bench/gen_betterbench.py`. It writes `$name` where that's
   allowed and `${expr}` elsewhere. Expected columns in errors change where a
   string got shorter. A few nested strings are converted by hand. The
   betterbench input on the benchmark machine is regenerated before step 6, or
   the nightly history run would fail to parse it.
6. **Remove `\(`.** It becomes an invalid escape, with a test. The end of an
   interpolation is only checked for at `}`. The comments, the fuzzer's
   dictionary, and the vim syntax lose the old form.

The prose in `doc/` that describes `\(` is updated with the next batch of
changes to the manual. Steps 1 to 3 don't depend on `$name`. Steps 1, 4, and 6
are measured on the desktop.

## Format specs and `=`

```
"${x}"              # the default format
"${x:08x}"          # x formatted with the spec 08x
"${x=}"             # x=4: a label, then the debug view
"${a + b = }"       # a + b = 7: the label's spacing is copied from the source
"${x=:08x}"         # x=000000ff: the label, then the spec instead of the debug view
```

The combined form is Python's `f"{x=:08x}"`: with a spec, the value after
the label is formatted with the spec, not the debug view. `$name` can't have
either, so `"$x:"` and `"$x="` are `x` followed by text.

### Parsing `=`

A single `=` can't occur inside an expression. Assignment isn't an
expression ([D8](D08-expressions.md)), `==` is a separate token, and
designators (`.a=`, [D9](D09-calls.md)) are only inside call parentheses.
So `subexpr` stops at the `=`, and the interpolation accepts an optional
`TK_EQ` before `STRING_MID`/`STRING_END` or the spec. The
name-then-`=` rule that declares a local ([D6](D06-assignment-declares.md))
is only checked at the start of a statement, so it doesn't apply.

The label is the source bytes from the expression's first token up to and
including the `=` and any spaces after it, as in Python, where `{x=}` gives
`x=4` and `{x = }` gives `x = 4` (decided 2026-11-26). A formatter that
changed spacing inside `${ }` would change the program's output, so it has
to leave the inside of a `${...=}` alone.

### Parsing the spec

The spec starts with a `:`, as in Python (agreed 2026-12-21). A `:` at the
interpolation's own bracket depth can't be part of the expression, since
slices and dict literals are bracketed:

```
interp -> expr ['='] [':' SPEC]
```

A `c ? a : b` operator would conflict with this, but
[D8](D08-expressions.md) already leans against it. `,` would parse as well,
and was the leaning before, because `:` makes some specs busy
(`{x:>10:...}`). `:` is preferred because it's familiar.

The spec can't be lexed as ordinary tokens. `08x` is a malformed number,
`.2f` is an error, and `>10` is an operator. When the current token is the
`:`, the lexer hasn't read past it, so the parser can call a separate lexer
function that reads the raw bytes up to the `}`. `lex_next` doesn't need to
check for a spec. A spec can't contain `}`, `"`, or a newline, and spaces at
its end are trimmed (agreed 2026-12-21).

Python's nested replacement fields in specs (`{x:{width}}`) aren't
supported. A `$name` inside a spec could be added later.

## Formatting functions

Leaning (2026-12-21): before specs, add prelude functions such as
`${hex(n, 8)}`. They don't need new syntax, their widths can be computed at
run time, and they can be used outside of a string. The `str` that one
returns inside an interpolation is in the scratch arena, so it's freed at the
end. A spec on a builtin type would then be a call to the same code, checked
when compiling.

## `$format`

This can wait until a user type needs it.

The text after the `:` is passed to a `$format` method, as `__format__` is
in Python, so luv only defines spec rules for the builtin types.

Unlike Python, the spec is always a literal in the source, so:

- For builtin types, the compiler parses and checks the spec, and emits a
  call with the width, precision, fill and flags already decoded. The
  runtime never parses a spec, and `${n:08q}` on an `int` is a compile
  error.
- For user types, `$format` receives the spec as a `str`. It's only
  checked when it runs.

The signature should write to a sink rather than return a `str`, so that
`print` still allocates nothing (but see "`print` and a scratch arena",
which makes `print` allocate only in memory it gives back, so that
`$str` can return a `str`):

```
def $format(self, *Writer w, str spec)
```

`Writer` would be a prelude struct. The `print` path passes one that writes
to stdout. Interpolation outside `print` passes one that appends to an
arena string. The same writer would be used by `$str`, which would then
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
body runs in one of them. The manager's `$enter` picks the one that
isn't the current arena, saves its top and the current arena in the
manager, and makes it current. `$exit` puts the scratch arena's top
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
calls any `$str` there. At the end, interpolation copies the text
into the outer arena with `_str_dup`, and `print` writes it with one
call to `luv_write_stdout`:

```
label = "item: \(thing) \(n)"
=>
tmp = Arena.scratch()                   # a hidden slot
with tmp:
    StrBuilder b
    b.append("item: ")
    b.append(thing.$str())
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

- Everything that `$str` allocates and everything the builder leaves
  behind as it grows is in the scratch arena, so the outer arena gets
  exactly the bytes of the result. That costs a copy of the result.
  Building in the outer arena would leave the builder's old blocks there,
  since `$str`'s allocations would keep it from being at the top.
- `_str_dup` allocates exactly the length with `luv_alloc_resize`, so the
  copy ends at the top of the outer arena, and a `+=` on it right after
  grows in place. `finish` isn't needed, and `print` doesn't call it
  either, since the reset gives everything back.
- An interpolation inside a `$str` enters its own scratch manager,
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

### `$str`

`$str` returns a `str` in the current arena, and can be written
without thinking about arenas:

```
def str $str(self):
    parts = [str(x) for x in self.items]
    return ", ".join(parts)
```

Called from interpolation or `print`, its garbage is in the scratch arena,
and is given back when the interpolation or `print` ends. Called directly,
it leaves its garbage in the caller's arena, as any function that
allocates does. A `$str` doesn't need `Arena.scratch()` itself, which
is mostly for code that wants to give back its own temporaries.

`$str` can't keep the `str` it returns, since it may be in a scratch
arena. A `$str` that caches its text keeps its own copy in an arena of
its own, and returns `_str_dup` of it each time. That needs a long-lived
arena, which is [D23](D23-arrays-lists.md) step 7g's question.

Passing an `*Arena` explicitly, so that `$str` is given the arena its
`str` goes in, was the alternative (2026-12-03). It puts the lifetime in
the signature, but says the same thing as the current arena does, and
every `$str` would have to take the parameter.

## `$str` and the debug view

Decided 2026-12-05, for roadmap item 4 in
[implementation steps](implementation-steps.md).

There are two views of a value. `$str` is the display text, and the
debug view (below) is the unambiguous text for developers. There's no
third method like Python's `__repr__`, which would mostly overlap the debug
view. Until the debug view exists, only `$str` is implemented.

- `\(x)`, `print x`, and `str(x)` use `$str`. `str(x)` is the same as
  `"\(x)"`.
- A struct without `$str` is an error. A view generated from a struct's
  fields needs tables or code for every type, so it will be opt-in, per
  type or with a global flag, rather than a default.
- A `$str` that converts `self` to a `str` calls itself until the stack
  overflows. It isn't checked, as other accidental recursion isn't.
- A pointer is shown as its address (`0x7ffd5c3a1e40`), or `null`. It's
  never followed, so values can't form cycles, and nothing has to guard
  against them. The pointee is shown with `"\(*p)"`.
- Containers show each element's debug view: `[1, 2]`, `["a, b", "c"]`.
  Until the debug view exists, the prelude's containers use a
  prelude-only `_debug_str(x)`, which is a `str` quoted and escaped as a
  luv literal, and `"\(x)"` for every other type. A struct in a list is
  shown with its `$str`, so one whose text contains `", "` is
  ambiguous there until it has a debug view. When the debug view exists,
  `_debug_str` becomes it, and the containers don't change. A fixed array
  is shown through its `Slice`, since arrays can't have methods. An element
  type without `$str` is reported where the container is converted,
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

`${x=}` shows a debug view of the value. For scalars that's the obvious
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
`Serializer`. The text for `${x=}` is produced by one built-in sink, and an
embedder supplies another, for example as a struct of function pointers
with the C ABI. Nothing is allocated in between, and the generated code for
a struct is the same whichever sink it's given.

Open: the name of the overriding method (`$debug`?), and how a type or
a build opts in to the generated view. `print` of a struct with no
`$str` is an error, rather than the debug view (2026-12-05).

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
