# D39 ConstInt without `__int128` (approach decided)

Written 2026-11-29. [D28](D28-constants.md) made untyped integer constants
`__int128` behind a `ConstInt` typedef, and said "a version over two
`u64`s" would come later for MSVC. That time has come: `parser.c` stops
at `#error "ConstInt needs an implementation without __int128"` under
`cl`. clang-cl gets further, since it accepts `__int128` in the front end,
but the link fails because the MSVC runtime doesn't have compiler-rt's
128-bit helpers.

This note lists what `ConstInt` is used for, the ways to replace it, and
the steps. Decided 2026-11-29: option B, `__int128` where it's supported
and two `u64`s on Windows, behind one set of helpers. The semantics in D28 don't change: 128-bit two's complement,
and an overflow error when a result goes past it.

## What's used

All uses are in `src/parser.c`, about 70 lines. The lexer's integer is a
`u64` (`Token.v.i`), so `__int128` doesn't leak out of the parser.

| Use | Where | Operations |
|---|---|---|
| Literals and small values | `primary()`, `sizeof`/`alignof`/`offsetof`, `len` of arrays, `ExpDesc one` | from `u64`, from small `int` |
| Fast path of the conversion check | `check_const_conversion()` | `(ConstUInt)v >= 128` |
| Range checks | `const_fits_in_type()`, `array_size()`, `check_shift_count()`, array index checks | `<`, `>=`, `1 << n`, negation, compare with `0`, `UINT32_MAX`, a bit width, an array count |
| Folding | `fold_arith()` | `__builtin_add_overflow`, `_sub_`, `_mul_`, `/`, `%`, `|`, `^`, `&`, `<<` (with overflow test by shifting back), arithmetic `>>` |
| Unary ops | `unary_arith()` | `~`, `0 - x` with overflow, `((1 << n) - 1) ^ x` |
| Comparison folding | `fold_compare()` | three-way compare |
| Floats | `fold_cast()`, `fold_arith()`, `fold_compare()`, `const_exact_in_float()`, field defaults | `(double)v`, `(float)v`, `(ConstInt)d` |
| Output | `int_str()` | unsigned `/ 10` and `% 10` |
| Emission | `emit_to_ref()`, `emit_index()`, field default images | truncate to `u64`, `offset + i * size` |

So it is close to the full set: add, subtract and multiply with overflow,
signed divide and remainder, the bitwise ops, both shifts, compares, and
conversions to and from `u64` and `double`. Only one function needs an
unsigned divide (`int_str()`), and that one only by 10.

The symbols clang-cl can't find are the compiler-rt routines that clang
calls instead of inlining: `__divti3`, `__modti3`, `__udivti3` and
`__umodti3` (divide and remainder), `__muloti4` (signed multiply with
overflow), and `__floattidf`, `__floattisf` and `__fixdfti` (conversions to
and from floats). Add, subtract, shifts and compares are inlined, which is
why they don't show up.

## Options

### A. A struct of two `u64`s, everywhere

    typedef struct ConstInt { u64 lo; u64 hi; } ConstInt;  // two's complement; hi's top bit is the sign

All arithmetic goes through `ci_*` functions in plain C, on every compiler
and platform. `__int128` is no longer used anywhere in the compiler.

- One code path. The Windows build runs the same code as Linux and macOS,
  so what's tested on one is tested on all.
- Doesn't depend on intrinsics (`_umul128` and `_addcarry_u64` are x64
  only, and arm64 MSVC has `__umulh` instead), or on which runtime
  library is linked.
- Every use in the parser is rewritten as a call. `a < b` becomes
  `ci_lt(a, b)` and `e.cv.i < 0` becomes `ci_is_neg(e.cv.i)`. It's harder
  to read, and D28 already planned for helpers.
- It's slower than `__int128`, but constants are rare compared with
  everything else the parser does, and the paths that run often (setting
  a literal, the `< 128` check) stay a store or two compares. It should be
  within noise on the benchmarks, and that needs measuring.

