# D46 Splitting parser.c

Written 2026-12-08, before starting item 8 in
[implementation steps](implementation-steps.md). Nothing is decided yet.
This is a starting point to iterate on.

parser.c is 8,729 lines (302KB). The goal is separate translation units
with small APIs, not one file split up and `#include`d back together. The
split mustn't make `luv parse` slower.

## What's in parser.c now

By function, roughly:

| Part | Lines | Examples |
|---|---|---|
| Structs and declarations | 660 | `Parser`, `TypeInfo`, `ExpDesc`, `Local` |
| Parsing and checking | 4,600 | `primary`, `subexpr`, `funcsig`, `check_assign`, scopes, calls, modules |
| Emission | 2,100 | `emit_*`, `il_type_of`, `image_*` |
| Types | 1,000 | `type_pointer_to`, `type_instance`, `substitute_types`, `type_size`, `sym_name_append_type` |
| Constant folding | 320 | `fold_arith`, `fold_cast`, `check_const_fits`, `int_str` |

How they depend on each other:

- Parsing calls 91 different emitters.
- Emitters call 37 non-emit functions. Most are small type queries
  (`type_info`, `type_size`, `type_agg`, `type_has_layout`, `type_is_*`).
  The rest are `exp_set_addr`, `exp_mark_non_const`, `error_at` (4 calls),
  and a few lookups (`struct_field`, `method_lookup`, `method_find`).
- Type construction calls emission in a few places: `struct_add_agg`,
  `emit_instance_image`, and the `image_*` calls in `fill_instance_fields`.
  These are about aggregates and images, and move to emission.
- Some functions named `type_*` are parsing, and are renamed regardless
  of the split (see "Renames").

### parser.c is compiled twice

`parser_check.c` defines `EMIT 0` and `parser_emit.c` defines `EMIT 1`,
and both include parser.c. `luv parse`, which is what dumbbench and
betterbench measure, uses the checking build. `luv il` uses the emitting
build. In the checking build, 86 emitters have empty bodies (`#if EMIT`
inside the function) and inline away, and 36 more aren't defined at all.

Several structs have `#if EMIT` fields, so the two builds lay them out
differently:

| Struct | `EMIT 0` | `EMIT 1` |
|---|---|---|
| `ExpDesc` | 32 | 32 |
| `Local` | 24 | 32 |
| `GlobalFunc` | 8 | 12 |
| `Method` | 20 | 24 |
| `GlobalVar` | 4 | 8 |
| `NamedConst` | 32 | 32 |
| `MethodInstance` | 32 | 32 |
| `Parser` | 58,192 | 66,608 |

`ExpDesc` is the same size in both, because its `#if EMIT` union fits in
existing padding. `Parser`'s difference is mostly the `IlFunc` and the
image buffers.

## Headers

Three levels, similar to dyibicc's `libdyibicc.h` (public) and
`dyibicc.h` (private):

- `libluvc.h`, public. What a driver needs to check a program, get its IL,
  and report errors. It's standalone: it only uses `<stdint.h>`,
  `<stdbool.h>`, and `<stddef.h>`, none of luvr's own types. `luv.c` only
  includes this. Its names start with `luvc_` and `Luvc`.
- `luvr.h`, private to the compiler. Platform, base (`VEC`, `HashTable`,
  `NameMap`), tokens and the lexer, `Ctx`, and the IL, as now. It
  includes `libluvc.h`. `unittest.c` and `fuzz.c` include this, since
  they test internals.
- `parsing.h`, private to the parser's files. `Parser`, `TypeInfo`,
  `ExpDesc`, `Local`, the other parser structs, the small inline type
  queries, and the declarations that the parser's files share. It includes
  `luvr.h`. The name says it's for all of parsing, not only parser.c.

Like dyibicc's private header, `parsing.h` has a section for each .c file
(`//\n// types.c\n//`), with the declarations of what that file provides.

### The public API

`luv.c` uses these internals now:

- `Ctx`: `ctx_init`, `ctx_free`, `load_file`, `on_func`, `on_agg`,
  `on_error` and the `setjmp`, `err` and `err_note`, `modules` (for the
  byte count), and `data_printed`.
- `parse_file` and `parse_file_emit`.
- `Diagnostic` and `diagnostic_location`.
- `il_dump`, `il_dump_data`, and `il_dump_agg`, with `IlFunc` and `AggId`.
- `MODULE_ROOT` and `FileBuf`, for the byte count.

