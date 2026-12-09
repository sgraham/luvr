# D46 Splitting parser.c

Written 2026-12-08, before starting item 8 in
[implementation steps](implementation-steps.md). Discussed and mostly
agreed 2026-12-08. The decisions are marked, and "Starting" at the end has
what's needed to begin.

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
  and a few lookups (`struct_field`, `method_materialize`, `method_find`).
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
  `<stdbool.h>`, and `<stddef.h>`, none of luvr's own types. Its names
  start with `luvc_` and `Luvc`. It's part of this work. It's only a
  header: drivers link against the compiler's .c files as they do now,
  and there's no single-file implementation of it (see decision 4).
- `luvr.h`, private to the compiler. Platform, base (`VEC`, `HashTable`,
  `NameMap`), tokens and the lexer, `Ctx`, and the IL, as now. It
  includes `libluvc.h`.

Who includes what:

- `luv.c` only includes `libluvc.h`.
- `fuzz.c` and `unittest.c` are our own tests, and include `luvr.h`.
  `fuzz.c` can keep calling `parse_file` and `parse_file_emit` with its
  own `Ctx`, and checks lexer rewinding with `lex_mark` and `lex_rewind`.
  Nothing for testing goes in `libluvc.h`.
- `front_end.h`, private to the parser's files. `Parser`, `TypeInfo`,
  `ExpDesc`, `Local`, the other parser structs, the small inline type
  queries, and the declarations that the parser's files share. It includes
  `luvr.h`. The name says it's for the whole front end, not only parser.c.

Like dyibicc's private header, `front_end.h` has a section for each .c file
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
  // Returns the file at path followed by LUVC_PADDING 0 bytes, or NULL if
  // it can't be read. The buffer belongs to the driver, and has to stay
  // valid until luvc_compile() returns. Called for the root module and
  // each import. The prelude is compiled in, so it isn't read.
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
- The compiler doesn't use `malloc` or `free` on the driver's buffers.
  The driver allocates them however it likes, and frees them all after
  `luvc_compile` returns (an arena, for `luv.c`). Decided over a
  `free_file` callback, which would only be called at the end anyway.
  `ctx_free` stops freeing module sources, and `fuzz.c` and `unittest.c`
  free their own.
- The driver formats the caret line, so it can add colours. The tests
  compare its output exactly, so it doesn't change.
- `IlFunc`, `AggId`, and the `on_func`/`on_agg` callbacks stay private.
  When there's a backend that's a separate client of the IL, it gets its
  own interface, perhaps with D25. `on_il_text` is only the text dump.

## The pieces

| File | Contents | Compiled |
|---|---|---|
| `error.c` | `error_at`, and the descriptions of names, types, tokens, and constants for error messages: `name_str`, `type_str`, `token_str`, `int_str`, `float_str`, `const_str` | once |
| `fold.c` | constant folding and range checks: `fold_*`, `const_*`, `check_const_fits`, `check_int_fits`, `check_f32_fits` | once |
| `types.c` | construction of pointer, array, and function types (`type_pointer_to`, `type_array_of`, `type_func`); layout (`type_size`, `type_align`, `type_has_layout`) | once |
| `emit.c` | every emitter, `il_type_of`, `il_arith_op`, `il_compare_op`, aggregates (`type_agg`, `struct_add_agg`), and images (`image_*`, `emit_instance_image`) | once, emitting |
| `parser.c` | grammar, scopes, checks, calls, methods, modules | twice, as now |

Module loading (`module_new`, `module_read`, `import_module`,
`parse_import`, `prelude_load`, about 300 lines) could be its own file. It
calls back into `parse_module`, so its API would be small but circular.
It's left in parser.c to start with.

Methods and generics (`method_materialize`, `method_instance`,
`instantiate_method`, `fill_instance_fields`) are tied to parsing, because
instantiating parses a body. They stay in parser.c.

## Decisions

### 1. What the checking build calls instead of emitters

parser.c calls emitters everywhere, and in `luv parse` they have to cost
nothing, as they do now. **Decided:** an X-macro list in its own file,
`src/emitters.h`, with one entry per line and no backslashes.

