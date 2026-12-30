# D52 Objects and the COFF writer

Written 2026-12-20, revised and decided the same day. The plan for
[D25](D25-backend.md) bring-up step 4: the object (sections, symbols, and
relocations), the COFF `.obj` writer, and `luv build`, with hand-encoded
functions linked by `link.exe` before there's a code generator. What the
step 6 loader is given is still open.

This changes D25 Decisions 2. There, the object owns its memory and holds
no pointers into `Ctx`. Here, the object is internal to the compiler and
shares `Ctx`'s symbols, names, and data, and the thing that must not point
into `Ctx` is the loaded program (see "Keeping the program apart from the
compiler").

## What exists now

- `luvc_compile` makes IL and nothing else. `LuvcOutput` ends at
  `LUVC_OUTPUT_COMPILE_TO_IL`, and `Ctx.on_func` is only used to dump IL
  text (`luvc_on_func` in `libluvc.c`).
- Functions are `Sym`s in `Ctx.syms`, named as in [D40](D40-mangling.md).
  The root module's functions and foreign functions both have `module`
  NULL, so they're printed as bare names (`@main`, `@luv_format_ptr`). The
  `@` is only the IL dump's sigil and isn't part of the name.
- Constant data is `IlData` in `Ctx.data`, with bytes in `Ctx.databytes`
  and `IlReloc`s in `Ctx.relocs` for the 8-byte addresses inside it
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
  `llvm-readobj-18` and `llvm-objdump-18`. The Windows VM has MSVC
  (`link.exe`, `dumpbin`) and LLVM.

## The object

The object is what the backend adds to `Ctx` while it compiles: the code,
the relocations in the code, and where each function starts. Everything
else in an object file is already in `Ctx` and is read from there, as
const: the symbols are `Ctx.syms`, their names are built from each
`Sym`'s interned names, and the data is `Ctx.data`, `Ctx.databytes`, and
`Ctx.relocs`.

The object is declared in `luvr.h`, not `libluvc.h`. Both of its readers
run inside `luvc_compile`, before the `Ctx` is freed: the COFF writer in
this step, and the in-memory loader in step 6. A program that embeds luv
gets the `.obj` bytes, or later the loaded program, and never sees
sections or symbols.

```c
typedef enum ObjRelocKind {
  // The 4 bytes at off are S + A - (P + 4), where P is the address of the 4
  // bytes. This is a call's or jmp's rel32, and a RIP-relative operand at
  // the end of its instruction.
  OBJ_RELOC_REL32,
  // The 8 bytes at off are S + A.
  OBJ_RELOC_ADDR64,
} ObjRelocKind;

// A relocation in the code. Its target is a function or data, as for an
// IlReloc.
typedef struct ObjReloc {
  u32 off;  // in Obj.text
  i32 addend;
  union {
    SymId sym;
    DataId data;
  };
  bool is_sym;
  u8 kind;  // ObjRelocKind
} ObjReloc;

// A function's code in Obj.text.
typedef struct ObjFunc {
  SymId sym;
  u32 off;
} ObjFunc;

typedef struct Obj {
  VEC(u8) text;
  VEC(ObjReloc) text_relocs;
  // The functions in text, in the order they were emitted.
  VEC(ObjFunc) funcs;
} Obj;
```

`Ctx` has an `Obj`, which is empty unless the output is an object. The
names are placeholders until the pieces are written.

### Why it looks like this

- **Sharing `Ctx`, rather than copying out.** A separate object would
  copy every symbol's name into its own buffer, every piece of data into
  its own section, and every `IlReloc` into its own relocations, only for
  the writer to copy them all again into the file. The writer reads them
  where they are instead.
- **One `.text`, not a section per function.** COFF would allow a
  section per function, as `/Gy` does, so that the linker can drop unused
  functions and fold duplicates. A program is one unit for now
  ([D36](D36-compilation-units.md)), and every generic instance is made
  once, so there's nothing to fold. A section per function waits until
  there's a plan for compiling modules separately, which is when unused
  and duplicate functions start to matter to the linker.
- **Each relocation has its addend in the record**, as ELF's RELA
  relocations do. COFF stores the addend in the bytes under the
  relocation, so the COFF writer writes the addend there. The loader
  writes the final value there, and needs no read first. The ELF and
  Mach-O writers in step 10 have the addend at hand either way.
- **REL32's addend is relative to the end of the 4 bytes**, as COFF's
  `IMAGE_REL_AMD64_REL32` is. A call or a RIP-relative operand at the end
  of an instruction then has an addend of 0, and so does almost every
  relocation in code. ELF's `R_X86_64_PC32` is relative to the start of
  the 4 bytes, so the ELF writer subtracts 4. An operand that has an
  immediate after it, such as `mov dword [rip + x], 5`, has an addend of
  minus the immediate's size. COFF also has `REL32_1` to `REL32_5` for
  that case, but plain `REL32` with an addend in the bytes does the same.
- **Where data goes is decided by the writer.** Each `IlData` goes in
  `.rdata`, `.data`, or `.bss` (`writable` and `zero`), at the next
  multiple of its alignment. The offsets are only needed while writing,
  so they're in an array of the writer's, indexed by `DataId`. A
  relocation inside data (`IlReloc`) becomes an `ADDR64` relocation in
  that data's section, with an addend of 0.
- **Each `IlData` gets a local symbol**, rather than relocations against
  the section with the data's offset as the addend. clang does the same
  for a `static const` array. It costs a symbol for each piece of data,
  and makes `llvm-objdump -d -r` print `lea rcx, [rip + $d3]` instead of
  an offset into `.rdata`. The name only has to be readable, because the
  linker resolves a local symbol by its index, not its name.

Data is only needed once code refers to it, which is step 7 (`print`'s
strings). Step 4's objects have only `.text`, and the writer's data
sections are written then.

### How the compiler fills it

With `LUVC_OUTPUT_OBJECT`, `on_func` is set to a function that generates
code for the function, appends it to `Obj.text`, and appends the
function and its offset to `Obj.funcs`. A call or a function value adds an `ObjReloc` whose
target is the callee's `SymId`, whether or not the callee has been
emitted yet.

In this step there's no code generator, and each function gets a
hand-encoded body instead:

- A function whose IL has a `CALL` of a function by name (a `KSYM`
  callee) gets `jmp rel32` to the first one. That's a tail call with a
  `REL32` relocation to a luv function or a foreign one, and like the
  other body, needs no frame or unwind data.
- Any other function gets `xor eax, eax`, `ret`.

The bodies are only there to put functions, symbols, and relocations to
both kinds of target in the object. Running the program only makes sense
when `main` has no calls, so that its body is `xor eax, eax`, `ret`. A
`jmp` goes to its target with whatever is in the argument registers, and
a runtime function called that way can crash. Step 5's code generator
replaces the bodies.

At the end of `luvc_compile`, and before `ctx_free`, the writer is run on
the `Ctx`, and passes the file's bytes to a new `on_obj_bytes` callback in
`LuvcOptions`, in pieces, as `on_il_text` does for IL text.

## Keeping the program apart from the compiler

The aim of D25 Decisions 2 is that a running program never points into
the compiler's memory, so that the `Ctx` can be freed while the program
runs.

- **For `luv build`**, the `.obj` file can't point into the compiler.
  The writer only reads the `Ctx` while it writes.
- **For `luv run`** (step 6), the loader reads `Obj` and `Ctx` directly,
  as the writer does, and never COFF. It copies `.text` and the data into
  memory of its own, applies the relocations, and looks up the foreign
  functions by name. Then `luvc_compile` frees the `Ctx`, with the debug
  fill first in debug builds, and only then is the program run. A pointer
  into the compiler that leaked into the loaded program then fails at
  once.

So the loaded program is what's checked, and the object can share
anything in `Ctx`.

What exactly the loader is given, and at what point it takes over from
the compiler, is decided in step 6. It could be `Obj` and `Ctx` at the
end of the compile, as above, or something smaller made for the loader,
such as each function's code and relocations as it's generated. Nothing
in this step depends on that choice.

## The COFF writer

`coff_write(const Ctx*, write, user)` writes the object as a COFF `.obj`
for x64 Windows. It runs on any host: the Mac writes Windows objects, and
`llvm-readobj` reads them there.

The records are C structs that are filled in and written whole. There
are five, with 3 to 10 fields each:

| Struct | Bytes | Fields | Packing |
|---|---|---|---|
| file header | 20 | 7 | natural |
| section header | 40 | 10 | natural |
| relocation | 10 | 3 | `#pragma pack(1)` |
| symbol | 18 | 6 | `#pragma pack(1)` |
| section symbol's auxiliary record | 18 | 6, and 3 unused bytes | `#pragma pack(1)` |

The file and section headers have no padding with natural alignment. The
other three would be padded to 12 and 20 bytes, so they're declared
inside `#pragma pack(push, 1)`, which clang, gcc, and MSVC all accept. Each
size is checked with a `static_assert`. A section's relocations and the
symbol table are each built in a `VEC` of these structs and written in
one call. COFF is little endian, and so is every host luvr supports, so
nothing is byte swapped.

### Which symbols are written

The functions that have been emitted are written in the order they were
emitted, followed by the ones that a relocation refers to. Others, such as a
foreign function that's declared but never called, are left out. A
symbol's index in the file is in an array of the writer's, indexed by
`SymId`, filled in before the relocations are written.

- A function that's been emitted is defined in `.text`. It's local, as
  D40 says for the root module's functions, so a root function named like
  a C function (`write`, `abs`) can't clash when linking. Other modules'
  functions are also local while a program is one unit.
- A function that's referred to but never emitted is a foreign function,
  and is an undefined, global symbol for the linker to find in another
  object.
- `luv_main`, the entry point, is the only global symbol that's defined
  (see "`luv build` and the entry point").

Names are built from the `Sym`'s parts by the same function as the IL
dump's, without the `@`. `il_dump_sym_name` becomes a function that
appends a symbol's name to a byte buffer, which both use.

### The layout

In file order:

1. **The file header** (20 bytes). `Machine` is `IMAGE_FILE_MACHINE_AMD64`
   (`0x8664`). `TimeDateStamp` is 0, so that the same input always gives
   the same bytes. There's no optional header, and `Characteristics` is 0.
2. **The section headers** (40 bytes each), for the sections that aren't
   empty, in the order `.text`, `.rdata`, `.data`, `.bss`. `VirtualSize`
   and `VirtualAddress` are 0, as they are in objects. `.bss` has its size
   in `SizeOfRawData` and no raw data. `Characteristics`:

   | Section | Flags |
   |---|---|
   | `.text` | `CNT_CODE`, `MEM_EXECUTE`, `MEM_READ` |
   | `.rdata` | `CNT_INITIALIZED_DATA`, `MEM_READ` |
   | `.data` | `CNT_INITIALIZED_DATA`, `MEM_READ`, `MEM_WRITE` |
   | `.bss` | `CNT_UNINITIALIZED_DATA`, `MEM_READ`, `MEM_WRITE` |

   Each also has an `IMAGE_SCN_ALIGN_*` flag for its alignment, which is
   `(log2(align) + 1) << 20`, so 16 bytes is `0x00500000`. `.text` is
   aligned to 16 bytes, and a data section to the largest alignment of the
   data in it.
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
   Then the functions, `luv_main`, and the data:
   - `Value` is the offset in the section, and `SectionNumber` is the
     section's 1-based index in the file, or 0 for an undefined symbol.
   - `Type` is `0x20` for a function, which `dumpbin` and the debugger
     show, and 0 otherwise.
   - `StorageClass` is `IMAGE_SYM_CLASS_EXTERNAL` (2) for global and
     undefined symbols, and `IMAGE_SYM_CLASS_STATIC` (3) for local ones.

   A symbol's index, which relocations refer to, counts the auxiliary
   records, so the first function is file symbol `2 * num_sections`.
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
  on the link line. Once `luv build` runs the linker, it names the runtime
  itself, so this won't be needed.
- **`.pdata` and `.xdata`.** Win64 needs a function table entry for every
  function that changes `rsp` or saves a nonvolatile register. A leaf
  function that does neither, such as `xor eax, eax`, `ret`, or a single
  `jmp rel32`, needs none, so unwind data waits for prologues in step 5.
  It's also the first use of a third relocation kind,
  `IMAGE_REL_AMD64_ADDR32NB`, for the image-relative addresses in
  `.pdata`.

## `luv build` and the entry point

`luv build x.luv -o x.obj` compiles with `LUVC_OUTPUT_OBJECT` and writes
the bytes from `on_obj_bytes` to the file. The `-o` file's extension
decides what's made: `.obj` or `.o` is an object, and `.exe` or no
extension is an executable. Only objects are made in this step, and
anything else is an error. Running the linker from `luv build` comes
later, which needs a way to find `link.exe`, `lld-link`, or the system's
linker, and the runtime library.

The program's `main` and C's `main` can't both be called `main`. Since
the program's `main` is a root function, it's local, so the two don't
clash when linking. But the runtime's C `main` has to find it, through a
global symbol:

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

- `luv_main` returns the exit status as an `int64_t` in `rax`, since a
  luv `int` is 64 bits. It's `main`'s result for an `int main`, and 0 for
  a `main` with no result, as the test runner expects. The C `main`
  truncates it to an `int`.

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

### Tests in the repo

The tests run an external tool on what `luv build` writes and compare its
text with the test's header, rather than checking bytes in a unittest,
which would only repeat the writer. They're tests in `test/obj/`, run by
`check_test.py`:

```
# DISASM: <helper>:
# DISASM:     xor eax, eax
# DISASM:     ret
# DISASM: <luv_main>:
# DISASM: <main>:
# DISASM:     jmp 0 <main+0x5>
# DISASM:         IMAGE_REL_AMD64_REL32 helper
```

Every function is disassembled except the prelude's 45, so a function
that isn't expected shows up as a failure. Whitespace in each line is
collapsed before comparing, so the instructions can be indented in the
header.

- `check_test.py` runs `luv build` to a `.obj` next to the test's result
  file in the build directory, then `llvm-objdump -d -r
  --show-all-symbols --no-leading-addr --no-show-raw-insn
  --x86-asm-syntax=intel`. It leaves out the file name and section lines,
  the section symbols' labels, and each block of labels whose labels are
  all the prelude's, with the instructions after it.
- `--show-all-symbols` prints every label at an address. Without it,
  `llvm-objdump` prints only one, so `luv_main` wouldn't be shown with
  `main`.
- Without leading addresses, the output doesn't change when a function
  moves, such as when the prelude changes. Branch targets are still
  printed as offsets in `.text`, so `check_test.py` replaces the number
  before a `<symbol+offset>` with 0.
- `llvm-objdump` is `/opt/homebrew/opt/llvm/bin/llvm-objdump` on the
  Mac, `llvm-objdump-18` on the desktop, and
  `C:\Program Files\LLVM\bin\llvm-objdump.exe` in the VM, from the
  LLVM that `setup.ps1` installs, which isn't on `PATH` in an ssh session.
  `llvm-objdump` on `PATH` is tried first. If it isn't found, the
  `test/obj/` tests fail with a message that names it, rather than being
  skipped, so that a machine without it doesn't look green.

These tests carry on into step 5, where they show the code that's
generated for small functions, as `luv il` dumps show the IL now.

The headers, section flags, and the string table aren't in these tests.
They're checked by hand with `llvm-readobj` and `dumpbin` in the pieces
that write them, and after that by linking.

### By hand, in the pieces

- **On the Mac**:
  - `llvm-readobj --file-headers --sections --symbols --relocations`
    for the headers, flags, symbols, and relocations.
  - `lld-link /nodefaultlib /force:unresolved /entry:luv_main
    /subsystem:console` to check that the relocations between luv
    functions resolve into an executable. `/force:unresolved` lets the
    runtime's functions stay unresolved, since the runtime isn't linked
    here. The executable can't be run on the Mac.
- **In the VM**: `dumpbin /all`, which is Microsoft's reading of the
  format rather than LLVM's, then a link with `link.exe` and `luvrt.lib`,
  and a run that checks the exit status.

Native runs in the test runner come with the loader in step 6 (D25
Decisions 5).

## The pieces

Each is one crit review. `luv build` comes early, so that every later
piece is checked by a test in `test/obj/`.

1. **The symbol name function.** `il_dump_sym_name` split into a function
   that appends a name to a byte buffer, with the IL dump using it. The
   dump doesn't change.
2. **`luv build`, with `.text` and its section header.** `Obj`,
   `LUVC_OUTPUT_OBJECT`, `on_obj_bytes`, the command and its `-o`
   extension check in `luv.c`, the `on_func` that appends `xor eax, eax`,
   `ret` for every function, and the writer's file header, `.text`
   header, and bytes. No symbols yet, so it's checked with `llvm-readobj
   --file-headers --sections`, and `dumpbin` in the VM.
3. **Symbols and the string table**, for the functions that are emitted,
   with the section symbols and `luv_main`. Adds the `test/obj/` tests to
   `check_test.py` and the first test.
4. **Relocations.** `ObjReloc`, the `jmp rel32` body for a function that
   calls another, the relocations in `.text`, the overflow record, and
   undefined symbols for the functions that are only referred to. A test
   with a call to a luv function and one to a foreign function. Checked by
   linking with `lld-link` on the Mac.
5. **The runtime's `main`, `luvrt.lib`, and a link in the VM.**
   `runtime_main.c`, the library in `gen_ninja.py`, and a script in
   `misc/winvm/` that builds, links, and runs a program and prints its
   exit status. The program's `main` has no calls, so it returns 0.
   Changing its body by hand to `mov eax, 42`, `ret` shows a value coming
   through.

Before piece 2, the VM's clock is compared with the Mac's
(`misc/winvm/README.md`), and `misc/winvm/sync.sh d test` is run, so that
the VM starts from a passing state.

## Decisions (2026-12-20)

1. **The entry point** is a global `luv_main`, the program's `main`'s C
   entry, called by the C `main` in `src/runtime_main.c`, so that the
   CRT's startup runs as it does for C programs.
2. **`luv build` doesn't run the linker yet**, so that finding
   `link.exe`, `lld-link`, or another linker can wait. It will later. The
   `-o` extension decides: `.obj` or `.o` is compiled only, and `.exe` or
   no extension is linked, which is an error until linking is added.
3. **No `.drectve`.** Once `luv build` runs the linker, it names the
   runtime library on the link line itself.
4. **No byte-compare unittest.** The tests in `test/obj/` compare
   `llvm-objdump`'s text instead.
5. **One `.text`**, until there's a plan for compiling modules
   separately.

## Done (2026-12-20)

All five pieces are in, as described above, except for these
differences:

- **`Obj`** has `funcs`, a list of each emitted function's `SymId` and
  offset in emission order, instead of `func_offs` indexed by `SymId`.
  `ObjReloc` is `{off, addend, sym}`: the kind and the data target come
  with `ADDR64` and data in step 7. The 4 bytes at a relocation hold its
  addend, as COFF expects, so the writer doesn't change `.text`.
- **`coff_write` takes `Ctx*`**, since it allocates. It only changes
  `Ctx.coff`, which has the relocations, symbol table, string table, and
  each function's symbol index while they're built.
- **More than 65535 relocations** is a `CHECK`, rather than the overflow
  record, until a program needs it.
- **Symbol order** is `.text` and its auxiliary record, the emitted
  functions in emission order, `luv_main`, then undefined symbols for the
  functions that a relocation refers to and that weren't emitted.
- **`test/obj/` tests** disassemble every function except the prelude's,
  with `--show-all-symbols`, so there's no header naming the functions.
- **Linking** is checked with `misc/winvm/run.sh`. With `main`'s body
  changed by hand to `mov eax, 42`, `ret`, a `main` with no calls and one
  that jumps to another function both exit with 42 in the VM.

**Data (2026-12-30).** The data sections and `ADDR64` are in, as described
above, except for these differences:

- **All four sections are always written**, even if they're empty, so that
  their numbers and their symbols' indexes are constants. clang also writes
  empty ones.
- **`ObjReloc` has no kind.** Every relocation in the code is a `REL32`, and
  every one inside data is an `ADDR64`.
- **All of the data is written**, including the prelude's that nothing
  refers to. Its symbols are named as in IL dumps, such as `.dat21`.

## Still open

- What the loader is given in step 6, and when it takes over from the
  compiler (see "Keeping the program apart from the compiler").
