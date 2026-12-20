# D52 Objects and the COFF writer

Written 2026-12-20. **Proposed**. The plan for [D25](D25-backend.md)
bring-up step 4: the object (sections, symbols, and relocations), the
COFF `.obj` writer, and `luv build`, with hand-encoded functions linked by
`link.exe` before there's a code generator. The questions at the end are
the user's call.

## What exists now

- `luvc_compile` makes IL and nothing else. `LuvcOutput` ends at
  `LUVC_OUTPUT_COMPILE_TO_IL`, and `Ctx.on_func` is only used to dump IL
  text (`luvc_on_func` in `libluvc.c`).
- Functions are `Sym`s, named as in [D40](D40-mangling.md). The root
  module's functions and foreign functions both have `module` NULL, so
  they're printed as bare names (`@main`, `@luv_format_ptr`). The `@` is
  only the IL dump's sigil and isn't part of the name.
- Constant data is `IlData` in `Ctx.data`, with bytes in `Ctx.databytes`
  and `IlReloc`s for the 8-byte addresses inside it
  ([D34](D34-constant-data.md)). Each relocation is the address of a
  function (`SymId`) or of other data (`DataId`). Code refers to both
  through `KSYM` and `IT_DATA` constants.
- Every program includes the prelude's functions. A two-line program with
  only `main` compiles to 45 functions.
- `runtime.c` is linked into `luv` and `unittest`. It has no C `main`.
  `luv_context_init` sets up the context, and [D51](D51-c-runtime.md) left
  how the program's `main` and C's `main` are named to this step.
- The test runner takes `main`'s result, masked to 8 bits, as the exit
  status, and 0 for a `main` with no result.
- Tools: the Mac has Homebrew's LLVM in `/opt/homebrew/opt/llvm/bin`
  (`llvm-readobj`, `llvm-objdump`, and `lld-link`). The desktop has
  `llvm-readobj-18`. The Windows VM has MSVC (`link.exe`, `dumpbin`) and
  LLVM.

## The object

The object is the backend's output, as D25 Decisions 2 defines it: the
bytes of each section, the symbols by name, and the relocations. It owns
all of its memory and has no pointers into `Ctx`. Two consumers read it:
the COFF writer in this step, and the in-memory loader in step 6. Since
the loader isn't part of the compiler, the object is a public type in
`libluvc.h`, made only of `stdint.h` types.

```c
typedef enum LuvcSectionKind {
  LUVC_SECTION_TEXT,   // code
  LUVC_SECTION_RDATA,  // constant data
  LUVC_SECTION_DATA,   // writable data
  LUVC_SECTION_BSS,    // writable data that starts as zeros, with no bytes
  LUVC_SECTION_COUNT,
} LuvcSectionKind;

typedef struct LuvcSection {
  uint8_t* bytes;  // NULL for LUVC_SECTION_BSS
  uint32_t len;
  uint32_t align;  // the largest alignment of anything in it
  LuvcReloc* relocs;
  uint32_t num_relocs;
} LuvcSection;

typedef enum LuvcRelocKind {
  // The 4 bytes at off are S + A - (P + 4), where P is the address of the 4
  // bytes. This is a call's or jmp's rel32, and a RIP-relative operand at
  // the end of its instruction.
  LUVC_RELOC_REL32,
  // The 8 bytes at off are S + A.
  LUVC_RELOC_ADDR64,
} LuvcRelocKind;

typedef struct LuvcReloc {
  uint32_t off;     // in the section
  uint32_t symbol;  // index in LuvcObject.symbols
  int32_t addend;
  LuvcRelocKind kind;
} LuvcReloc;

typedef struct LuvcSymbol {
  uint32_t name_off;  // in LuvcObject.names
  uint32_t name_len;
  uint32_t value;  // offset in the section, if it's defined
  // A LuvcSectionKind, or LUVC_SYMBOL_UNDEFINED for a symbol from another
  // object, such as a foreign function.
  uint8_t section;
  bool is_global;
  bool is_function;
} LuvcSymbol;

typedef struct LuvcObject {
  LuvcSection sections[LUVC_SECTION_COUNT];
  LuvcSymbol* symbols;
  uint32_t num_symbols;
  char* names;  // the symbols' names, not NUL-terminated
  uint32_t names_len;
} LuvcObject;

void luvc_object_free(LuvcObject* obj);
```

The names are placeholders until the pieces are written.

### Why it looks like this