```c
EMITTER(Ref, emit_to_ref, (Parser* p, const ExpDesc* e, TypeId t), return 0;)
EMITTER(void, emit_not, (Parser* p, ExpDesc* e), exp_mark_non_const(e);)
EMITTER(void, emit_loop_begin, (Parser* p, Loop* loop), )
...
```

The last argument is the checking build's body. Most are empty or a
dummy return, but some are what checking needs, such as
`exp_mark_non_const(e)`, so a plain empty or dummy-returning stub isn't
enough. `front_end.h` includes the list once. With `EMIT 0` each entry is
a `static inline` function with the checking body, and otherwise it's a
declaration. The list covers the 88 emitters that parsing calls. The 10
that only emitters call stay `static`.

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

Measured 2026-12-08 on the desktop, with every `EMIT` field present in the
checking build, against 9966992. Instructions were +0.04% on both dumbbench
(8,785M to 8,789M) and betterbench (8,300M to 8,304M). Cycles, as the mean
of 7 interleaved `perf stat -r 5` runs, were +0.6% on dumbbench (2,684M to
2,699M) and -0.07% on betterbench (4,857M to 4,854M), where single runs
vary by about 1%. That's flat, so (a) is used.

### 3. Performance and LTO

No decision until there are measurements.

With 1(a), `luv parse` never calls into `emit.c`. The calls that cross
files in `luv parse` are then:

- the small type queries, which become `static inline` in `front_end.h`;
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

Not wanted yet. `libluvc.h` is the public header now, but drivers link
against the .c files like any other program. Packaging `libluvc.h` with
the whole implementation in it, and the scripts for distribution, are a
separate task, once there are backends. The split only has to avoid
making that harder.

**Decided:** no `IMPLSTATIC` (dyibicc's macro that's empty normally and
`static` in its bundle) for now. Without a bundling procedure and tests
it would end up wrong. Instead, as much as possible stays `static`: a
function is only shared if another file calls it, and the shared ones are
declared in `front_end.h`. The double compile of parser.c is the awkward
part of a bundle, and that's the same before and after the split.

### 5. Order

1. Renames (below). Small and independent.
2. Measure 2(a) in place: always include the `EMIT` fields, and bench
   `luv parse`.
3. `front_end.h`, with the structs and the inline type queries. parser.c
   still includes it twice.
4. `fold.c`, as the pilot. Its API is narrow, and it tests the header,
   the build, and the bench with little at stake.
5. `types.c`.
6. `emit.c`, with 1(a)'s list.
7. `libluvc.h` and `luvc_compile`, with `luv.c` changed to use it. This doesn't depend on the other steps, so it could also go
   first.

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

## Later: global state and arenas

Not part of the split, and benched separately after it.

With one `luvc_compile` call per program, and no context in the public
API, there's only ever one compilation at a time in a process. `Parser`,
`Ctx`, and the rest could be static globals, cleared with `memset` on
entry to `luvc_compile`. That might be faster (fixed addresses instead of
loads through `p` and `ctx`), and it would remove the `p` and `ctx`
parameters from hundreds of functions. It gives up running two
compilations at once in one process, which nothing does.

Along with that, more of the parser's storage could be fixed-size global
buffers. The larger ones that can't reasonably be fixed, such as the
`VEC`s for types, locals, and IL, could each be an arena that reserves a
large address range and commits as it grows, like the runtime's arenas.
Their elements then never move, so pointers into them stay valid. See
also [D16](D16-errors.md)'s arenas.

## Starting

Enough to begin in a fresh session.

**The build.** `misc/gen_ninja.py` lists the front end's sources (`src/lex.c`
first, then `parser_check.c`, `parser_emit.c`, and the rest), and the
`unittest` target's own list. New .c files go in both where they're
needed. `m d test` runs everything. The desktop bench builds with

    clang -std=c11 -O2 -DBUILD_DEBUG=0 -falign-functions=64 -o ../luv \
      lex.c parser_check.c parser_emit.c il.c path.c ctx.c luv.c

in `~/luvr/scratch` (with `prelude.h` copied from `out/md/gen/`), so new
files are added there too. Measure with
`taskset -c 6 perf stat -r 5 -e instructions:u,cycles:u ./luv parse -q`
on dumbbench and betterbench, against a build of HEAD.

