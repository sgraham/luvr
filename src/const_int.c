// The out-of-line ConstInt functions for the two-u64 representation. Under
// __int128 they're one-liners in luvr.h, so this file is empty there.

#include "luvr.h"

#if !CONST_INT_IS_INT128

// __shiftleft128() and __shiftright128() shift by n mod 64, so shifts of 64
// and more move a whole word and shift the rest.

ConstInt ci_shl(ConstInt v, u32 n) {
  ASSERT(n < 128);
  if (n >= 64) {
    return (ConstInt){.lo = 0, .hi = v.lo << (n - 64)};
  }
  return (ConstInt){.lo = v.lo << n, .hi = __shiftleft128(v.lo, v.hi, (unsigned char)n)};
}

ConstInt ci_sar(ConstInt v, u32 n) {
  ASSERT(n < 128);
  int64_t hi = (int64_t)v.hi;
  if (n >= 64) {
    return (ConstInt){.lo = (u64)(hi >> (n - 64)), .hi = (u64)(hi >> 63)};
  }
  return (ConstInt){.lo = __shiftright128(v.lo, v.hi, (unsigned char)n), .hi = (u64)(hi >> n)};
}

// The magnitude of v as an unsigned value, which is right even for the
// minimum, since its negation wraps to 2^127.
static ConstInt magnitude(ConstInt v) {
  ConstInt m = v;
  if (ci_is_neg(v)) {
    ci_neg_ovf(v, &m);
  }
  return m;
}

// The product is found on the magnitudes, as the schoolbook multiply of two
// 2-digit numbers in base 2^64. The partial product of the two high words is
// a multiple of 2^128, and the high halves of the two cross products are
// multiples of 2^128 too. None of those contribute to the wrapped result, so
// any of them being nonzero is overflow. So is a carry out of the high word.
// What's left has to fit in 127 bits, or be exactly 2^127 for a negative
// result, which is the minimum.
bool ci_mul_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  bool neg = ci_is_neg(a) != ci_is_neg(b);
  ConstInt ma = magnitude(a);
  ConstInt mb = magnitude(b);
  u64 hi;
  u64 lo = _umul128(ma.lo, mb.lo, &hi);
  u64 cross1_hi, cross2_hi;
  u64 cross1 = _umul128(ma.hi, mb.lo, &cross1_hi);
  u64 cross2 = _umul128(ma.lo, mb.hi, &cross2_hi);
  unsigned char carry1 = _addcarry_u64(0, hi, cross1, &hi);
  unsigned char carry2 = _addcarry_u64(0, hi, cross2, &hi);
  bool ovf = (ma.hi != 0 && mb.hi != 0) || cross1_hi != 0 || cross2_hi != 0 || carry1 || carry2;
  if ((int64_t)hi < 0 && !(neg && hi == 0x8000000000000000ull && lo == 0)) {
    ovf = true;
  }
  ConstInt m = {.lo = lo, .hi = hi};
  if (neg) {
    ci_neg_ovf(m, &m);
  }
  *r = m;
  return ovf;
}

#else

typedef int const_int_is_empty;

#endif
