#include "front_end.h"

static bool const_fits_in_type(ConstInt v, TypeId t) {
  ConstInt limit = (ConstInt)1 << (type_int_bits(t) - !type_is_unsigned(t));
  return v < limit && v >= (type_is_unsigned(t) ? 0 : -limit);
}

// An untyped integer can hold any ConstInt.
void check_int_fits(Parser* p, ConstInt v, TypeId t, SrcLoc at) {
  if (!type_is_untyped(t) && !const_fits_in_type(v, codepoint_as_u32(t))) {
    error_at(p, at, "%s doesn't fit in %s.", int_str(p, v), type_str(p, t));
  }
}

// Floats are rounded, and are only out of range if they round to infinity.
static void check_f32_fits(Parser* p, double v, SrcLoc at) {
  float f = (float)v;
  if (f > FLT_MAX || f < -FLT_MAX) {
    error_at(p, at, "%s doesn't fit in f32.", float_str(p, v));
  }
}

// Integer constants have to be exactly representable as a float, since
// unlike decimal fractions they can be, and rounding one is likely a mistake.
// The bound keeps the conversion back to ConstInt in range when v rounds up
// to 2^127.
static bool const_exact_in_float(ConstInt v, TypeId t) {
  double d = t.u == TY_F32 ? (double)(float)v : (double)v;
  return d < 0x1p127 && (ConstInt)d == v;
}

// Out of line, since check_const_conversion() handles nearly all constants
// without it.
NOINLINE void check_const_fits(Parser* p, const ExpDesc* e, TypeId t, SrcLoc at) {
  if (!type_is_integer(e->type)) {
    if (t.u == TY_F32) {
      check_f32_fits(p, e->cv.f, at);
    }
  } else if (type_is_integer(t)) {
    check_int_fits(p, e->cv.i, t, at);
  } else if ((t.u == TY_F32 || t.u == TY_F64) && !const_exact_in_float(e->cv.i, t)) {
    error_at(p, at, "%s can't be represented exactly in %s.", int_str(p, e->cv.i), type_str(p, t));
  }
}

// Messages for constant overflow, taking the operands in order, except for
// addition and subtraction, which read better with them swapped. Only
// division can overflow out of / and %, for MIN / -1, and only << out of the
// bitwise operators.
// clang-format off
static const char* const overflow_error[] = {
    [OPR_ADD] = "%s added to %s overflows.",
    [OPR_SUB] = "%s subtracted from %s overflows.",
    [OPR_MUL] = "%s multiplied by %s overflows.",
    [OPR_DIV] = "%s divided by %s overflows.",
    [OPR_SHL] = "%s shifted left by %s overflows.",
};
// clang-format on

static bool const_is_zero(const ExpDesc* e) {
  ASSERT(e->kind == EK_CONST);
  if (type_is_integer(e->type)) {
    return e->cv.i == 0;
  }
  return type_is_float(e->type) && e->cv.f == 0;
}

// A constant zero divisor is an error even when the dividend isn't constant.
static void check_divisor(Parser* p, BinOpr op, const ExpDesc* rhs, SrcLoc at) {
  if ((op == OPR_DIV || op == OPR_MOD) && rhs->kind == EK_CONST && const_is_zero(rhs)) {
    error_at(p, at, "Divide by zero.");
  }
}

// A constant shift count can't be negative, or at least the width of a typed
// value being shifted. `t` is the type of the value being shifted.
static void check_shift_count(Parser* p, BinOpr op, TypeId t, const ExpDesc* rhs, SrcLoc at) {
  if ((op != OPR_SHL && op != OPR_SHR) || rhs->kind != EK_CONST || !type_is_integer(rhs->type)) {
    return;
  }
  if (rhs->cv.i < 0) {
    error_at(p, at, "Shift count %s is negative.", int_str(p, rhs->cv.i));
  }
  if (type_is_integer(t) && !type_is_untyped(t) && rhs->cv.i >= type_int_bits(t)) {
    error_at(p, at, "Shift count %s is too large for %s.", int_str(p, rhs->cv.i), type_str(p, t));
  }
}