Each program has its own `Ctx`, which is made and freed by one call, so
the public API doesn't need a context. One call compiles a program from
its root module, and everything else is a callback:

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum LuvcDiagnosticKind {
  LUVC_ERROR,
  LUVC_NOTE,  // a second location for the error before it
} LuvcDiagnosticKind;

typedef struct LuvcDiagnostic {
  LuvcDiagnosticKind kind;
  const char* msg;
  const char* file;
  // The source line, which isn't NUL-terminated. NULL if the diagnostic
  // isn't about a location, such as a file that can't be read.
  const uint8_t* line_text;
  uint32_t line_len;
  uint32_t line;
  uint32_t col;
} LuvcDiagnostic;

// Source buffers have to be followed by this many 0 bytes.
#define LUVC_PADDING 16

typedef struct LuvcOptions {
  void* user;
  // Returns the file at path in a malloc()ed buffer followed by
  // LUVC_PADDING 0 bytes, which the compiler frees, or NULL if it can't be
  // read. Called for the root module and each import. The prelude is
  // compiled in, so it isn't read.
  uint8_t* (*load_file)(void* user, const char* path, size_t* len);
  // Called with the error, then its note if it has one. Compiling stops at
  // the first error.
  void (*on_diagnostic)(void* user, const LuvcDiagnostic* d);
  // Called with the IL text, in pieces. If it's NULL, the program is only
  // checked and no IL is made.
  void (*on_il_text)(void* user, const char* text, size_t len);
} LuvcOptions;

// Compiles the program whose root module is at path. Returns false if
// there was an error, after it's been passed to on_diagnostic.
bool luvc_compile(const LuvcOptions* opts, const char* path);
```

- "Go" is `luvc_compile`. Whether `on_il_text` is set picks the checking
  or the emitting build of the parser, which `luv parse` and `luv il`
  choose with `parse_file` and `parse_file_emit` now.
- The `setjmp` moves inside `luvc_compile`. The driver only sees
  diagnostics through `on_diagnostic`.
- `luv parse`'s throughput summary counts the bytes that `load_file`
  returns, and times the `luvc_compile` call itself. The prelude isn't
  read, so it's left out of the count as it is now.
- The driver formats the caret line, so it can add colours. The tests
  compare its output exactly, so it doesn't change.
- `IlFunc`, `AggId`, and the `on_func`/`on_agg` callbacks stay private.
  When there's a backend that's a separate client of the IL, it gets its
  own interface, perhaps with D25. `on_il_text` is only the text dump.

## The pieces

| File | Contents | Compiled |
|---|---|---|
| `fold.c` | constant folding and range checks: `fold_*`, `const_*`, `check_const_fits`, `check_int_fits`, `check_f32_fits`, `int_str`, `float_str` | once |
| `types.c` | `TypeInfo` storage; construction (`type_pointer_to`, `type_array_of`, `type_func`, `type_instance`, `substitute_types`); layout (`type_size`, `type_align`, `type_has_layout`); `type_str`; symbol names (`sym_name_append_*`) | once |
| `emit.c` | every emitter, `il_type_of`, `il_arith_op`, `il_compare_op`, aggregates (`type_agg`, `struct_add_agg`), and images (`image_*`, `emit_instance_image`) | once, emitting |
| `parser.c` | grammar, scopes, checks, calls, methods, modules | twice, as now |

Module loading (`module_new`, `module_read`, `import_module`,
`parse_import`, `prelude_load`, about 300 lines) could be its own file. It
calls back into `parse_module`, so its API would be small but circular.
It's left in parser.c to start with.

Methods and generics (`method_lookup`, `method_instance`,
`instantiate_method`, `fill_instance_fields`) are tied to parsing, because
instantiating parses a body. They stay in parser.c.

## Decisions

### 1. What the checking build calls instead of emitters

parser.c calls emitters everywhere, and in `luv parse` they have to cost
nothing, as they do now. **Decided:** an X-macro list in `parsing.h`.

```c
#define EMITTERS(X, XR)                                             \
  X(emit_not, (Parser* p, ExpDesc* e))                              \
  XR(Ref, 0, emit_to_ref, (Parser* p, const ExpDesc* e, TypeId t))  \
  ...
```

With `EMIT 1`, `X` and `XR` declare the functions that `emit.c` defines.
With `EMIT 0`, they define empty `static inline` functions of the same
name, and `XR` returns its dummy (`Ref` 0, `BlockId` 0, `false`). It covers
the 86 emitters that parsing calls in both builds, 11 of which return a
value. The 36 that are only called from `#if EMIT` code are ordinary
declarations in `emit.c`'s section.

