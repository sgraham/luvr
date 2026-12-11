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

// Divides (hi:lo) by d. The quotient has to fit in 64 bits, which is hi < d,
// or the divide instruction faults.
static u64 udiv128(u64 hi, u64 lo, u64 d, u64* rem) {
  ASSERT(hi < d);
#if COMPILER_MSVC
  return _udiv128(hi, lo, d, rem);
#else
  // clang-cl doesn't have _udiv128. divq divides rdx:rax by its operand, and
  // leaves the quotient in rax and the remainder in rdx.
  u64 q, r;
  __asm__("divq %4" : "=a"(q), "=d"(r) : "a"(lo), "d"(hi), "rm"(d));
  *rem = r;
  return q;
#endif
}

ConstInt ci_udivmod_u64(ConstInt n, u64 d, u64* rem) {
  ASSERT(d != 0);
  // Long division in base 2^64, with two digits. The remainder of the high
  // digit is less than d, so the second divide can't fault.
  u64 r = n.hi % d;
  u64 q_hi = n.hi / d;
  u64 q_lo = udiv128(r, n.lo, d, rem);
  return (ConstInt){.lo = q_lo, .hi = q_hi};
}

static bool unsigned_lt(ConstInt a, ConstInt b) {
  return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo);
}

// The unsigned quotient and remainder of n / d, for a nonzero d.
static ConstInt udivmod(ConstInt n, ConstInt d, ConstInt* rem) {
  if (d.hi == 0) {
    u64 r;
    ConstInt q = ci_udivmod_u64(n, d.lo, &r);
    *rem = ci_from_u64(r);
    return q;
  }
  // The divisor is at least 2^64, so the quotient fits in 64 bits. It's
  // estimated by dividing by only the divisor's top 64 bits, after shifting
  // the divisor left so that its highest bit is set. n is shifted right by 1
  // so that the divide can't fault, and the quotient is shifted right to undo
  // both shifts. The estimate is either right or one too large. Subtracting 1
  // makes it right or one too small, so that q * d can't be more than n, and
  // one check of the remainder corrects it.
  unsigned long top;
  _BitScanReverse64(&top, d.hi);
  u32 s = 63 - (u32)top;
  u64 d_top = __shiftleft128(d.lo, d.hi, (unsigned char)s);
  u64 n_hi = n.hi >> 1;
  u64 n_lo = __shiftright128(n.lo, n.hi, 1);
  u64 unused;
  u64 q = udiv128(n_hi, n_lo, d_top, &unused) >> (63 - s);
  if (q != 0) {
    --q;
  }
  // n - q * d. The product can't be more than n, so it fits in 128 bits.
  ConstInt qd;
  qd.lo = _umul128(q, d.lo, &qd.hi);
  qd.hi += q * d.hi;
  ConstInt r;
  ci_sub_ovf(n, qd, &r);
  if (!unsigned_lt(r, d)) {
    ++q;
    ci_sub_ovf(r, d, &r);
  }
  *rem = r;
  return ci_from_u64(q);
}

ConstInt ci_divmod(ConstInt a, ConstInt b, ConstInt* rem) {
  ASSERT(!ci_is_zero(b));
  ASSERT(!(ci_cmp_i64(b, -1) == 0 && ci_eq(a, ci_shl(ci_from_u64(1), 127))));
  bool a_neg = ci_is_neg(a);
  bool b_neg = ci_is_neg(b);
  ConstInt r;
  ConstInt q = udivmod(magnitude(a), magnitude(b), &r);
  if (a_neg != b_neg) {
    ci_neg_ovf(q, &q);
  }
  if (a_neg) {
    ci_neg_ovf(r, &r);
  }
  *rem = r;
  return q;
}

#else

typedef int const_int_is_empty;

#endif
