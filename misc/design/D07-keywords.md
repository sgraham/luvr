# D7 Keywords vs. builtin names

luv60 reserves many words (`fmt` is now dropped, [D13](D13-literals.md)): `print len range fmt sizeof offsetof alignof
typeof cast check alloc del relocate typeid`, plus about 18 type names. Each
keyword is one less identifier and one more interned "reserved" entry, but it
costs nothing at runtime. The question is which ones need **special syntax**:

| Word | Special syntax? | Recommendation |
|---|---|---|
| builtin types (`int`, `u8`, `str`, ...) | yes: they start type FIRST sets ([D5](D05-decl-vs-expr.md)) | keyword |
| `print` | `print expr` without parens | keyword statement (or make it a function and drop the rule; **user's call**) |
| `cast` | `cast T(x)`: a type, then a parenthesized operand | keyword. **Decided: required parens**, like `sizeof(...)`. Plain `T(x)` can't work for all types in expression position (`[4]int(x)` vs. a list literal), so the `cast` keyword is what enables types there. With parens, there's no precedence rule, and `cast i64(x) * -1` vs. `cast i64(x * -1)` is explicit. A long operand wraps inside the parens (these parens are required syntax, not grouping, so [section 9](formatter.md) rule 2 is unaffected) |
| `sizeof`, `alignof` | take a type **or** an expression | keyword. First token decides: builtin type or `*` → type. Literal, `(`, `-`, `not`, `&` → expression. `NAME`/`TYPENAME` → [D5](D05-decl-vs-expr.md) postfix chain, then `VTYPE` → type, otherwise expression (`Stuff(1)` has the same size as `Stuff` anyway). `[`/`{` → **always type** (fixed rule, still LL(1)). `sizeof(([1,2]))` forces an expression. No `sizeof_expr` keyword needed |
| `typeof` | takes an expression, **produces a type** | **removed** (2026-12-08). It was a keyword and a type-starting token (`typeof(x) y = ...`, `sizeof(typeof(e))`), but it was never given a type. It may come back with `__debug__` and related features |
| `offsetof` | `(type, field)` | keyword, type only |
| `new` | `(type)` or `(expr)`, like `sizeof` | **not a keyword** (2026-12-04). It was one from 2026-11-30 ([D23](D23-arrays-lists.md)). As a builtin name like `len`, a static method can be called `new`, as in `Arena.new()`, since a method is only looked up after `.`. A local, parameter, or module function named `new` hides the builtin in its scope, as for `len` |
| `check`, `pass`, `global`, `with`, `on`, `foreign`, `struct`, `import`, `elif` | statement introducers | keyword |
| `len`, `range` | no, ordinary call syntax | **not keywords**. Resolve as builtin symbols in the global scope (compile-time intrinsics). (`fmt` is dropped in favour of `\(expr)` interpolation, [D13](D13-literals.md)) |
| `max`, `min` | no, ordinary call syntax | **not keywords** (2026-12-08), builtins like `len`. Two or more numbers, combined pairwise with the same type rules as arithmetic, so untyped constants adapt and mixed types are an error. Constants fold. For floats, a NaN argument gives NaN and `0.0` is greater than `-0.0`, IEEE 754-2019's `maximum` and `minimum`, as in Go. Each pair is one IL `MAX`/`MIN` (`UMAX`/`UMIN` for unsigned). Python's form for an iterable is left to methods (`xs[:].max()`), with `List.sort`, once there's `__lt__` |
| `true false null` | literals | keyword |
| `in`, `not`, `and`, `or`, `as` | operators | keyword. (Lua 4 avoided making `in` reserved with a "dirty" check, `lparser.c:873`. We don't need that.) |
