# D39 ConstInt without `__int128` (steps 0–3 and 5 done 2026-12-11, step 4 waiting on `--clang` on Windows)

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

Decided: one set of `ci_*` operations on `ConstInt`, which are one-liners
over `__int128` on Linux and macOS, and a struct of two `u64`s on Windows,
written with x64 intrinsics. The semantics in D28 don't change: 128-bit
two's complement, and an overflow error when a result goes past it.

## What changed since 2026-11-30

- **The struct is Windows-only, and written with intrinsics.** It's
  compiled only where it's used, with `_umul128`, `_addcarry_u64`,
  `_subborrow_u64`, `__shiftleft128`, `__shiftright128`,
  `_BitScanReverse64`, and `_udiv128` (an inline-asm `divq` under
  clang-cl, which doesn't have `_udiv128`) called directly. The plan in
  plain C (a multiply on 32-bit halves, and a shift-and-subtract divide)
  is gone.
- **No `cip_*` names, no `--portable-int`, and no measuring of B against
  A.** Those existed to build the struct on Linux and macOS, where
  `__int128` could test it. A first version kept that, with a layer of
  `u64_*` wrappers (intrinsics on Windows, `unsigned __int128` elsewhere)
  under the struct. Splitting and joining `u64`s on platforms that have
  `__int128` was more code than it was worth. The struct is tested on
  Windows instead, where it runs (see Testing). Option B is final.
- **No `alignas(16)`.** It was there so that the checking build's
  `ExpDesc` would be 32 bytes everywhere. [D46](D46-parser-split.md) made
  structs the same in both builds, and `ExpDesc` is 32 bytes either way.
- **D46 split `parser.c`.** The uses are now spread over `fold.c`,
  `parser.c`, `emit.c`, `error.c` and `front_end.h`.
- **The tests past 64 bits from the old step 2 don't exist yet.**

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
`__umodti3` (divide and remainder), and `__floattidf`, `__floattisf` and
`__fixdfti` (conversions to and from floats). Add, subtract, multiply,
shifts and compares are inlined, which is why they don't show up. (Checked
2026-12-10 with clang 23, which inlines `__builtin_mul_overflow` on
`__int128`, rather than calling `__muloti4`.)

## Options

### A. A struct of two `u64`s, everywhere

The struct and its functions on every platform. One code path, but Linux
and macOS lose the code `__int128` gives them, and every operation there
becomes a function over two words that the compiler could have done
itself. Not chosen.

### B. `ci_*` operations, over `__int128` where it exists (chosen)

`ci_*` functions implemented as one-liners over `__int128` on Linux and
macOS, and over the struct on Windows (`cl` and clang-cl).

- Linux and macOS keep the code the compiler generates. `ci_add(a, b)` is
  `a + b`.
- The front end is written once, against `ci_*`, so it doesn't care which
  is underneath.
- There are two implementations, and the struct only runs on Windows.
  It's tested there: the whole `.luv` suite under `cl` and clang-cl, and a
  differential test against `__int128` under clang-cl (see Testing).

### C. Link compiler-rt for clang-cl, and give up on `cl`

Rejected 2026-11-29, and it fits even less now that `cl` is the default on
Windows. Linking `clang_rt.builtins` into `unittest` only, under
`--clang`, is used for the differential test (see Testing).

### D. Use less than 128 bits

Rejected, since it changes the language: `(1 << 64) - 1` would overflow in
the middle. Go allows that (with arbitrary precision), and D28 kept 128
bits to allow it.

### E. C++ operator overloading, or a big-integer library

The project is C, and a library brings in far more than is needed and has
to fit D16's no-allocation, no-globals rules. Rejected.

## The implementation

### Representation and selection

    #if defined(__SIZEOF_INT128__) && !OS_WINDOWS
    #  define CONST_INT_IS_INT128 1
    typedef __int128 ConstInt;
    #else
    #  define CONST_INT_IS_INT128 0
    typedef struct ConstInt { u64 lo; u64 hi; } ConstInt;
    #endif

clang-cl defines `__SIZEOF_INT128__`, and has to take the struct, since
its problem is the missing runtime routines, not the type.