- **One section of each kind, not one per function.** COFF would allow
  a section per function, as `/Gy` does, so that the linker can drop
  unused functions and fold duplicates. A program is one unit for now
  ([D36](D36-compilation-units.md)), and every generic instance is made
  once, so there's nothing to fold. One section of each kind also makes
  the loader's layout a loop over four sections. Section per function can
  come later, if unused functions, such as most of the prelude's, turn out
  to matter in executables.
- **Each relocation has its addend in the record**, as ELF's RELA
  relocations do. COFF stores the addend in the bytes under the
  relocation, so the COFF writer writes the addend there. The loader
  writes the final value there, and needs no read first. ELF and Mach-O
  writers in step 10 have the addend at hand either way.
- **REL32's addend is relative to the end of the 4 bytes**, as COFF's
  `IMAGE_REL_AMD64_REL32` is. A call or a RIP-relative operand at the end
  of an instruction then has an addend of 0, and so does almost every
  relocation in code. ELF's `R_X86_64_PC32` is relative to the start of
  the 4 bytes, so the ELF writer subtracts 4. An operand that has an
  immediate after it, such as `mov dword [rip + x], 5`, has an addend of
  minus the immediate's size. COFF also has `REL32_1` to `REL32_5` for
  that case, but plain `REL32` with an addend in the bytes does the same.
- **Names are copied into one buffer.** Symbol names are built from a
  `Sym`'s parts, which are interned names in `Ctx`, so the object needs
  its own copy. The IL dump's `il_dump_sym_name` becomes a function that
  writes the name's bytes to a buffer, used by both.
- **Data gets a local symbol for each `IlData`**, rather than relocations
  against the section with the data's offset as the addend. clang does the
  same for a `static const` array. It costs a symbol for each piece of
  data, and makes `llvm-objdump -d -r` print `lea rcx, [rip + $d3]`
  instead of an offset into `.rdata`. The name only has to be readable,
  because the linker resolves a local symbol by its index, not its name.
  Data sections and their symbols are only needed once code refers to
  data, which is step 7 (`print`'s strings), so step 4 makes only `.text`.

### How the compiler makes it

`Ctx` gets the object being built, and `on_func` is set to a function
that generates code for the function and appends it to `.text`. In this
step that's a hand-encoded body, not generated code (see "The pieces").

- **Symbols for functions.** A `SymId` maps to its object symbol through
  an array indexed by `SymId`, filled in the first time the symbol is
  used. That's when the function is emitted, or when a call or a function
  value refers to it, whichever comes first. A call to a function that
  hasn't been emitted yet makes its symbol undefined, and the symbol is
  defined later when the function is emitted. Any symbol that's still
  undefined at the end is a foreign function, from another object.
- **Linkage.** As D40 says, the root module's functions are local, so a
  root function named like a C function (`write`, `abs`) can't clash
  when linking. Other modules' functions are also local while a program is
  one unit. Only the entry point and foreign functions are global.
- **Handing it over.** `luvc_compile` takes the object out of `Ctx` into
  a `LuvcObject` given in the options, then frees the `Ctx`. So once
  `luvc_compile` returns, nothing in the object can point into the
  compiler's memory, which is the check that D25 Decisions 2 wants for
  `luv run`. In debug builds, `ctx_free` filling the memory first would
  make that check fail at once, rather than when the memory is reused.

## The COFF writer

`luvc_write_coff(const LuvcObject*, write, user)` writes the object as a
COFF `.obj` for x64 Windows, through a callback like `on_il_text`. It's
part of `libluvc`, so that a host which embeds the compiler can write
objects too. It runs on any host: the Mac writes Windows objects, and
`llvm-readobj` reads them there.

Every field is written byte by byte as little endian, with small `put_u16`
and `put_u32` helpers. COFF's records are packed (a relocation is 10
bytes, a symbol 18), so C structs would need packing pragmas and the
host's byte order.

The layout, in file order:

1. **The file header** (20 bytes). `Machine` is `IMAGE_FILE_MACHINE_AMD64`
   (`0x8664`). `TimeDateStamp` is 0, so that the same input always gives
   the same bytes. There's no optional header, and `Characteristics` is 0.