// Checks constant operands of an arithmetic, bitwise or comparison op, where
// t is the type that untyped constants are converted to. Out of line, since
// most operands aren't constants.
NOINLINE void check_const_operands(Parser* p,
                                   BinOpr op,
                                   TypeId t,
                                   const ExpDesc* lhs,
                                   SrcLoc lhs_at,
                                   const ExpDesc* rhs,
                                   SrcLoc rhs_at,
                                   SrcLoc at) {
  if (!type_is_untyped(t)) {
    check_const_conversion(p, t, lhs, lhs_at);
    // A shift count keeps its own type.
    if (op != OPR_SHL && op != OPR_SHR) {
      check_const_conversion(p, t, rhs, rhs_at);
    }
  }
  check_divisor(p, op, rhs, at);
  check_shift_count(p, op, t, rhs, at);
}

// Folds constants `e op rhs` into e for an arithmetic or bitwise op, giving a
// value of type t. Typed results overflow at their own width, and untyped ones
// past the range of ConstInt or double. Divisors and shift counts have already
// been checked.
void fold_arith(Parser* p, BinOpr op, TypeId t, ExpDesc* e, const ExpDesc* rhs, SrcLoc at) {
  bool overflow = false;
  double fr = 0;
  ConstInt ir = ci_from_i64(0);
  if (type_is_float(t)) {
    double a = const_as_f64(e);
    double b = const_as_f64(rhs);
    switch (op) {
      case OPR_ADD:
        fr = a + b;
        break;
      case OPR_SUB:
        fr = a - b;
        break;
      case OPR_MUL:
        fr = a * b;
        break;
      case OPR_DIV:
        fr = a / b;
        break;
      default:
        ASSERT(false && "not a folded float operator");
        break;
    }
    if (t.u == TY_F32) {
      fr = (float)fr;
    }
    overflow = isinf(fr);
  } else {
    ConstInt a = e->cv.i;
    ConstInt b = rhs->cv.i;
    switch (op) {
      case OPR_ADD:
        overflow = ci_add_ovf(a, b, &ir);
        break;
      case OPR_SUB:
        overflow = ci_sub_ovf(a, b, &ir);
        break;
      case OPR_MUL:
        overflow = ci_mul_ovf(a, b, &ir);
        break;
      // ci_divmod truncates toward zero, but can't divide the minimum ConstInt
      // by -1.
      case OPR_DIV:
        if (ci_cmp_i64(b, -1) == 0) {
          overflow = ci_neg_ovf(a, &ir);
        } else {
          ConstInt rem;
          ir = ci_divmod(a, b, &rem);
        }
        break;
      case OPR_MOD:
        if (ci_cmp_i64(b, -1) == 0) {
          ir = ci_from_i64(0);
        } else {
          ci_divmod(a, b, &ir);
        }
        break;
      case OPR_BOR:
        ir = ci_or(a, b);
        break;
      case OPR_BXOR:
        ir = ci_xor(a, b);
        break;
      case OPR_BAND:
        ir = ci_and(a, b);
        break;
      // An untyped count can be as large as ConstInt's limit. Overflow is
      // tested by checking for any 1s that are lost by shifting left and then
      // right.
      case OPR_SHL:
        if (ci_cmp_i64(b, 128) >= 0) {
          overflow = !ci_is_zero(a);
        } else {
          u32 count = (u32)ci_lo(b);
          ir = ci_shl(a, count);
          overflow = !ci_eq(ci_sar(ir, count), a);
        }
        break;
      // Negative values shift in sign bits, so they stay negative.
      case OPR_SHR:
        if (ci_cmp_i64(b, 128) >= 0) {
          ir = ci_from_i64(ci_is_neg(a) ? -1 : 0);
        } else {
          ir = ci_sar(a, (u32)ci_lo(b));
        }
        break;
      default:
        ASSERT(false && "not a folded integer operator");
        break;
    }
    overflow = overflow || (!type_is_untyped(t) && !const_fits_in_type(ir, t));
  }
  if (overflow) {
    const char* as = const_str(p, e);
    const char* bs = const_str(p, rhs);
    bool swap = op == OPR_ADD || op == OPR_SUB;
    error_at(p, at, overflow_error[op], swap ? bs : as, swap ? as : bs);
  }
  if (type_is_float(t)) {
    e->cv.f = fr;
  } else {
    e->cv.i = ir;
  }
}

