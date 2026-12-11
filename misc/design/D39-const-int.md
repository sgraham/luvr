# D39 ConstInt without `__int128` (approach decided, revised 2026-12-11)

Written 2026-11-29, revised 2026-12-11. [D28](D28-constants.md) made
untyped integer constants `__int128` behind a `ConstInt` typedef, and said
"a version over two `u64`s" would come later for MSVC. That time has come:
`front_end.h` stops at `#error ConstInt needs an implementation` under
`cl`, which is now the default compiler on Windows (`m d`, with `--clang`
for clang-cl). clang-cl gets further, since it accepts `__int128` in the
front end, but the link fails because the MSVC runtime doesn't have
compiler-rt's 128-bit helpers.

Targets: x64 Windows (`cl` and clang-cl), x64 Linux and arm64 macOS
(clang). Not arm64 Windows.

This note lists what `ConstInt` is used for, the ways to replace it, and
the steps. Decided 2026-11-29: option B, `__int128` where it's supported
and two `u64`s on Windows, behind one set of helpers. The semantics in D28
don't change: 128-bit two's complement, and an overflow error when a
result goes past it.

## What changed since 2026-11-30

- **Intrinsics on Windows.** Since arm64 Windows isn't a target, the
  struct's Windows path uses x64 intrinsics: `_umul128`, `_addcarry_u64`,
  `_subborrow_u64`, `__shiftleft128`, `__shiftright128`,
  `_BitScanReverse64`, and `_udiv128` under `cl`. These replace the plain C
  that was planned: a multiply on 32-bit halves and a shift-and-subtract
  divide. They sit behind a few `u64_*` wrappers, and on Linux and macOS
  the wrappers are written over `unsigned __int128` (see The `u64`
  primitives).
- **[D46](D46-parser-split.md) split `parser.c`.** The uses are now spread
  over `fold.c`, `parser.c`, `emit.c`, `error.c` and `front_end.h`, and the
  typedef is in `front_end.h`. Structs are the same in both builds, so the
  checking build's `ExpDesc` is no longer a separate case. That removes the
  reason for `alignas(16)` (see Representation).
- **`cl` is the default on Windows,** in place of `--msvc`, and `--clang`
  selects clang-cl. MSVC release builds use `/GL` and `/LTCG`, so
  `const_int.c`'s out-of-line functions can be inlined there. clang-cl
  release builds don't use LTO.
- **The tests past 64 bits from step 2 don't exist yet.**

## What's used

Counted 2026-12-11: about 60 lines over five files. The lexer's integer is
a `u64` (`Token.v.i`), so `ConstInt` doesn't reach the lexer.

| File | Where | Operations |
|---|---|---|
| `front_end.h` | the typedef, `ConstValue.i`, `check_const_conversion()`, `const_as_f64()` | `(ConstUInt)v >= 128`, `(double)v` |
| `fold.c` | `const_fits_in_type()`, `check_int_fits()` | `1 << bits`, `<`, `>=`, negation |
| `fold.c` | `const_exact_in_float()`, `fold_cast()` | `(double)v`, `(float)v`, `(ConstInt)d`, compare with `0x1p127` |
| `fold.c` | `check_shift_count()`, `const_is_zero()` | compare with 0 and a bit width |
| `fold.c` | `fold_arith()` | `__builtin_add/sub/mul_overflow`, `/`, `%`, `\|`, `^`, `&`, `<<` with an overflow test by shifting back, arithmetic `>>`, compares with `-1` and `128` |
| `fold.c` | `fold_compare()`, `fold_minmax()` | three-way compare, `>` |
| `parser.c` | `array_size()` | `< 0`, `== 0`, `> UINT32_MAX`, truncate to `u32` |
| `parser.c` | `unary_arith()` (around line 1180) | `~`, `((1 << bits) - 1) ^ x`, `__builtin_sub_overflow(0, x)` |
| `parser.c` | slice bounds and index checks (around lines 2145, 2234, 2268) | `< 0`, `>`, `>=` an array count |
| `parser.c` | `primary()`, `len`, `sizeof`/`alignof`/`offsetof`, `ExpDesc one` | from `u64`, from small `int` |
| `parser.c` | int-to-float constant (around line 3258) | `(double)v` |
| `emit.c` | `emit_to_ref()`, field default images, slice bounds | truncate to `u64` |
| `emit.c` | `ExpDesc` initializers `one`, `num`, `zero`, `count` | `.cv.i = 1`, `-1`, `0`, a count |
| `emit.c` | `emit_index()` | `offset + i * size`, range check against `UINT32_MAX` |
| `emit.c` | slice length | `hi - lo` |
| `error.c` | `int_str()` | magnitude, unsigned `/ 10` and `% 10` |