The struct is two's complement, with `hi` read as signed for signed
operations. Unsigned values (needed only in `int_str()` and inside
multiply and divide) use the same struct. `ConstUInt` goes away from the
front end, and `unsigned __int128` is used only inside the `__int128`
one-liners.

The struct has its natural 8-byte alignment. `ExpDesc` is 32 bytes either
way, since its union ends at 16, so `cv` is at offset 16. Only
`NamedConst` differs: 24 bytes on Windows, and 32 with a 12-byte hole
under `__int128`. Nothing asserts `NamedConst`'s size, and it isn't
stored often.

### The functions

All take and return by value. Under `__int128`, each is a
`static inline` one-liner: `a + b`, `__builtin_add_overflow`,
`(double)v`, and so on. The notes are about the struct versions.

| Function | Replaces | Struct version |
|---|---|---|
| `ci_from_i64`, `ci_from_u64` | casts and designated initializers | sign or zero extend |
| `ci_lo` | `(u64)v`, `(u32)v` | the low word |
| `ci_is_neg`, `ci_is_zero` | `v < 0`, `v == 0` | one compare each |
| `ci_cmp`, `ci_lt`, `ci_eq` | `<`, `>`, `==` | `hi` signed, then `lo` unsigned |
| `ci_cmp_i64` | compares with `-1`, `128`, `UINT32_MAX`, a bit width, an array count | the many compares with a small value, without building a `ConstInt` |
| `ci_and`, `ci_or`, `ci_xor`, `ci_not` | `&`, `\|`, `^`, `~` | per word |
| `ci_add_ovf`, `ci_sub_ovf` | `__builtin_add/sub_overflow` | `_addcarry_u64`/`_subborrow_u64` across both words. Overflow when the operands' signs (for subtract, `a`'s and `~b`'s) match and the result's doesn't |
| `ci_neg_ovf` | `__builtin_sub_overflow(0, x)` | overflows only for the minimum |
| `ci_mul_ovf` | `__builtin_mul_overflow` | see below |
| `ci_divmod` | `/`, `%` | see below |
| `ci_shl`, `ci_sar` | `<<` through `ConstUInt`, `>>` | `__shiftleft128`/`__shiftright128` for counts below 64, which use the count mod 64, and a word move for 64 to 127 |
| `ci_fits_bits(v, bits, is_unsigned)` | `const_fits_in_type()`'s `1 << bits` compares | for signed, `hi` is `lo`'s sign extension and `lo` is in range. For unsigned, `hi == 0` and `lo` is in range |
| `ci_to_double`, `ci_to_float` | `(double)v`, `(float)v` | see below |
| `ci_from_double` | `(ConstInt)d` | truncates toward zero, as C's conversion does, since `fold_cast()` uses it to test whether `d` is integral. `d` is in `[-2^127, 2^127)`, which callers already check |
| `ci_udivmod_u64` | `/ 10`, `% 10` in `int_str()` | two 128-by-64 divides |

Callers keep their structure, with two exceptions. `const_fits_in_type()`
uses `ci_fits_bits()`, which is clearer than building `1 << bits` and
negating it. `emit_index()` checks the index against `UINT32_MAX` first
and then computes `offset + i * size` in `u64`, which can't overflow:
(2^32 - 1)^2 + 2^32 - 1 < 2^64. `fold_arith()`'s `<<` overflow test still
shifts left and back.

### Intrinsics

Checked 2026-12-11 with `cl` 19.51 and clang-cl 23.1: `_umul128`,
`_addcarry_u64`, `_subborrow_u64`, `__shiftleft128`, `__shiftright128`
and `_BitScanReverse64` are in both. clang-cl doesn't declare `_udiv128`
(or `_div128`). `const_int.c` has one small static helper for the
128-by-64 divide: `_udiv128` under `cl`, and a GNU inline-asm `divq` under
clang-cl, which accepts it.