The call sites in parser.c don't change. Each build of parser.c is its own
translation unit, so the checking build's `static inline emit_not` and
`emit.c`'s `emit_not` never meet. A bundle that puts both builds in one
file already has to rename every `static` in one copy of parser.c, and
the stubs are only more of those.

Rejected: compiling parser.c once with a runtime `p->emit` test at each
call, which adds a branch to every emitter call in `luv parse`.

### 2. Structs that differ between the builds

`fold.c`, `types.c`, and `emit.c` are compiled once, but they share
`Parser`, `TypeInfo`, `Local`, and others with both parser.c builds. Every
file has to agree on the layout.

- **(a)** Always include the `EMIT` fields. `Local` grows from 24 to 32
  bytes, the global and method records grow by 4, and `Parser` grows by
  8KB (allocated once). `ExpDesc` doesn't change. This is the least code.
- **(b)** Move the `EMIT` fields into their own structs: an `IlFunc*`
  and image state behind a pointer in `Parser`, and the slots and symbols
  in side arrays indexed like the locals and globals. The layouts are the
  same in both builds without `luv parse` paying for them, but it changes
  more code.
- **(c)** Compile the new files twice too, with per-build names. This
  avoids the problem by spreading the double compile to every file.

Leaning (a), if `luv parse` instructions and cycles don't move when the
fields are always present. That's measured before any split (step 2 in
"Order").

### 3. Performance and LTO

No decision until there are measurements.

With 1(a), `luv parse` never calls into `emit.c`. The calls that cross
files in `luv parse` are then:

- the small type queries, which become `static inline` in `parsing.h`;
- type construction (`type_pointer_to`, `type_instance`), which is warm,
  but mostly on the first use of each type;
- folding, which only happens for constant operands.

So `luv parse` might not need LTO at all. `luv il` loses inlining between
parser.c and emit.c, which is where LTO would be measured. That only
matters once there's a backend, and fits with the LTO/PGO measurement
already planned after the backend exists.

Each piece is benched on the desktop: `luv parse` on dumbbench and
betterbench (instructions and cycles, as usual), and `luv il` on
betterbench for the emission pieces. Then the whole split with and
without LTO.

### 4. The single-file bundle

Not wanted yet. Packaging and distribution scripts are a separate task,
once there are backends. The split only has to avoid making a bundle
harder.

For when it happens: dyibicc declares internal functions `IMPLSTATIC`,
which is empty in the normal build and `static` in the bundle, and its
bundler checks that only the public API's symbols are exported. luvr's
shared functions could be declared the same way from the start, which
costs nothing now. The double compile of parser.c is the awkward part of
a bundle, and that's the same before and after the split.

### 5. Order

1. Renames (below). Small and independent.
2. Measure 2(a) in place: always include the `EMIT` fields, and bench
   `luv parse`.
3. `parsing.h`, with the structs and the inline type queries. parser.c
   still includes it twice.
4. `fold.c`, as the pilot. Its API is narrow, and it tests the header,
   the build, `IMPLSTATIC`, and the bench with little at stake.
5. `types.c`.
6. `emit.c`, with 1(a)'s list.
7. `libluvc.h`, and `luv.c` changed to use only it. This doesn't depend
   on the other steps, so it could be first or last.

## Renames

These `type_*` functions parse, and the `type_` prefix should belong to
`types.c`:

| Now | Proposed |
|---|---|
| `type` | `typespec` |
| `type_args` | `typeargs` |
| `type_param` | `typeparam` |
| `type_params` | `typeparams` |
| `func_type` | `functype` |
| `func_type_params` | `functype_params` |
| `type_or_expr` | `typespec_or_expr` |

The grammar functions mostly use grammar names (`funcsig`, `funcdef`,
`primary`, `subexpr`), so joining the words keeps them apart from
`type_*` helpers. `check_type_args_follow` and `check_type_arg_count` are
checks, and keep their names.

## Open questions

- Do `types.c` and `fold.c` take a `Parser*`, or narrower arguments? They
  mostly need `p->types` and `p->ls.ctx` (for errors and strings). One
  option is a substruct embedded in `Parser` (say `TypeTable`), so other
  files can be passed only what they use. Decided when `types.c` moves,
  once the code's shape is visible. `fold.c` probably only needs a `Ctx*`
  and a location for errors.
- Module loading (about 300 lines: `module_new`, `module_read`,
  `import_module`, `parse_import`, and `prelude_load`) could be its own
  file. Its API would be small, but it calls back into `parse_module`, and
  the trim is small. Left in parser.c for now, and reconsidered after
  `emit.c`.
