# D18 Things that are easy to make non-LL(1) by accident (future syntax)

| Future feature | Trap | LL(1)-safe form |
|---|---|---|
| Methods without `on` | `def Stuff.method()` vs. `def mod.Type func()` needs 2–3 tokens | keep `on T def name(self...)` |
| Generics | `List<int>` vs. less-than, `List[int]` vs. indexing | `{}` ([D21](D21-generics.md)): `{` after a name or type always opens type arguments. This works only because of [D4](D04-types-vs-values.md) |
| Function types | `def int(int)` in type position, return type first as in a definition ([D42](D42-function-pointers.md), 2026-12-05) | At statement start, `def` and an optional return type are consumed, then a name means a definition and `(` means a function type |
| Prefix deref | `*p = 1` vs. `*int p` | decide after the operand ([D5](D05-decl-vs-expr.md), [D37](D37-dereference.md)) |
| Tuples / parenthesized targets | `(a, b) = ...` | don't add. Use [D5b](D05-decl-vs-expr.md)'s `a, b = ...` |
| Decorators | `@name` before `def` | `TK_DECORATOR` token, LL(1) prefix |
| Unchecked index | `p@[i]` ([D23](D23-arrays-lists.md) 5d) also uses `@` | `@[` is one token, and only follows an operand. A decorator's `@name` only starts a statement |
| Enums | `Color.RED` | `TYPENAME '.' NAME` in expression position, which `VTYPE` handles |
