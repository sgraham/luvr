# D40 Symbol names (decided)

Written and decided 2026-11-29, before [D21](D21-generics.md) step 5a,
which needs names for instantiated methods.

Symbols are readable names, built from a `Sym`'s parts when they're
printed, as `il_dump_sym_name()` does now. They aren't restricted to C
identifier characters.

| Symbol | Name |
|---|---|
| root function | `@helper` |
| root method | `@Stuff.get` |
| imported module's function | `@sub/util.helper` |
| prelude method | `@prelude.Range.$iter` |
| nested function | ``@main`inner`` |
| instance's method, generic in `mod` | `@mod.Pair{int,sub.Box}.swap` |

Instance arguments are written as types are in source, without spaces,
with struct names qualified by their module other than the root's. A name
can be read back without knowing anything about the program: module
components are lowercase and can't contain `.` or `/`, struct names are
capitalized, braces delimit arguments, `` ` `` only separates a nested
function from its parent, and `$` only starts a protocol method's name. No
symbol contains a space, so the IL dump separates operands with spaces.

Foreign functions keep their C names, and so do the runtime's symbols
(`luv_print_i64`).

## Why not C identifiers

Go and Zig do the same. Go's symbols are the import path and name
(`github.com/foo/bar.Baz`, `pkg.(*T).Method`,
`pkg.Map[go.shape.int,go.shape.string]`), written to ELF, Mach-O and PE
unchanged, including through the system linker. Zig writes instances as
their call (`array_list.ArrayListAligned(u8,null).append`), as quoted
LLVM names. Mangling into C identifiers (Itanium, Rust v0, D, Swift) is
either unreadable without a demangler, or needs a table of generic arities
to read back.

Where these names work as they are:

- ELF, Mach-O and COFF accept any bytes other than NUL.
- LLVM IR with quoted names (`@"mod.Pair{int,str}.swap"`).
- Cranelift, whose names are arbitrary strings.
- GAS with quoted names (binutils 2.26 and later).
- Debuggers, `nm` and `perf`.

Where they don't, the backend escapes them on the way out, with an
injective mapping into the identifiers it accepts (in the style of GHC's
Z-encoding):

- MASM, which has no quoting.
- C source. gcc and clang can keep the real name with
  `__asm__("name")`, and MSVC with `/alternatename` and `/EXPORT:` linker
  options. A C backend isn't planned.
- QBE, if it's used for more than testing.

## Visibility

- Nothing can import the root module (`test/errors/import_self.luv`), and
  an instance is named under its generic's module, so no other unit ever
  refers to a root function by name. Root symbols can have local linkage,
  so a root function named like a libc one (`write`, `abs`) can't clash
  when linking.
- Other modules' symbols always contain `.` or `/`, so they can't clash
  with C symbols. They're global only when another unit
  ([D36](D36-compilation-units.md)) calls them, and hidden so they aren't
  exported from the executable or a DSO.
- Exports to C with chosen names come later, and are the only place where
  names have to be picked carefully.

## Open

- In one unit (now, and in a single assembly or C file), a root function
  and a foreign function of the same name declared in another module are
  the same assembler symbol. Rare, and either an error or a fallback to a
  qualified name for the root's function would do.
- A root function named like a runtime symbol (`luv_print_i64`). A
  reserved prefix, or runtime names that can't be luv names, would avoid
  it.
- MASM's identifier limit of 247 characters, once its escape is written.