Not chosen (see the decision below).

### B. The same helpers, over `__int128` where it exists (chosen)

The `ci_*` API from A, implemented as one-liners over `__int128` on
clang and gcc where `__int128` works, and as the struct on Windows (`cl`
and clang-cl).

- Linux and macOS keep the code the compiler generates, and the native
  build doesn't pay for anything it doesn't need.
- The parser is written once, against `ci_*`, so it doesn't care which is
  underneath.
- Two implementations. Left alone, the struct one would only run on
  Windows, so a bug in it would only be found there. Two things fix that
  (see Where it lives and Testing): the struct functions are always
  compiled, under their own names, so `unittest.c` can compare them with
  `__int128` on Linux and macOS, and `-DCONST_INT_PORTABLE=1` makes the
  struct the `ConstInt` on any platform, so the whole `.luv` suite can run
  through it.
- `__int128` is right there as the test oracle.

### C. Link compiler-rt for clang-cl, and give up on `cl`

Pass `clang_rt.builtins-x86_64.lib` from the LLVM install to the clang-cl
link. No code changes.

- Fixes clang-cl in one line of `gen_ninja.py`.
- `--msvc` stays broken, and D16 says the library is plain portable C, so
  an embedder using `cl` can't build it.
- The library path depends on where LLVM is installed and its version
  (`lib/clang/<ver>/lib/windows`), and a stb-style single header shouldn't
  need an extra runtime library.

It's a stopgap at best. Rejected 2026-11-29: Windows has been broken for a
while, and can stay broken until B is done.

### D. Use less than 128 bits

Sign and a `u64` magnitude cover every value of every integer type,
from `-2^63` to `2^64 - 1`, and every op on that is a `u64` op with
`__builtin_*_overflow` or MSVC's equivalents.

- Much less code.
- Changes D28: `(1 << 64) - 1` overflows in the middle, and so does
  anything else that goes past 64 bits and comes back. Go allows those
  (with arbitrary precision), and D28 kept 128 bits to allow them.

Rejected, since it changes the language.

### E. C++ operator overloading, or a big-integer library

Operators on a class would keep the parser readable, but the project is C.
A library (like a bignum or a `uint128_t` header) brings in far more than
is needed and has to fit D16's no-allocation, no-globals rules. Neither
fits.

### Decision: B

Decided 2026-11-29. `__int128` where the compiler supports it fully, the
two-`u64` struct on Windows, and one `ci_*` API that the parser uses
everywhere. B's cost, a second implementation that only Windows would
otherwise run, is covered by always compiling the struct functions and
testing them against `__int128` on Linux and macOS, and by a build flag
that selects them on any platform.

