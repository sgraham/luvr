# D41 Struct padding (goal, survey done)

Written 2026-11-30. The goal is for every struct to be explicit about its
padding: fields in decreasing order of alignment so that holes fill in by
default, and an explicit `pad_` field (as `Token.pad_` already has) for
anything left over. Then `-Wpadded` can go into the cflags, and with
`-Werror` a new hole fails the build. It's for tidiness more than size or
speed, so a reorder that measurably costs performance isn't done.

## Survey (2026-11-30)

clang's `-Wpadded` reports every hole, and `-Xclang
-fdump-record-layouts-complete` gives every struct's size and offsets.
Both were run over the release and debug builds of `parser_emit.c`,
`parser_check.c`, `lex.c`, `il.c`, `ctx.c` and the drivers. The release
and debug builds have the same holes.

| Struct | Size | Padding | Fixable by reordering? |
|---|---|---|---|
| `Parser` | 66528 | 32 bytes in 7 holes, between scalars and bools among its arrays | Yes, but there's one instance |
| `NamedConst` | 32 | 12 bytes after `type` | No. `ConstInt` is `__int128` on Linux and macOS, with 16-byte alignment. On Windows it's two `u64`s ([D39](D39-const-int.md)), and `NamedConst` is 24 bytes with 4 after `type` |
| `ExpDesc` | 32 | 2 bytes after `shape` and `kind` | No, the same 16-byte alignment |
| `Module` | 80 | 7 bytes at the end of `FileBuf` (after `is_static`), 7 after `loading` | Only by moving `is_static` out of `FileBuf`, which saves 8 bytes |
| `Name` | 24 | 2 bytes after `kind` and `is_const` | No, it stays 24 |
| `Method` | 24 | 2 bytes after `has_self` and `is_foreign` | No, it stays 24 |
| `Local` | 32 | 3 bytes at the end of a union member (after `is_definition`) | No. It needs `shadowed` as an index and a narrower union |
| `LexPos` | 40 | 3 bytes at the end, after `interp_sp` | No, only by narrowing fields |
| `IlFunc` | 136 | 4 bytes after `ret_agg` | Yes, one per function depth |
| `Ctx` | 1552 | 4 bytes before `aggs` | Yes, one instance |
| `TypeInfo` | 32 | 2 bytes at the end of a union member | No, the union is sized by a larger member |
| `ForIter`, `Loop` | 84, 12 | 2 and 3 bytes | Stack only |
| keyword table in `lex_init()` | 16 | 7 bytes after `kind` | Static data, a few dozen entries |

The structs stored many times over (names, locals, methods, types, fields,
IL instructions and slots) are already tight. No struct that has many
instances gets smaller by reordering, so this is about being explicit,
not about memory.

### Other findings

- `Parser.local_consts[MAX_LOCALS]` is an array of 1024 `NamedConst`s
  alongside `locals`, 32 KB, half of `Parser`. Only `LK_CONST` locals use
  it, by index in `locals`. Pages that aren't touched cost nothing, so it's
  only tidiness. It'll likely change with the compiler's own allocation
  (D16's arenas).
- `NamedConst`'s 12-byte hole is there because `ConstInt` is `__int128`,
  with 16-byte alignment. [D39](D39-const-int.md) kept `__int128` on Linux
  and macOS, so it stays. `ExpDesc` is 32 bytes either way.
- `Parser`'s scalars (`num_locals`, `func_base`, `func_depth`,
  `type_params`, ...) are after its arrays, about 66 KB from the start.
  Almost every field is past offset 127 anyway (`ls` alone is 144 bytes),
  so nearly every access already has a 4-byte displacement on x64.
  Moving the hottest few to the front would make some instructions
  shorter, but it would need measuring to justify it.

## How

- Order fields by decreasing alignment, then add `pad_` fields for what's
  left, so a struct reads as its layout. Where a hot field ordering is
  better than the alignment order, keep it and pad explicitly.
- A reorder that doesn't change a struct's size can still change speed,
  by moving which fields share a cache line. `Parser`, `LexState`,
  `ExpDesc` and `Local` are checked with the usual interleaved benchmarks.
  The rest aren't hot.
- Static asserts on sizes stay as they are (`ExpDesc`, `LexPos`, `Token`).
- `-Wpadded` is in clang and gcc. MSVC's equivalent is C4820, which is off
  by default and isn't needed, since clang and gcc catch the same holes.

## Steps

1. The small structs: `Name`, `Method`, `Local`, `LexPos`, `IlFunc`,
   `Ctx`, `TypeInfo`'s union, `ForIter`, `Loop`, and the keyword table.
2. `Module` and `FileBuf`.
3. `NamedConst` and `ExpDesc`. `ConstInt`'s alignment differs between
   Linux and macOS (16) and Windows (8), so explicit padding has to be
   right for both.
4. `Parser`, last, since the compiler's allocation work will likely
   change its fixed arrays.
5. `-Wpadded` in `gen_ninja.py`'s cflags for clang and gcc.
