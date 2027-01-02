// Tests of functions that are easier to check directly than through .luv
// files.
//   unittest
// Prints each failure. Exit status is 1 if any failed.
//   unittest --x64-forms
// Prints the x64 encoder's instruction forms, for misc/check_x64.py.

#include "luvr.h"
#include "runtime.h"

static int failures;

static void test_path_dir_len(void) {
  static const struct {
    const char* path;
    u32 want;
  } cases[] = {
      {"", 0}, {"x", 0}, {"a/x", 2}, {"a/b/x", 4}, {"../x", 3}, {"a/", 2},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    const char* path = cases[i].path;
    u32 got = path_dir_len((const u8*)path, (u32)strlen(path));
    if (got != cases[i].want) {
      printf("path_dir_len(\"%s\") = %u, want %u\n", path, got, cases[i].want);
      ++failures;
    }
  }
}

static void test_path_stem(void) {
  static const struct {
    const char* path;
    const char* want;
  } cases[] = {
      {"x.luv", "x"},   {"test/x.luv", "x"},    {"a/b/x.luv", "x"},  {"x", "x"},
      {".luv", ".luv"}, {"x.luv.luv", "x.luv"}, {"test/x.c", "x.c"},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    u32 len;
    const char* got = path_stem(cases[i].path, &len);
    if (len != strlen(cases[i].want) || memcmp(got, cases[i].want, len) != 0) {
      printf("path_stem(\"%s\") = \"%.*s\", want \"%s\"\n", cases[i].path, (int)len, got,
             cases[i].want);
      ++failures;
    }
  }
}

static void test_path_import_is_invalid(void) {
  const char* empty = "An import path can't have an empty component.";
  const char* dot = "An import path can't have a '.' component.";
  const char* name = "An import path component must be a lowercase name.";
  const struct {
    const char* path;
    const char* want;
  } cases[] = {
      {"x", NULL},  {"sub/x", NULL}, {"../x", NULL}, {"..", NULL},  {"x_1", NULL},
      {"_x", NULL}, {"", empty},     {"/x", empty},  {"x/", empty}, {"a//b", empty},
      {".", dot},   {"./x", dot},    {"a/./b", dot}, {"a/.", dot},  {".x", name},
      {"x.", name}, {"...", name},   {"a.b", name},  {"X", name},   {"sub/Xy", name},
      {"1x", name}, {"a-b", name},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    const char* path = cases[i].path;
    const char* got = path_import_is_invalid((const u8*)path, (u32)strlen(path));
    const char* want = cases[i].want;
    if (got && want ? strcmp(got, want) != 0 : got != want) {
      printf("path_import_is_invalid(\"%s\") = %s, want %s\n", path, got ? got : "NULL",
             want ? want : "NULL");
      ++failures;
    }
  }
}

static void test_path_normalize(void) {
  static const struct {
    const char* path;
    const char* want;
  } cases[] = {
      {"x", "x"},
      {"sub/x", "sub/x"},
      {"sub/../x", "x"},
      {"a/b/..", "a"},
      {"sub/..", ""},
      {"../x", "../x"},
      {"../../x", "../../x"},
      {"a/../../x", "../x"},
      {"sub/../../nopes", "../nopes"},
      {"../a/../b", "../b"},
      {"a/b/../../..", ".."},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    u8 buf[64];
    u32 len = (u32)strlen(cases[i].path);
    memcpy(buf, cases[i].path, len);
    u32 got = path_normalize(buf, len);
    if (got != strlen(cases[i].want) || memcmp(buf, cases[i].want, got) != 0) {
      printf("path_normalize(\"%s\") = \"%.*s\", want \"%s\"\n", cases[i].path, (int)got, buf,
             cases[i].want);
      ++failures;
    }
  }
}

typedef struct DumpText {
  char text[1024];
  size_t len;
} DumpText;

static void dump_text_write(void* user, const char* text, size_t len) {
  DumpText* out = (DumpText*)user;
  CHECK(out->len + len < sizeof(out->text));
  memcpy(out->text + out->len, text, len);
  out->len += len;
}

static void expect_il_dump(const IlFunc* f, const char* src, const char* want, const char* what) {
  DumpText got = {0};
  for (u32 i = 0; i < f->ctx->aggs.num; ++i) {
    il_dump_agg(f->ctx, i, dump_text_write, &got);
  }
  for (u32 i = 0; i < f->ctx->data.num; ++i) {
    il_dump_data(f->ctx, i, dump_text_write, &got);
  }
  il_dump(f, (const u8*)src, dump_text_write, &got);
  if (strcmp(got.text, want) != 0) {
    printf("%s: il_dump gave\n%swant\n%s", what, got.text, want);
    ++failures;
  }
}

static void il_init_test(IlFunc* f, Ctx* ctx, IlType ret) {
  il_init(f, ctx);
  il_reset(f, ctx_sym_add(ctx, lex_intern_safe(ctx, "f"), NULL), ret);
  il_block_start(f, il_block_declare(f));
}

#if BUILD_DEBUG
static void expect_ssa_check(const IlFunc* f, const char* want, const char* what) {
  const char* got = ssa_check_debug(f);
  if (got != want && (!got || !want || strcmp(got, want) != 0)) {
    printf("%s: ssa_check_debug gave \"%s\", want \"%s\"\n", what, got ? got : "(none)",
           want ? want : "(none)");
    ++failures;
  }
}
#endif

static void test_float_as_str_precise_slow(void) {
  static const struct {
    double v;
    bool is_f32;
    const char* want;
  } cases[] = {
      {0.1, false, "0.1"},
      {1, false, "1.0"},
      {300, false, "300.0"},
      {-0.0, false, "-0.0"},
      {0.0001, false, "0.0001"},
      {1e-5, false, "1e-05"},
      {1e15, false, "1000000000000000.0"},
      {1e16, false, "1e+16"},
      {1.0 / 3, false, "0.3333333333333333"},
      {5e-324, false, "5e-324"},
      {-1.7976931348623157e308, false, "-1.7976931348623157e+308"},
      // A power of two, where the nearest 16 digits don't read back but the
      // next 16 digits up do.
      {0x1p-1017, false, "7.120236347223045e-307"},
      {INFINITY, false, "inf"},
      {-INFINITY, false, "-inf"},
      {-NAN, false, "nan"},
      {0.1f, true, "0.1"},
      {1234567, true, "1234567.0"},
      {16777216, true, "1.6777216e+07"},
      {123456789, true, "1.2345679e+08"},
      {1.0f / 3, true, "0.33333334"},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    char got[FLOAT_STR_MAX];
    float_as_str_precise_slow(got, cases[i].v, cases[i].is_f32);
    if (strcmp(got, cases[i].want) != 0) {
      printf("float_as_str_precise_slow(%.17g, %d) = %s, want %s\n", cases[i].v, cases[i].is_f32,
             got, cases[i].want);
      ++failures;
    }
  }
}

// ConstInt test values are written as their two 64-bit halves, so that the
// same tables work for both representations.
static ConstInt ci_join(u64 hi, u64 lo) {
#if CONST_INT_IS_INT128
  return (ConstInt)(((unsigned __int128)hi << 64) | lo);
#else
  return (ConstInt){.lo = lo, .hi = hi};
#endif
}

static void ci_split(ConstInt v, u64* hi, u64* lo) {
#if CONST_INT_IS_INT128
  *hi = (u64)((unsigned __int128)v >> 64);
  *lo = (u64)v;
#else
  *hi = v.hi;
  *lo = v.lo;
#endif
}

static void test_ci_from_i64_u64(void) {
  static const struct {
    int64_t v;
    u64 hi, lo;
  } signed_cases[] = {
      {0, 0, 0},
      {1, 0, 1},
      {-1, UINT64_MAX, UINT64_MAX},
      {INT64_MAX, 0, 0x7fffffffffffffffull},
      {INT64_MIN, UINT64_MAX, 0x8000000000000000ull},
  };
  for (size_t i = 0; i < COUNTOF(signed_cases); ++i) {
    u64 hi, lo;
    ci_split(ci_from_i64(signed_cases[i].v), &hi, &lo);
    if (hi != signed_cases[i].hi || lo != signed_cases[i].lo) {
      printf("ci_from_i64(%" PRId64 ") = %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64 ":%#" PRIx64
             "\n",
             signed_cases[i].v, hi, lo, signed_cases[i].hi, signed_cases[i].lo);
      ++failures;
    }
  }
  static const u64 unsigned_cases[] = {0, 1, 0x8000000000000000ull, UINT64_MAX};
  for (size_t i = 0; i < COUNTOF(unsigned_cases); ++i) {
    u64 hi, lo;
    ci_split(ci_from_u64(unsigned_cases[i]), &hi, &lo);
    if (hi != 0 || lo != unsigned_cases[i]) {
      printf("ci_from_u64(%#" PRIx64 ") = %#" PRIx64 ":%#" PRIx64 ", want 0:%#" PRIx64 "\n",
             unsigned_cases[i], hi, lo, unsigned_cases[i]);
      ++failures;
    }
  }
}

static void test_ci_lo_is_neg_is_zero(void) {
  static const struct {
    u64 hi, lo;
    bool is_neg, is_zero;
  } cases[] = {
      {0, 0, false, true},
      {0, 1, false, false},
      {UINT64_MAX, UINT64_MAX, true, false},
      // 2^64, which is zero in the low word only.
      {1, 0, false, false},
      // The minimum and maximum.
      {0x8000000000000000ull, 0, true, false},
      {0x7fffffffffffffffull, UINT64_MAX, false, false},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    ConstInt v = ci_join(cases[i].hi, cases[i].lo);
    u64 lo = ci_lo(v);
    bool is_neg = ci_is_neg(v);
    bool is_zero = ci_is_zero(v);
    if (lo != cases[i].lo || is_neg != cases[i].is_neg || is_zero != cases[i].is_zero) {
      printf("%#" PRIx64 ":%#" PRIx64 ": ci_lo %#" PRIx64
             ", ci_is_neg %d, ci_is_zero %d, want %#" PRIx64 ", %d, %d\n",
             cases[i].hi, cases[i].lo, lo, is_neg, is_zero, cases[i].lo, cases[i].is_neg,
             cases[i].is_zero);
      ++failures;
    }
  }
}

static void test_ci_cmp(void) {
  static const struct {
    u64 a_hi, a_lo, b_hi, b_lo;
    int want;
  } cases[] = {
      {0, 0, 0, 0, 0},
      {0, 1, 0, 2, -1},
      // -1 and 0. The high words differ in sign.
      {UINT64_MAX, UINT64_MAX, 0, 0, -1},
      // 2^64 and UINT64_MAX. Only the high words decide.
      {1, 0, 0, UINT64_MAX, 1},
      // The minimum and the maximum.
      {0x8000000000000000ull, 0, 0x7fffffffffffffffull, UINT64_MAX, -1},
      // -1 and -2. The high words are equal, and the low words decide.
      {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX - 1, 1},
      // The low words are compared as unsigned, so 2^63 is above 2^63 - 1.
      {0, 0x8000000000000000ull, 0, 0x7fffffffffffffffull, 1},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    ConstInt a = ci_join(cases[i].a_hi, cases[i].a_lo);
    ConstInt b = ci_join(cases[i].b_hi, cases[i].b_lo);
    int want = cases[i].want;
    int cmp = ci_cmp(a, b);
    bool lt = ci_lt(a, b);
    bool eq = ci_eq(a, b);
    if (cmp != want || lt != (want < 0) || eq != (want == 0)) {
      printf("%#" PRIx64 ":%#" PRIx64 " vs %#" PRIx64 ":%#" PRIx64
             ": ci_cmp %d, ci_lt %d, ci_eq %d, want ci_cmp %d\n",
             cases[i].a_hi, cases[i].a_lo, cases[i].b_hi, cases[i].b_lo, cmp, lt, eq, want);
      ++failures;
    }
  }
}

static void test_ci_cmp_i64(void) {
  static const struct {
    u64 a_hi, a_lo;
    int64_t b;
    int want;
  } cases[] = {
      {0, 0, 0, 0},
      {0, 128, 127, 1},
      {UINT64_MAX, UINT64_MAX, -1, 0},
      {UINT64_MAX, UINT64_MAX, 0, -1},
      // UINT64_MAX isn't -1 when it's extended to 128 bits.
      {0, UINT64_MAX, -1, 1},
      {UINT64_MAX, 0x8000000000000000ull, INT64_MIN, 0},
      // 2^64 - 2^63 and INT64_MIN, which differ only in the high word.
      {0, 0x8000000000000000ull, INT64_MIN, 1},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    int got = ci_cmp_i64(ci_join(cases[i].a_hi, cases[i].a_lo), cases[i].b);
    if (got != cases[i].want) {
      printf("ci_cmp_i64(%#" PRIx64 ":%#" PRIx64 ", %" PRId64 ") = %d, want %d\n", cases[i].a_hi,
             cases[i].a_lo, cases[i].b, got, cases[i].want);
      ++failures;
    }
  }
}

static void test_ci_bitwise(void) {
  ConstInt a = ci_join(0x0123456789abcdefull, 0xfedcba9876543210ull);
  ConstInt b = ci_join(0xff00ff00ff00ff00ull, 0x0f0f0f0f0f0f0f0full);
  struct {
    const char* name;
    ConstInt got;
    u64 hi, lo;
  } cases[] = {
      {"ci_and", ci_and(a, b), 0x010045008900cd00ull, 0x0e0c0a0806040200ull},
      {"ci_or", ci_or(a, b), 0xff23ff67ffabffefull, 0xffdfbf9f7f5f3f1full},
      {"ci_xor", ci_xor(a, b), 0xfe23ba6776ab32efull, 0xf1d3b597795b3d1full},
      {"ci_not", ci_not(a), 0xfedcba9876543210ull, 0x0123456789abcdefull},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    u64 hi, lo;
    ci_split(cases[i].got, &hi, &lo);
    if (hi != cases[i].hi || lo != cases[i].lo) {
      printf("%s = %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64 ":%#" PRIx64 "\n", cases[i].name, hi,
             lo, cases[i].hi, cases[i].lo);
      ++failures;
    }
  }
}