Revised 2026-11-30: B is built first, and then measured against the
struct on Linux to decide whether to switch to A (see "Measuring B
against A").

## The implementation

### Representation

Native: `__int128` as now. Portable: `struct { u64 lo; u64 hi; }`, two's
complement, with `hi` read as signed for signed operations. Unsigned values
(only needed in `int_str()` and inside the multiply and divide) use the
same struct, with separate functions such as `ci_udivmod_u64()`, rather
than another type for `ConstUInt`. The native side drops `ConstUInt` from
the parser too, and keeps `unsigned __int128` only inside the helpers.

The native path is selected by

    #if defined(__SIZEOF_INT128__) && !defined(_MSC_VER) && !CONST_INT_PORTABLE

clang-cl defines both `__SIZEOF_INT128__` and `_MSC_VER`, and has to take
the portable path, since its problem is the missing runtime routines, not
the type.

The struct's natural alignment is 8, where `__int128`'s is 16 on SysV and
Apple arm64. Left that way, the checking build's `ExpDesc` would be 24
bytes on Windows and 32 elsewhere (the emitting build is 32 on both), and
the `static_assert` in `parser.c` would need to know which. So the struct
is declared `alignas(16)` (decided 2026-11-29), which keeps every layout
the same on every platform, and the asserts unchanged, for 8 bytes of
padding in the checking build on Windows.

### The functions

Names and the operations they replace. All take and return by value. On
the native path, each is a `static inline` one-liner: `a + b`,
`__builtin_add_overflow`, `(double)v`, and so on. The portable versions
are out of line (see Where it lives), and the notes are about them.

| Function | Replaces | Notes |
|---|---|---|
| `ci_from_i64`, `ci_from_u64` | casts in assignments | sign or zero extend |
| `ci_lo` | `(u64)v`, `(u32)v` | truncate |
| `ci_is_neg`, `ci_is_zero` | `v < 0`, `v == 0` | one compare each |
| `ci_cmp` | `<`, `>`, `==` in `fold_compare()` and range checks | signed compare of `hi`, then unsigned of `lo` |
| `ci_lt_u64` (or `ci_cmp` with `ci_from_u64`) | `v > UINT32_MAX`, `v >= bits`, `v >= count` | for the many compares against a small value |
| `ci_and`, `ci_or`, `ci_xor`, `ci_not` | `&`, `|`, `^`, `~` | per word |
| `ci_add_ovf`, `ci_sub_ovf` | `__builtin_add/sub_overflow` | carry from `lo`, overflow when the operands' signs match and the result's doesn't |
| `ci_neg_ovf` | `__builtin_sub_overflow(0, x, ...)` | overflows only for the minimum |
| `ci_mul_ovf` | `__builtin_mul_overflow` | see below |
| `ci_divmod` | `/`, `%` | see below |
| `ci_shl`, `ci_sar` | `<<` on `ConstUInt`, `>>` | counts 0 to 127, handling 0 and 64 and above separately, since shifting a `u64` by 64 is undefined |
| `ci_to_double`, `ci_to_float` | `(double)v`, `(float)v` | see below |
| `ci_from_double` | `(ConstInt)d` | `d` is integral and in `[-2^127, 2^127)`, which callers already check |
| `ci_udivmod_u64` | `u / 10`, `u % 10` in `int_str()` | divide by a `u64` |

Callers keep their structure: `fold_arith()`'s `<<` overflow test still
shifts left and back, `const_fits_in_type()` still compares against
`1 << bits`.

### The hard parts

Most of the table is a few lines each. Three need care:

**Multiply with overflow.** Take magnitudes of both operands. If both
have a nonzero `hi`, the product is at least `2^128`, which overflows.
Otherwise it's at most two 64×64→128 multiplies (`a.lo * b.lo`, and
`a.hi * b.lo` or `a.lo * b.hi` shifted up 64), with overflow if the
second's high half is nonzero or the add carries. Then the magnitude has
to be at most `2^127 - 1`, or `2^127` when the result is negative, before
the sign is applied. The 64×64→128 multiply is done with 32-bit halves in
plain C (four multiplies), which is the same code `_umul128` would replace.
About 40 lines.