- `_udiv128` and `divq` fault (#DE) when the quotient doesn't fit in 64
  bits, so callers make sure the high word is less than the divisor.
- `_BitScanReverse64` rather than `__lzcnt64`. LZCNT needs Haswell or
  later, and older CPUs run it as BSR, which gives a different result
  without an error.

### The hard parts

Most of the table is a few lines each. Three functions need care.

**Multiply with overflow.** Take the magnitudes of both operands. If both
have a nonzero `hi`, the product is at least 2^128, which overflows.
Otherwise it's `_umul128(a.lo, b.lo)`, plus the low half of
`_umul128(a.hi, b.lo)` (or `a.lo * b.hi`) added to the high word. There's
overflow if that second product's high half is nonzero, or if the add
carries. Then the magnitude has to be at most 2^127 - 1, or 2^127 when the
result is negative, before the sign is applied. About 25 lines.

**Divide and remainder.** Signs are handled as C does (truncate toward
zero, and the remainder has the dividend's sign), on magnitudes.
`fold_arith()` already handles `b == -1` before dividing, so the minimum
divided by -1 never gets here. The unsigned 128-by-128 divide:

- When the divisor's `hi == 0` (nearly always): `q.hi = n.hi / d` and
  `r = n.hi % d` in `u64`, then `q.lo` is the 128-by-64 divide of
  `(r:n.lo)` by `d`, which can't fault since `r < d`. This is also
  `ci_udivmod_u64()`.
- When the divisor's `hi != 0`, the quotient fits in a `u64`. Use Hacker's
  Delight's method, as in compiler-rt's `__udivti3`:
  `s = 63 - top_bit(d.hi)`, `v = (d << s).hi`, and `q` is the 128-by-64
  divide of `n >> 1` by `v`, shifted right by `63 - s`. Then decrement `q`
  if it's nonzero, and increment it if `n - q*d >= d`. It can't fault,
  since `(n >> 1).hi < 2^63 <= v`. About 15 lines.

**Conversion to `double` and `float`.** It has to round correctly
(nearest, ties to even), because `const_exact_in_float()` compares the
result with the original to decide whether a constant is exact in `f64` or
`f32`, and `fold_cast()` reports what `cast f32(x)` gives. Converting `hi`
and `lo` separately and adding them rounds twice, which gets some values
wrong. Instead, on the magnitude:

- Below 2^63, convert it as an `i64`.
- Otherwise, shift it right (with `_BitScanReverse64` to find the top bit)
  so that the top bit lands at bit 62. If any shifted-out bit was set, OR a
  1 into bit 0. That's a sticky bit, far below where a `double` or `float`
  rounds, so it only breaks ties correctly.
- Convert that as an `i64` and scale with `ldexp`.

The conversion goes through `i64` rather than `u64` on purpose. `i64` is
one `cvtsi2sd`/`cvtsi2ss`, which rounds once. How `cl` lowers a `u64` to
`float` without AVX-512 isn't something to depend on. The current
`(double)(float)v` for f32 becomes `(double)ci_to_float(v)`.

`ci_from_double()` is the reverse, and truncates. Below 2^63 in magnitude
it's `(i64)d`, which truncates. Doubles of 2^63 or more are integers, so
there `frexp` gives the exponent, the 53-bit significand becomes a `u64`,
and that's shifted left into place.

### Where it lives

- `luvr.h`: the selection `#if`, the type, all of the `__int128`
  one-liners, and the short struct functions as `static inline`
  (`from_*`, `lo`, `is_neg`, `is_zero`, the compares, the bitwise ops,
  `add_ovf`, `sub_ovf`, `neg_ovf`, and `fits_bits`), with the long ones
  declared. It's in `luvr.h` rather than `front_end.h` so that
  `unittest.c` can use it without the front end's headers.
- `src/const_int.c` (new): the long struct functions (`ci_mul_ovf`,
  `ci_divmod`, `ci_udivmod_u64`, the shifts, and the float conversions).
  Its body is inside `#if !CONST_INT_IS_INT128`, so it's empty on Linux
  and macOS. It's in the `luv`, `luv_fuzz` and `unittest` targets on every
  platform, so the target lists don't depend on the platform, and the
  single header picks it up like the other `.c` files.
- `front_end.h`: loses the typedef, `ConstUInt` and the `#error`.

The paths that run often (setting a literal's value, the `< 128` check in
`check_const_conversion()`, which becomes `v.hi != 0 || v.lo >= 128` on
the struct) use only inline functions. The long functions are calls. But
`__int128`'s multiply, divide and float conversions are calls to
compiler-rt too, so the struct doesn't add calls the native path avoids.
`cl` release builds can inline them through `/LTCG`.

### Size

About 150 lines in `const_int.c`, and about 150 in `luvr.h` for the type,
the `__int128` one-liners and the short struct functions. About 60 lines
change across the five front-end files, nearly all mechanically.

## Testing

- **Existing tests.** `test/errors/*_overflow.luv`, the shift count errors,
  the `cast_const*`, `const_*` and `compare_const*` errors, and
  `cast_const.luv`, `float_constants.luv` and the `const_*` tests cover the
  folding paths. They have to pass unchanged on all three platforms, and
  under both `cl` and `--clang` on Windows.
- **Known answers in `unittest.c`, everywhere.** Edge cases with results
  computed in Python, for each `ci_*` function. On Windows they test the
  struct, and they're the only unit test of `cl`'s code for it (including
  `_udiv128`). On Linux and macOS they test the one-liners, which mostly
  checks the API's contract, such as which way `ci_cmp` orders.
- **Differential test in `unittest.c`, under `--clang`.** clang-cl has
  `__int128` in the front end, so `unittest` can compare every struct
  function with the same operation on `__int128` when `gen_ninja.py` links
  `clang_rt.builtins-x86_64.lib` into `unittest`. Its directory comes from
  `clang-cl /clang:-print-runtime-dir`, so no LLVM version is hard-coded.
  **Only `unittest` links it.** `luv`, `luv_fuzz` and the runtime never do,
  so a stray `__int128` operation in compiler code still fails to link.
  - Inputs: edge values (0, ±1, ±2, `INT64_MIN`/`MAX`, `UINT64_MAX`, 2^64,
    2^126, the 128-bit minimum and maximum, and each of those ±1), all
    pairs of them, and some thousands of random pairs from a fixed seed.
    The random values get random widths, so that small and large values
    are both common.
  - Divisors with `hi != 0`, to reach the normalized branch.
  - For the overflow functions, the flag must match, and so must the
    result when there's no overflow.
  - For the float conversions, every value with a tie at the rounding
    position.
- **New `.luv` tests** for paths that aren't covered yet. These pass with
  the current code on Linux or macOS, so they test the change:
  - an untyped constant past 64 bits that comes back (`(1 << 100) >> 90`)
  - untyped multiply and divide past 64 bits
  - `int_str()` of a value past 2^64, shown in an error
  - a 128-bit overflow of an untyped constant (`1 << 127`,
    `(1 << 126) * 2`)
  - a value past 2^64 cast to `f64` and to `f32`
- **Benchmarks,** before and after, on Linux or macOS. The `__int128` path
  should compile to the same code as now, so any difference is a sign that
  a one-liner isn't being inlined. On Windows there's no before, since
  nothing builds there now.

## Steps

0. Done: `cl` as the default on Windows, `--clang` for clang-cl, and
   `lex.c` building under `cl`.
1. Done 2026-12-11. Add `ConstInt` and the `ci_*` functions in `luvr.h` and
   `src/const_int.c`, not yet used by the front end, with tests in
   `unittest.c`. In small pieces, each with its tests:
   - a. The type, the selection `#if`, and `ci_from_i64`, `ci_from_u64`,
     `ci_lo`, `ci_is_neg`, and `ci_is_zero`. The typedef leaves
     `front_end.h`.
   - b. The differential test's edge values and seeded random values,
     checking the functions from a. None of the functions before h need
     compiler-rt, since clang inlines them on `__int128`.
   - c. The compares and the bitwise ops.
   - d. `ci_add_ovf`, `ci_sub_ovf`, and `ci_neg_ovf`.
   - e. `ci_fits_bits`.
   - f. `src/const_int.c` in the targets, with `ci_shl` and `ci_sar`.
   - g. `ci_mul_ovf`.
   - h. `ci_udivmod_u64` and `ci_divmod`, and compiler-rt linked into
     `unittest` under `--clang`, since divide is the first operation that
     needs it (`__divti3`).
   - i. `ci_to_double` and `ci_to_float`.
   - j. `ci_from_double`.
2. Done 2026-12-11. Add the `.luv` tests for the paths past 64 bits, and check that they
   pass with the current code on Linux or macOS.
3. Done 2026-12-11. Switch the front end to `ci_*`, file by file:
   `fold.c`, `parser.c`, `emit.c`, `error.c`, and `front_end.h`'s inline
   functions. Remove `ConstUInt`, the direct `__builtin_*_overflow` calls,
   and the `#error`. Done as pieces 0–5 (see "How step 3 went").
4. Test everywhere: `m d test` and `m r test` on Linux and macOS, and each
   with and without `--clang` on Windows. Benchmark on Linux or macOS
   against before step 3. Done 2026-12-11, except `--clang` on Windows:
   - macOS: `m d test` and `m r test` pass.
   - `cl`: `m d --wine test` and `m r --wine test` (msvc-wine on the
     Linux desktop, run with wine) pass the whole suite, including
     `unittest` and the manual's examples.
   - Benchmark on the desktop, 64b7361 (before piece 0) against 42042eb:
     `luv parse` instructions are the same (dumbbench 8824.9M both,
     betterbench 8339.7M and 8338.2M), and times are within noise (1.117 s
     and 1.118 s, 1.698 s and 1.702 s, σ about 0.01 to 0.02 s).
   - Left: `m d --clang` and `m r --clang` on a real Windows machine, for
     the differential test and clang-cl's warnings.
5. Done 2026-12-11. Update D28's representation section, D41's
   `NamedConst` entry, and the README log. Move D39 to done once step 4's
   `--clang` run passes.

## How step 3 went

Each piece is one commit, and none of them changed how a constant folds.

- 0: the `ExpDesc` designated initializers that set `cv.i` (`one`, `num`,
  and `zero`) became `ci_from_i64`/`ci_from_u64`. On the struct, `cl`
  accepts `.cv.i = 1` with brace elision, setting only `lo`, and warns
  only for negative values (C4245), so the compile errors didn't find
  these. clang's `-Wmissing-braces` (in `-Wall`) does, so `--clang` on
  Windows catches new ones. `cl` has nothing for it even at `/Wall`.
- 1: `#pragma warning(disable : 4100)` around `emitters.h`, next to the
  clang pragma, for the checking build's unused emitter parameters.
- 2a, 2b: `fold.c`. `const_fits_in_type()` is `ci_fits_bits()`.
- 3: `parser.c`. The unsigned complement's mask is
  `ci_from_u64(UINT64_MAX >> (64 - bits))`.
- 3b: C4701 false positives in `parser.c` (`first`/`end` in slicing,
  `as_name`/`as_at` in `with`), zero-initialized rather than disabling
  C4701.
- 4: `emit.c`. `emit_index()` computes `offset + i * size` in `u64` and
  uses the field offset when that's at most `UINT32_MAX`, with no check of
  the index first. The index is an i64, and the IL's add wraps at 64 bits
  too, so it's the same address either way.
- 5: `int_str()`, and `ConstUInt` and the `#error` removed.

## Decided

On 2026-11-29:

- Option B.
- ~~The struct is `alignas(16)`.~~ Superseded 2026-12-11.
- No stopgap (option C) for clang-cl. Windows stays broken until B is
  done.

On 2026-11-30:

- The short functions are `static inline` in `luvr.h`, and the long ones
  are out of line in `src/const_int.c`, so the paths that run often are
  inlined without LTO.
- ~~After the front end switches, benchmark native against
  `--portable-int`, and switch to A if they're within noise.~~
  Superseded 2026-12-11.

On 2026-12-11:

- Targets are x64 Windows, x64 Linux and arm64 macOS. Not arm64 Windows.
- No `alignas(16)`, since D46 made the `ExpDesc` reason for it go away.
- The struct is compiled only on Windows, and written with x64
  intrinsics directly. No `u64_*` wrapper layer, no `cip_*` names, and no
  `--portable-int`. B is final, with no measuring against A.
- Under `--clang`, compiler-rt is linked into `unittest`, and only
  `unittest`, so that the differential test can compare the struct with
  `__int128`. Never into the compiler or the runtime.
