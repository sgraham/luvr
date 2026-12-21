# D54 Executables without a system linker (future)

Written 2026-12-21. A plan for later, not a decision. It answers
[D25](D25-backend.md)'s open questions 5 (whether executables are written
directly) and 6 (whether external objects are loaded) with "probably, after
the loader".

## The idea

minc (https://minc.dev/compiler.html) has no object files for its own code
and runs no linker. The compiler places the code and data, applies the
relocations, and writes PE, ELF, or Mach-O itself, with import tables it
makes from `extern "kernel32.dll"`-style declarations. There's no C
runtime. C objects can be added with `--link`, with restrictions: objects
with static constructors are refused, and calls that the C compiler adds,
such as gcc's stack protector, need the library they come from.

For a program that's all luv, `luv build` would then make an `.exe` in
about the time that it takes to compile, with nothing to find or install.
Running `link.exe` or `lld-link` costs much more than the compile of a
small program, and finding `link.exe` is its own problem (D52 Decisions 2).

## Why not yet

The `.obj` writer and the system linker stay while the code generator is
written. `link.exe`, `dumpbin`, and `llvm-objdump` read our output
independently of anything we wrote, which is the check that's wanted while
the generator is new. Afterwards, they stay as the general path for C code
that needs the CRT, and as a second check on the PE writer.

## What it takes

- **A PE writer**, as a consumer after the step 6 loader. The loader
  already lays out the sections, applies the relocations, and resolves
  external symbols. The writer adds the file headers, an import table,
  `.pdata` in the exception directory, and either a `.reloc` section for
  the `ADDR64` relocations or a fixed base address without ASLR. D25
  estimated 0.6k lines.
- **A CRT-free runtime.** On 2026-12-20, `luvrt.lib` (debug) needed, beyond
  three kernel32 functions (`GetStdHandle`, `VirtualAlloc`, `WriteFile`):
  - `/GS`: `__security_cookie`, `__security_check_cookie`, and
    `__GSHandlerCheck`.
  - float_str.c's slow path: `__stdio_common_vsprintf` and `strtod`, and
    a COMDAT for the inline `__local_stdio_printf_options`.
  - `memcpy`, `memset`, `strlen`, `strcpy`, `abs`, `atoi`, `fabs`,
    `_dclass`, `_dsign`, and `_fltused`.
  - `/DEFAULTLIB:LIBCMT` and `/DEFAULTLIB:OLDNAMES` in `.drectve`.

  Building with `/GS-` and `/Zl`, defining the memory and string functions
  in the runtime, replacing the float formatting (the zmij todo), and
  defining `_fltused` leaves only the kernel32 imports. The entry point is
  then the runtime's own, in place of the CRT's `mainCRTStartup`: it calls
  `luv_context_init`, then `luv_main`, then `ExitProcess`.
- **A COFF reader** for C objects, as a producer of the same sections and
  relocations as the code generator, so that the loader and the PE writer
  both get it (D25 "Keeping the modes equal"). The problem can be made
  smaller by accepting only what a CRT-free object from cl or clang
  contains: the usual sections, `.pdata` and `.xdata`, the `REL32`,
  `ADDR64`, and `ADDR32NB` relocations, and COMDATs resolved by taking the
  first. `.debug$*` is skipped, and anything else is an error. A rough
  guess is 300 to 500 lines, and about 150 more for the import table.
- **Where an import comes from.** The DLL for each function is named in
  the `foreign` declaration, as minc does, or found in a built-in table for
  the runtime's few functions. Reading the Windows SDK's import libraries
  would also work, but needs the SDK to be found.

## Debug info

`link.exe` makes a PDB from the CodeView sections in the objects. Writing
our own linker gives that up, but it saves less than it seems: the CodeView
records (`.debug$S` and `.debug$T`) for luv code would have to be written by
us either way, and that's most of the work. The part `link.exe` does is
turning those records into a PDB. With our own writer, we'd write the PDB
from what the compiler knows directly, as the user's `dyn_basic_pdb.h`
already does for JIT code with files and lines. What's lost is the C
runtime's debug info in a built `.exe`, unless the COFF reader also reads
its CodeView.

## Other targets

- **Linux:** a static ELF with no libc is the simplest of the three, if the
  runtime makes system calls itself.
- **macOS:** the system calls aren't stable, so a program has to link
  libSystem dynamically. That needs the dyld load commands and binding
  information, and an ad-hoc code signature, which makes Mach-O the most
  work.

## When

After the step 6 loader, since the PE writer is mostly the loader's work
written to a file. Nothing in the code generator depends on it: its output
is the object either way.