static void check_ci_ovf(const char* name,
                         ConstInt got,
                         bool ovf,
                         u64 want_hi,
                         u64 want_lo,
                         bool want_ovf) {
  u64 hi, lo;
  ci_split(got, &hi, &lo);
  if (hi != want_hi || lo != want_lo || ovf != want_ovf) {
    printf("%s = %#" PRIx64 ":%#" PRIx64 " overflow %d, want %#" PRIx64 ":%#" PRIx64
           " overflow %d\n",
           name, hi, lo, ovf, want_hi, want_lo, want_ovf);
    ++failures;
  }
}

// The wanted results are wrapped to 128 bits even when they overflow.
static void test_ci_add_sub_neg_ovf(void) {
  static const struct {
    u64 a_hi, a_lo, b_hi, b_lo, hi, lo;
    bool ovf;
  } adds[] = {
      {0, 1, 0, 2, 0, 3, false},
      // The maximum plus 1, and the minimum plus -1.
      {0x7fffffffffffffffull, UINT64_MAX, 0, 1, 0x8000000000000000ull, 0, true},
      {0x8000000000000000ull, 0, UINT64_MAX, UINT64_MAX, 0x7fffffffffffffffull, UINT64_MAX, true},
      // -1 + 1 carries out of the high word, but doesn't overflow.
      {UINT64_MAX, UINT64_MAX, 0, 1, 0, 0, false},
      // A carry from the low word into the high word.
      {0, UINT64_MAX, 0, 1, 1, 0, false},
      {0x7fffffffffffffffull, UINT64_MAX, 0x8000000000000000ull, 0, UINT64_MAX, UINT64_MAX, false},
      {0x4000000000000000ull, 0, 0x4000000000000000ull, 0, 0x8000000000000000ull, 0, true},
  };
  for (size_t i = 0; i < COUNTOF(adds); ++i) {
    ConstInt r;
    bool ovf =
        ci_add_ovf(ci_join(adds[i].a_hi, adds[i].a_lo), ci_join(adds[i].b_hi, adds[i].b_lo), &r);
    check_ci_ovf("ci_add_ovf", r, ovf, adds[i].hi, adds[i].lo, adds[i].ovf);
  }
  static const struct {
    u64 a_hi, a_lo, b_hi, b_lo, hi, lo;
    bool ovf;
  } subs[] = {
      {0, 3, 0, 5, UINT64_MAX, 0xfffffffffffffffeull, false},
      // The minimum minus 1, and the maximum minus -1.
      {0x8000000000000000ull, 0, 0, 1, 0x7fffffffffffffffull, UINT64_MAX, true},
      {0x7fffffffffffffffull, UINT64_MAX, UINT64_MAX, UINT64_MAX, 0x8000000000000000ull, 0, true},
      {0, 0, 0x8000000000000000ull, 0, 0x8000000000000000ull, 0, true},
      // A borrow from the high word into the low word.
      {1, 0, 0, 1, 0, UINT64_MAX, false},
      {UINT64_MAX, UINT64_MAX, 0x7fffffffffffffffull, UINT64_MAX, 0x8000000000000000ull, 0, false},
      {0x8000000000000000ull, 0, 0x8000000000000000ull, 0, 0, 0, false},
  };
  for (size_t i = 0; i < COUNTOF(subs); ++i) {
    ConstInt r;
    bool ovf =
        ci_sub_ovf(ci_join(subs[i].a_hi, subs[i].a_lo), ci_join(subs[i].b_hi, subs[i].b_lo), &r);
    check_ci_ovf("ci_sub_ovf", r, ovf, subs[i].hi, subs[i].lo, subs[i].ovf);
  }
  static const struct {
    u64 v_hi, v_lo, hi, lo;
    bool ovf;
  } negs[] = {
      {0, 0, 0, 0, false},
      {0, 1, UINT64_MAX, UINT64_MAX, false},
      {0x8000000000000000ull, 0, 0x8000000000000000ull, 0, true},
      {0x7fffffffffffffffull, UINT64_MAX, 0x8000000000000000ull, 1, false},
      {1, 0, UINT64_MAX, 0, false},
      {UINT64_MAX, UINT64_MAX, 0, 1, false},
  };
  for (size_t i = 0; i < COUNTOF(negs); ++i) {
    ConstInt r;
    bool ovf = ci_neg_ovf(ci_join(negs[i].v_hi, negs[i].v_lo), &r);
    check_ci_ovf("ci_neg_ovf", r, ovf, negs[i].hi, negs[i].lo, negs[i].ovf);
  }
}

static void test_ci_fits_bits(void) {
  static const struct {
    u64 hi, lo;
    u32 bits;
    bool is_unsigned, want;
  } cases[] = {
      // The limits of i8 and u8, and one past each.
      {0, 0x7f, 8, false, true},
      {0, 0x80, 8, false, false},
      {UINT64_MAX, 0xffffffffffffff80ull, 8, false, true},
      {UINT64_MAX, 0xffffffffffffff7full, 8, false, false},
      {0, 0xff, 8, true, true},
      {0, 0x100, 8, true, false},
      {UINT64_MAX, UINT64_MAX, 8, true, false},
      // The limits of i64 and u64, and one past each, where the high word
      // decides.
      {0, 0x7fffffffffffffffull, 64, false, true},
      {0, 0x8000000000000000ull, 64, false, false},
      {UINT64_MAX, 0x8000000000000000ull, 64, false, true},
      {UINT64_MAX, 0x7fffffffffffffffull, 64, false, false},
      {0, UINT64_MAX, 64, true, true},
      {1, 0, 64, true, false},
      {UINT64_MAX, UINT64_MAX, 64, true, false},
      {0, 0, 64, true, true},
      {0, 0xffffffff, 32, true, true},
      {0, 0x100000000ull, 32, true, false},
      // A 1-bit signed type holds only 0 and -1.
      {0, 0, 1, false, true},
      {UINT64_MAX, UINT64_MAX, 1, false, true},
      {0, 1, 1, false, false},
      {0, 1, 1, true, true},
      {0, 2, 1, true, false},
      // -2^64 + 1, which has a small low word, but doesn't fit in 64 bits.
      {UINT64_MAX, 1, 64, false, false},
      // The maximum.
      {0x7fffffffffffffffull, UINT64_MAX, 64, false, false},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    bool got = ci_fits_bits(ci_join(cases[i].hi, cases[i].lo), cases[i].bits, cases[i].is_unsigned);
    if (got != cases[i].want) {
      printf("ci_fits_bits(%#" PRIx64 ":%#" PRIx64 ", %u, %d) = %d, want %d\n", cases[i].hi,
             cases[i].lo, cases[i].bits, cases[i].is_unsigned, got, cases[i].want);
      ++failures;
    }
  }
}

static void test_ci_shifts(void) {
  static const struct {
    u64 hi, lo;
    u32 n;
    u64 want_hi, want_lo;
  } shls[] = {
      {0, 1, 0, 0, 1},
      {0, 1, 1, 0, 2},
      {0, 1, 63, 0, 0x8000000000000000ull},
      // 64 and more move the low word into the high word.
      {0, 1, 64, 1, 0},
      {0, 1, 127, 0x8000000000000000ull, 0},
      {0x1234, 0x5678, 64, 0x5678, 0},
      // Bits that cross from the low word into the high word.
      {0, 0x8000000000000001ull, 1, 1, 2},
      {0, UINT64_MAX, 4, 0xf, 0xfffffffffffffff0ull},
      {UINT64_MAX, UINT64_MAX, 127, 0x8000000000000000ull, 0},
      {0x1234, 0x5678, 0, 0x1234, 0x5678},
  };
  for (size_t i = 0; i < COUNTOF(shls); ++i) {
    u64 hi, lo;
    ci_split(ci_shl(ci_join(shls[i].hi, shls[i].lo), shls[i].n), &hi, &lo);
    if (hi != shls[i].want_hi || lo != shls[i].want_lo) {
      printf("ci_shl(%#" PRIx64 ":%#" PRIx64 ", %u) = %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64
             ":%#" PRIx64 "\n",
             shls[i].hi, shls[i].lo, shls[i].n, hi, lo, shls[i].want_hi, shls[i].want_lo);
      ++failures;
    }
  }
  static const struct {
    u64 hi, lo;
    u32 n;
    u64 want_hi, want_lo;
  } sars[] = {
      // The minimum, which shifts in 1s.
      {0x8000000000000000ull, 0, 127, UINT64_MAX, UINT64_MAX},
      {0x8000000000000000ull, 0, 64, UINT64_MAX, 0x8000000000000000ull},
      {0x7fffffffffffffffull, UINT64_MAX, 127, 0, 0},
      {0x7fffffffffffffffull, UINT64_MAX, 126, 0, 1},
      {UINT64_MAX, 0xfffffffffffffffeull, 1, UINT64_MAX, UINT64_MAX},
      // Bits that cross from the high word into the low word.
      {1, 0, 1, 0, 0x8000000000000000ull},
      {UINT64_MAX, 0, 1, UINT64_MAX, 0x8000000000000000ull},
      {0x8000000000000000ull, 5, 63, UINT64_MAX, 0},
      {UINT64_MAX, 0xfffffffffffffffdull, 0, UINT64_MAX, 0xfffffffffffffffdull},
      // -2^70 >> 70 is -1.
      {0xffffffffffffffc0ull, 0, 70, UINT64_MAX, UINT64_MAX},
      {0x1234, 0x5678, 64, 0, 0x1234},
  };
  for (size_t i = 0; i < COUNTOF(sars); ++i) {
    u64 hi, lo;
    ci_split(ci_sar(ci_join(sars[i].hi, sars[i].lo), sars[i].n), &hi, &lo);
    if (hi != sars[i].want_hi || lo != sars[i].want_lo) {
      printf("ci_sar(%#" PRIx64 ":%#" PRIx64 ", %u) = %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64
             ":%#" PRIx64 "\n",
             sars[i].hi, sars[i].lo, sars[i].n, hi, lo, sars[i].want_hi, sars[i].want_lo);
      ++failures;
    }
  }
}

static void test_ci_mul_ovf(void) {
  static const struct {
    u64 a_hi, a_lo, b_hi, b_lo, hi, lo;
    bool ovf;
  } cases[] = {
      {0, 3, 0, 4, 0, 12, false},
      {UINT64_MAX, 0xfffffffffffffffdull, 0, 4, UINT64_MAX, 0xfffffffffffffff4ull, false},
      {UINT64_MAX, 0xfffffffffffffffdull, UINT64_MAX, 0xfffffffffffffffcull, 0, 12, false},
      {0, 0, 0x8000000000000000ull, 0, 0, 0, false},
      // The minimum times 1 and -1.
      {0x8000000000000000ull, 0, 0, 1, 0x8000000000000000ull, 0, false},
      {0x8000000000000000ull, 0, UINT64_MAX, UINT64_MAX, 0x8000000000000000ull, 0, true},
      // 2^64 * 2^63 is 2^127, which is one past the maximum. Negated, it's
      // the minimum.
      {1, 0, 0, 0x8000000000000000ull, 0x8000000000000000ull, 0, true},
      {UINT64_MAX, 0, 0, 0x8000000000000000ull, 0x8000000000000000ull, 0, false},
      // Both high words are nonzero.
      {1, 0, 1, 0, 0, 0, true},
      {0, UINT64_MAX, 0, UINT64_MAX, 0xfffffffffffffffeull, 1, true},
      {0, 0x8000000000000000ull, 0, 0x8000000000000000ull, 0x4000000000000000ull, 0, false},
      {0x7fffffffffffffffull, UINT64_MAX, 0, 2, UINT64_MAX, 0xfffffffffffffffeull, true},
      {0x7fffffffffffffffull, UINT64_MAX, UINT64_MAX, UINT64_MAX, 0x8000000000000000ull, 1, false},
      // (2^64 + 2) * (2^64 - 1) is 2^128 + 2^64 - 2. Only adding a cross
      // product to the high word shows the overflow, with a carry, since the
      // wrapped result is small. Swapping the operands moves it to the other
      // cross product.
      {1, 2, 0, UINT64_MAX, 0, 0xfffffffffffffffeull, true},
      {0, UINT64_MAX, 1, 2, 0, 0xfffffffffffffffeull, true},
      // Only the high half of a cross product is nonzero, and then the other.
      {2, 0, 0, 0x8000000000000000ull, 0, 0, true},
      {0, 0x8000000000000000ull, 2, 0, 0, 0, true},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    ConstInt r;
    bool ovf = ci_mul_ovf(ci_join(cases[i].a_hi, cases[i].a_lo),
                          ci_join(cases[i].b_hi, cases[i].b_lo), &r);
    check_ci_ovf("ci_mul_ovf", r, ovf, cases[i].hi, cases[i].lo, cases[i].ovf);
  }
}

static void test_ci_udivmod_u64(void) {
  static const struct {
    u64 hi, lo, d, q_hi, q_lo, rem;
  } cases[] = {
      {0, 7, 2, 0, 3, 1},
      {1, 0, 2, 0, 0x8000000000000000ull, 0},
      // The magnitude of the minimum, which int_str() divides by 10.
      {0x8000000000000000ull, 0, 10, 0x0ccccccccccccccc, 0xccccccccccccccccull, 8},
      // n is read as unsigned, so this is 2^128 - 1, not -1.
      {UINT64_MAX, UINT64_MAX, 10, 0x1999999999999999ull, 0x9999999999999999ull, 5},
      {0, UINT64_MAX, UINT64_MAX, 0, 1, 0},
      {0x123, 0x456, 1, 0x123, 0x456, 0},
      // The largest remainder of the high word, which the second divide
      // still allows.
      {0xfffffffffffffffeull, UINT64_MAX, UINT64_MAX, 0, UINT64_MAX, 0xfffffffffffffffeull},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    u64 rem, q_hi, q_lo;
    ConstInt q = ci_udivmod_u64(ci_join(cases[i].hi, cases[i].lo), cases[i].d, &rem);
    ci_split(q, &q_hi, &q_lo);
    if (q_hi != cases[i].q_hi || q_lo != cases[i].q_lo || rem != cases[i].rem) {
      printf("ci_udivmod_u64(%#" PRIx64 ":%#" PRIx64 ", %#" PRIx64 ") = %#" PRIx64 ":%#" PRIx64
             " rem %#" PRIx64 ", want %#" PRIx64 ":%#" PRIx64 " rem %#" PRIx64 "\n",
             cases[i].hi, cases[i].lo, cases[i].d, q_hi, q_lo, rem, cases[i].q_hi, cases[i].q_lo,
             cases[i].rem);
      ++failures;
    }
  }
}