So it is close to the full set: add, subtract and multiply with overflow,
signed divide and remainder, the bitwise ops, both shifts, compares, and
conversions to and from `u64` and `double`.

Designated initializers such as `.cv.i = 1` don't compile when `ConstInt`
is a struct, so they become `.cv.i = ci_from_i64(1)`. They're all locals,
so a call is allowed there.

The symbols clang-cl can't find are the compiler-rt routines that clang
calls instead of inlining: `__divti3`, `__modti3`, `__udivti3` and
`__umodti3` (divide and remainder), `__muloti4` (signed multiply with
overflow), and `__floattidf`, `__floattisf` and `__fixdfti` (conversions to
and from floats). Add, subtract, shifts and compares are inlined, which is
why they don't show up.

## Options

### A. A struct of two `u64`s, everywhere

    typedef struct ConstInt { u64 lo; u64 hi; } ConstInt;  // two's complement; hi's top bit is the sign

All arithmetic goes through `ci_*` functions, on every compiler and
platform. `__int128` is no longer used in the compiler, except under the
`u64_*` wrappers on Linux and macOS.

- One code path above the wrappers.
- Every use in the front end is rewritten as a call. `a < b` becomes
  `ci_lt(a, b)` and `e.cv.i < 0` becomes `ci_is_neg(e.cv.i)`. That's
  harder to read, and D28 already planned for helpers.
- It's slower than `__int128`, but constants are rare compared with
  everything else the parser does. The paths that run often (setting a
  literal, the `< 128` check) stay a store or two compares. It should be
  within noise on the benchmarks, which needs measuring.

Not chosen yet. See "Measuring B against A".

### B. The same helpers, over `__int128` where it exists (chosen)

The `ci_*` API from A, implemented as one-liners over `__int128` on Linux
and macOS, and as the struct on Windows (`cl` and clang-cl).

- Linux and macOS keep the code the compiler generates, and the native
  build doesn't pay for anything it doesn't need.
- The front end is written once, against `ci_*`, so it doesn't care which
  is underneath.
- There are two implementations. Left alone, the struct would only run on
  Windows, so a bug in it would only be found there. Two things fix that
  (see Where it lives, and Testing). The struct functions are always
  compiled, under their own names, so `unittest.c` can compare them with
  `__int128` on Linux and macOS. And `-DCONST_INT_PORTABLE=1` makes the
  struct the `ConstInt` on any platform, so the whole `.luv` suite can run
  through it.
- `__int128` is right there as the test oracle.

### C. Link compiler-rt for clang-cl, and give up on `cl`

Rejected 2026-11-29, and it fits even less now that `cl` is the default on
Windows. Linking `clang_rt.builtins` into `unittest` only, under
`--clang`, is still useful as a test oracle on Windows (see Testing).

### D. Use less than 128 bits

Rejected, since it changes the language: `(1 << 64) - 1` would overflow in
the middle. Go allows that (with arbitrary precision), and D28 kept 128
bits to allow it.

### E. C++ operator overloading, or a big-integer library

The project is C, and a library brings in far more than is needed and has
to fit D16's no-allocation, no-globals rules. Rejected.

### Decision: B

Decided 2026-11-29. `__int128` where the compiler supports it fully, the
two-`u64` struct on Windows, and one `ci_*` API that the front end uses
everywhere.