**Step 1, renames.** The table above. Only names change.

**Step 2, the layout measurement.** Remove the `#if EMIT` around the
fields of `NamedConst`, `GlobalFunc`, `Method`, `MethodInstance`,
`GlobalVar`, `Local`, `Parser`, and `ExpDesc` (lines 255 to 615 or so),
keeping the `#if EMIT` on code that uses them. The checking build then
carries the fields unused. Bench `luv parse`. If it's flat, that's 2(a),
and the change is kept.

**Step 3, `front_end.h`.** Move everything above the first function
(about 660 lines: typedefs, `TypeId`, `FixedType`, `TypeInfo`, the
structs, `Parser`, `ExpDesc`, and the forward declarations) into
`src/front_end.h`. The small type queries (`type_info`, `type_is_*`,
`type_is_created`) become `static inline` there, since `emit.c` and
`types.c` call them constantly. parser.c includes `front_end.h`, and is
still compiled twice. The `EMIT`-dependent bits of the header (if any are
left after step 2) need care, since `front_end.h` will be included by files
compiled once.

Done 2026-12-08. The forward declarations of parser.c's own `static`
functions stayed in parser.c, along with the typedefs of the structs only
it uses (`DictPair`, `ForIter`, `LogicalJoin`, and `Targets`). The queries
that moved are the block from `type_is_created` to `type_is_aggregate`
(with `type_first_arg`, `type_strip_arrays`, and `type_strip_pointers`),
and `type_is_untyped`, `type_is_integer`, `type_is_float`, and
`type_is_unsigned`, which `fold.c` needs. `type_is_incomplete` and
`type_is_indexable` stay until a split needs them. No `EMIT`-dependent
parts were left. `luv parse` runs the same number of instructions.

**Step 4, `fold.c`.** The functions:
`const_fits_in_type`,
`check_int_fits`, `check_f32_fits`, `const_exact_in_float`,
`check_const_fits`, `check_const_conversion`, `const_is_zero`,
`check_divisor`, `check_shift_count`, `check_const_operands`,
`const_as_f64`, `fold_arith`, `fold_cast`, `fold_compare`, and
`fold_minmax`. None of them read `Parser` fields directly. They take
`Parser*` only for `error_at`, `type_str`, and `ctx_err_str` (through
`p->ls.ctx`). So `fold.c` keeps `Parser*` for now. Only the ones parser.c
calls are declared in `front_end.h`. The rest stay `static` in `fold.c`.

`error_at` and `type_str` can't be shared from parser.c, because it's
compiled twice, so each would be defined twice. They go first, as step 4a,
into `error.c`, which is compiled once. So do the other functions that
describe things for error messages (`name_str`, `token_str`, `int_str`,
`float_str`, and `const_str`). Done 2026-12-08. `luv parse` instructions
were -0.01% on dumbbench and flat on betterbench. Cycles were -0.2% on
betterbench and +1.6% to +3.2% on dumbbench, in two batches. In the checking
build, `primary` and `subexpr` moved 0x700 to 0x800 bytes earlier, since
the moved code was before them, and branch and icache misses didn't go up.
So it's probably placement.

`fold.c` was done 2026-12-08 as step 4b. `check_const_conversion` is the
fast path in front of `check_const_fits`, and is called for every store,
so it's `static inline` in `front_end.h` rather than in `fold.c`. So is
`const_as_f64`, which the emitters use too, along with `type_int_bits` and
`codepoint_as_u32`. `BinOpr` moved to `front_end.h`. Against 4a, `luv
parse` instructions were +0.01% on dumbbench and +0.10% on betterbench, and
cycles were -0.4% and -0.2%. In the same batch, 4a's dumbbench cycles were
only +0.45% over step 3.

**Steps 5 and 6** start by listing what the moved functions call, the way
the counts in "What's in parser.c now" were found: a script over
parser.c's `static` definitions that finds each function's calls to the
others. Whatever crosses the new boundary is the API, and goes in
`front_end.h`.