static void test_ci_divmod(void) {
  static const struct {
    u64 a_hi, a_lo, b_hi, b_lo, q_hi, q_lo, r_hi, r_lo;
  } cases[] = {
      // Truncation toward zero, with the remainder's sign from a.
      {0, 7, 0, 2, 0, 3, 0, 1},
      {UINT64_MAX, 0xfffffffffffffff9ull, 0, 2, UINT64_MAX, 0xfffffffffffffffdull, UINT64_MAX,
       UINT64_MAX},
      {0, 7, UINT64_MAX, 0xfffffffffffffffeull, UINT64_MAX, 0xfffffffffffffffdull, 0, 1},
      {UINT64_MAX, 0xfffffffffffffff9ull, UINT64_MAX, 0xfffffffffffffffeull, 0, 3, UINT64_MAX,
       UINT64_MAX},
      // The minimum, whose magnitude only fits when it's read as unsigned.
      {0x8000000000000000ull, 0, 0, 1, 0x8000000000000000ull, 0, 0, 0},
      {0x8000000000000000ull, 0, 0, 2, 0xc000000000000000ull, 0, 0, 0},
      {0x8000000000000000ull, 0, 0x7fffffffffffffffull, UINT64_MAX, UINT64_MAX, UINT64_MAX,
       UINT64_MAX, UINT64_MAX},
      {0x7fffffffffffffffull, UINT64_MAX, 0x8000000000000000ull, 0, 0, 0, 0x7fffffffffffffffull,
       UINT64_MAX},
      {0x7fffffffffffffffull, UINT64_MAX, UINT64_MAX, UINT64_MAX, 0x8000000000000000ull, 1, 0, 0},
      // Divisors of 2^64 or more. The quotient's estimate is 0, then it's
      // decremented and right, and then it's decremented and corrected by
      // checking the remainder.
      {0, 5, 1, 0, 0, 0, 0, 5},
      {0x59b6e68e7669458dull, 0x6944c6480b0cb7e5ull, 3, 0xc5c66cca137151adull, 0,
       0x17c7e23fc49b4d9cull, 3, 0xc4ec579334aee979ull},
      {0x5017795b929eull, 0x9a9a80fdea7b5bf5ull, 0xa163, 0x8b529b4a97b75092ull, 0, 0x7f0b3f64,
       0x10dc, 0x2ca606aba5c5f4edull},
      // -(2^100 + 5) / -(2^64 + 1), with both signs negative.
      {0xffffffefffffffffull, 0xfffffffffffffffbull, 0xfffffffffffffffeull, UINT64_MAX, 0,
       0xfffffffff, UINT64_MAX, 0xffffffffa},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    ConstInt rem;
    ConstInt q = ci_divmod(ci_join(cases[i].a_hi, cases[i].a_lo),
                           ci_join(cases[i].b_hi, cases[i].b_lo), &rem);
    u64 q_hi, q_lo, r_hi, r_lo;
    ci_split(q, &q_hi, &q_lo);
    ci_split(rem, &r_hi, &r_lo);
    if (q_hi != cases[i].q_hi || q_lo != cases[i].q_lo || r_hi != cases[i].r_hi ||
        r_lo != cases[i].r_lo) {
      printf("ci_divmod(%#" PRIx64 ":%#" PRIx64 ", %#" PRIx64 ":%#" PRIx64 ") = %#" PRIx64
             ":%#" PRIx64 " rem %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64 ":%#" PRIx64
             " rem %#" PRIx64 ":%#" PRIx64 "\n",
             cases[i].a_hi, cases[i].a_lo, cases[i].b_hi, cases[i].b_lo, q_hi, q_lo, r_hi, r_lo,
             cases[i].q_hi, cases[i].q_lo, cases[i].r_hi, cases[i].r_lo);
      ++failures;
    }
  }
}

static void test_ci_to_double_float(void) {
  static const struct {
    u64 hi, lo;
    double d;
    float f;
  } cases[] = {
      {0, 0, 0.0, 0.0f},
      {0, 1, 1.0, 1.0f},
      {UINT64_MAX, UINT64_MAX, -1.0, -1.0f},
      // 2^53 + 1 is a tie, which rounds to even, and 2^53 + 3 rounds up.
      {0, 0x20000000000001ull, 0x1p53, 0x1p53f},
      {0, 0x20000000000003ull, 0x1.0000000000002p53, 0x1p53f},
      // 2^24 + 1 and 2^24 + 3, the same for float.
      {0, 0x1000001, 0x1.000001p24, 0x1p24f},
      {0, 0x1000003, 0x1.000003p24, 0x1.000004p24f},
      // Either side of 2^63, which is where the shifting starts.
      {0, 0x7fffffffffffffffull, 0x1p63, 0x1p63f},
      {0, 0x8000000000000000ull, 0x1p63, 0x1p63f},
      {0, UINT64_MAX, 0x1p64, 0x1p64f},
      // 2^64 + 2^11 is a tie for double, which rounds down to even. Adding 1
      // only changes a bit that's shifted out, which has to round it up.
      // 2^64 + 3 * 2^11 is a tie that rounds up to even.
      {1, 0x800, 0x1p64, 0x1p64f},
      {1, 0x801, 0x1.0000000000001p64, 0x1p64f},
      {1, 0x1800, 0x1.0000000000002p64, 0x1p64f},
      // 2^64 + 2^40, and adding 1, the same for float.
      {1, 0x10000000000ull, 0x1.000001p64, 0x1p64f},
      {1, 0x10000000001ull, 0x1.000001p64, 0x1.000002p64f},
      {0xfffffffffffffffeull, 0xfffffeffffffffffull, -0x1.000001p64, -0x1.000002p64f},
      // The maximum rounds up to 2^127, and the minimum is exactly -2^127.
      {0x7fffffffffffffffull, UINT64_MAX, 0x1p127, 0x1p127f},
      {0x8000000000000000ull, 0, -0x1p127, -0x1p127f},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    ConstInt v = ci_join(cases[i].hi, cases[i].lo);
    double d = ci_to_double(v);
    float f = ci_to_float(v);
    if (d != cases[i].d || f != cases[i].f) {
      printf("%#" PRIx64 ":%#" PRIx64 ": ci_to_double %a, ci_to_float %a, want %a, %a\n",
             cases[i].hi, cases[i].lo, d, (double)f, cases[i].d, (double)cases[i].f);
      ++failures;
    }
  }
}

static void test_ci_from_double(void) {
  static const struct {
    double d;
    u64 hi, lo;
  } cases[] = {
      {0.0, 0, 0},
      {-0.0, 0, 0},
      {1.0, 0, 1},
      {-1.0, UINT64_MAX, UINT64_MAX},
      {123456789.0, 0, 123456789},
      // Fractions truncate toward zero.
      {0.5, 0, 0},
      {-0.5, 0, 0},
      {1.5, 0, 1},
      {-1.5, UINT64_MAX, UINT64_MAX},
      // 2^52 - 0.5, the largest double with a fraction.
      {0x1.fffffffffffffp51, 0, 0xfffffffffffff},
      // Either side of 2^63, which is where the shifting starts.
      {0x1.fffffffffffffp62, 0, 0x7ffffffffffffc00ull},
      {-0x1.fffffffffffffp62, UINT64_MAX, 0x8000000000000400ull},
      {0x1p63, 0, 0x8000000000000000ull},
      {-0x1p63, UINT64_MAX, 0x8000000000000000ull},
      {0x1p64, 1, 0},
      {0x1.0000000000001p64, 1, 0x1000},
      {-0x1.0000000000001p64, 0xfffffffffffffffeull, 0xfffffffffffff000ull},
      // The largest double below 2^127, and the minimum.
      {0x1.fffffffffffffp126, 0x7ffffffffffffc00ull, 0},
      {-0x1p127, 0x8000000000000000ull, 0},
  };
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    u64 hi, lo;
    ci_split(ci_from_double(cases[i].d), &hi, &lo);
    if (hi != cases[i].hi || lo != cases[i].lo) {
      printf("ci_from_double(%a) = %#" PRIx64 ":%#" PRIx64 ", want %#" PRIx64 ":%#" PRIx64 "\n",
             cases[i].d, hi, lo, cases[i].hi, cases[i].lo);
      ++failures;
    }
  }
}

// clang-cl has __int128, but uses the two-u64 ConstInt, so every ConstInt
// function can be checked against the same operation on __int128. The inputs
// are edge values and pseudo-random values from a fixed seed, so a failure
// can be reproduced.
#if !CONST_INT_IS_INT128 && defined(__SIZEOF_INT128__)

typedef __int128 i128;
typedef unsigned __int128 u128;

static u64 diff_rng_state = 0x2545f4914f6cdd1dull;