Revised 2026-11-30: B is built first, and then measured against the
struct on Linux to decide whether to switch to A (see "Measuring B
against A").

## The implementation

### Representation

Native: `__int128` as now. Portable: `struct { u64 lo; u64 hi; }`, two's
complement, with `hi` read as signed for signed operations. Unsigned values
(only needed in `int_str()` and inside the multiply and divide) use the
same struct, with separate functions such as `cip_udivmod_u64()`, rather
than another type for `ConstUInt`. The native side drops `ConstUInt` from
the front end too, and keeps `unsigned __int128` only inside the helpers.

The native path is selected by

    #if defined(__SIZEOF_INT128__) && !OS_WINDOWS && !CONST_INT_PORTABLE

clang-cl defines `__SIZEOF_INT128__`, and has to take the portable path,
since its problem is the missing runtime routines, not the type.

**Alignment (decided 2026-12-11: no `alignas(16)`).** On 2026-11-29 the struct was made
`alignas(16)` so that the checking build's `ExpDesc` would be 32 bytes on
every platform, rather than 24 on Windows. D46 made `ExpDesc` the same in
both builds, and its union ends at 16, so `cv` is at offset 16 whether
`ConstInt` is 8- or 16-aligned: `ExpDesc` is 32 either way, and its
`static_assert` holds. Only `NamedConst` differs: 24 bytes with the
struct's natural 8-byte alignment on Windows, and 32 with a 12-byte hole
under `__int128`. So the struct has no `alignas`. Nothing asserts
`NamedConst`'s size, and it isn't stored often.

### The `u64` primitives

The long portable functions are written against a few `u64` primitives,
each a `static inline` wrapper in `luvr.h`:

| Wrapper | `cl` | clang-cl | clang (Linux x64, macOS arm64) |
|---|---|---|---|
| `u64_mul_full(a, b, &hi)` | `_umul128` | `_umul128` | `unsigned __int128` multiply (inline: `mul`, `umulh`) |
| `u64_add_carry(c, a, b, &r)` | `_addcarry_u64` | `_addcarry_u64` | `__builtin_addcll` |
| `u64_sub_borrow(b, x, y, &r)` | `_subborrow_u64` | `_subborrow_u64` | `__builtin_subcll` |
| `u64_shl128_hi(lo, hi, n)` | `__shiftleft128` | `__shiftleft128` | `unsigned __int128` shift |
| `u64_shr128_lo(lo, hi, n)` | `__shiftright128` | `__shiftright128` | `unsigned __int128` shift |
| `u64_div_full(hi, lo, d, &rem)` | `_udiv128` | inline asm `divq` | `unsigned __int128` divide (compiler-rt `__udivti3`, which is linked there) |
| `u64_top_bit(x)` | `_BitScanReverse64` | `_BitScanReverse64` | `63 - __builtin_clzll` |

The Windows column is selected by `OS_WINDOWS`, so clang-cl gets the
intrinsics rather than `__int128`. Checked 2026-12-11 with `cl` 19.51 and
clang-cl 23.1: every intrinsic is in both, except `_udiv128` (and
`_div128`), which clang-cl doesn't declare. The 128-by-64 divide there is a
GNU inline-asm `divq`, which clang-cl accepts. The Linux and macOS column
only runs under `--portable-int` and in the differential test, until a
switch to A.

Caveats for the wrappers' comments:

- `__shiftleft128` and `__shiftright128` use the count mod 64 (`shld` and
  `shrd`), so the 128-bit shifts still handle counts of 64 and above
  separately. Give the clang versions the same contract (count 0 to 63),
  so the code above them doesn't depend on the platform.
- `_udiv128` and `divq` fault (#DE) when the quotient doesn't fit in 64
  bits, so callers make sure `hi < d`, and the clang version asserts it.
- `_BitScanReverse64` rather than `__lzcnt64`, since LZCNT needs Haswell
  or later, and older CPUs run it as BSR and give a different answer with
  no error.

### The functions

Names and the operations they replace. All take and return by value. On
the native path, each is a `static inline` one-liner: `a + b`,
`__builtin_add_overflow`, `(double)v`, and so on. The portable versions
(`cip_*`) are the ones the notes are about.

| Function | Replaces | Notes |
|---|---|---|
| `ci_from_i64`, `ci_from_u64` | casts and designated initializers | sign or zero extend |
| `ci_lo` | `(u64)v`, `(u32)v` | truncate |
| `ci_is_neg`, `ci_is_zero` | `v < 0`, `v == 0` | one compare each |
| `ci_cmp`, `ci_lt`, `ci_eq` | `<`, `>`, `==` | `hi` signed, then `lo` unsigned |
| `ci_cmp_i64` | compares with `-1`, `128`, `UINT32_MAX`, a bit width, an array count | the many compares with a small value, without building a `ConstInt` |
| `ci_and`, `ci_or`, `ci_xor`, `ci_not` | `&`, `\|`, `^`, `~` | per word |
| `ci_add_ovf`, `ci_sub_ovf` | `__builtin_add/sub_overflow` | carry across words with `u64_add_carry`/`u64_sub_borrow`. Overflow when the operands' signs (for subtract, `a`'s and `~b`'s) match and the result's doesn't |
| `ci_neg_ovf` | `__builtin_sub_overflow(0, x)` | overflows only for the minimum |
| `ci_mul_ovf` | `__builtin_mul_overflow` | see below |
| `ci_divmod` | `/`, `%` | see below |
| `ci_shl`, `ci_sar` | `<<` through `ConstUInt`, `>>` | counts 0 to 127, with 0 and with 64 and above handled separately |
| `ci_fits_bits(v, bits, is_unsigned)` | `const_fits_in_type()`'s `1 << bits` compares | for signed, `hi` is `lo`'s sign extension and `lo` is in range; for unsigned, `hi == 0` and `lo` is in range |
| `ci_to_double`, `ci_to_float` | `(double)v`, `(float)v` | see below |
| `ci_from_double` | `(ConstInt)d` | `d` is integral and in `[-2^127, 2^127)`, which callers already check |
| `ci_udivmod_u64` | `/ 10`, `% 10` in `int_str()` | two `u64_div_full`s |

Callers keep their structure, with two exceptions. `const_fits_in_type()`
uses `ci_fits_bits()`, which is clearer than building `1 << bits` and
negating it. `emit_index()` checks the index against `UINT32_MAX` first
and then computes `offset + i * size` in `u64`, which can't overflow:
(2^32 - 1)^2 + 2^32 - 1 < 2^64. `fold_arith()`'s `<<` overflow test still
shifts left and back.

### The hard parts

Most of the table is a few lines each. Three functions need care.

**Multiply with overflow.** Take the magnitudes of both operands. If both
have a nonzero `hi`, the product is at least 2^128, which overflows.
Otherwise it's `u64_mul_full(a.lo, b.lo)`, plus the low half of
`u64_mul_full(a.hi, b.lo)` (or `a.lo * b.hi`) added to the high word.
There's overflow if that second product's high half is nonzero, or if the
add carries. Then the magnitude has to be at most 2^127 - 1, or 2^127 when
the result is negative, before the sign is applied. About 25 lines.

**Divide and remainder.** Signs are handled as C does (truncate toward
zero, and the remainder has the dividend's sign), on magnitudes.
`fold_arith()` already handles `b == -1` before dividing, so the minimum
divided by -1 never gets here. The unsigned 128-by-128 divide:

- When the divisor's `hi == 0` (nearly always): `q.hi = n.hi / d` and
  `r = n.hi % d` in `u64`, then `q.lo = u64_div_full(r, n.lo, d, &r)`,
  which can't fault since `r < d`. This is also `cip_udivmod_u64()`.
- When the divisor's `hi != 0`, the quotient fits in a `u64`. Use Hacker's
  Delight's method, as in compiler-rt's `__udivti3`:
  `s = 63 - u64_top_bit(d.hi)`, `v = (d << s).hi`,
  `q = u64_div_full((n >> 1).hi, (n >> 1).lo, v) >> (63 - s)`. Then
  decrement `q` if it's nonzero, and increment it if `n - q*d >= d`. It
  can't fault, since `(n >> 1).hi < 2^63 <= v`. About 15 lines.

**Conversion to `double` and `float`.** It has to round correctly
(nearest, ties to even), because `const_exact_in_float()` compares the
result with the original to decide whether a constant is exact in `f64` or
`f32`, and `fold_cast()` reports what `cast f32(x)` gives. Converting `hi`
and `lo` separately and adding them rounds twice, which gets some values
wrong. Instead, on the magnitude:

- Below 2^63, convert it as an `i64`.
- Otherwise, shift it right with `u64_top_bit` so that its top bit lands at
  bit 62. If any shifted-out bit was set, OR a 1 into bit 0. That's a
  sticky bit, far below where a `double` or `float` rounds, so it only
  breaks ties correctly.
- Convert that as an `i64` and scale with `ldexp`.

The conversion goes through `i64` rather than `u64` on purpose. `i64` is
one `cvtsi2sd`/`cvtsi2ss` (`scvtf` on arm64), which rounds once. How `cl`
lowers a `u64` to `float` without AVX-512 isn't something to depend on. The
current `(double)(float)v` for f32 becomes `(double)ci_to_float(v)`.

`ci_from_double()` is the reverse and doesn't round. Below 2^63 in
magnitude it's `(i64)d`. Otherwise `frexp` gives the exponent, the 53-bit
mantissa becomes a `u64`, and that's shifted left into place.

### Where it lives

The portable functions are split by size (decided 2026-11-30). The short
ones are `static inline` in `luvr.h`: `cip_from_i64`, `cip_from_u64`,
`cip_lo`, `cip_is_neg`, `cip_is_zero`, the compares, the bitwise ops,
`cip_add_ovf`, `cip_sub_ovf`, `cip_neg_ovf` and `cip_fits_bits`. The long
ones are out of line in a new `src/const_int.c`: `cip_mul_ovf`,
`cip_divmod`, `cip_udivmod_u64`, the shifts, and the conversions to and
from `double` and `float`. The `ConstInt` typedef moves from `front_end.h`
to `luvr.h`, so that `unittest.c` can use it without the front end's
headers. That section of `luvr.h` has four parts:

1. The `u64_*` wrappers.
2. The portable type and its functions, always present, under their own
   names: `CiPortable`, `cip_add_ovf()`, `cip_mul_ovf()`, and so on. The
   short ones are defined here and the long ones are declared.
3. If native: `typedef __int128 ConstInt`, and `ci_*` as `static inline`
   one-liners over it.
4. Otherwise: `typedef CiPortable ConstInt`, and each `ci_*` defined as a
   macro for its `cip_*`, so forwarding adds no bodies either.

`src/const_int.c` is compiled on every platform and added to the `luv`,
`luv_fuzz` and `unittest` targets in `gen_ninja.py`. That, and part 2
always being declared, is what lets `unittest.c` compare the portable
functions with `__int128` in a normal Linux or macOS build. The stb-style
single header picks up `const_int.c` like the other `.c` files.

The paths that run often (setting a literal's value, the `< 128` check in
`check_const_conversion()`, which becomes `v.hi != 0 || v.lo >= 128`) use
only the short functions, so they're inlined on every platform without
LTO. The long functions are calls. But `__int128`'s multiply, divide and
float conversions are calls to compiler-rt too, so the native path doesn't
avoid that cost either. `cl` release builds can inline them through
`/LTCG`.

`gen_ninja.py` gets a `--portable-int` option, done as `--clang` is, that
adds `-DCONST_INT_PORTABLE=1` and builds into its own `out/` directory.
Then `m d --portable-int test` runs the whole suite through the struct on
Linux or macOS.

### Size

About 150 lines for the portable functions in `const_int.c` (the wrappers
take the place of the 32-bit-halves multiply and the divide loop), and
about 120 in `luvr.h` for the wrappers, the short portable functions, the
native one-liners and the forwarding macros. About 60 lines change across
the five front-end files, nearly all mechanically. A day of work, most of
it testing the multiply, divide and float conversions.

## Testing

- **Existing tests.** `test/errors/*_overflow.luv`, the shift count errors,
  the `cast_const*`, `const_*` and `compare_const*` errors, and
  `cast_const.luv`, `float_constants.luv` and the `const_*` tests cover the
  folding paths. They have to pass unchanged on all three platforms, under
  `cl` and `--clang` on Windows, and under `--portable-int` on Linux and
  macOS.
- **Differential test in `unittest.c`,** built where `__SIZEOF_INT128__`
  is defined. It checks every `cip_*` function against the `__int128`
  operation.
  - Inputs: a set of edge values (0, ±1, ±2, `INT64_MIN`/`MAX`,
    `UINT64_MAX`, 2^64, 2^126, the 128-bit minimum and maximum, and each
    of those ±1), all pairs of them, and some thousands of random pairs
    from a fixed seed. The random values get random widths, so that small
    and large values are both common.
  - Divisors with `hi != 0`, to reach the normalized branch.
  - For the overflow functions, the flag must match, and so must the
    result when there's no overflow.
  - For the float conversions, every value with a tie at the rounding
    position.

  On Linux and macOS, this tests the `cip_*` logic over the `__int128`
  wrappers. On Windows under `--clang`, it runs too: `gen_ninja.py`
  links `clang_rt.builtins-x86_64.lib` into `unittest`, which tests
  the same logic over the intrinsic wrappers that Windows actually uses.
  The library's directory comes from `clang-cl /clang:-print-runtime-dir`,
  so no LLVM version is hard-coded. **Only `unittest` links it.** `luv`,
  `luv_fuzz`, the runtime and anything else built from compiler or
  runtime code never do, so a stray `__int128` operation there still fails
  to link, as it should.
- **Known answers in `unittest.c`, under every compiler.** A short table of
  edge cases with results computed in Python, for multiply, divide, the
  conversions and `int_str()`. It's the only unit test of `_udiv128` and
  of `cl`'s code for the wrappers.
- **New `.luv` tests** for paths that aren't covered yet:
  - an untyped constant past 64 bits that comes back (`(1 << 100) >> 90`)
  - untyped multiply and divide past 64 bits
  - `int_str()` of a value past 2^64, shown in an error
  - a 128-bit overflow of an untyped constant (`1 << 127`,
    `(1 << 126) * 2`)
  - a value past 2^64 cast to `f64` and to `f32`
- **Benchmarks,** before and after, on Linux or macOS. The native path
  should compile to the same code as now, so any difference there is a
  sign that a one-liner isn't being inlined. On Windows there's no before,
  since nothing builds there now.

## Measuring B against A

Once the front end uses `ci_*` (step 4), the native build and the
`--portable-int` build differ only in `ConstInt`. Benchmarking the two on
the desktop answers whether `__int128` is worth a second implementation.
If the instructions and cycles on betterbench and dumbbench are within
noise, switch to A:

- The struct is `ConstInt` everywhere. The native one-liners, the
  forwarding macros and `--portable-int` are removed, and the `cip_*`
  names become `ci_*`.
- The `u64_*` wrappers stay, with their `__int128` column now the one that
  runs on Linux and macOS.
- `__int128` stays in the wrappers and in `unittest.c`, as the oracle for
  the differential test.
- Every platform runs the same code above the wrappers, so the
  differential test covers the code every platform runs.

If the struct is measurably slower, B stays as decided.

## Steps

0. Commit the `gen_ninja.py`/`m.bat` change (`cl` as the default on
   Windows, `--clang` for clang-cl) on its own.
1. Add the `u64_*` wrappers, the `CiPortable` type and the `cip_*`
   functions: the short ones in `luvr.h`, and the long ones in
   `src/const_int.c`, added to the `luv`, `luv_fuzz` and `unittest`
   targets. The front end doesn't use them yet. Add the differential and
   known-answer tests to `unittest.c`. Everything can be checked on Linux
   or macOS against `__int128` before the front end changes. Then check
   the Windows wrappers with `m d unittest` and `m d --clang unittest`, the
   latter with compiler-rt linked into `unittest`.
2. Add the `.luv` tests for the paths past 64 bits (above), and check that
   they pass with the current code on Linux or macOS, so that they test the
   change in step 4.
3. Add the native `ci_*` one-liners, the forwarding macros, the selection
   `#if`, and `--portable-int` in `gen_ninja.py`.
4. Switch the front end to `ci_*`. The typedef moves from `front_end.h` to
   `luvr.h`, then go file by file: `fold.c`, `parser.c`, `emit.c`,
   `error.c`, and `front_end.h`'s inline functions. Remove `ConstUInt`, the
   direct `__builtin_*_overflow` calls and the `#error`. Run the suite
   natively and with `--portable-int`. Benchmark native against
   `--portable-int`, and switch to A if they're within noise (see
   "Measuring B against A").
5. Build and test on Windows: `m d test` and `m r test`, each with and
   without `--clang`.
6. Update D28's representation section, D41's `NamedConst` entry, and the
   README log with what `ConstInt` ended up as, B or A.

## Decided

All on 2026-11-29:

- Option B.
- ~~The struct is `alignas(16)`, not a conditional size assert.~~
  Superseded 2026-12-11: no `alignas`. See Representation.
- The portable bodies are out of line in `src/const_int.c`, with LTCG
  (investigated later) expected to recover the cost of the calls.
- No stopgap (option C) for clang-cl. Windows stays broken until B is
  done.

On 2026-11-30:

- The short portable functions are `static inline` in `luvr.h`, and only
  the long ones are out of line in `src/const_int.c`, so the paths that
  run often are inlined without LTCG. No LTO was chosen on 2026-11-29.
- After step 4, the native build is benchmarked against
  `--portable-int`. If they're within noise, A replaces B.

On 2026-12-11:

- Targets are x64 Windows, x64 Linux and arm64 macOS. Not arm64 Windows.
- The portable functions use `u64_*` wrappers: x64 intrinsics on Windows
  (`_umul128`, `_addcarry_u64`, `_subborrow_u64`, `__shiftleft128`,
  `__shiftright128`, `_BitScanReverse64`, and `_udiv128` under `cl`, with
  inline-asm `divq` under clang-cl), and `unsigned __int128` and clang
  builtins on Linux and macOS.

- No `alignas(16)` on the struct, since D46 made the `ExpDesc` reason for
  it go away.
- Under `--clang`, compiler-rt is linked into `unittest`, and only
  `unittest`, so that the differential test also runs over the Windows
  wrappers. Never into the compiler or the runtime.