// Casts of numeric constants give a constant, which has to be in range of
// the target. Integers can be rounded when cast to a float type, but a float
// has to be integral to be cast to an integer type. Out of line, since casts
// of constants are rare.
NOINLINE void fold_cast(Parser* p, ExpDesc* e, TypeId t, SrcLoc at) {
  if (type_is_float(t)) {
    double d;
    if (type_is_integer(e->type)) {
      // Every ConstInt is in range of f32.
      d = t.u == TY_F32 ? (double)(float)e->cv.i : (double)e->cv.i;
    } else if (t.u == TY_F32) {
      check_f32_fits(p, e->cv.f, at);
      d = (double)(float)e->cv.f;
    } else {
      d = e->cv.f;
    }
    e->cv.f = d;
    return;
  }
  if (type_is_float(e->type)) {
    // Doubles outside of ConstInt's range are all integral, so they only need
    // the range check.
    double d = e->cv.f;
    bool in_range = d >= -0x1p127 && d < 0x1p127;
    if (in_range && (double)(ConstInt)d != d) {
      error_at(p, at, "%s isn't an integer.", float_str(p, d));
    }
    if (!in_range || !const_fits_in_type((ConstInt)d, t)) {
      error_at(p, at, "%s doesn't fit in %s.", float_str(p, d), type_str(p, t));
    }
    e->cv.i = (ConstInt)d;
    return;
  }
  check_int_fits(p, e->cv.i, t, at);
}

// The value of a comparison of two numeric or bool constants. NaN can't be
// a constant, so the ordering is total.
NOINLINE bool fold_compare(BinOpr op, const ExpDesc* a, const ExpDesc* b) {
  int c;
  if (a->type.u == TY_BOOL) {
    c = (int)a->cv.b - (int)b->cv.b;
  } else if (type_is_float(a->type) || type_is_float(b->type)) {
    double x = const_as_f64(a);
    double y = const_as_f64(b);
    c = (x > y) - (x < y);
  } else {
    c = (a->cv.i > b->cv.i) - (a->cv.i < b->cv.i);
  }
  switch (op) {
    case OPR_EQ:
      return c == 0;
    case OPR_NE:
      return c != 0;
    case OPR_LT:
      return c < 0;
    case OPR_LE:
      return c <= 0;
    case OPR_GT:
      return c > 0;
    case OPR_GE:
      return c >= 0;
    default:
      ASSERT(false && "not a folded comparison");
      return false;
  }
}

// Folds max or min of two constants into e, with the same rules as OP_MAX and
// OP_MIN.
void fold_minmax(bool is_max, ExpDesc* e, const ExpDesc* rhs, TypeId t) {
  if (type_is_float(t)) {
    double a = const_as_f64(e);
    double b = const_as_f64(rhs);
    double v;
    if (isnan(a) || isnan(b)) {
      v = NAN;
    } else if (a == b) {
      // Only 0.0 and -0.0 are equal and different, and 0.0 is greater.
      v = (signbit(a) != 0) == is_max ? b : a;
    } else {
      v = (a > b) == is_max ? a : b;
    }
    e->cv.f = v;
  } else if ((e->cv.i > rhs->cv.i) != is_max) {
    e->cv.i = rhs->cv.i;
  }
  e->type = t;
}