// splitmix64.
static u64 diff_rng_next(void) {
  u64 z = (diff_rng_state += HASH_GOLDEN);
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

// Values near the boundaries of i64, u64, and the 128-bit range, where carries,
// sign extension, and overflow change.
static u32 diff_edge_values(u128* out) {
  static const u128 bases[] = {
      0,
      2,
      (u128)-2,
      (u128)(i128)INT64_MIN,
      (u128)INT64_MAX,
      (u128)UINT64_MAX,
      (u128)1 << 64,
      (u128)1 << 126,
      (u128)1 << 127,        // the minimum
      ((u128)1 << 127) - 1,  // the maximum
  };
  u32 n = 0;
  for (size_t i = 0; i < COUNTOF(bases); ++i) {
    out[n++] = bases[i] - 1;
    out[n++] = bases[i];
    out[n++] = bases[i] + 1;
  }
  return n;
}

#define DIFF_MAX_EDGE_VALUES 30

// A random width from 0 to 128 bits, then a random sign, so that small and
// large magnitudes of both signs are common.
static u128 diff_random_value(void) {
  u32 width = (u32)(diff_rng_next() % 129);
  u128 v = ((u128)diff_rng_next() << 64) | diff_rng_next();
  v = width == 0 ? 0 : v >> (128 - width);
  return diff_rng_next() & 1 ? -v : v;
}

#define DIFF_RANDOM_COUNT 10000

static ConstInt ci_from_u128(u128 v) {
  return ci_join((u64)(v >> 64), (u64)v);
}

static bool ci_matches(ConstInt v, u128 want) {
  u64 hi, lo;
  ci_split(v, &hi, &lo);
  return hi == (u64)(want >> 64) && lo == (u64)want;
}

// A random failure is likely to repeat thousands of times, so only the first
// few are printed.
static int diff_printed;

static void diff_failed(const char* what, u128 x) {
  ++failures;
  if (++diff_printed <= 10) {
    printf("%s differs from __int128 for %#" PRIx64 ":%#" PRIx64 "\n", what, (u64)(x >> 64),
           (u64)x);
  }
}

static void diff_failed_pair(const char* what, u128 x, u128 y) {
  ++failures;
  if (++diff_printed <= 10) {
    printf("%s differs from __int128 for %#" PRIx64 ":%#" PRIx64 " and %#" PRIx64 ":%#" PRIx64 "\n",
           what, (u64)(x >> 64), (u64)x, (u64)(y >> 64), (u64)y);
  }
}

static void diff_from_64(u64 bits) {
  if (!ci_matches(ci_from_i64((int64_t)bits), (u128)(i128)(int64_t)bits)) {
    diff_failed("ci_from_i64", bits);
  }
  if (!ci_matches(ci_from_u64(bits), bits)) {
    diff_failed("ci_from_u64", bits);
  }
}

static void diff_unary(u128 x) {
  ConstInt v = ci_from_u128(x);
  if (ci_lo(v) != (u64)x) {
    diff_failed("ci_lo", x);
  }
  if (ci_is_neg(v) != ((i128)x < 0)) {
    diff_failed("ci_is_neg", x);
  }
  if (ci_is_zero(v) != (x == 0)) {
    diff_failed("ci_is_zero", x);
  }
  if (!ci_matches(ci_not(v), ~x)) {
    diff_failed("ci_not", x);
  }
  ConstInt r;
  i128 want;
  bool ovf = ci_neg_ovf(v, &r);
  if (ovf != __builtin_sub_overflow((i128)0, (i128)x, &want) || !ci_matches(r, (u128)want)) {
    diff_failed("ci_neg_ovf", x);
  }
}

// Compared by their bits, so that a sign of zero would be checked too.
static void diff_to_double_float(u128 x) {
  ConstInt v = ci_from_u128(x);
  double d = ci_to_double(v);
  double want_d = (double)(i128)x;
  float f = ci_to_float(v);
  float want_f = (float)(i128)x;
  if (memcmp(&d, &want_d, sizeof(d)) != 0) {
    diff_failed("ci_to_double", x);
  }
  if (memcmp(&f, &want_f, sizeof(f)) != 0) {
    diff_failed("ci_to_float", x);
  }
  // Back from the double, which is integral, unless it rounded up to 2^127,
  // which is out of range. This needs compiler-rt's __fixdfti.
  if (d >= 0x1p127) {
    return;
  }
  if (!ci_matches(ci_from_double(d), (u128)(i128)d)) {
    diff_failed("ci_from_double of ci_to_double", x);
  }
  // Scaled down, which gives values with fractions.
  double frac = ldexp(d, -(int)(diff_rng_next() % 64));
  if (!ci_matches(ci_from_double(frac), (u128)(i128)frac)) {
    diff_failed("ci_from_double of a fraction from", x);
  }
}

// Values whose bits below where a double or float rounds are exactly a tie,
// and one either side of it. Random values almost never are.
static void diff_float_ties(u128 x) {
  if (x == 0) {
    return;
  }
  u128 m = (i128)x < 0 ? -x : x;
  u32 top = 127;
  while (!(m >> top)) {
    --top;
  }
  // double has 53 significant bits, and float has 24.
  static const u32 precisions[] = {53, 24};
  for (size_t i = 0; i < COUNTOF(precisions); ++i) {
    if (top < precisions[i]) {
      continue;
    }
    u32 lost = top + 1 - precisions[i];
    u128 tie = (m >> lost << lost) | ((u128)1 << (lost - 1));
    bool neg = (i128)x < 0;
    for (int delta = -1; delta <= 1; ++delta) {
      u128 t = tie + (u128)(i128)delta;
      diff_to_double_float(neg ? -t : t);
    }
  }
}

// Every width and signedness, which is cheap enough to do for every value.
static void diff_fits_bits(u128 x) {
  ConstInt v = ci_from_u128(x);
  i128 sx = (i128)x;
  for (u32 bits = 1; bits <= 64; ++bits) {
    i128 limit = (i128)1 << (bits - 1);
    bool want_signed = sx >= -limit && sx < limit;
    bool want_unsigned = sx >= 0 && sx < (i128)1 << bits;
    if (ci_fits_bits(v, bits, false) != want_signed) {
      diff_failed_pair("ci_fits_bits signed with width", x, bits);
    }
    if (ci_fits_bits(v, bits, true) != want_unsigned) {
      diff_failed_pair("ci_fits_bits unsigned with width", x, bits);
    }
  }
}

// Every shift count, which is cheap enough to do for every value.
static void diff_shifts(u128 x) {
  ConstInt v = ci_from_u128(x);
  for (u32 n = 0; n < 128; ++n) {
    if (!ci_matches(ci_shl(v, n), x << n)) {
      diff_failed_pair("ci_shl by", x, n);
    }
    if (!ci_matches(ci_sar(v, n), (u128)((i128)x >> n))) {
      diff_failed_pair("ci_sar by", x, n);
    }
  }
}

static void diff_binary(u128 x, u128 y) {
  ConstInt a = ci_from_u128(x);
  ConstInt b = ci_from_u128(y);
  i128 sx = (i128)x;
  i128 sy = (i128)y;
  if (ci_cmp(a, b) != (sx > sy) - (sx < sy)) {
    diff_failed_pair("ci_cmp", x, y);
  }
  if (ci_lt(a, b) != (sx < sy)) {
    diff_failed_pair("ci_lt", x, y);
  }
  if (ci_eq(a, b) != (x == y)) {
    diff_failed_pair("ci_eq", x, y);
  }
  // The low word of y, read as signed, is a value with both signs and the
  // range of i64.
  int64_t y64 = (int64_t)y;
  if (ci_cmp_i64(a, y64) != (sx > y64) - (sx < y64)) {
    diff_failed_pair("ci_cmp_i64", x, (u128)(i128)y64);
  }
  if (!ci_matches(ci_and(a, b), x & y)) {
    diff_failed_pair("ci_and", x, y);
  }
  if (!ci_matches(ci_or(a, b), x | y)) {
    diff_failed_pair("ci_or", x, y);
  }
  if (!ci_matches(ci_xor(a, b), x ^ y)) {
    diff_failed_pair("ci_xor", x, y);
  }
  ConstInt r;
  i128 want;
  bool ovf = ci_add_ovf(a, b, &r);
  if (ovf != __builtin_add_overflow(sx, sy, &want) || !ci_matches(r, (u128)want)) {
    diff_failed_pair("ci_add_ovf", x, y);
  }
  ovf = ci_sub_ovf(a, b, &r);
  if (ovf != __builtin_sub_overflow(sx, sy, &want) || !ci_matches(r, (u128)want)) {
    diff_failed_pair("ci_sub_ovf", x, y);
  }
  ovf = ci_mul_ovf(a, b, &r);
  if (ovf != __builtin_mul_overflow(sx, sy, &want) || !ci_matches(r, (u128)want)) {
    diff_failed_pair("ci_mul_ovf", x, y);
  }
  // These need compiler-rt's __divti3, __modti3, __udivti3, and __umodti3.
  bool min_by_neg_one = x == (u128)1 << 127 && sy == -1;
  if (y != 0 && !min_by_neg_one) {
    ConstInt q = ci_divmod(a, b, &r);
    if (!ci_matches(q, (u128)(sx / sy)) || !ci_matches(r, (u128)(sx % sy))) {
      diff_failed_pair("ci_divmod", x, y);
    }
  }
  u64 d = (u64)y;
  if (d != 0) {
    u64 rem;
    ConstInt q = ci_udivmod_u64(a, d, &rem);
    if (!ci_matches(q, x / d) || rem != (u64)(x % d)) {
      diff_failed_pair("ci_udivmod_u64", x, d);
    }
  }
}

static void test_ci_differential(void) {
  u128 edges[DIFF_MAX_EDGE_VALUES];
  u32 num_edges = diff_edge_values(edges);
  ASSERT(num_edges <= DIFF_MAX_EDGE_VALUES);
  // The values on either side of each power of two and its negation are where
  // the range of a width ends.
  for (u32 k = 0; k < 128; ++k) {
    u128 p = (u128)1 << k;
    diff_fits_bits(p - 1);
    diff_fits_bits(p);
    diff_fits_bits(-p);
    diff_fits_bits(-p - 1);
  }
  for (u32 i = 0; i < num_edges; ++i) {
    diff_from_64((u64)edges[i]);
    diff_unary(edges[i]);
    diff_fits_bits(edges[i]);
    diff_shifts(edges[i]);
    diff_to_double_float(edges[i]);
    diff_float_ties(edges[i]);
    for (u32 j = 0; j < num_edges; ++j) {
      diff_binary(edges[i], edges[j]);
    }
  }
  for (u32 i = 0; i < DIFF_RANDOM_COUNT; ++i) {
    diff_from_64(diff_rng_next());
    diff_unary(diff_random_value());
    diff_fits_bits(diff_random_value());
    diff_shifts(diff_random_value());
    u128 f = diff_random_value();
    diff_to_double_float(f);
    diff_float_ties(f);
    // Random pairs are rarely equal or close, so each random value is also
    // compared with itself and with an edge value.
    u128 x = diff_random_value();
    diff_binary(x, diff_random_value());
    diff_binary(x, x);
    diff_binary(x, edges[i % num_edges]);
  }
}

#else

static void test_ci_differential(void) {}

#endif

static void test_il_const_int(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init(&f, &ctx);
  Ref one = il_const_int(&f, IT_I64, 1);
  if (il_const_int(&f, IT_I64, 1) != one || il_const_int(&f, IT_I32, 1) == one) {
    printf("il_const_int: constants aren't interned by value and type\n");
    ++failures;
  }
  if (il_const_int(&f, IT_I32, 0xffffffff) != il_const_int(&f, IT_I32, (u64)-1)) {
    printf("il_const_int: i32 0xffffffff and -1 aren't the same constant\n");
    ++failures;
  }
  // Enough to grow the table a few times.
  Ref refs[1000];
  for (u32 i = 0; i < COUNTOF(refs); ++i) {
    refs[i] = il_const_int(&f, IT_I64, i * 1000);
  }
  for (u32 i = 0; i < COUNTOF(refs); ++i) {
    if (il_const_int(&f, IT_I64, i * 1000) != refs[i]) {
      printf("il_const_int: %u isn't the same constant after growing\n", i * 1000);
      ++failures;
      break;
    }
  }
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_dump(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  Ref sum = il_emit(&f, OP_ADD, IT_I64, il_const_int(&f, IT_I64, 1), il_const_int(&f, IT_I64, 2));
  Ref diff = il_emit(&f, OP_SUB, IT_I64, sum, il_const_int(&f, IT_I64, (u64)-3));
  il_emit(&f, OP_RET, IT_I64, diff, 0);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 ":0\n"
                 "  %1 = ADD i64 1 2\n"
                 "  %2 = SUB i64 %1 -3\n"
                 "  RET i64 %2\n",
                 "test_il_dump");
  il_reset(&f, f.sym, IT_VOID);
  il_block_start(&f, il_block_declare(&f));
  il_emit(&f, OP_RET, IT_VOID, 0, 0);
  expect_il_dump(&f, "", "func @f\n:0\n  RET\n", "test_il_dump after il_reset");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_trap(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_VOID);
  il_emit(&f, OP_TRAP, IT_VOID, 0, 0);
  expect_il_dump(&f, "", "func @f\n:0\n  TRAP\n", "test_il_trap");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_ctx(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  Ref context = il_emit(&f, OP_CTX, IT_I64, 0, 0);
  il_emit(&f, OP_RET, IT_I64, il_emit(&f, OP_LOAD, IT_I64, context, 0), 0);
  expect_il_dump(&f, "", "func i64 @f\n:0\n  %1 = CTX\n  %2 = LOAD i64 %1\n  RET i64 %2\n",
                 "test_il_ctx");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_alloc(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  Ref count = il_emit(&f, OP_PARAM, IT_I64, 0, 0);
  il_alloc(&f, /*zeroed=*/true, count, 24, 8);
  Ref later = il_alloc(&f, /*zeroed=*/false, il_const_int(&f, IT_I64, 0), 1, 16);
  il_alloc_set_count(&f, later, il_const_int(&f, IT_I64, 5));
  il_emit(&f, OP_RET, IT_I64, later, 0);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 ":0\n"
                 "  %1 = PARAM i64 0\n"
                 "  %2 = ALLOC %1 24 8 zero\n"
                 "  %4 = ALLOC 5 1 16\n"
                 "  RET i64 %4\n",
                 "test_il_alloc");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_blocks(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_VOID);
  BlockId end = il_block_declare(&f);
  il_branch(&f, il_const_int(&f, IT_I32, 1), end);
  il_jump(&f, end);
  il_block_start(&f, end);
  il_emit(&f, OP_RET, IT_VOID, 0, 0);
  il_func_end(&f);
  expect_il_dump(&f, "",
                 "func @f\n"
                 ":0\n"
                 "  BR 1 :1\n"
                 ":2  ; preds :0\n"
                 "  JMP :1\n"
                 ":1  ; preds :0 :2\n"
                 "  RET\n",
                 "test_il_blocks");
  il_free(&f);
  ctx_free(&ctx);
}

// The location in src of the first occurrence of text.
static SrcLoc src_loc_of(const char* src, const char* text) {
  return (SrcLoc){(u32)(strstr(src, text) - src)};
}

static void test_il_slots(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  SlotId sx = il_slot_add(&f, IT_I64, lex_intern_safe(&ctx, "x"));
  il_slot_add(&f, IT_I32, (NameId){IL_SLOT_UNNAMED});
  const char* src = "def int main():\n    int x = 5\n    pass\n    return x\n";
  il_source_pos(&f, src_loc_of(src, "int x"));
  il_slot_store(&f, IT_I64, il_const_int(&f, IT_I64, 5), sx);
  il_source_pos(&f, src_loc_of(src, "pass"));
  il_source_pos(&f, src_loc_of(src, "return"));
  Ref addr = il_slot_addr(&f, sx);
  Ref v = il_emit(&f, OP_LOAD, IT_I64, addr, 0);
  il_emit(&f, OP_RET, IT_I64, v, 0);
  expect_il_dump(&f, src,
                 "func i64 @f\n"
                 "  slot $0 i64 x\n"
                 "  slot $1 i32\n"
                 ":0\n"
                 "  ;     int x = 5\n"
                 "  %1 = SLOT $0\n"
                 "  STORE i64 5 %1\n"
                 "  ;     pass\n"
                 "  ;     return x\n"
                 "  %3 = SLOT $0\n"
                 "  %4 = LOAD i64 %3\n"
                 "  RET i64 %4\n",
                 "test_il_slots");
  il_free(&f);
  ctx_free(&ctx);
}

// Checks that ssa_check_debug() accepts the SSA pass's output for a small
// function, and that it reports each rule when that output is broken by hand.
static void test_ssa_check(void) {
#if BUILD_DEBUG
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  SlotId sx = il_slot_add(&f, IT_I64, lex_intern_safe(&ctx, "x"));
  il_slot_store(&f, IT_I64, il_emit(&f, OP_PARAM, IT_I64, 0, 0), sx);
  il_emit(&f, OP_RET, IT_I64, il_emit(&f, OP_LOAD, IT_I64, il_slot_addr(&f, sx), 0), 0);
  il_func_end(&f);
  ssa_run(&ctx, &f);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 "  ; promoted: slot $0 i64 x\n"
                 ":0\n"
                 "  %1 = PARAM i64 0\n"
                 "  RET i64 %1\n",
                 "test_ssa_check");
  expect_ssa_check(&f, NULL, "test_ssa_check");

  Ins param = f.ins.items[1];
  f.ins.items[1] = ins_make(OP_SLOT, IT_I64, sx.u, 0);
  expect_ssa_check(&f, "a promoted slot's SLOT is left", "test_ssa_check SLOT");
  f.ins.items[1] = param;

  f.blocks.items[0].start = 1;
  expect_ssa_check(&f, "a block's start isn't its BLOCK", "test_ssa_check start");
  f.blocks.items[0].start = 0;

  il_free(&f);
  ctx_free(&ctx);
#endif
}

// Checks that ssa_check_debug() accepts the phi made by the SSA pass for a
// join, and that it reports each rule about phis and operands when the phi or
// its use is broken by hand.
static void test_ssa_check_phis(void) {
#if BUILD_DEBUG
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  SlotId sx = il_slot_add(&f, IT_I64, lex_intern_safe(&ctx, "x"));
  BlockId b_else = il_block_declare(&f);
  BlockId b_join = il_block_declare(&f);
  il_branch(&f, il_emit(&f, OP_PARAM, IT_I32, 0, 0), b_else);
  il_slot_store(&f, IT_I64, il_emit(&f, OP_PARAM, IT_I64, 1, 0), sx);
  il_jump(&f, b_join);
  il_block_start(&f, b_else);
  il_slot_store(&f, IT_I64, il_emit(&f, OP_PARAM, IT_I64, 2, 0), sx);
  il_jump(&f, b_join);
  il_block_start(&f, b_join);
  il_emit(&f, OP_RET, IT_I64, il_emit(&f, OP_LOAD, IT_I64, il_slot_addr(&f, sx), 0), 0);
  il_func_end(&f);
  ssa_run(&ctx, &f);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 "  ; promoted: slot $0 i64 x\n"
                 ":0\n"
                 "  %1 = PARAM i32 0\n"
                 "  BR %1 :1\n"
                 ":3  ; preds :0\n"
                 "  %4 = PARAM i64 1\n"
                 "  JMP :2\n"
                 ":1  ; preds :0\n"
                 "  %7 = PARAM i64 2\n"
                 "  JMP :2\n"
                 ":2  ; preds :3 :1\n"
                 "  %10 = PHI i64 :3|%4 :1|%7\n"
                 "  RET i64 %10\n",
                 "test_ssa_check_phis");
  expect_ssa_check(&f, NULL, "test_ssa_check_phis");

  IlBlock* join = &f.blocks.items[b_join.u];
  Ref phi_ref = join->first_phi;
  u32 phi = phi_ref & ~REF_INS;
  Ins phi_ins = f.ins.items[phi];
  Ins ext_ins = f.ins.items[phi + 1];

  join->first_phi = REF_INS | (phi - 3);
  expect_ssa_check(&f, "a phi chain links to something that isn't a PHI",
                   "test_ssa_check_phis not a PHI");
  join->first_phi = phi_ref;

  f.ins.items[phi] = ins_make(OP_PHI, IT_I64, phi_ref, ins_b(phi_ins));
  expect_ssa_check(&f, "a PHI is in a phi chain twice", "test_ssa_check_phis twice");
  f.ins.items[phi] = phi_ins;

  join->first_phi = 0;
  expect_ssa_check(&f, "a PHI isn't in any phi chain", "test_ssa_check_phis unchained");
  join->first_phi = phi_ref;

  f.ins.items[phi + 1] = ins_make(OP_PARAM, IT_I64, 3, 0);
  expect_ssa_check(&f, "a PHI's operand count isn't its block's number of predecessors",
                   "test_ssa_check_phis too few");
  f.ins.items[phi + 1] = ext_ins;

  join->num_preds = 1;
  expect_ssa_check(&f, "a PHI's operand count isn't its block's number of predecessors",
                   "test_ssa_check_phis too many");
  join->num_preds = 2;

  f.ins.items[phi + 1] = ins_make(OP_EXT, IT_VOID, 0, 0);
  expect_ssa_check(&f, "a PHI has a missing operand", "test_ssa_check_phis missing");
  f.ins.items[phi + 1] = ins_make(OP_EXT, IT_VOID, ins_b(phi_ins), 0);
  expect_ssa_check(&f, "a join's PHI has the same operand from every predecessor",
                   "test_ssa_check_phis same");
  f.ins.items[phi + 1] = ext_ins;

  // A join's PHI can have REF_UNDEF from a predecessor with no stored value,
  // but its operands can't be later instructions or bad constants. phi + 2
  // is the RET, and phi - 2 is a JMP, which has no result.
  f.ins.items[phi] = ins_make(OP_PHI, IT_I64, 0, REF_UNDEF);
  expect_ssa_check(&f, NULL, "test_ssa_check_phis undef");
  f.ins.items[phi] = ins_make(OP_PHI, IT_I64, 0, REF_INS | (phi - 2));
  expect_ssa_check(&f, "a PHI's operand isn't defined", "test_ssa_check_phis no result");
  f.ins.items[phi] = ins_make(OP_PHI, IT_I64, 0, f.consts.num + 1);
  expect_ssa_check(&f, "a PHI's operand isn't defined", "test_ssa_check_phis bad const");
  f.ins.items[phi] = phi_ins;

  Ins ret_ins = f.ins.items[phi + 2];
  f.ins.items[phi + 2] = ins_make(OP_RET, IT_I64, REF_UNDEF, 0);
  expect_ssa_check(&f, "REF_UNDEF is used by an instruction other than a PHI",
                   "test_ssa_check_phis undef in RET");
  f.ins.items[phi + 2] = ins_make(OP_RET, IT_I64, REF_INS | (phi + 2), 0);
  expect_ssa_check(&f, "an operand isn't defined before it's used",
                   "test_ssa_check_phis RET uses itself");
  f.ins.items[phi + 2] = ret_ins;

  Ins block_ins = f.ins.items[phi - 1];
  f.ins.items[phi - 1] = ins_make(OP_PARAM, IT_I64, 3, 0);
  expect_ssa_check(&f, "an instruction is after its block's terminator",
                   "test_ssa_check_phis after terminator");
  f.ins.items[phi - 1] = block_ins;
  expect_ssa_check(&f, NULL, "test_ssa_check_phis restored");

  il_free(&f);
  ctx_free(&ctx);
#endif
}