2. **The section headers** (40 bytes each), for the sections that aren't
   empty, in `LuvcSectionKind` order. `VirtualSize` and `VirtualAddress`
   are 0, as they are in objects. `.bss` has its size in `SizeOfRawData`
   and no raw data. `Characteristics`:

   | Section | Flags |
   |---|---|
   | `.text` | `CNT_CODE`, `MEM_EXECUTE`, `MEM_READ` |
   | `.rdata` | `CNT_INITIALIZED_DATA`, `MEM_READ` |
   | `.data` | `CNT_INITIALIZED_DATA`, `MEM_READ`, `MEM_WRITE` |
   | `.bss` | `CNT_UNINITIALIZED_DATA`, `MEM_READ`, `MEM_WRITE` |

   Each also has an `IMAGE_SCN_ALIGN_*` flag for its alignment, which is
   `(log2(align) + 1) << 20`, so 16 bytes is `0x00500000`.
3. **Each section's bytes, then its relocations.** A relocation is
   `VirtualAddress` (the offset in the section), `SymbolTableIndex`, and
   `Type`: `IMAGE_REL_AMD64_REL32` (4) or `IMAGE_REL_AMD64_ADDR64` (1).
   `NumberOfRelocations` in the section header is 16 bits. A section
   with more than 65535 relocations, which a large program's `.text` can
   have, sets `IMAGE_SCN_LNK_NRELOC_OVFL`, puts `0xFFFF` in
   `NumberOfRelocations`, and puts the real count, plus one, in a first
   relocation record whose other fields are 0.
