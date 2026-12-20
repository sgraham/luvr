// Formatting floats, which the compiler and the runtime share, so it doesn't
// include either one's headers.
#pragma once

#include <stdbool.h>

// The longest is 24 chars, as in -2.2250738585072014e-308 or
// -0.00012345678901234567.
#define FLOAT_STR_MAX 32

// Writes v as Python's repr() does: the shortest digits that read back as v,
// as in 0.1, 300.0, 0.0001, 1e-05 and 1e+16. If is_f32 is set, the digits are
// the shortest that read back as the f32, and an exponent is used from 1e7
// rather than 1e16, since an f32 only has about 7 digits. The digits are found
// by trying each precision in turn, so it's slow.
void float_as_str_precise_slow(char buf[FLOAT_STR_MAX], double v, bool is_f32);