static void test_il_call(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  SymId sym = ctx_sym_add(&ctx, lex_intern_safe(&ctx, "g"), NULL);
  Ref callee = il_const_sym(&f, sym);
  if (il_const_sym(&f, sym) != callee || il_const_int(&f, IT_I64, sym.u) == callee) {
    printf("il_const_sym: symbols aren't interned apart from integers\n");
    ++failures;
  }
  Ref param = il_emit(&f, OP_PARAM, IT_I32, 1, 0);
  Ref one_arg[] = {il_const_int(&f, IT_I64, 5)};
  il_call(&f, IT_VOID, callee, one_arg, 1);
  Ref three_args[] = {il_const_int(&f, IT_I64, 1), param, il_const_int(&f, IT_I64, 3)};
  Ref r = il_call(&f, IT_I64, callee, three_args, 3);
  il_emit(&f, OP_RET, IT_I64, r, 0);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 ":0\n"
                 "  %1 = PARAM i32 1\n"
                 "  CALL @g 5\n"
                 "  %4 = CALL i64 @g 1 %1 3\n"
                 "  RET i64 %4\n",
                 "test_il_call");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_call_env(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  Ref code = il_emit(&f, OP_PARAM, IT_I64, 0, 0);
  Ref env = il_emit(&f, OP_PARAM, IT_I64, 1, 0);
  il_call_env(&f, IT_VOID, code, env, NULL, 0);
  Ref two_args[] = {il_const_int(&f, IT_I64, 5), il_const_int(&f, IT_I64, 6)};
  Ref r = il_call_env(&f, IT_I64, code, env, two_args, 2);
  il_emit(&f, OP_RET, IT_I64, r, 0);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 ":0\n"
                 "  %1 = PARAM i64 0\n"
                 "  %2 = PARAM i64 1\n"
                 "  CALLENV %1 %2\n"
                 "  %5 = CALLENV i64 %1 %2 5 6\n"
                 "  RET i64 %5\n",
                 "test_il_call_env");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_data(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_VOID);
  SymId sym = ctx_sym_add(&ctx, lex_intern_safe(&ctx, "g"), NULL);
  DataId hi = il_data_add(&ctx, (const u8*)"hi", 2, 1, /*writable=*/false, NULL, 0);
  DataId escaped = il_data_add(&ctx, (const u8*)"\"\\\n\t~ ", 6, 1, /*writable=*/false, NULL, 0);
  il_data_add(&ctx, NULL, 0, 1, /*writable=*/false, NULL, 0);
  il_data_add(&ctx, (const u8*)"a\x00\x7f\xff", 4, 1, /*writable=*/false, NULL, 0);
  static const u8 image[] = {1, 0, 0, 0, 0, 0, 0, 0};
  il_data_add(&ctx, image, 8, 8, /*writable=*/true, NULL, 0);
  static const u8 str_image[16] = {[8] = 2};
  IlReloc str_relocs[] = {{.off = 0, .data = hi}};
  il_data_add(&ctx, str_image, 16, 8, /*writable=*/false, str_relocs, COUNTOF(str_relocs));
  static const u8 two_image[24] = {1, 2, 3, 4, 5, 6, 7, 8};
  IlReloc two_relocs[] = {{.off = 16, .data = hi}, {.off = 8, .data = escaped}};
  il_data_add(&ctx, two_image, 24, 8, /*writable=*/false, two_relocs, COUNTOF(two_relocs));
  il_data_add_zero(&ctx, 4000, 8, /*writable=*/true);
  static const u8 func_image[16] = {[8] = 1};
  IlReloc func_relocs[] = {{.off = 0, .is_sym = true, .sym = sym}};
  il_data_add(&ctx, func_image, 16, 8, /*writable=*/false, func_relocs, COUNTOF(func_relocs));
  Ref args[] = {il_const_data(&f, escaped), il_const_int(&f, IT_I64, 6), il_const_data(&f, hi),
                il_const_int(&f, IT_I64, 2)};
  il_call(&f, IT_VOID, il_const_sym(&f, sym), args, 4);
  il_emit(&f, OP_RET, IT_VOID, 0, 0);
  expect_il_dump(&f, "",
                 "data @.dat0 ro align 1 \"hi\"\n"
                 "data @.dat1 ro align 1 \"\\\"\\\\\\n\\t~ \"\n"
                 "data @.dat2 ro align 1 \"\"\n"
                 "data @.dat3 ro align 1 61 00 7f ff\n"
                 "data @.dat4 rw align 8 01 00 00 00 00 00 00 00\n"
                 "data @.dat5 ro align 8 @.dat0 02 00 00 00 00 00 00 00\n"
                 "data @.dat6 ro align 8 01 02 03 04 05 06 07 08 @.dat1 @.dat0\n"
                 "data @.dat7 rw align 8 zero 4000\n"
                 "data @.dat8 ro align 8 @g 01 00 00 00 00 00 00 00\n"
                 "func @f\n"
                 ":0\n"
                 "  CALL @g @.dat1 6 @.dat0 2\n"
                 "  RET\n",
                 "test_il_data");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_agg_add(void) {
  // The checked cases in the design notes, and a few around the limits.
  static const struct {
    const char* what;
    u32 size;
    u32 align;
    AggLeaf leaves[6];
    u32 num_leaves;
    u8 want_abi;
  } cases[] = {
      {"str", 16, 8, {{0, IT_I64}, {8, IT_I64}}, 2, 0},
      {"f32, f32", 8, 4, {{0, IT_F32}, {4, IT_F32}}, 2, AGG_SSE0 | AGG_HFA_F32},
      {"f32, f32, f32",
       12,
       4,
       {{0, IT_F32}, {4, IT_F32}, {8, IT_F32}},
       3,
       AGG_SSE0 | AGG_SSE1 | AGG_HFA_F32},
      {"f64, f64", 16, 8, {{0, IT_F64}, {8, IT_F64}}, 2, AGG_SSE0 | AGG_SSE1 | AGG_HFA_F64},
      {"f64 x 4", 32, 8, {{0, IT_F64}, {8, IT_F64}, {16, IT_F64}, {24, IT_F64}}, 4, AGG_HFA_F64},
      {"[4]f32",
       16,
       4,
       {{0, IT_F32}, {4, IT_F32}, {8, IT_F32}, {12, IT_F32}},
       4,
       AGG_SSE0 | AGG_SSE1 | AGG_HFA_F32},
      {"f32, i32", 8, 4, {{0, IT_F32}, {4, IT_I32}}, 2, 0},
      {"f64, i64", 16, 8, {{0, IT_F64}, {8, IT_I64}}, 2, AGG_SSE0},
      {"f32, f32, f64", 16, 8, {{0, IT_F32}, {4, IT_F32}, {8, IT_F64}}, 3, AGG_SSE0 | AGG_SSE1},
      {"f64, f32", 16, 8, {{0, IT_F64}, {8, IT_F32}}, 2, AGG_SSE0 | AGG_SSE1},
      {"i32, i32, i32", 12, 4, {{0, IT_I32}, {4, IT_I32}, {8, IT_I32}}, 3, 0},
      {"u8, u8, u8", 3, 1, {{0, IT_U8}, {1, IT_U8}, {2, IT_U8}}, 3, 0},
      {"i16, u8", 4, 2, {{0, IT_I16}, {2, IT_U8}}, 2, 0},
      {"i64 x 3", 24, 8, {{0, IT_I64}, {8, IT_I64}, {16, IT_I64}}, 3, 0},
      {"f32 x 5", 20, 4, {{0, IT_F32}, {4, IT_F32}, {8, IT_F32}, {12, IT_F32}, {16, IT_F32}}, 5, 0},
      {"i32, f32, f64", 16, 8, {{0, IT_I32}, {4, IT_F32}, {8, IT_F64}}, 3, AGG_SSE1},
      {"f64 x 4 (too large to read)", 40, 8, {{0, IT_F64}}, 1, 0},
  };
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  for (size_t i = 0; i < COUNTOF(cases); ++i) {
    AggId agg =
        il_agg_add(&ctx, cases[i].size, cases[i].align, cases[i].leaves, cases[i].num_leaves);
    const AggInfo* got = il_agg(&ctx, agg);
    if (agg.u != i || got->size != cases[i].size || 1u << got->align_log2 != cases[i].align ||
        got->abi != cases[i].want_abi) {
      printf("il_agg_add(%s) = #%u {size %u, align %u, abi %#x}, want #%zu {%u, %u, %#x}\n",
             cases[i].what, agg.u, got->size, 1u << got->align_log2, got->abi, i, cases[i].size,
             cases[i].align, cases[i].want_abi);
      ++failures;
    }
  }
  ctx_free(&ctx);
}