4. **The symbol table.** First a static symbol for each section, named
   as the section, with one auxiliary record that gives the section's
   length and relocation count. clang and MSVC both emit these, so the
   writer does too, rather than finding out which tools depend on them.
   Then the object's symbols:
   - `Value` is the offset in the section, and `SectionNumber` is the
     section's 1-based index in the file, or 0 for an undefined symbol.
   - `Type` is `0x20` for a function, which `dumpbin` and the debugger
     show, and 0 otherwise.
   - `StorageClass` is `IMAGE_SYM_CLASS_EXTERNAL` (2) for global and
     undefined symbols, and `IMAGE_SYM_CLASS_STATIC` (3) for local ones.

   A symbol's index, which relocations refer to, counts the auxiliary
   records, so the object's symbol `i` is file symbol `2 * num_sections +
   i`.
5. **The string table.** A name of up to 8 bytes is stored in the symbol
   itself, padded with zeros. A longer one is stored here, NUL-terminated,
   and the symbol holds 4 zero bytes and the name's offset. The table
   starts with its own size, including those 4 bytes. D40 names never
   contain NUL, so any of them can be written as it is.

Left out, compared with clang's objects:

- **`@feat.00`**, an absolute symbol with flag bits for the linker. On
  x64 they're for options such as `/guard:cf`, which luv code doesn't
  support.
- **`.file`**, `.debug$S`, and `.llvm_addrsig`. CodeView debug info is
  more sections later (D25 Decisions 3).
- **`.drectve`**, which can hold linker options such as
  `/DEFAULTLIB:luvrt`, so that the runtime is found without being named
  on the link line. See question 3.
- **`.pdata` and `.xdata`.** Win64 needs a function table entry for every
  function that changes `rsp` or saves a nonvolatile register. A leaf
  function that does neither, such as `xor eax, eax`, `ret`, or a single
  `jmp rel32`, needs none, so unwind data waits for prologues in step 5.
  It's also the first use of a third relocation kind,
  `IMAGE_REL_AMD64_ADDR32NB`, for the image-relative addresses in
  `.pdata`.

## `luv build` and the entry point

`luv build x.luv -o x.obj` compiles with a new `LUVC_OUTPUT_OBJECT` and
writes the `.obj`. It doesn't run a linker in this step (question 2).

The program's `main` and C's `main` can't both be called `main`. Since
the program's `main` is a root function, it's local, so the two don't
clash when linking. But the runtime's C `main` has to find it, through a
global symbol. Proposal:

- The compiler adds a global symbol **`luv_main`**, which is `main`'s C
  entry ([D42](D42-function-pointers.md), [D51](D51-c-runtime.md) "From C
  into luv"). The C entry sets up `r15` and calls `main`.
- The runtime's C `main` is in its own file, `src/runtime_main.c`, so
  that `luv` and `unittest`, which link `runtime.c`, don't get a second
  `main`:

  ```c
  int main(void) {
    luv_context_init();
    return (int)luv_main();
  }
  ```

- `luv_main` returns an `int` exit status in `eax`. It's `main`'s result
  for an `int main`, and 0 for a `main` with no result, as the test runner
  expects.

In step 4, nothing uses `r15`, so `luv_main` is a second symbol at
`main`'s offset instead of a separate C entry. The real C entry, with
`push r15` and a frame that needs unwind data, comes with `CTX` in
step 7.

`luv_` is the runtime's prefix, so a root function named `luv_main`
would be the same name. Root functions are local, so the link still
works. It's the same as D40's open question about root functions named
like runtime functions.

### The runtime for linking

`gen_ninja.py` builds the runtime as a static library on Windows,
`out/<config>/luvrt.lib`, from `runtime.c`, `runtime_main.c`, and
`float_str.c`. Debug builds define `LUV_RT_DEBUG`, as they do now. A
program is then linked with:

    link /nologo /subsystem:console /out:x.exe x.obj out\wd\luvrt.lib

The CRT supplies the startup code that calls `main`, and `kernel32.lib`,
which the runtime calls for memory and output, is a default library.

## Checking the output

- **On the Mac**, after each change:
  - `llvm-readobj --file-headers --sections --symbols --relocations`
    for the headers, flags, symbols, and relocations.
  - `llvm-objdump -d -r` to disassemble the code with its relocation
    targets, which goes in the crit summary.
  - `lld-link /nodefaultlib /entry:luv_main /subsystem:console` to check
    that the symbols and relocations resolve into an executable. It can't
    be run on the Mac.
- **In the VM**: `dumpbin /all`, which is Microsoft's reading of the
  format rather than LLVM's, then a link with `link.exe` and `luvrt.lib`,
  and a run that checks the exit status.

None of these tools are needed by `m d test`. In the repo, a unittest
builds a small object by hand and checks the written bytes of the file
header, one section header, and one relocation, at known offsets. That
keeps the format from changing by accident, without a byte-for-byte
expected file that nobody can read. Native runs in the test runner come
with the loader in step 6 (D25 Decisions 5).

## The pieces

Each is one crit review.

1. **The object type**, `luvc_object_free`, and the functions that add a
   symbol and append bytes and a relocation to a section. A short
   unittest.
2. **The COFF writer for sections and symbols.** The unittest writes a
   one-function object (`xor eax, eax`, `ret`) and checks the header
   bytes. Checked with `llvm-readobj`, then `dumpbin` in the VM.
3. **Relocations in the writer**, including the overflow record. A second
   hand-built function, `jmp rel32` to the first, is a tail call that
   needs no frame or unwind data. Checked with `llvm-objdump -d -r`.
4. **`luv build`.** `LUVC_OUTPUT_OBJECT`, the options' object, the `SymId`
   to symbol map, and the shared symbol name function. Every function's
   body is the hand-encoded `xor eax, eax`, `ret`, and the IL is ignored.
   Checked by linking with `lld-link` on the Mac.
5. **The runtime's `main`, `luvrt.lib`, and a link in the VM.**
   `runtime_main.c`, the `luv_main` symbol, the library in `gen_ninja.py`,
   and a script in `misc/winvm/` that builds, links, and runs a program
   and prints its exit status. Changing the hand-encoded `main` to
   `mov eax, 42`, `ret` shows a value coming through.

Before piece 2, the VM's clock is compared with the Mac's
(`misc/winvm/README.md`), and `misc/winvm/sync.sh d test` is run, so that
the VM starts from a passing state.

## Questions for the user

1. **The entry point's name.** `luv_main`, as the program's `main`'s C
   entry, with the runtime's C `main` in `src/runtime_main.c`. Or the
   other way round: the program's `main` keeps its name and is global, and
   the runtime uses `/ENTRY` and its own startup without the CRT's.
   Recommended: `luv_main`, since the CRT's startup (its heap, `argv`, and
   exit handling) is what C code linked with luv expects.
2. **Whether `luv build` runs the linker.** In this step it only writes
   the `.obj`, and the script in `misc/winvm/` links it. Later, `luv
   build` could run `link.exe` or `lld-link` itself, which needs the
   runtime library's path and a way to find the linker.
3. **`.drectve` with `/DEFAULTLIB:luvrt`**, so that the link line needs
   no runtime library. It's a few lines, but it ties the object to a
   library name. Recommended: leave it out until `luv build` links.
4. **The unittest's byte checks.** Checking a few fields at known offsets,
   as above, or no in-repo check of the format until the loader can run
   the object in step 6.
5. **Section per function** later, for the linker to drop the prelude's
   unused functions. Recommended: not now, and measured once executables
   exist.
