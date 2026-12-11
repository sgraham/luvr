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

#else

typedef int const_int_is_empty;

#endif