A file that's compiled once can't call anything in parser.c, since parser.c
is compiled twice. So `type_instance` and `substitute_types` stay in
parser.c: instantiating calls `fill_instance_fields`, which is part of
generics, and which calls `emit_instance_image`, which only has a body in the
emitting build. `sym_name_append_*` is only used when emitting, so it goes
to `emit.c` in step 6.

Step 6 starts by untangling the emitters that call into parsing, since
`emit.c` can't. `emit_prelude_method_call` used `method_materialize`, which
instantiates methods of generic receivers, so `Dict{K, V}.__index__` for a
dict literal and `List{T}.append` for a list literal were only instantiated
and checked when emitting. A dict literal with a key that has no `__hash__`
passed `luv parse` and failed `luv il`. In 6b1 (done 2026-12-08), a dict
literal looks up `__index__` while parsing and passes it to
`emit_dict_store`, which uses `emit_deref` rather than `deref`, whose checks
can't fail there. 6b2 (done 2026-12-08) does the same for `append` in
comprehensions, which are the only lists built with it, through a
`prelude_method` helper that both use. With 6b1, `luv parse` on
betterbench runs 0.2% more instructions, for the method bodies it now
instantiates and checks. 6b3
(done 2026-12-08) leaves emission with only lookups that can't
instantiate: `emit_prelude_method_call` is only used for non-generic
receivers (str, `StrBuilder`, and `_ScratchScope`), and uses `method_find`.
`emit_local_use` gets a global's address from `emit_global_var_use` rather
than `load_global_var`. The parser.c functions that emitters still call are
data lookups and emission helpers, which 6a moves. In 6a (done 2026-12-08),
`exp_mark_non_const`, `module_global_info`, `type_concrete`,
`type_list_elem`, and the method table's `method_tag`, `method_slot`, and
`method_find` became `static inline` in `front_end.h`, and `struct_field`
moved to `types.c`. `luv parse` instructions were +0.01% on both inputs.
After that, emitters only call `il_mem_type_of` and `type_agg_leaves` in
parser.c, which are emission themselves.

6c1 (done 2026-12-08) gives the structs that emitters share with parsing
one layout in both builds, as step 2 did for the others: `With` and `Loop`
always have their `EMIT` fields, and `LiteralEmit`, `CallEmit`, and
`Interp` are no longer `int` in the checking build. No function's stack
frame in the checking build changed size (`-fstack-usage`). `luv parse`
instructions were +0.014% on dumbbench and flat on betterbench. Cycles were
+1.1% and +1.3% on dumbbench in two batches, and +1.3% and +0.35% on
betterbench, which is probably placement. 6c2 (done 2026-12-08) moves them to `front_end.h`, along with `LogicalJoin`,
`ForIter`, `DictPair`, `MAX_TARGETS`, and `FUNC_ENV_FOREIGN`.

`emit.c` is filled in two parts before the X-macro (6e), each a set of
functions that only call each other, since `emit.c` can't call parser.c.
6d1 (done 2026-12-08) is aggs, images, and symbol names: `type_agg`,
`func_agg`, `type_agg_leaves`, `il_mem_type_of`, `image_*`,
`type_has_image`, `store_le`, `emit_str_data`, `sym_name_append_*`,
`instance_sym_name`, and `MAX_CONST_DATA`. 13 of them are declared in
`front_end.h`, because emitters still in parser.c call them. `luv parse`
instructions were flat. `luv il` on betterbench was flat in instructions
and +0.7% in cycles. 6d2 (done 2026-12-09) is the 18 small IL helpers (`il_type_of`,
`il_arith_op`, `il_compare_op`, `exp_set_addr`, `emit_offset_addr`, ...),
all declared in `front_end.h` until their callers move in 6e. `luv parse`
was flat. `luv il` on betterbench was +0.22% in instructions, for the calls
that were inlined before, and -1.0% in cycles.