**Divide and remainder.** Signs handled as C does (truncate toward zero,
remainder has the dividend's sign), on magnitudes. `fold_arith()` already
handles `b == -1` before dividing, so the minimum divided by -1 never
reaches it. For the unsigned divide, a shift-and-subtract loop (one bit
per iteration, up to 128) is about 15 lines, is easy to check, and the
cost doesn't matter for constants. When both operands fit in a `u64`,
which is nearly always, a fast path uses the `u64` `/`. Hacker's Delight's
`divlu` with normalization is faster in general but longer and easier to
get wrong. `ci_udivmod_u64()` for `int_str()` can divide `hi` and then
`(rem:lo)` 32 bits at a time, or just call the general one.

**Conversion to `double` and `float`.** It has to round correctly
(nearest, ties to even), because `const_exact_in_float()` compares the
result with the original to decide whether a constant is exact in `f64` or
`f32`, and `fold_cast()` reports what `cast f32(x)` gives. Converting
`hi` and `lo` separately and adding (`hi * 2^64 + lo`) rounds twice, and
gets some values wrong. Instead: on the magnitude, if `hi` is zero,
convert `lo` directly. Otherwise shift the top 64 bits down into a `u64`,
OR a 1 into its lowest bit if any of the shifted-out bits were set (a
sticky bit, which is far below where a `double` or `float` rounds, so it
only breaks ties correctly), convert that `u64`, and scale by the shift
with `ldexp`. The same works for `float` with `(float)u64`. The current
code's `(double)(float)v` for f32 becomes `(double)ci_to_float(v)`.

The `u64` to `double` conversion relies on the C compiler doing it
correctly, which `cl` and clang both do on x64 and arm64.

`ci_from_double()` is the reverse and doesn't round: below `2^63` in
magnitude, `(i64)d`; otherwise `frexp` gives the exponent, the 53-bit
mantissa becomes a `u64`, which is shifted left into place.

### Where it lives

The portable functions are split by size (decided 2026-11-30). The short
ones are `static inline` in `luvr.h`: `cip_from_i64`, `cip_from_u64`,
`cip_lo`, `cip_is_neg`, `cip_is_zero`, `cip_cmp`, `cip_lt_u64`, the
bitwise ops, and `cip_add_ovf`, `cip_sub_ovf` and `cip_neg_ovf`. The long
ones are out of line in a new `src/const_int.c`: `cip_mul_ovf`,
`cip_divmod`, `cip_udivmod_u64`, the shifts, and the conversions to and
from `double` and `float`. The `ConstInt` typedef moves from `parser.c` to
`luvr.h`, in a section with three parts:

1. The portable type and its functions, always present, under their own
   names: `CiPortable` and `cip_add_ovf()`, `cip_mul_ovf()`, and so on.
   The short ones are defined here and the long ones are declared.
2. If native: `typedef __int128 ConstInt` and `ci_*` as `static inline`
   one-liners over it.
3. Otherwise: `typedef CiPortable ConstInt` and each `ci_*` defined as a
   macro for its `cip_*`, so the forwarding adds no bodies either.

`src/const_int.c` is compiled on every platform and added to the `luv`
and `unittest` targets in `gen_ninja.py`. That, and part 1 always being
declared, is what lets `unittest.c` compare the portable functions with
`__int128` in a normal Linux or macOS build. The stb-style single header
picks up `const_int.c` like the other `.c` files.

The paths that run often (setting a literal's value, the `< 128` check in
`check_const_conversion()`) only use the short functions, so they're
inlined on every platform without LTCG. The long functions are calls, but
`__int128`'s multiply, divide and float conversions are calls to
compiler-rt too, so the native path doesn't avoid that cost either.

`gen_ninja.py` gets a `--portable-int` option (as `--msvc` is done) that
adds `-DCONST_INT_PORTABLE=1` and builds into its own `out/` directory, so
`m d --portable-int test` runs the whole suite through the struct on Linux
or macOS.

### Size

About 250 lines for the portable functions in `const_int.c`, maybe 300
with comments, and about 60 in `luvr.h` for the declarations, the native
one-liners and the forwarding macros. About 70 lines in
`parser.c` change, nearly all mechanically. A day of work, most of it
spent on testing the multiply, divide and float conversions.

## Testing

- The existing tests: `test/errors/*_overflow.luv`, the shift count
  errors, `cast_const*.luv`, `float_constants.luv` and the `const_*`
  tests cover the folding paths through the parser. They have to pass
  unchanged on all three platforms, under `--msvc`, and under
  `--portable-int` on Linux or macOS.
- A differential test in `unittest.c`, built where `__SIZEOF_INT128__` is
  defined (Linux, macOS): every `cip_*` function against the `__int128`
  operation, over a set of edge values (0, ±1, ±2, `INT64_MIN`/`MAX`,
  `UINT64_MAX`, `2^64`, `2^126`, the 128-bit minimum and maximum, and
  each of those ±1), all pairs, plus some thousands of random pairs from a
  fixed seed, with random widths so that small and large values are both
  common. For overflow functions, the flag and (when there's no overflow)
  the result must match. For the float conversions, every value with a
  tie at the rounding position. Windows doesn't run it, since there's no
  `__int128` to compare with, but the code it tests is the code Windows
  runs.
- A few `.luv` tests added for paths that aren't covered yet, which the
  table above suggests: an untyped constant past 64 bits that comes back
  (`(1 << 100) >> 90`), untyped multiply and divide past 64 bits,
  `int_str()` of a value past `2^64` in an error, and a 128-bit overflow
  of an untyped constant (`1 << 127`, `(1 << 126) * 2`).
- The benchmarks, before and after, on Linux or macOS. The native path
  should compile to the same code as now, so any difference there is a
  sign that a one-liner isn't being inlined. On Windows there's no
  before, but a run with and without LTCG, when that's investigated, will
  show what the out-of-line calls cost.

## Measuring B against A

Once the parser uses `ci_*` (step 4), the native build and the
`--portable-int` build differ only in `ConstInt`, so benchmarking the two
on the desktop answers whether `__int128` is worth having a second
implementation. If the instructions and cycles on betterbench and
dumbbench are within noise, switch to A:

- The struct is `ConstInt` everywhere, and the native one-liners, the
  forwarding macros and `--portable-int` are removed.
- The `alignas(16)` is removed, so `ConstInt` has 8-byte alignment.
  `NamedConst` goes from 32 to 24 bytes, since its 12-byte hole after
  `type` comes from the 16-byte alignment (see
  [D41](D41-struct-padding.md)). The checking build's `ExpDesc` goes
  from 32 to 24.
- `__int128` stays only in `unittest.c`, as the oracle for the
  differential test.
- Windows runs the same code as everywhere else, so the differential test
  covers the code every platform runs.

If the struct is measurably slower, B stays as decided.

## Steps

1. Add the `CiPortable` type and `cip_*` declarations to `luvr.h`, their
   bodies in `src/const_int.c` (added to the `luv` and `unittest` targets),
   not yet used by the parser, and the differential test in `unittest.c`.
   Everything can be checked on Linux or macOS against `__int128` before
   the parser changes.
2. Add the `.luv` tests for the paths past 64 bits (above), and check they
   pass with the current code, so they test the change in step 4.
3. Add the native `ci_*` one-liners, the forwarding macros, the selection
   `#if`, and `--portable-int` in `gen_ninja.py`.
4. Switch `parser.c` to `ci_*`: the typedef moves out, then each use.
   Remove `ConstUInt`, the direct `__builtin_*_overflow` calls and the
   `#error`. Run the suite natively and with `--portable-int`.
   Benchmark native against `--portable-int`, and switch to A if they're
   within noise (see "Measuring B against A").
5. Build and test on Windows with clang-cl and `--msvc`.
6. Update D28's representation section and the README log with what
   `ConstInt` ended up as, B or A.

## Decided

All on 2026-11-29:

- Option B.
- The struct is `alignas(16)`, not a conditional size assert.
- The portable bodies are out of line in `src/const_int.c`, with LTCG
  (investigated later) expected to recover the cost of the calls.
- No stopgap (option C) for clang-cl. Windows stays broken until B is
  done.

On 2026-11-30:

- The short portable functions are `static inline` in `luvr.h`, and only
  the long ones are out of line in `src/const_int.c`, so the paths that
  run often are inlined without LTCG. No LTO was chosen on 2026-11-29.
- After step 4, the native build is benchmarked against
  `--portable-int`. If they're within noise, A replaces B, and the
  `alignas(16)` goes.
