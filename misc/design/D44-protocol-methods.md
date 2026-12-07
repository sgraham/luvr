# D44 Protocol methods

Written 2026-12-07 as an open note. Nothing here is decided. The ownership
work ([D43](D43-ownership-spread.md), implementation-steps item 6) keeps
`__copy__`, and the dunders stay as they are until this is settled.

Methods that the compiler calls are spelled as Python's dunders:
`__iter__`, `__add__`. Dunders are tolerated rather than liked. They're a
lexer and parser concession, because `on str def str +(self, str other)`
doesn't parse easily. Adding `copy()` raised the question of why a container
author writes `__copy__` when users would rather call `xs.copy()`, and that
leads to whether any of the dunders can go away.

## What the compiler calls

| method | called by | status |
|---|---|---|
| `__iter__`, `__next__` | `for` | implemented ([D33](D33-iteration.md)) |
| `__enter__`, `__exit__` | `with` | implemented ([D38](D38-defer.md)) |
| `__len__` | `len(x)` | implemented |
| `__str__` | interpolation, `print` | implemented ([D35](D35-interpolation-formatting.md)) |
| `__eq__` | `==` | implemented for `str` |
| `__add__` | `+` | implemented for `str` |
| `__copy__` | `copy(x)` | ownership, item 6 ([D23](D23-arrays-lists.md)) |
| `__lt__` and the other comparisons | `<` etc. | planned ([D22](D22-methods.md)) |
| `__contains__` | `in` | planned with `Dict` |
| `__hash__` | `Dict` keys | planned with `Dict` |
| `__getitem__`, `__setitem__` | indexing a user type | planned with `Dict` |
| `__format__` | interpolation with a spec | leaning ([D35](D35-interpolation-formatting.md)) |

They're of two kinds:

- **Named protocols**, used by a statement or a builtin function: `iter`,
  `next`, `enter`, `exit`, `len`, `str`, `copy`, `contains`, `hash`, and
  `format`.
- **Operators**: `==`, `<`, `+`, and the rest, and `[]`.

A builtin function is needed for some of these regardless of spelling,
because generic code has to apply them to any `T`. `copy(x)` of an `int` is
a plain copy, and `int` has no methods. Also, `.` dereferences pointers, so
with `T = *List{int}`, `x.copy()` would copy the list rather than the
pointer. `copy(x)`, `len(x)` and `hash(x)` don't go through `.`.

## A. Keep dunders

What's implemented now. The name carries the information that the method is
special, and anything with the name is special. Accidental matches can't
happen, because nobody names an ordinary method `__next__`. Typos
(`__nxt__`) are ordinary methods and aren't reported.

## B. Plain names

A builtin function or statement calls the method of the same name:
`copy(x)` calls `x.copy()`, `len(x)` calls `x.len()`, `for` calls `iter` and
`next`. The rule explains itself, and protocol methods are callable by their
names (`xs.copy()`). Operators stay dunders, so the rule for users is
"dunders are operators".

- Common names have other meanings. A lexer's `Token next(*self)` or a game
  state's `enter(*self)` would be taken as the protocol. Signatures would
  have to be checked where a protocol uses the method rather than where it's
  defined, so `Parser.next` is fine until `for t in parser`. Errors move to
  use sites, which can be inside a generic instance.
- `str` is a keyword, so a method can't be named `str`.
- An iterator can't have both a `next` field and a `next` method.

## C. A token per operator

`op+`, `op==`, `op[]` as single tokens, for operators only. `op` on its own
stays an identifier, but the lexer has to join `op` with an operator
character that follows it directly, so `op+1` and `op==x` for a variable
`op` lex differently from `op + 1`. It's tedious to read, and it leaves the
named protocols as they are.

## D. A word that marks a protocol method

A method that the compiler calls is marked at its definition, either in
place of `def`, or between the return type and the name:

```
on Parser proto bool next(*self, *Token out):    # in place of def
on Parser def bool proto next(*self, *Token out): # before the name
on Vec def Vec proto +(self, Vec o):
on List{T} def List{T} proto copy(self):
```

- It's an explicit opt-in, so there are no accidental matches.
  `def Token next(*self)` is an ordinary method, and only a marked `next` is
  the protocol. Signatures are still checked at the definition.
- The names are a closed set. A marked `nxt` is "'nxt' isn't a protocol
  method."
- Named protocols and operators are declared the same way.
- After the word, the parser takes a name or an operator from the set, so
  `str` as a keyword isn't a problem: `def str proto str(self)`.
- Marked named methods are ordinary methods too, so `xs.copy()` and
  `it.next(&x)` work. Operators aren't callable by name. Internally the
  method tables can keep dunder-style names for operators, so lookups barely
  change.
- `str(x)` could call the `str` protocol, which matches the builtin
  function rule from B.
- A keyword is reserved, and there are two kinds of method definitions. The
  difference is a real one that's only a naming convention now.

**Placement.** In place of `def`, the choice after `on RECEIVER` is `def`,
`foreign` or the word, but a protocol with no return type and an operator
name is ambiguous: `proto []=(*self, int i, T v)` starts like the slice type
`[]T` until the `=`, three tokens in. Directly before the name, the word
ends the optional return type, so `def proto []=(...)` and
`def T proto [](self, int i)` are both LL(1). That placement is longer
to write, but has no ambiguity.

A sigil before the name is the same placement with one character:
`def Vec $+(self, Vec o)`, `def bool $next(*self, *Token out)`,
`def $[]=(*self, int i, T v)`. It reserves no word, and it's close to what a
dunder is, with the closed set and the operator spellings added. `@` is
taken by pointer indexing (`p@[i]`). `$` and `%` are free. A sigil is
harder to search for and to say.

`[]=` might not be needed at all. If `[]` returns a pointer to the element,
as C++'s `operator[]` returns a reference, then reads, writes, and
`d[k] += 1` all use it. `Dict` still needs a reading `[]` that doesn't
insert a missing key, so this probably becomes two named protocols rather
than one operator.

### Words

What the word should say is that the language calls this method, not only
that it's defined for the type. `impl` reads as implementing any method.

| word | notes |
|---|---|
| `proto` | short for protocol. Clear once known, a little opaque at first. |
| `protocol` | clear, long for something written on one line. |
| `hook` | says that the language calls in. Short, and rare as an identifier. |
| `special` | Python's own term ("special method names"). Long. |
| `magic` | Python slang for dunders. Suggests hidden behaviour. |
| `op` | reads well for operators and oddly for `next`, and reserves `op`, which compilers use. |
| `operator` | C++'s. Odd for `next` and `copy`. |
| `builtin` | reads as something the compiler provides, the wrong direction. |
| `trait` | suggests trait declarations, which luvr doesn't have. |
| `impl` | reads as implementing any method. |
| `for` | an existing keyword, so nothing new is reserved. `def bool for next(...)` doesn't read well, and `for` already has a meaning at statement starts. |
| `as` | existing. `def Vec as +(self, Vec o)` reads as "def Vec, as +". Weak for `next`. |
| sigil `$` | as above. |

`hook` and `proto` read best. `hook` describes what happens, and `proto`
describes what kind of method it is.

## Open

- A, B, D, or D's sigil form. Leaning D before the name, or the sigil.
- The word.
- Whether `[]` returns a pointer, and what `Dict`'s reading `[]` is called.
- Interpolation's protocol: `str` alone, or `format` with a spec
  ([D35](D35-interpolation-formatting.md)).
- Moving every dunder over is its own step in small pieces, one protocol at a
  time, with `__copy__` among them.