static void test_il_agg_slot(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_VOID);
  AggLeaf leaves[] = {{0, IT_I64}, {8, IT_U8}};
  AggId agg = il_agg_add(&ctx, 16, 8, leaves, 2);
  AggLeaf float_leaves[] = {{0, IT_F64}, {8, IT_F64}};
  il_agg_add(&ctx, 16, 8, float_leaves, 2);
  SlotId slot = il_slot_add_agg(&f, agg, lex_intern_safe(&ctx, "s"));
  SlotId temp = il_slot_add_agg(&f, agg, (NameId){IL_SLOT_UNNAMED});
  SymId sym = ctx_sym_add(&ctx, lex_intern_safe(&ctx, "g"), NULL);
  Ref param = il_emit(&f, OP_PARAMAGG, IT_I64, 0, agg.u);
  Ref addr = il_slot_addr(&f, slot);
  il_emit(&f, OP_ZERO, IT_VOID, addr, agg.u);
  Ref temp_addr = il_slot_addr(&f, temp);
  il_copy(&f, temp_addr, param, agg);
  Ref arg = il_emit(&f, OP_ARGAGG, IT_I64, addr, agg.u);
  il_call(&f, IT_VOID, il_const_sym(&f, sym), &arg, 1);
  il_emit(&f, OP_RET, IT_VOID, 0, 0);
  expect_il_dump(&f, "",
                 "agg #0 size 16 align 8\n"
                 "agg #1 size 16 align 8 sse0 sse1 hfa_f64\n"
                 "func @f\n"
                 "  slot $0 escaped #0 s\n"
                 "  slot $1 escaped #0\n"
                 ":0\n"
                 "  %1 = PARAMAGG 0 #0\n"
                 "  %2 = SLOT $0\n"
                 "  ZERO %2 #0\n"
                 "  %4 = SLOT $1\n"
                 "  COPY %4 %1 #0\n"
                 "  %7 = ARGAGG %2 #0\n"
                 "  CALL @g %7\n"
                 "  RET\n",
                 "test_il_agg_slot");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_il_agg_result(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_AGG);
  AggLeaf leaves[] = {{0, IT_I64}, {8, IT_I64}};
  f.ret_agg = il_agg_add(&ctx, 16, 8, leaves, 2);
  SymId sym = ctx_sym_add(&ctx, lex_intern_safe(&ctx, "g"), NULL);
  SlotId temp = il_slot_add_agg(&f, f.ret_agg, (NameId){IL_SLOT_UNNAMED});
  Ref addr = il_slot_addr(&f, temp);
  Ref args[] = {il_emit(&f, OP_RESULTAGG, IT_I64, addr, f.ret_agg.u), il_const_int(&f, IT_I64, 3)};
  il_call(&f, IT_VOID, il_const_sym(&f, sym), args, 2);
  il_emit(&f, OP_RET, IT_AGG, addr, 0);
  expect_il_dump(&f, "",
                 "agg #0 size 16 align 8\n"
                 "func #0 @f\n"
                 "  slot $0 escaped #0\n"
                 ":0\n"
                 "  %1 = SLOT $0\n"
                 "  %2 = RESULTAGG %1 #0\n"
                 "  CALL @g %2 3\n"
                 "  RET %1\n",
                 "test_il_agg_result");
  il_free(&f);
  ctx_free(&ctx);
}

static void test_runtime_arena_new(void) {
  LuvArenaState* arena = luv_arena_new();
  uint8_t* base = (uint8_t*)arena;
  CHECK(arena->base == base);
  CHECK(arena->aligned_next == base + sizeof(LuvArenaState));
  CHECK(arena->exact_next == base + sizeof(LuvArenaState));
  CHECK(arena->end == base + LUV_ARENA_COMMIT);
  CHECK(arena->limit == base + LUV_ARENA_RESERVE);
#if LUV_RT_DEBUG
  // New memory isn't zeroed.
  CHECK(arena->aligned_next[0] == 0xA5);
  CHECK(arena->end[-1] == 0xA5);
#endif
  // All of the first step is usable.
  arena->end[-1] = 1;
  CHECK(arena->end[-1] == 1);

  // A second arena is in another range.
  LuvArenaState* other = luv_arena_new();
  CHECK((uint8_t*)other >= arena->limit || other->limit <= base);

  // A released range is reused, and keeps what it had committed.
  luv_arena_release(arena);
#if LUV_RT_DEBUG
  // The released arena is filled, including its LuvArenaState.
  CHECK(base[offsetof(LuvArenaState, limit)] == 0xDD);
  CHECK(base[LUV_ARENA_COMMIT - 1] == 0xDD);
#endif
  LuvArenaState* reused = luv_arena_new();
  CHECK(reused == arena);
  CHECK(reused->aligned_next == base + sizeof(LuvArenaState));
  CHECK(reused->end == base + LUV_ARENA_COMMIT);
#if LUV_RT_DEBUG
  CHECK(reused->end[-1] == 0xDD);
#else
  CHECK(reused->end[-1] == 1);
#endif

  luv_arena_release(reused);
  luv_arena_release(other);
}

static void test_runtime_context_init(void) {
  LuvContext* context = luv_context_init();
  CHECK(luv_context == context);
  // The three arenas are live, and are different arenas.
  LuvArenaState* arenas[] = {context->arena, context->scratch[0], context->scratch[1]};
  for (int i = 0; i < 3; ++i) {
    CHECK(arenas[i]->base == (uint8_t*)arenas[i]);
  }
  CHECK(arenas[0] != arenas[1] && arenas[0] != arenas[2] && arenas[1] != arenas[2]);
}

static void test_runtime_scratch_arena(void) {
  LuvContext* context = luv_context;
  LuvArenaState* current = context->arena;
  CHECK(luv_scratch_arena() == context->scratch[0]);
  // Inside a scratch arena, the other one is used.
  context->arena = context->scratch[0];
  CHECK(luv_scratch_arena() == context->scratch[1]);
  context->arena = context->scratch[1];
  CHECK(luv_scratch_arena() == context->scratch[0]);
  context->arena = current;
}

static void test_runtime_arena_reset_top(void) {
  LuvArenaState* arena = luv_arena_new();
  uint8_t* aligned_next = arena->aligned_next;
  uint8_t* exact_next = arena->exact_next;
  // Allocations after the top was saved, as emitted code and the runtime make
  // them.
  memset(arena->aligned_next, 1, 24);
  arena->aligned_next += 24;
  arena->exact_next = arena->aligned_next - 3;
  luv_arena_reset_top(arena, aligned_next, exact_next);
  CHECK(arena->aligned_next == aligned_next);
  CHECK(arena->exact_next == exact_next);
#if LUV_RT_DEBUG
  // What was allocated since is filled.
  CHECK(aligned_next[0] == 0xDD && aligned_next[23] == 0xDD);
#endif
  luv_arena_release(arena);
}

static void test_runtime_alloc_resize(void) {
  LuvArenaState* saved = luv_context->arena;
  LuvArenaState* arena = luv_arena_new();
  luv_context->arena = arena;

  // A new block is aligned, and ends at the top.
  uint8_t* p = luv_alloc_resize(NULL, 0, 10, 4, 16, false);
  CHECK(((uintptr_t)p & 15) == 0);
  CHECK(arena->exact_next == p + 40);
  CHECK(arena->aligned_next == p + 40);
  memset(p, 7, 40);

  // At the top, it grows and shrinks in place.
  CHECK(luv_alloc_resize(p, 10, 20, 4, 16, false) == p);
  CHECK(arena->exact_next == p + 80);
  CHECK(p[39] == 7);
  CHECK(luv_alloc_resize(p, 20, 5, 4, 16, true) == p);
  CHECK(arena->exact_next == p + 20);
  CHECK(arena->aligned_next == p + 24);
#if LUV_RT_DEBUG
  CHECK(p[20] == 0xDD && p[79] == 0xDD);
#endif

  // Below the top, shrinking keeps the block, and growing moves it.
  uint8_t* top = luv_alloc_resize(NULL, 0, 3, 1, 1, false);
  CHECK(luv_alloc_resize(p, 5, 4, 4, 16, false) == p);
  CHECK(arena->exact_next == top + 3);
  uint8_t* moved = luv_alloc_resize(p, 5, 6, 4, 16, true);
  CHECK(moved != p && moved > top);
  CHECK(((uintptr_t)moved & 15) == 0);
  CHECK(moved[0] == 7 && moved[19] == 7);
  CHECK(arena->exact_next == moved + 24);
#if LUV_RT_DEBUG
  CHECK(p[0] == 0xDD && p[19] == 0xDD);
#endif

  // Growing past what's committed commits more.
  uint8_t* big = luv_alloc_resize(moved, 6, 3 * LUV_ARENA_COMMIT, 4, 16, false);
  CHECK(big == moved);
  CHECK(arena->end >= big + 12 * LUV_ARENA_COMMIT);
  big[12 * LUV_ARENA_COMMIT - 1] = 1;

  luv_context->arena = saved;
  luv_arena_release(arena);
}

static void expect_runtime_format(int64_t len,
                                  const uint8_t* dst,
                                  const char* want,
                                  const char* what) {
  if (len != (int64_t)strlen(want) || memcmp(dst, want, (size_t)len) != 0) {
    printf("%s: got '%.*s', want '%s'\n", what, (int)len, dst, want);
    ++failures;
  }
}

static void test_runtime_format(void) {
  uint8_t dst[64];
  expect_runtime_format(luv_format_i64(dst, 0), dst, "0", "i64 0");
  expect_runtime_format(luv_format_i64(dst, 42), dst, "42", "i64 42");
  expect_runtime_format(luv_format_i64(dst, -7), dst, "-7", "i64 -7");
  expect_runtime_format(luv_format_i64(dst, INT64_MAX), dst, "9223372036854775807", "i64 max");
  expect_runtime_format(luv_format_i64(dst, INT64_MIN), dst, "-9223372036854775808", "i64 min");
  expect_runtime_format(luv_format_u64(dst, 0), dst, "0", "u64 0");
  expect_runtime_format(luv_format_u64(dst, UINT64_MAX), dst, "18446744073709551615", "u64 max");
  expect_runtime_format(luv_format_bool(dst, true), dst, "true", "bool true");
  expect_runtime_format(luv_format_bool(dst, false), dst, "false", "bool false");
  // The formatting itself is checked by test_float_as_str_precise_slow().
  expect_runtime_format(luv_format_f64(dst, 0.1), dst, "0.1", "f64 0.1");
  expect_runtime_format(luv_format_f64(dst, -1e300), dst, "-1e+300", "f64 -1e300");
  expect_runtime_format(luv_format_f32(dst, 0.1f), dst, "0.1", "f32 0.1");
  expect_runtime_format(luv_format_f32(dst, 16777216.0f), dst, "1.6777216e+07", "f32 2^24");
  expect_runtime_format(luv_format_ptr(dst, NULL), dst, "null", "ptr null");
  expect_runtime_format(luv_format_ptr(dst, (uint8_t*)(uintptr_t)0x1f), dst, "0x1f", "ptr 0x1f");
  expect_runtime_format(luv_format_ptr(dst, (uint8_t*)(uintptr_t)0xdeadbeef00), dst, "0xdeadbeef00",
                        "ptr 0xdeadbeef00");
}

static void expect_runtime_quoted(const char* src, const char* want) {
  uint8_t dst[64];
  int64_t len = luv_format_quoted(dst, (uint8_t*)src, (int64_t)strlen(src));
  expect_runtime_format(len, dst, want, "luv_format_quoted");
}

static void expect_runtime_quoted_codepoint(uint32_t c, const char* want) {
  uint8_t dst[64];
  int64_t len = luv_format_quoted_codepoint(dst, c);
  expect_runtime_format(len, dst, want, "luv_format_quoted_codepoint");
}

// The expected text is what misc/interp.py gives.
static void test_runtime_format_quoted(void) {
  expect_runtime_quoted("", "\"\"");
  expect_runtime_quoted("a\"b", "\"a\\\"b\"");
  expect_runtime_quoted("it's", "\"it's\"");
  expect_runtime_quoted("$5", "\"\\$5\"");
  expect_runtime_quoted("\n\t\r\\", "\"\\n\\t\\r\\\\\"");
  expect_runtime_quoted("\x01\x7f", "\"\\x01\\x7f\"");
  expect_runtime_quoted("\xc3\xa9", "\"\xc3\xa9\"");
  // U+0080 is a C1 control character.
  expect_runtime_quoted("\xc2\x80", "\"\\u{80}\"");
  // Invalid UTF-8: a lone byte, a truncated sequence, an overlong form, and a
  // surrogate.
  expect_runtime_quoted("\xff", "\"\\xff\"");
  expect_runtime_quoted("\xe2\x82", "\"\\xe2\\x82\"");
  expect_runtime_quoted("\xc0\x80", "\"\\xc0\\x80\"");
  expect_runtime_quoted("\xed\xa0\x80", "\"\\xed\\xa0\\x80\"");

  expect_runtime_quoted_codepoint('a', "'a'");
  expect_runtime_quoted_codepoint('\'', "'\\''");
  expect_runtime_quoted_codepoint('"', "'\"'");
  expect_runtime_quoted_codepoint('$', "'$'");
  expect_runtime_quoted_codepoint(0, "'\\x00'");
  expect_runtime_quoted_codepoint(0x85, "'\\u{85}'");
  expect_runtime_quoted_codepoint(0x10FFFF, "'\xf4\x8f\xbf\xbf'");
  // Values that aren't Unicode scalar values are U+FFFD.
  expect_runtime_quoted_codepoint(0x110000, "'\xef\xbf\xbd'");
  expect_runtime_quoted_codepoint(0xD800, "'\xef\xbf\xbd'");
  expect_runtime_quoted_codepoint(0xFFFFFFFF, "'\xef\xbf\xbd'");
}

// The layout of a _DictEntry{int, int}.
typedef struct TestDictEntry {
  uint64_t hash;
  int64_t key;
  int64_t value;
} TestDictEntry;

static TestDictEntry* test_dict_insert(LuvDictTable** t, uint64_t hash, int64_t key) {
  TestDictEntry* e = (TestDictEntry*)luv_dict_insert(t, hash, sizeof(TestDictEntry), 8);
  CHECK(e->hash == hash && e->key == 0 && e->value == 0);
  e->key = key;
  return e;
}

