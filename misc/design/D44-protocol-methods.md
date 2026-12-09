# D44 Protocol methods

Written 2026-12-07 as an open note, with a leaning added the same day
([Leaning](#leaning)). Updated 2026-12-09 with what's been implemented
since, and what changing would cost ([Cost](#cost-of-changing)).
**Decided 2026-12-09:** the `$` sigil, as part of the name, with the steps
in [Steps](#steps). The ownership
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
| `__iter_ptr__` | `for` over pointers to the elements | implemented |
| `__enter__`, `__exit__` | `with` | implemented ([D38](D38-defer.md)) |
| `__len__` | `len(x)` | implemented |
| `__str__` | interpolation, `print` | implemented ([D35](D35-interpolation-formatting.md)) |
| `__eq__` | `==` and `!=` on structs | implemented |
| `__contains__` | `in` | implemented ([D45](D45-dict.md)) |
| `__hash__` | `hash(x)`, `Dict` keys | implemented ([D45](D45-dict.md)) |
| `__index__` | `[]` on a struct | implemented. Takes `*self` and returns a pointer |
| `__copy__` | `copy(x)` | implemented ([D23](D23-arrays-lists.md)) |
| `__add__` | `+` | only for `str`. `+` on other structs isn't dispatched |
| `__lt__` and the other comparisons | `<` etc. | planned ([D22](D22-methods.md)) |
| `__format__` | interpolation with a spec | leaning ([D35](D35-interpolation-formatting.md)) |

The signatures of all of them are checked where they're defined
(`check_for_special_methods` in parser.c), not where they're used, since
any method with one of these names is special.

They're of two kinds:

- **Named protocols**, used by a statement or a builtin function: `iter`,
  `iter_ptr`, `next`, `enter`, `exit`, `len`, `str`, `copy`, `contains`,
  `hash`, and `format`.
- **Operators**: `==`, `<`, `+`, and the rest, and `[]`. Only `==` and `[]`
  are implemented for user types, and `+` for `str`, so most operator
  overloading is still unbuilt.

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
  use sites, which can be inside a generic instance. Today's checks at the
  definition would have to move.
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
name is ambiguous: `proto [](...)` starts like the slice type `[]T` until
the token after `]`. Directly before the name, the word ends the optional
return type, so `def *V proto [](*self, K key)` is LL(1). That placement
is longer to write, but has no ambiguity.

A sigil before the name is the same placement with one character:
`def Vec $+(self, Vec o)`, `def bool $next(*self, *Token out)`,
`def *V $[](*self, K key)`. It reserves no word, and it's close to what a
dunder is, with the closed set and the operator spellings added. `@` is
taken by pointer indexing (`p@[i]`), and `%` is the remainder operator, so
`x %next` would be ambiguous. `$` isn't used by the lexer. A sigil is
harder to search for and to say.

`[]=` isn't needed. `__index__` returns a pointer to the element, as C++'s
`operator[]` returns a reference, so reads, writes, and `d[k] += 1` all use
it. `Dict`'s `__index__` adds a missing key with a zero value, and reading
without adding is an ordinary method, `get(key, default)`. So `[]` is the
only indexing operator in the set.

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
describes what kind of method it is. A word is better as a modifier after
`def` than in place of it, both for the ambiguity above and because it reads
as what it is, a kind of `def`. By the same reasoning `foreign` would be
`def foreign`.

## Leaning, then decided

The sigil, with `$` part of the name rather than a prefix the parser
reads. The lexer makes `$` followed by an identifier, or by an operator from
the closed set, one name token, matching the longest operator first (`<=`
before `<`). Two questions decide it over `hook`.

**Calling a hook directly.** Generic code doesn't need to, so there's no
wrapper like `add()`. The operator is the generic call: `a + b` in an
instance is the builtin `+` with `T = int` and the hook with `T = Vec`, and
`copy(x)`, `len(x)` and `hash(x)` are the builtins for the named hooks.
Calling one directly is still useful: an iterator driven by hand, as a
prelude `zip` would (`while a.$next(&x) and b.$next(&y)`), one hook calling
another type's, or a hook as a function value
([D42](D42-function-pointers.md)). As a name, `$+` is spelled the same at
its definition, in a call (`v.$+(w)`, `it.$next(&x)`), as a value
(`Vec.$+`), in errors ("Vec has no $+."), and in symbols (`@Vec.$+`), as
Python's `__add__` is nameable. With `hook`, named hooks are callable as
plain methods, but an operator has no spelling in a call, and would need
something like `v.+(w)`.

**A hook and a method with the same name.** `hook next` reads as a tag on
`next`, so it has to share the namespace of plain methods, and a type can't
have both. A lexer with `Token next(*self)` can't also be iterable without
renaming one of them. In separate namespaces, there'd be two methods spelled
`next` on one type, and `p.next()` could only reach one of them. `$next` is
a different name from `next`, so both can exist, as `__next__` and `next` do
in Python, and the spelling shows which one is meant.

As a name token, `def *V $[](*self, K key)` has no ambiguity at all,
since a name can't start a type. Nothing modifies `def`, so the `def foreign`
question doesn't come up. The costs are the operator set in the lexer, names
that are harder to search for, and the odd look of `a.$+(b)`, which should
be rare.

## Cost of changing

Counted 2026-12-09:

- 13 dunder names are in use: `__enter__`, `__exit__`, `__iter__`,
  `__next__`, `__str__`, `__len__`, `__copy__`, `__contains__`,
  `__iter_ptr__`, `__eq__`, `__hash__`, `__index__`, and `__add__`.
- The prelude defines 37 of them.
- 83 of the 885 test files mention one, about 280 times in all, most of them
  `__enter__`/`__exit__` (107) and `__iter__`/`__next__` (73).
- The compiler has them as `Ctx.name___*__` names, and about 28 error
  messages spell them out, most in `check_for_special_methods`. The manual
  (`doc/`) has one file that mentions them.

The rename itself is mechanical, one protocol per piece, and test updates
can be scripted. The parts that aren't are the lexer's name token for the
sigil (or the word, for D), operator spellings in errors and symbols, and
B's move of signature checks to use sites. Since most operators aren't
implemented yet, choosing their spelling now costs the least it ever will.

IL symbols already use `$`, to join a nested function to its enclosing one
(`@main$inner`), and IL text uses it for slots (`$3`). With the sigil, a
method's symbol would be `@Vec.$next`, and a function nested in it
`@Vec.$next$helper`. That's unambiguous, since identifiers can't contain
`$`, but it's crowded, and the nested separator could change.

## Decision

The sigil. Three things decided it:

- Python's names promise Python's meanings, and several of ours differ.
  Python's `__index__` converts to an integer, and its hook for `[]` is
  `__getitem__`. Its `__next__` returns the value and raises at the end,
  where ours returns `bool` and writes through pointers. Its `__copy__` is
  a shallow copy in the `copy` module, and its `__exit__` takes exception
  details. Only `__add__`, `__eq__`, `__len__`, `__contains__`, `__hash__`,
  and `__str__` mean roughly what a Python reader expects.
- An operator is named by its own punctuation, `$[]` and `$+`, so there's
  no table from operators to names to remember. Named protocols have no
  punctuation, and `$next` is the word without the underscores.
- `$` is mostly in definition headers. A body uses the operators
  themselves, also in generic code, and calls by name, like `it.$next(&x)`,
  are rare. `on Dict{K, V} def *V $[](*self, K key):` is the densest it
  gets.

## Steps

Each step is its own piece, and keeps `m d test` passing.

1. **IL symbols stop using `$`.** A nested function's symbol joins it to
   its enclosing function with `` ` `` rather than `$` (`` @main`inner ``),
   so that `$` only starts a protocol method's name. That's the separator
   in `il_dump_sym_name` and the text in [D40](D40-mangling.md). No test
   checks symbol text, so only the dump changes.
2. **The lexer's `$` names.** A closed list, `PROTOCOLS(X)` in luvr.h,
   with `X(name, spelling)`, gives each protocol method:
   `X(iter, "$iter")`, `X(iter_ptr, "$iter_ptr")`, `X(next, "$next")`,
   `X(enter, "$enter")`, `X(exit, "$exit")`, `X(len, "$len")`,
   `X(str, "$str")`, `X(copy, "$copy")`, `X(contains, "$contains")`,
   `X(hash, "$hash")`, `X(eq, "$==")`, `X(index, "$[]")`, and
   `X(add, "$+")`. The comparisons and other operators are added when
   they're implemented. The list gives `Ctx` its `name_Dnext`,
   `name_Deq`, and the rest, interned with the `$`, so `$next` and `next`
   are different names.
   - The lexer reads `$` followed by an identifier or by operator
     characters as one `TK_PROTOCOL` token, matching the longest spelling
     in the list (`$[]` rather than `$[`). A spelling that isn't in the list
     is an error: "'$foo' isn't a protocol method." `$str` is lexed whole,
     so the `str` keyword doesn't get in the way.
   - The parser takes `TK_PROTOCOL` only as a method's name in
     `on T def ...`, and after `.` (`it.$next(&x)`, `Vec.$+`). Since it's
     its own token kind, a local, parameter, field, or plain function named
     `$next` is already an error, as any non-name is there.
   - grammar.md gets the token and the two places it's used.
   - Tests: a definition and a call for each spelling, the error for a
     spelling that isn't in the list, and the errors for `$next` used as a
     plain function, local, or field.
   - Nothing uses the `$` names yet. The dunders still work, since they're
     ordinary `TK_NAME`s.
3. **One protocol, or one group, per piece.** Each piece switches
   `name___x__` to `name_Dx` in the compiler (the checks in
   `check_for_special_methods`, the calls, and the error messages), the
   prelude's definitions, and the tests, with a script for the tests. A
   doc/ file that defines one has to change in the same piece, because
   `m d doc` runs its examples. Groups that are checked together move
   together: `$iter`, `$iter_ptr`, and `$next`, since a type can't have both
   `$iter` and `$next`, and `$enter` and `$exit`. In order, smallest first:
   `$len`, `$str`, `$hash`, `$contains`, `$copy`, `$==`, `$+`, `$[]`, then
   the iteration group, then `$enter` and `$exit`, which have the most
   tests.
4. **After the last one,** a method named `__next__` is an ordinary method
   again, with nothing special to check, and the special names are only in
   `PROTOCOLS`. D44's table and the manual use the new names.

## Open

- Interpolation's protocol, which is a question for
  [D35](D35-interpolation-formatting.md) rather than about spelling. `$str`
  makes a `str` for `\(x)`. D35 leans to a second protocol, `$format`,
  that's passed the spec in `\(x, 08x)` for a user type. Whether that's
  added, and whether `$str` then becomes `$format` with an empty spec,
  changes which names are in `PROTOCOLS`, but not how they're spelled.
