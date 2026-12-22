# D55 Attempted real code: what luv-format needed

Opened 2026-12-22. `luvformat.luv` (on the `formatter` branch) is the first
program of any size written in luv, at about 1,560 lines. This lists
everything that got in the way, so that each one is either fixed or
deliberately left alone. When one is settled, change its status here and
link to where it was decided.

Every example was checked against `luv il` and `interp.py` at c63ba3b plus
the `formatter` branch's prelude additions.

## Summary

| # | Finding | Already covered by | Status |
|---|---|---|---|
| 1 | [Changing a collection inside `print` or `${}` corrupts it](#1-changing-a-collection-inside-print-or--corrupts-it) | [D23](D23-arrays-lists.md) step 8's misuse list, [D35](D35-interpolation-formatting.md) | **fixed** for `print` and `${}`, **open** for an explicit `with` |
| 2 | [No forward references](#2-no-forward-references) | [D11](D11-forward-refs.md), decided | **not built** |
| 3 | [No enums](#3-no-enums) | only the syntax, in [D18](D18-future-syntax.md) | **open** |
| 4 | [No `switch`](#4-no-switch) | nothing | **open** |
| 5 | [No multiple return values or error type](#5-no-multiple-return-values-or-error-type) | [D5b](D05-decl-vs-expr.md), deferred "until real code needs it" | **open** |
| 6 | [No `u8` character literal](#6-no-u8-character-literal) | [D13](D13-literals.md), which makes `'x'` a `codepoint` | **open** |
| 7 | [Dicts can't be constants](#7-dicts-cant-be-constants) | [D34](D34-constant-data.md) covers other constant data | **open** |
| 8 | [Functions that never return](#8-functions-that-never-return) | nothing | **open** |
| 9 | [`List` isn't converted to `Slice` in a call](#9-list-isnt-converted-to-slice-in-a-call) | `misc/todo.txt` | **open** |
| 10 | [A declaration in a loop needs a value](#10-a-declaration-in-a-loop-needs-a-value) | [D48](D48-uninitialized-locals.md), decided | works as decided |
| 11 | [No ternary](#11-no-ternary) | [D8](D08-expressions.md), decided | works as decided |
| 12 | [Missing library functions](#12-missing-library-functions) | "useful stdlib" in `misc/todo.txt` | **open** |

1 was the most important, because it's the only one that gave wrong results
without an error. 2 and 3 had the most effect on how the program is
structured. The rest are inconveniences.

## 1. Changing a collection inside `print` or `${}` corrupts it

```
on Lexer def int add(*self, int x):
    self.toks.append(x)
    return len(self.toks)

print lexer.add(1)
print lexer.toks[0]         # garbage
```

The expressions in a `print` or an interpolation are evaluated with a scratch
arena current. If `append` has to allocate, the list's new storage is in that
arena, and it's released at the end of the statement. The list is left
pointing at it.

This is on D23's misuse list, with `"${count_after_adding(xs, 1)}"` as the
example. What's new is how easy it was to do by accident, and how ordinary the
code looks:

- `print read_file_to_string(path, &text)` leaves `text` pointing at released
  memory. This is how it was found, in the first test of that function.
- `print groups["a"]` corrupts an empty `Dict`. It looks like it only reads,
  but `$[]` inserts a missing key ([D45](D45-dict.md)), and the first insert
  allocates the table. The next use of `groups` can trap, or read garbage.
- Whether it goes wrong depends on whether that call had to allocate, so
  adding a `print` while debugging can break a program that worked, and only
  for some inputs.

The other entries on the misuse list need a `with` that the author wrote. Here,
nothing in the source shows that an arena changed.

These are the options. A is done (2026-12-22, see
[D35](D35-interpolation-formatting.md)):

- **A. Evaluate the expressions in the current arena**, and make the scratch
  arena current only for building the text, which includes the calls to `$str`.
  All of the examples above work with this. What the expressions allocate, such
  as the result of `a + b`, stays in the current arena, as it does in any other
  statement.
- **B. Keep a collection in the arena it first allocated in**, as planned in
  D23 step 8. This fixes growing a list, in `with Arena.scratch():` as well.
  It doesn't fix the first allocation, so an empty list or `Dict` would still
  be wrong, and so would a `str` assigned through a pointer.
- **C. Detect it in a debug runtime.** The debug fill already makes the values
  look wrong, but nothing traps when they're read.
- **D. Go back to `malloc` and `free`**, or some other redesign, if it stays
  too hard to see what's happening. No arena is ever current, so this can't
  happen. The cost is that every temporary `str` needs an owner that frees it,
  including the ones in the middle of an expression, and the mistakes become
  leaks, double frees, and uses after a free.

A and B fix different cases, so doing both is possible.

How much has to change depends on whether the problem is arenas, or only that
`print` and `${}` change the arena without showing it. What's known so far
(2026-12-22):

- If each expression is assigned to a local first, and the local is printed,
  all of the examples above work. That's the order that A evaluates them in.
- With A, the arena is only changed by a `with` in the source, other than
  while `$str` runs. `$str` can only take `self` by value, so it can't change
  the collection that's being printed, except through a pointer.
- The formatter has one `with Arena.scratch():`, and it didn't cause any bugs.
  That's too little to show that the explicit form is safe. The rest of D23's
  misuse list still applies to it, and none of those mistakes trap.

Results of A, which evaluates the operand of `print` and `str()` before the
scratch arena is entered, and makes the outer arena current again around each
piece of an interpolation:

- Temporaries are no longer freed at the end of a `print`. Bytes left in the
  current arena by each one:

  | Statement | Before | With A |
  |---|---|---|
  | `print i` | 0 | 0 |
  | `print str(i)` | 0 | 8 |
  | `print "item ${i} of ten"` | 0 | 16 |
  | `print [i]` | 0 | 8 |
  | `print "a" + str(i)` | 0 | 16 |

- These are still silently wrong with A, since they come from a `with` in the
  source. In each one the body is `with Arena.scratch():`, and the variable is
  from outside it:
  - `xs.append(1)`, when it has to allocate. It works if there's already
    room, so it can pass small tests.
  - `s += "b"`.
  - `return "a" + "b"`.
  - `log.add(name)`, where `add` appends to a list in `log`.
  - `with keep: xs.append(name)`, where `name` was built in the body. The list
    is in the right arena, but the text isn't.
- A `Slice` or pointer into a list is still left behind when the list grows,
  with or without an arena. That's a separate problem, and is in
  [D23](D23-arrays-lists.md).

The next real program should use more explicit arenas. If the mistakes on the
misuse list happen there too, that's the evidence for a redesign.

## 2. No forward references

The layout code is recursive: an expression contains brackets, which contain
expressions. That's six functions in a cycle. A function can't be called
before it's defined, so `place_expr` is passed in and stored in a field, and
is called through it:

```
struct Layout:
    ...
    def int(*Layout, int, int, Place) place_expr_func
```

[D11](D11-forward-refs.md) already decided how this will work (skim on first
miss), and it's step 4 of the [implementation steps](implementation-steps.md).
D11 found no mutual recursion in the luv60 tests. This is an example of a
program that needs it, and a parser would be the same.

It also affects the order of the file. Everything has to be written from the
bottom up, with `main` last.

## 3. No enums

There are 31 token kinds and 12 precedences, all numbered by hand:

```
T_NAME = 1
T_TYPE = 2
...
```

- Adding one in the middle means renumbering, and nothing reports a duplicate.
- They're all `int`, so a precedence can be passed as a token kind.
- They print as numbers, which makes debugging output hard to read.

[D18](D18-future-syntax.md) notes that `Color.RED` is LL(1), but there's no
design. Questions for one: whether it's a distinct type or only named
constants, the underlying type (a `u8` field is wanted for tokens), whether
`$str` gives the name, and how flags like the `CLASS_` constants, which are
combined with `|`, are written.

## 4. No `switch`

`kind == T_IF or kind == T_ELIF or ...` is common, and the longest has eight
comparisons. The lexer's main loop and `annotate()` are long `if`/`elif`
chains on one value.

`kind in [T_IF, T_ELIF]` works today and is shorter, but the formatter doesn't
use it. It allocates the list in the current arena each time it's evaluated, then calls
`$contains`. Compiling `in` with a list literal on its right to comparisons
would fix that, and might be enough without a `switch`. With enums, a `switch`
could also report cases that aren't covered.

## 5. No multiple return values or error type

`read_file_to_string` has to return both a string and whether it worked:

```
str text
if not read_file_to_string(path, &text):
```

It's usable, but the result has to be declared first, nothing makes the caller
check the `bool`, there's no reason given for the failure, and the pointer is
what led to finding 1. [D5b](D05-decl-vs-expr.md) was deferred until real code
needed it, together with a `!T`/`try` error type.

The formatter itself has only one other case, a range of tokens, where a small
struct (`ExprRange`) was fine. Its errors all print a message and exit. So
this is more evidence for an error type than for multiple return values.

## 6. No `u8` character literal

Indexing a `str` gives a `u8`, and `'x'` is a `codepoint`, so they can't be
compared:

```
s[i] == '\n'                # Can't compare u8 and codepoint.
s[i] == cast u8('\n')
```

There are 22 of these casts, 9 of them to define constants such as `NEWLINE`.
Any lexer has this problem. Options:

- **A.** Let a codepoint constant below 0x80 convert to `u8`, as an untyped
  integer constant does if it fits. That's safe for ASCII, since the byte
  and the code point are the same.
- **B.** A suffix, `'x'u8`, like `97u8`.
- **C.** Leave it, and iterate over codepoints instead of bytes where possible.

## 7. Dicts can't be constants

`KINDS = {"and": T_AND, ...}` is an error ("A dict can't be a constant yet."),
so the keyword and operator tables are empty globals that are filled in by
`init_tables()`, which `main` has to remember to call. A constant array works.

A constant `Dict` needs its table laid out at compile time, which means that
the compiler has to compute the same hashes as the prelude. Running an
initializer before `main` is the other way, but raises the question of order
between modules.

## 8. Functions that never return

`fail()` prints a message and calls `exit(1)`, but the compiler doesn't know
that the code after it can't be reached:

```
def int f(int x):
    if x == 1:
        return 2
    fail("no")              # Missing return at the end of a function
```

`check false` at the end is the same error. The formatter only avoided this by
how it's arranged. Options are a return type that means it never returns, and
treating `check false` as the end of a block, which would at least give a way
to write it.

## 9. `List` isn't converted to `Slice` in a call

A function that only reads a list has to choose between taking `*List{Tok}`
and being called with `&toks`, or taking `Slice{Tok}` and being called with
`toks[:]`. The formatter mostly takes `*List{Tok}`, which also allows the list
to be changed, so the signature doesn't show that it's only read. This is
already in `misc/todo.txt`.

## 10. A declaration in a loop needs a value

`Layout as_is` in a loop is an error, and `as_is = Layout()` is what works.
It's as decided in [D48](D48-uninitialized-locals.md), and it's easy to follow
once it's known.

## 11. No ternary

It was missed in a few places, all of this form:

```
tail = 0
if has_comma:
    tail = 1
```

[D8](D08-expressions.md) leaned towards none for now. This isn't strong
evidence for changing that.

## 12. Missing library functions

Added on the `formatter` branch, in the prelude until there's a stdlib:
`read_file_to_string`, `write_stdout`, `write_stderr`, `program_args`, `exit`,
`List.pop`, and `Slice.to_list`.

Written in the formatter, but useful in general:

- Appending a number of spaces to a `StrBuilder`, or repeating a `str`.
- Removing trailing whitespace from a `str`.
- Testing for a prefix at a position. A slice past the end of a `str` traps, so
  the comparison needs a `min()` with the length.
- Classifying characters (digit, letter, and so on).
- Counting the code points in a `str`, for its width.

## What worked well

- Structs, methods, `List`, `Dict`, slices, and interpolation were enough for
  the whole design, with nothing worked around apart from the above.
- Most mistakes were compile errors, with messages that made the fix clear.
- `with Arena.scratch():` around each line, with `clone_to()` for the
  result, was all the memory management that was needed.