static void test_runtime_dict(void) {
  LuvArenaState* saved = luv_context->arena;
  LuvArenaState* arena = luv_arena_new();
  luv_context->arena = arena;
  int64_t size = sizeof(TestDictEntry);

  // A null table is empty.
  int64_t cursor = 0;
  CHECK(luv_dict_find(NULL, 1, &cursor, size) == NULL);
  CHECK(luv_dict_next(NULL, &cursor, size) == NULL);

  // Enough entries to fill several segments and grow the index several times.
  LuvDictTable* t = NULL;
  TestDictEntry* first = test_dict_insert(&t, 0, 0);
  LuvDictTable* before_growth = t;
  for (int64_t i = 1; i < 300; ++i) {
    test_dict_insert(&t, (uint64_t)i * 0x9E3779B97F4A7C15, i);
  }
  CHECK(t->count == 300);
  // The index is grown to keep it at most 2/3 full.
  CHECK(t->mask + 1 == 512);
  CHECK(t != before_growth);
#if LUV_RT_DEBUG
  // The tables that were replaced are filled.
  CHECK((uint64_t)before_growth->mask == 0xDDDDDDDDDDDDDDDD);
#endif
  // Entries don't move.
  CHECK(first->key == 0);
  for (int64_t i = 0; i < 300; ++i) {
    cursor = 0;
    TestDictEntry* e =
        (TestDictEntry*)luv_dict_find(t, (uint64_t)i * 0x9E3779B97F4A7C15, &cursor, size);
    CHECK(e && e->key == i);
  }
  cursor = 0;
  CHECK(luv_dict_find(t, 12345, &cursor, size) == NULL);
  // Entries are iterated in the order they were added.
  cursor = 0;
  for (int64_t i = 0; i < 300; ++i) {
    TestDictEntry* e = (TestDictEntry*)luv_dict_next(t, &cursor, size);
    CHECK(e && e->key == i);
  }
  CHECK(luv_dict_next(t, &cursor, size) == NULL);

  // Entries with the same hash are all found, one after another.
  LuvDictTable* same = NULL;
  for (int64_t i = 0; i < 3; ++i) {
    test_dict_insert(&same, 42, i);
  }
  cursor = 0;
  for (int64_t i = 0; i < 3; ++i) {
    TestDictEntry* e = (TestDictEntry*)luv_dict_find(same, 42, &cursor, size);
    CHECK(e && e->key == i);
  }
  CHECK(luv_dict_find(same, 42, &cursor, size) == NULL);

  luv_context->arena = saved;
  luv_arena_release(arena);
}

// Checks the uses and calls found by the SSA pass in a function with a join, a
// loop, and two calls, and the size of the calls' outgoing area on Win64.
static void test_ssa_uses(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  IlFunc f;
  il_init_test(&f, &ctx, IT_I64);
  Ref callee = il_const_sym(&f, ctx_sym_add(&ctx, lex_intern_safe(&ctx, "g"), NULL));
  SlotId sx = il_slot_add(&f, IT_I64, lex_intern_safe(&ctx, "x"));
  BlockId b_else = il_block_declare(&f);
  BlockId b_join = il_block_declare(&f);
  BlockId b_head = il_block_declare(&f);
  BlockId b_exit = il_block_declare(&f);
  Ref p0 = il_emit(&f, OP_PARAM, IT_I64, 0, 0);
  Ref p1 = il_emit(&f, OP_PARAM, IT_I64, 1, 0);
  il_branch(&f, p0, b_else);
  il_slot_store(&f, IT_I64, il_emit(&f, OP_ADD, IT_I64, p0, p0), sx);
  il_jump(&f, b_join);
  il_block_start(&f, b_else);
  Ref args[] = {p0, p0, p0, p0, p0};
  il_call_env(&f, IT_I64, callee, p0, args, 5);
  il_call(&f, IT_I64, callee, args, 1);
  il_slot_store(&f, IT_I64, p1, sx);
  il_jump(&f, b_join);
  il_block_start(&f, b_join);
  il_loop_begin(&f, b_head);
  il_branch(&f, il_emit(&f, OP_LOAD, IT_I64, il_slot_addr(&f, sx), 0), b_exit);
  Ref x = il_emit(&f, OP_LOAD, IT_I64, il_slot_addr(&f, sx), 0);
  il_slot_store(&f, IT_I64, il_emit(&f, OP_SUB, IT_I64, x, il_const_int(&f, IT_I64, 1)), sx);
  il_jump(&f, b_head);
  il_loop_end(&f);
  il_block_start(&f, b_exit);
  il_emit(&f, OP_RET, IT_I64, il_emit(&f, OP_LOAD, IT_I64, il_slot_addr(&f, sx), 0), 0);
  il_func_end(&f);
  ssa_run(&ctx, &f);
  expect_il_dump(&f, "",
                 "func i64 @f\n"
                 "  ; promoted: slot $0 i64 x\n"
                 ":0\n"
                 "  %1 = PARAM i64 0\n"
                 "  %2 = PARAM i64 1\n"
                 "  BR %1 :1\n"
                 ":5  ; preds :0\n"
                 "  %5 = ADD i64 %1 %1\n"
                 "  JMP :2\n"
                 ":1  ; preds :0\n"
                 "  %8 = CALLENV i64 @g %1 %1 %1 %1 %1 %1\n"
                 "  %12 = CALL i64 @g %1\n"
                 "  JMP :2\n"
                 ":2  ; preds :5 :1\n"
                 "  %17 = PHI i64 :5|%5 :1|%2\n"
                 ":3  ; preds :2 :6, loop header storing $0\n"
                 "  %19 = PHI i64 :2|%17 :6|%23\n"
                 "  BR %19 :4\n"
                 ":6  ; preds :3\n"
                 "  %23 = SUB i64 %19 1\n"
                 "  JMP :3\n"
                 ":4  ; preds :3\n"
                 "  RET i64 %19\n",
                 "test_ssa_uses");

  DumpText got = {0};
  for (u32 i = 0; i < f.ins.num; ++i) {
    if (ctx.ssa.num_uses.items[i] > 0) {
      char line[64];
      int len = snprintf(line, sizeof(line), "%%%u: %u%s\n", i, ctx.ssa.num_uses.items[i],
                         ctx.ssa.crosses_blocks.items[i] ? ", crosses blocks" : "");
      dump_text_write(&got, line, (size_t)len);
    }
  }
  // %5 and %23 are only used by phis, at the ends of their own blocks.
  const char* want =
      "%1: 10, crosses blocks\n"
      "%2: 1, crosses blocks\n"
      "%5: 1\n"
      "%17: 1, crosses blocks\n"
      "%19: 3, crosses blocks\n"
      "%23: 1\n";
  if (strcmp(got.text, want) != 0) {
    printf("test_ssa_uses gave\n%swant\n%s", got.text, want);
    ++failures;
  }
  CHECK(ctx.ssa.calls.num == 2);
  CHECK(ctx.ssa.calls.items[0] == 8);
  CHECK(ctx.ssa.calls.items[1] == 12);
  // 5 arguments of 8 bytes, where the first 4 are the home space. The
  // environment is in a register.
  CHECK(x64_outgoing_size(&ctx.ssa, &f) == 40);
  il_free(&f);
  ctx_free(&ctx);
}

static const char* const x64_reg_names[2][16] = {
    {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "r8d", "r9d", "r10d", "r11d", "r12d",
     "r13d", "r14d", "r15d"},
    {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13",
     "r14", "r15"},
};

static const char* const x64_reg8_names[16] = {
    "al",  "cl",  "dl",   "bl",   "spl",  "bpl",  "sil",  "dil",
    "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b",
};

static const char* const x64_reg16_names[16] = {
    "ax",  "cx",  "dx",   "bx",   "sp",   "bp",   "si",   "di",
    "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w",
};

// Indexed by X64Cond.
static const char* const x64_cond_names[16] = {
    "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g",
};

// Prints the instruction from start to end in ctx->x64.code as a line of its
// bytes, a tab, and the text that llvm-mc should disassemble the bytes to.
static void print_x64_range(Ctx* ctx, u32 start, u32 end, const char* text) {
  for (u32 i = start; i < end; ++i) {
    printf("0x%02x ", ctx->x64.code[i]);
  }
  printf("\t%s\n", text);
}

// Prints the only instruction that's been written since x64_ensure_init().
static void print_x64_form(Ctx* ctx, const char* text) {
  print_x64_range(ctx, ctx->x64.pos, X64_CODE_SIZE, text);
}

// Prints jumps over dist bytes, forward and back. They're jmp if name is "jmp",
// and otherwise jcc with cond. misc/check_x64.py can't check the length of a
// jump, so that's checked here.
static void print_x64_jumps(Ctx* ctx, const char* name, X64Cond cond, u32 dist) {
  bool is_jmp = strcmp(name, "jmp") == 0;
  u32 long_len = is_jmp ? 5 : 6;
  char text[64];

  // The skipped bytes aren't printed, so they don't need to be written.
  x64_ensure_init(ctx);
  ctx->x64.pos -= dist;
  u32 end = ctx->x64.pos;
  if (is_jmp) {
    x64_jmp(ctx, X64_CODE_SIZE);
  } else {
    x64_jcc(ctx, cond, X64_CODE_SIZE);
  }
  CHECK(end - ctx->x64.pos == (dist <= 127 ? 2 : long_len));
  snprintf(text, sizeof(text), "%s %u", name, dist);
  print_x64_range(ctx, ctx->x64.pos, end, text);

  x64_ensure_init(ctx);
  X64PatchId patch = is_jmp ? x64_jmp_back(ctx) : x64_jcc_back(ctx, cond);
  u32 start = ctx->x64.pos;
  CHECK(X64_CODE_SIZE - start == long_len);
  ctx->x64.pos -= dist;
  x64_patch_back(ctx, patch);
  // The offset is from the end of the jump, so the jump is skipped too.
  snprintf(text, sizeof(text), "%s -%u", name, dist + long_len);
  print_x64_range(ctx, start, X64_CODE_SIZE, text);
}

// Writes mem as llvm-mc prints it, such as "[rcx + 8]", to buf.
static void format_x64_mem(char* buf, size_t buf_size, X64Mem mem) {
  const char* base = mem.is_data ? "rip" : x64_reg_names[X64_SIZE_64][mem.base];
  if (mem.disp == 0) {
    snprintf(buf, buf_size, "[%s]", base);
  } else if (mem.disp > 0) {
    snprintf(buf, buf_size, "[%s + %d]", base, mem.disp);
  } else {
    snprintf(buf, buf_size, "[%s - %" PRId64 "]", base, -(int64_t)mem.disp);
  }
}