6e1 (done 2026-12-09) adds `src/emitters.h`. The 88 emitters lose
`static` and their `#else` bodies, which became the list's checking
bodies, and they stay in parser.c under `#if EMIT` until 6e2 moves them to
`emit.c`. parser_check.o's code was unchanged, but `luv parse` on
dumbbench was +2.0% in cycles with the same instructions. That was
placement: parser_emit.o grew with out-of-line copies of the now global
emitters, which moved everything linked after it. parser_emit.c and
`emit.c` are now linked last, so emission changes no longer move what
`luv parse` runs. With that order, 6e1 and 6d2 were the same, but that
order alone was +1.0% on dumbbench and -0.4% on betterbench against 6d2's
old order. `luv il` was -0.25% in instructions and -1.1% in cycles.

6e2 (done 2026-12-09) moves the 98 emitter definitions, the 88 in the list
and the 10 static ones only emitters call, from parser.c to `emit.c`.
parser.c went from 6383 to 4882 lines. `luv parse` was flat. `luv il` on
betterbench was -0.16% in instructions and +0.8% in cycles.

6e3 (done 2026-12-09) makes emitters of the `check` statement's
`il_check` and the Parser's IL setup and teardown: `emit_check_stat`,
`emit_parser_init`, and `emit_parser_free`. The `#if EMIT` blocks left
in parser.c are four simple assignments of `data`, `sym`, and `ref`
fields, which stay for now. Everything was flat.

Step 5 was done 2026-12-08. `types.c` has the leaf constructors and layout,
plus `array_type_is`, `func_type_is`, and `struct_agg`, which stay
`static`. Against 4b, `luv parse` instructions were -0.01% on dumbbench and
+0.01% on betterbench, and cycles were -0.3% and +0.7%. `luv il` on
betterbench was +0.03% instructions. So calling `type_size` and
`type_has_layout` out of line, from 25 places each, costs nothing
measurable. Only the per-store fast path (`check_const_conversion`) and the
type queries needed to be `static inline`.

**Step 7, `libluvc.h`.** `luvc_compile` goes in a new `src/luvc.c`
(or `ctx.c`), and does what `luv.c`'s `run_file` does now: `ctx_init`,
the `setjmp`, `parse_file` or `parse_file_emit`, `ctx_free`, and turning
`Ctx.err` and `Ctx.err_note` into `LuvcDiagnostic`s (with
`diagnostic_location` for the line and column). `on_il_text` replaces
`luv.c`'s `print_func` and `print_agg`, so `il_dump`, `il_dump_data`, and
`il_dump_agg` write through a callback rather than to a `FILE*`. Then
`luv.c` keeps only argument parsing, `load_file`, timing, and
`print_diagnostic`. Its `CERR` output must stay byte for byte the same,
which `m d test` checks.

Step 7 is in three pieces. 7a (done 2026-12-09) makes `il_dump`,
`il_dump_data`, and `il_dump_agg` write through an `IlWriteFn` and a user
pointer rather than a `FILE*`. il.c builds the text in a 4 KB buffer and
flushes it at the end of each call. `luv il` on betterbench went down 18.8%
in instructions and 12.0% in cycles, because it was making an `fprintf` or
`fputc` call per token.

7b (done 2026-12-09) makes the driver own the source buffers. `LoadFileFn`
takes a user pointer, `Ctx.load_file_user`, and `ctx_free` no longer frees
`src.buf`. luv.c and fuzz.c keep a list of the files they loaded and free
it after `ctx_free`. The Ctx still owns module filenames. The prelude's is
allocated like the others now, so `FileBuf.is_static` is gone.

7c (done 2026-12-09) adds `src/libluvc.h` and `src/luvc.c`, as in "The
public API" above. `luvc_compile` does what `luv.c`'s `run_file` did:
`ctx_init`, the `setjmp`, `parse_file` or `parse_file_emit`, and
`ctx_free`. It turns `Ctx.err` and `Ctx.err_note` into `LuvcDiagnostic`s,
and prints data before the first function that can refer to it, which
`luv.c` did before. `Ctx.load_file_user` became `Ctx.user`, which luvc.c
sets to the `LuvcOptions` for its `load_file`, `on_func`, and `on_agg`
callbacks. `luv.c` only includes `libluvc.h`. It counts the bytes that its
`load_file` returns, and times the whole `luvc_compile` call, which now
includes `ctx_init` and `ctx_free`. Running out of memory in `ctx_init` is
reported as an error diagnostic, where `luv.c` used to print it and exit.