// Prints every instruction form that the encoder has, with every register,
// for misc/check_x64.py to check with llvm-mc.
static void print_x64_forms(void) {
  Ctx ctx;
  CHECK(ctx_init(&ctx));
  char text[64];
  static const struct {
    X64Alu op;
    const char* name;
  } alus[] = {{X64_ADD, "add"}, {X64_OR, "or"},   {X64_AND, "and"},
              {X64_SUB, "sub"}, {X64_XOR, "xor"}, {X64_CMP, "cmp"}};
  for (X64Size size = X64_SIZE_32; size <= X64_SIZE_64; ++size) {
    for (X64Reg dst = X64_RAX; dst <= X64_R15; ++dst) {
      for (X64Reg src = X64_RAX; src <= X64_R15; ++src) {
        const char* dst_name = x64_reg_names[size][dst];
        const char* src_name = x64_reg_names[size][src];
        x64_ensure_init(&ctx);
        x64_mov_rr(&ctx, size, dst, src);
        snprintf(text, sizeof(text), "mov %s, %s", dst_name, src_name);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_test_rr(&ctx, size, dst, src);
        snprintf(text, sizeof(text), "test %s, %s", dst_name, src_name);
        print_x64_form(&ctx, text);
        for (u32 i = 0; i < sizeof(alus) / sizeof(alus[0]); ++i) {
          x64_ensure_init(&ctx);
          x64_alu_rr(&ctx, alus[i].op, size, dst, src);
          snprintf(text, sizeof(text), "%s %s, %s", alus[i].name, dst_name, src_name);
          print_x64_form(&ctx, text);
        }
      }
    }
  }
  // llvm-mc prints a 32-bit operation's imm8 as signed, and its imm32 as
  // unsigned. The 64-bit moves with a u32 are expected to be 32-bit moves,
  // and the others with an i32 to be sign-extended, not movabs.
  static const struct {
    X64Size size;
    int64_t imm;
    X64Size want_size;
    const char* want;
  } movs[] = {
      {X64_SIZE_32, 0, X64_SIZE_32, "mov %s, 0"},
      {X64_SIZE_32, -1, X64_SIZE_32, "mov %s, 4294967295"},
      {X64_SIZE_32, INT32_MIN, X64_SIZE_32, "mov %s, 2147483648"},
      {X64_SIZE_64, 0, X64_SIZE_32, "mov %s, 0"},
      {X64_SIZE_64, UINT32_MAX, X64_SIZE_32, "mov %s, 4294967295"},
      {X64_SIZE_64, -1, X64_SIZE_64, "mov %s, -1"},
      {X64_SIZE_64, INT32_MIN, X64_SIZE_64, "mov %s, -2147483648"},
      {X64_SIZE_64, (int64_t)UINT32_MAX + 1, X64_SIZE_64, "movabs %s, 4294967296"},
      {X64_SIZE_64, INT64_MIN, X64_SIZE_64, "movabs %s, -9223372036854775808"},
      {X64_SIZE_64, INT64_MAX, X64_SIZE_64, "movabs %s, 9223372036854775807"},
  };
  static const struct {
    i32 imm;
    const char* want[2];
  } imms[] = {
      {0, {"0", "0"}},
      {-1, {"-1", "-1"}},
      {INT8_MAX, {"127", "127"}},
      {INT8_MIN, {"-128", "-128"}},
      {INT8_MAX + 1, {"128", "128"}},
      {INT8_MIN - 1, {"4294967167", "-129"}},
      {INT32_MAX, {"2147483647", "2147483647"}},
      {INT32_MIN, {"2147483648", "-2147483648"}},
  };
  for (X64Reg dst = X64_RAX; dst <= X64_R15; ++dst) {
    for (u32 i = 0; i < sizeof(movs) / sizeof(movs[0]); ++i) {
      x64_ensure_init(&ctx);
      x64_mov_ri(&ctx, movs[i].size, dst, movs[i].imm);
      snprintf(text, sizeof(text), movs[i].want, x64_reg_names[movs[i].want_size][dst]);
      print_x64_form(&ctx, text);
    }
    for (X64Size size = X64_SIZE_32; size <= X64_SIZE_64; ++size) {
      for (u32 i = 0; i < sizeof(alus) / sizeof(alus[0]); ++i) {
        for (u32 j = 0; j < sizeof(imms) / sizeof(imms[0]); ++j) {
          x64_ensure_init(&ctx);
          x64_alu_ri(&ctx, alus[i].op, size, dst, imms[j].imm);
          snprintf(text, sizeof(text), "%s %s, %s", alus[i].name, x64_reg_names[size][dst],
                   imms[j].want[size]);
          print_x64_form(&ctx, text);
        }
      }
    }
  }
  static const struct {
    X64Shift op;
    const char* name;
  } shifts[] = {{X64_SHL, "shl"}, {X64_SHR, "shr"}, {X64_SAR, "sar"}};
  // llvm-mc prints a shift by 1 without the count.
  static const u32 shift_counts[] = {1, 2, 31, 63};
  for (X64Size size = X64_SIZE_32; size <= X64_SIZE_64; ++size) {
    x64_ensure_init(&ctx);
    x64_cqo(&ctx, size);
    print_x64_form(&ctx, size == X64_SIZE_64 ? "cqo" : "cdq");
    for (X64Reg dst = X64_RAX; dst <= X64_R15; ++dst) {
      const char* dst_name = x64_reg_names[size][dst];
      x64_ensure_init(&ctx);
      x64_neg(&ctx, size, dst);
      snprintf(text, sizeof(text), "neg %s", dst_name);
      print_x64_form(&ctx, text);
      x64_ensure_init(&ctx);
      x64_div(&ctx, size, dst);
      snprintf(text, sizeof(text), "div %s", dst_name);
      print_x64_form(&ctx, text);
      x64_ensure_init(&ctx);
      x64_idiv(&ctx, size, dst);
      snprintf(text, sizeof(text), "idiv %s", dst_name);
      print_x64_form(&ctx, text);
      for (u32 i = 0; i < sizeof(shifts) / sizeof(shifts[0]); ++i) {
        x64_ensure_init(&ctx);
        x64_shift_cl(&ctx, shifts[i].op, size, dst);
        snprintf(text, sizeof(text), "%s %s, cl", shifts[i].name, dst_name);
        print_x64_form(&ctx, text);
        for (u32 j = 0; j < sizeof(shift_counts) / sizeof(shift_counts[0]); ++j) {
          u32 count = shift_counts[j];
          if (size == X64_SIZE_32 && count >= 32) {
            continue;
          }
          x64_ensure_init(&ctx);
          x64_shift_ri(&ctx, shifts[i].op, size, dst, count);
          if (count == 1) {
            snprintf(text, sizeof(text), "%s %s", shifts[i].name, dst_name);
          } else {
            snprintf(text, sizeof(text), "%s %s, %u", shifts[i].name, dst_name, count);
          }
          print_x64_form(&ctx, text);
        }
      }
      for (X64Reg src = X64_RAX; src <= X64_R15; ++src) {
        const char* src_name = x64_reg_names[size][src];
        x64_ensure_init(&ctx);
        x64_imul_rr(&ctx, size, dst, src);
        snprintf(text, sizeof(text), "imul %s, %s", dst_name, src_name);
        print_x64_form(&ctx, text);
        for (u32 i = 0; i < sizeof(imms) / sizeof(imms[0]); ++i) {
          x64_ensure_init(&ctx);
          x64_imul_rri(&ctx, size, dst, src, imms[i].imm);
          snprintf(text, sizeof(text), "imul %s, %s, %s", dst_name, src_name, imms[i].want[size]);
          print_x64_form(&ctx, text);
        }
      }
    }
  }
  for (X64Reg dst = X64_RAX; dst <= X64_R15; ++dst) {
    for (X64Cond cond = X64_COND_O; cond <= X64_COND_G; ++cond) {
      x64_ensure_init(&ctx);
      x64_setcc(&ctx, cond, dst);
      snprintf(text, sizeof(text), "set%s %s", x64_cond_names[cond], x64_reg8_names[dst]);
      print_x64_form(&ctx, text);
    }
    for (X64Reg src = X64_RAX; src <= X64_R15; ++src) {
      x64_ensure_init(&ctx);
      x64_movzx8(&ctx, dst, src);
      snprintf(text, sizeof(text), "movzx %s, %s", x64_reg_names[X64_SIZE_32][dst],
               x64_reg8_names[src]);
      print_x64_form(&ctx, text);
      x64_ensure_init(&ctx);
      x64_movzx16(&ctx, dst, src);
      snprintf(text, sizeof(text), "movzx %s, %s", x64_reg_names[X64_SIZE_32][dst],
               x64_reg16_names[src]);
      print_x64_form(&ctx, text);
      x64_ensure_init(&ctx);
      x64_movsxd(&ctx, dst, src);
      snprintf(text, sizeof(text), "movsxd %s, %s", x64_reg_names[X64_SIZE_64][dst],
               x64_reg_names[X64_SIZE_32][src]);
      print_x64_form(&ctx, text);
      for (X64Size size = X64_SIZE_32; size <= X64_SIZE_64; ++size) {
        const char* dst_name = x64_reg_names[size][dst];
        x64_ensure_init(&ctx);
        x64_movsx8(&ctx, size, dst, src);
        snprintf(text, sizeof(text), "movsx %s, %s", dst_name, x64_reg8_names[src]);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_movsx16(&ctx, size, dst, src);
        snprintf(text, sizeof(text), "movsx %s, %s", dst_name, x64_reg16_names[src]);
        print_x64_form(&ctx, text);
        for (X64Cond cond = X64_COND_O; cond <= X64_COND_G; ++cond) {
          x64_ensure_init(&ctx);
          x64_cmovcc(&ctx, cond, size, dst, src);
          snprintf(text, sizeof(text), "cmov%s %s, %s", x64_cond_names[cond], dst_name,
                   x64_reg_names[size][src]);
          print_x64_form(&ctx, text);
        }
      }
    }
  }
  static const i32 disps[] = {
      0, 1, -1, INT8_MAX, INT8_MIN, INT8_MAX + 1, INT8_MIN - 1, INT32_MAX, INT32_MIN};
  static const char* const ptr_names[2] = {"dword ptr", "qword ptr"};
  char mem_text[48];
  // The last one is data, which uses rip as its base.
  for (u32 base = X64_RAX; base <= X64_R15 + 1; ++base) {
    for (u32 i = 0; i < sizeof(disps) / sizeof(disps[0]); ++i) {
      X64Mem mem = {.base = (X64Reg)base, .disp = disps[i]};
      if (base > X64_R15) {
        mem = (X64Mem){.data = {7}, .is_data = true, .disp = disps[i]};
      }
      format_x64_mem(mem_text, sizeof(mem_text), mem);
      for (X64Reg reg = X64_RAX; reg <= X64_R15; ++reg) {
        x64_ensure_init(&ctx);
        x64_lea(&ctx, reg, mem);
        snprintf(text, sizeof(text), "lea %s, %s", x64_reg_names[X64_SIZE_64][reg], mem_text);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_mov_mr8(&ctx, mem, reg);
        snprintf(text, sizeof(text), "mov byte ptr %s, %s", mem_text, x64_reg8_names[reg]);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_mov_mr16(&ctx, mem, reg);
        snprintf(text, sizeof(text), "mov word ptr %s, %s", mem_text, x64_reg16_names[reg]);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_movzx8_rm(&ctx, reg, mem);
        snprintf(text, sizeof(text), "movzx %s, byte ptr %s", x64_reg_names[X64_SIZE_32][reg],
                 mem_text);
        print_x64_form(&ctx, text);
        x64_ensure_init(&ctx);
        x64_movzx16_rm(&ctx, reg, mem);
        snprintf(text, sizeof(text), "movzx %s, word ptr %s", x64_reg_names[X64_SIZE_32][reg],
                 mem_text);
        print_x64_form(&ctx, text);
        for (X64Size size = X64_SIZE_32; size <= X64_SIZE_64; ++size) {
          const char* reg_name = x64_reg_names[size][reg];
          x64_ensure_init(&ctx);
          x64_mov_rm(&ctx, size, reg, mem);
          snprintf(text, sizeof(text), "mov %s, %s %s", reg_name, ptr_names[size], mem_text);
          print_x64_form(&ctx, text);
          x64_ensure_init(&ctx);
          x64_mov_mr(&ctx, size, mem, reg);
          snprintf(text, sizeof(text), "mov %s %s, %s", ptr_names[size], mem_text, reg_name);
          print_x64_form(&ctx, text);
          x64_ensure_init(&ctx);
          x64_movsx8_rm(&ctx, size, reg, mem);
          snprintf(text, sizeof(text), "movsx %s, byte ptr %s", reg_name, mem_text);
          print_x64_form(&ctx, text);
          x64_ensure_init(&ctx);
          x64_movsx16_rm(&ctx, size, reg, mem);
          snprintf(text, sizeof(text), "movsx %s, word ptr %s", reg_name, mem_text);
          print_x64_form(&ctx, text);
          for (u32 j = 0; j < sizeof(alus) / sizeof(alus[0]); ++j) {
            x64_ensure_init(&ctx);
            x64_alu_rm(&ctx, alus[j].op, size, reg, mem);
            snprintf(text, sizeof(text), "%s %s, %s %s", alus[j].name, reg_name, ptr_names[size],
                     mem_text);
            print_x64_form(&ctx, text);
          }
        }
      }
      // Data has a relocation for the last 4 bytes of every instruction.
      CHECK((ctx.x64.relocs.num > 0) == mem.is_data);
      for (u32 j = 0; j < ctx.x64.relocs.num; ++j) {
        ObjReloc reloc = ctx.x64.relocs.items[j];
        CHECK(reloc.off == X64_CODE_SIZE - 4 && reloc.addend == mem.disp);
        CHECK(!reloc.is_sym && reloc.data.u == mem.data.u);
      }
      vec_clear(&ctx.x64.relocs);
    }
  }
  for (X64Reg reg = X64_RAX; reg <= X64_R15; ++reg) {
    x64_ensure_init(&ctx);
    x64_push(&ctx, reg);
    snprintf(text, sizeof(text), "push %s", x64_reg_names[X64_SIZE_64][reg]);
    print_x64_form(&ctx, text);
    x64_ensure_init(&ctx);
    x64_pop(&ctx, reg);
    snprintf(text, sizeof(text), "pop %s", x64_reg_names[X64_SIZE_64][reg]);
    print_x64_form(&ctx, text);
  }
  x64_ensure_init(&ctx);
  x64_rep_stosb(&ctx);
  print_x64_form(&ctx, "rep stosb byte ptr es:[rdi], al");
  x64_ensure_init(&ctx);
  x64_rep_movsb(&ctx);
  print_x64_form(&ctx, "rep movsb byte ptr es:[rdi], byte ptr [rsi]");
  x64_ensure_init(&ctx);
  x64_ret(&ctx);
  print_x64_form(&ctx, "ret");
  x64_ensure_init(&ctx);
  x64_ud2(&ctx);
  print_x64_form(&ctx, "ud2");
  // The offset is 0 until it's relocated.
  x64_ensure_init(&ctx);
  x64_call(&ctx, (SymId){0});
  CHECK(ctx.x64.relocs.num == 1 && ctx.x64.relocs.items[0].off == ctx.x64.pos + 1);
  CHECK(ctx.x64.relocs.items[0].is_sym);
  print_x64_form(&ctx, "call 0");
  static const u32 dists[] = {0, 1, 127, 128, 1000000};
  for (u32 i = 0; i < sizeof(dists) / sizeof(dists[0]); ++i) {
    print_x64_jumps(&ctx, "jmp", X64_COND_O, dists[i]);
    for (X64Cond cond = X64_COND_O; cond <= X64_COND_G; ++cond) {
      snprintf(text, sizeof(text), "j%s", x64_cond_names[cond]);
      print_x64_jumps(&ctx, text, cond, dists[i]);
    }
  }
  ctx_free(&ctx);
}

int main(int argc, char** argv) {
  if (argc == 2 && strcmp(argv[1], "--x64-forms") == 0) {
    print_x64_forms();
    return 0;
  }
  test_path_dir_len();
  test_path_stem();
  test_path_import_is_invalid();
  test_path_normalize();
  test_float_as_str_precise_slow();
  // Releasing an arena reads the context, so it's set up first.
  test_runtime_context_init();
  test_runtime_arena_new();
  test_runtime_scratch_arena();
  test_runtime_arena_reset_top();
  test_runtime_alloc_resize();
  test_runtime_format();
  test_runtime_format_quoted();
  test_runtime_dict();
  test_ci_from_i64_u64();
  test_ci_lo_is_neg_is_zero();
  test_ci_cmp();
  test_ci_cmp_i64();
  test_ci_bitwise();
  test_ci_add_sub_neg_ovf();
  test_ci_fits_bits();
  test_ci_shifts();
  test_ci_mul_ovf();
  test_ci_udivmod_u64();
  test_ci_divmod();
  test_ci_to_double_float();
  test_ci_from_double();
  test_ci_differential();
  test_il_const_int();
  test_il_dump();
  test_il_blocks();
  test_il_trap();
  test_il_ctx();
  test_il_alloc();
  test_il_slots();
  test_ssa_check();
  test_ssa_check_phis();
  test_il_call();
  test_il_call_env();
  test_il_data();
  test_il_agg_add();
  test_il_agg_slot();
  test_il_agg_result();
  test_ssa_uses();
  return failures ? 1 : 0;
}
