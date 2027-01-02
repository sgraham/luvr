#pragma once

// Platform

#if defined(__clang__)

#define COMPILER_CLANG 1

#if defined(_WIN32)
#define OS_WINDOWS 1
#elif defined(__gnu_linux__) || defined(__linux__)
#define OS_LINUX 1
#elif defined(__APPLE__) && defined(__MACH__)
#define OS_MAC 1
#else
#error port
#endif

#if defined(__amd64__) || defined(__amd64) || defined(__x86_64__) || defined(__x86_64)
#define ARCH_X64 1
#elif defined(__aarch64__)
#define ARCH_ARM64 1
#else
#error port
#endif

#elif defined(_MSC_VER)

#define COMPILER_MSVC 1

#if defined(_WIN32)
#define OS_WINDOWS 1
#else
#error port
#endif

#if defined(_M_AMD64)
#define ARCH_X64 1
#elif defined(_M_ARM64)
#define ARCH_ARM64 1
#else
#error port
#endif

#else

#error Compiler not supported.

#endif

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error little-endian only
#endif

#if !defined(BUILD_DEBUG)
#define BUILD_DEBUG 1
#endif

#if !defined(ARCH_X64)
#define ARCH_X64 0
#endif
#if !defined(ARCH_ARM64)
#define ARCH_ARM64 0
#endif
#if !defined(COMPILER_MSVC)
#define COMPILER_MSVC 0
#endif
#if !defined(COMPILER_CLANG)
#define COMPILER_CLANG 0
#endif
#if !defined(OS_WINDOWS)
#define OS_WINDOWS 0
#endif
#if !defined(OS_LINUX)
#define OS_LINUX 0
#endif
#if !defined(OS_MAC)
#define OS_MAC 0
#endif

#if COMPILER_MSVC
#pragma warning(disable : 4127)  // conditional expression is constant
#pragma warning(disable : 4201)  // nameless union/struct
#endif

// Base

#include <assert.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "float_str.h"
#include "libluvc.h"

#if OS_WINDOWS
#include <intrin.h>
#include <malloc.h>
#define ALLOCA(size) _alloca(size)
#else
#include <alloca.h>
#define ALLOCA(size) alloca(size)
#endif

#if COMPILER_MSVC
#define FORCE_INLINE __forceinline
#elif COMPILER_CLANG || COMPILER_GCC
#define FORCE_INLINE __attribute__((always_inline))
#endif

#if COMPILER_MSVC
#define NOINLINE __declspec(noinline)
#elif COMPILER_CLANG || COMPILER_GCC
#define NOINLINE __attribute__((noinline))
#endif

#if COMPILER_MSVC
#define NORETURN __declspec(noreturn)
#elif COMPILER_CLANG || COMPILER_GCC
#define NORETURN __attribute__((noreturn))
#else
#error port
#endif

#if COMPILER_MSVC
#define FALLTHROUGH
#elif COMPILER_CLANG || COMPILER_GCC
#define FALLTHROUGH __attribute__((fallthrough))
#else
#error port
#endif

#if COMPILER_MSVC
#define TRAP() __debugbreak()
#elif COMPILER_CLANG || COMPILER_GCC
#define TRAP() __builtin_trap()
#else
#error port
#endif

#define COUNTOF(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(x)                                                            \
  do {                                                                      \
    if (!(x)) {                                                             \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); \
      TRAP();                                                               \
    }                                                                       \
  } while (0)

#if BUILD_DEBUG
#define ASSERT(x) CHECK(x)
#else
#define ASSERT(x)
#endif

typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

// align must be a power of 2.
static inline u32 align_up(u32 v, u32 align) {
  return (v + align - 1) & ~(align - 1);
}

// align must be a power of 2.
static inline u64 align_up_u64(u64 v, u64 align) {
  return (v + align - 1) & ~(align - 1);
}

// The value of an integer constant. It needs more than 64 bits so that every
// value of every integer type fits, as well as intermediates like
// (1 << 64) - 1. Values of unsigned types are signed here too, since every
// u64 fits. Typed results are range checked against their type after
// folding, so there's no unsigned version. MSVC doesn't have __int128, and
// clang-cl doesn't link the runtime functions it needs, so on Windows it's
// two u64s in two's complement, with hi read as signed.
#if defined(__SIZEOF_INT128__) && !OS_WINDOWS
#define CONST_INT_IS_INT128 1
typedef __int128 ConstInt;
#else
#define CONST_INT_IS_INT128 0
typedef struct ConstInt {
  u64 lo;
  u64 hi;
} ConstInt;
#endif

#if CONST_INT_IS_INT128

static inline ConstInt ci_from_i64(i64 v) {
  return v;
}

static inline ConstInt ci_from_u64(u64 v) {
  return v;
}

static inline u64 ci_lo(ConstInt v) {
  return (u64)v;
}

static inline bool ci_is_neg(ConstInt v) {
  return v < 0;
}

static inline bool ci_is_zero(ConstInt v) {
  return v == 0;
}

static inline int ci_cmp(ConstInt a, ConstInt b) {
  return (a > b) - (a < b);
}

static inline bool ci_lt(ConstInt a, ConstInt b) {
  return a < b;
}

static inline bool ci_eq(ConstInt a, ConstInt b) {
  return a == b;
}

static inline int ci_cmp_i64(ConstInt a, i64 b) {
  return (a > b) - (a < b);
}

static inline ConstInt ci_and(ConstInt a, ConstInt b) {
  return a & b;
}

static inline ConstInt ci_or(ConstInt a, ConstInt b) {
  return a | b;
}

static inline ConstInt ci_xor(ConstInt a, ConstInt b) {
  return a ^ b;
}

static inline ConstInt ci_not(ConstInt v) {
  return ~v;
}

static inline bool ci_add_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  return __builtin_add_overflow(a, b, r);
}

static inline bool ci_sub_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  return __builtin_sub_overflow(a, b, r);
}

static inline bool ci_neg_ovf(ConstInt v, ConstInt* r) {
  return __builtin_sub_overflow((ConstInt)0, v, r);
}

// Whether v is in the range of an integer type with the given width, from 1
// to 64 bits.
static inline bool ci_fits_bits(ConstInt v, u32 bits, bool is_unsigned) {
  ASSERT(bits >= 1 && bits <= 64);
  if (is_unsigned) {
    // Negative values are at least 2^127 when unsigned, so one compare checks
    // both ends.
    return (unsigned __int128)v < (unsigned __int128)1 << bits;
  }
  ConstInt limit = (ConstInt)1 << (bits - 1);
  return v >= -limit && v < limit;
}

// Shifting a negative signed value left is undefined, so it's shifted as
// unsigned.
static inline ConstInt ci_shl(ConstInt v, u32 n) {
  ASSERT(n < 128);
  return (ConstInt)((unsigned __int128)v << n);
}

static inline ConstInt ci_sar(ConstInt v, u32 n) {
  ASSERT(n < 128);
  return v >> n;
}

static inline bool ci_mul_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  return __builtin_mul_overflow(a, b, r);
}

// C's division, which truncates toward zero, with a remainder that has a's
// sign. b can't be 0, and the minimum divided by -1 overflows, so callers
// handle both first.
static inline ConstInt ci_divmod(ConstInt a, ConstInt b, ConstInt* rem) {
  ASSERT(b != 0 && !(b == -1 && a == (ConstInt)((unsigned __int128)1 << 127)));
  *rem = a % b;
  return a / b;
}

// Divides n, read as unsigned, by d.
static inline ConstInt ci_udivmod_u64(ConstInt n, u64 d, u64* rem) {
  ASSERT(d != 0);
  *rem = (u64)((unsigned __int128)n % d);
  return (ConstInt)((unsigned __int128)n / d);
}

// Rounded to nearest, with ties to even.
static inline double ci_to_double(ConstInt v) {
  return (double)v;
}

static inline float ci_to_float(ConstInt v) {
  return (float)v;
}

// Truncates toward zero, as C's conversion does. d has to be in
// [-2^127, 2^127), so that the result is in range.
static inline ConstInt ci_from_double(double d) {
  ASSERT(d >= -0x1p127 && d < 0x1p127);
  return (ConstInt)d;
}

#else  // !CONST_INT_IS_INT128

static inline ConstInt ci_from_i64(i64 v) {
  return (ConstInt){.lo = (u64)v, .hi = v < 0 ? UINT64_MAX : 0};
}

static inline ConstInt ci_from_u64(u64 v) {
  return (ConstInt){.lo = v, .hi = 0};
}

static inline u64 ci_lo(ConstInt v) {
  return v.lo;
}

static inline bool ci_is_neg(ConstInt v) {
  return (i64)v.hi < 0;
}

static inline bool ci_is_zero(ConstInt v) {
  return (v.lo | v.hi) == 0;
}

// Only the high words carry the sign, so they're compared as signed. When they
// are equal, the low words are compared as unsigned.
static inline int ci_cmp(ConstInt a, ConstInt b) {
  if (a.hi != b.hi) {
    return (i64)a.hi < (i64)b.hi ? -1 : 1;
  }
  return (a.lo > b.lo) - (a.lo < b.lo);
}

static inline bool ci_lt(ConstInt a, ConstInt b) {
  return (i64)a.hi < (i64)b.hi || (a.hi == b.hi && a.lo < b.lo);
}

static inline bool ci_eq(ConstInt a, ConstInt b) {
  return a.lo == b.lo && a.hi == b.hi;
}

static inline int ci_cmp_i64(ConstInt a, i64 b) {
  return ci_cmp(a, ci_from_i64(b));
}

static inline ConstInt ci_and(ConstInt a, ConstInt b) {
  return (ConstInt){.lo = a.lo & b.lo, .hi = a.hi & b.hi};
}

static inline ConstInt ci_or(ConstInt a, ConstInt b) {
  return (ConstInt){.lo = a.lo | b.lo, .hi = a.hi | b.hi};
}

static inline ConstInt ci_xor(ConstInt a, ConstInt b) {
  return (ConstInt){.lo = a.lo ^ b.lo, .hi = a.hi ^ b.hi};
}

static inline ConstInt ci_not(ConstInt v) {
  return (ConstInt){.lo = ~v.lo, .hi = ~v.hi};
}

// The overflowing functions store the result wrapped to 128 bits, as
// __builtin_add_overflow() and __builtin_sub_overflow() do. The carry or
// borrow out of the high word isn't overflow, since the values are signed.
// For example, -1 + 1 carries out, and the result, 0, is correct.
//
// Overflow is found from the signs alone, which are the top bit of each hi.
// In x ^ y, the top bit is set when x and y have different signs, so the
// expressions below build a top bit that's set only when there's overflow,
// and the cast to i64 tests that bit.
static inline bool ci_add_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  unsigned char carry = _addcarry_u64(0, a.lo, b.lo, &r->lo);
  _addcarry_u64(carry, a.hi, b.hi, &r->hi);
  // Adding values with different signs can't overflow, since the result is
  // between them. Adding values with the same sign overflows when the
  // result's sign is different, as for the maximum + 1, which wraps to the
  // minimum. ~(a.hi ^ b.hi) is set when a and b have the same sign, and
  // a.hi ^ r->hi is set when the result's sign differs from a's.
  return (i64)(~(a.hi ^ b.hi) & (a.hi ^ r->hi)) < 0;
}

static inline bool ci_sub_ovf(ConstInt a, ConstInt b, ConstInt* r) {
  unsigned char borrow = _subborrow_u64(0, a.lo, b.lo, &r->lo);
  _subborrow_u64(borrow, a.hi, b.hi, &r->hi);
  // a - b is a + -b, so this is the test for add with b's sign flipped, which
  // drops the ~. Subtracting can only overflow when a and b have different
  // signs, and then it overflows when the result's sign differs from a's, as
  // for the minimum - 1, which wraps to the maximum.
  return (i64)((a.hi ^ b.hi) & (a.hi ^ r->hi)) < 0;
}

// Only the minimum overflows, since it's the only value whose negation is
// out of range.
static inline bool ci_neg_ovf(ConstInt v, ConstInt* r) {
  return ci_sub_ovf(ci_from_u64(0), v, r);
}

// Whether v is in the range of an integer type with the given width, from 1
// to 64 bits. Every such value fits in lo, so hi has to be lo's extension to
// 128 bits. For a signed type, lo also has to be unchanged by sign extending
// it from the type's width.
static inline bool ci_fits_bits(ConstInt v, u32 bits, bool is_unsigned) {
  ASSERT(bits >= 1 && bits <= 64);
  if (is_unsigned) {
    // Shifting a u64 by 64 is undefined.
    return v.hi == 0 && (bits == 64 || v.lo >> bits == 0);
  }
  i64 s = (i64)v.lo;
  u32 unused = 64 - bits;
  return v.hi == (u64)(s >> 63) && (i64)(v.lo << unused) >> unused == s;
}

// In const_int.c.
ConstInt ci_shl(ConstInt v, u32 n);
ConstInt ci_sar(ConstInt v, u32 n);
bool ci_mul_ovf(ConstInt a, ConstInt b, ConstInt* r);
ConstInt ci_divmod(ConstInt a, ConstInt b, ConstInt* rem);
ConstInt ci_udivmod_u64(ConstInt n, u64 d, u64* rem);
double ci_to_double(ConstInt v);
float ci_to_float(ConstInt v);
ConstInt ci_from_double(double d);

#endif  // CONST_INT_IS_INT128

// The bits of v as an f64, or rounded to f32 in the low 32 bits.
static inline u64 float_bits(double v, bool is_f32) {
  if (is_f32) {
    float narrow = (float)v;
    u32 bits;
    memcpy(&bits, &narrow, sizeof(bits));
    return bits;
  }
  u64 bits;
  memcpy(&bits, &v, sizeof(bits));
  return bits;
}

// A growable array of T. The elements are items[0..num).
#define VEC(T) \
  struct {     \
    T* items;  \
    u32 num;   \
    u32 cap;   \
  }

// Makes room for n more elements in vec.
#define vec_reserve(ctx, vec, n)                                                           \
  ((size_t)(vec)->num + (n) > (vec)->cap                                                   \
       ? (void)((vec)->items = vec_grow_((ctx), (vec)->items, &(vec)->cap,                 \
                                         (size_t)(vec)->num + (n), sizeof(*(vec)->items))) \
       : (void)0)

#define vec_ensure_capacity(ctx, vec, n)                                                     \
  ((n) > (vec)->cap ? (void)((vec)->items = vec_grow_((ctx), (vec)->items, &(vec)->cap, (n), \
                                                      sizeof(*(vec)->items)))                \
                    : (void)0)

// Appends an uninitialized element to vec, and returns a pointer to it.
#define vec_push(ctx, vec) (vec_reserve((ctx), (vec), 1), &(vec)->items[(vec)->num++])

#define vec_clear(vec) ((vec)->num = 0)

typedef struct Ctx Ctx;

// calloc() and realloc(), except that running out of memory is an error, so
// they never return NULL. All of the compiler's allocations go through them.
void* ctx_calloc(Ctx* ctx, size_t num, size_t size);
void* ctx_realloc(Ctx* ctx, void* mem, size_t size);

// Grows *cap to at least need, and returns v reallocated to match. Running out
// of memory, or needing more than 2^32 elements, is an error.
void* vec_grow_(Ctx* ctx, void* v, u32* cap, size_t need, size_t elem_size);

// Swap the contents of two vectors.
#define vec_swap(type, a, b)     \
  do {                           \
    type* tmp_items = (a).items; \
    u32 tmp_num = (a).num;       \
    u32 tmp_cap = (a).cap;       \
    (a).items = (b).items;       \
    (a).num = (b).num;           \
    (a).cap = (b).cap;           \
    (b).items = tmp_items;       \
    (b).num = tmp_num;           \
    (b).cap = tmp_cap;           \
  } while (0)

typedef struct HashSlot {
  u32 tag;  // 0 is empty
  u32 val;
} HashSlot;

// A hash table using open addressing and linear probing. A slot's position
// is its tag & mask, so growing only needs the slots. The tag can be the
// whole key, or part of a hash with the key stored elsewhere, in which case
// a slot with a matching tag still has to be compared with the key.
typedef struct HashTable {
  HashSlot* slots;
  u32 num;
  // One less than a power of 2. The table is kept at most half full, so a
  // probe always reaches an empty slot.
  u32 mask;
} HashTable;

// cap must be a power of 2. Returns false if allocation fails.
void hashtable_init(Ctx* ctx, HashTable* t, u32 cap);
void hashtable_free(HashTable* t);

// Empties t, keeping its allocation.
void hashtable_clear(HashTable* t);

// A tag from a 64-bit hash. 0 is empty, so it's mapped to 1.
static inline u32 hashtable_tag(u64 h) {
  u32 tag = (u32)(h >> 32);
  return tag ? tag : 1;
}

// 2^64 divided by the golden ratio. It's odd and its bits are irregular, so
// multiplying by it spreads the bits of a key into the high 32 bits, which
// are the ones hashtable_tag() keeps.
#define HASH_GOLDEN 0x9e3779b97f4a7c15ull

// A tag for a key that's a small integer or a few packed fields, rather than
// a hash.
static inline u32 hashtable_tag_of_key(u64 key) {
  return hashtable_tag(key * HASH_GOLDEN);
}

static inline HashSlot* hashtable_probe_(const HashTable* t, u32 tag, u32 pos) {
  for (;;) {
    HashSlot* s = &t->slots[pos];
    if (s->tag == tag || s->tag == 0) {
      return s;
    }
    pos = (pos + 1) & t->mask;
  }
}

// Returns the first slot with tag, or the empty slot where it would be
// inserted.
static inline HashSlot* hashtable_first(const HashTable* t, u32 tag) {
  return hashtable_probe_(t, tag, tag & t->mask);
}

// Returns the next slot after s with tag, or the empty slot where it would be
// inserted.
static inline HashSlot* hashtable_next(const HashTable* t, const HashSlot* s, u32 tag) {
  return hashtable_probe_(t, tag, (u32)(s - t->slots + 1) & t->mask);
}

// Leaves s at the first slot with tag for which matches is true, or at the
// empty slot where the entry would be inserted. matches is an expression that
// compares the entry that s->val refers to with the key being looked for.
#define hashtable_find(t, tag, s, matches)                             \
  for ((s) = hashtable_first((t), (tag)); (s)->tag != 0 && !(matches); \
       (s) = hashtable_next((t), (s), (tag))) {                        \
  }

// Fills the empty slot s, which was returned by hashtable_first() or
// hashtable_next() for tag. s can't be used afterwards, because the table
// might have grown.
void hashtable_insert(Ctx* ctx, HashTable* t, HashSlot* s, u32 tag, u32 val);

// Index of an interned Name in Ctx.names. It's a struct so that it can't be
// mixed up with offsets or other indices.
typedef struct NameId {
  u32 u;
} NameId;

// A byte offset in a source buffer.
typedef struct SrcLoc {
  u32 u;
} SrcLoc;

// A hash table from NameId to u32. The tag is NameId.u + 1, so a slot with a
// matching tag is the name. A NameId is an index into Ctx.names, allocated in
// the order that names are first interned, so ids are compact, and names that
// are declared together are usually close together. Using the id itself as the
// tag keeps them in nearby slots, and on a table with many entries that's much
// faster than spreading them out with a hash. An array indexed directly by the
// id would avoid probing, but it would have to cover every name in the Ctx,
// and grow as more names are interned.
typedef struct NameMap {
  HashTable table;
} NameMap;

// cap must be a power of 2. Returns false if allocation fails.
static inline void namemap_init(Ctx* ctx, NameMap* m, u32 cap) {
  hashtable_init(ctx, &m->table, cap);
}

static inline void namemap_free(NameMap* m) {
  hashtable_free(&m->table);
}

// Sets name's value, adding it if it's new.
void namemap_set(Ctx* ctx, NameMap* m, NameId name, u32 val);

// Returns the value for name, or NULL if it isn't in m.
static inline u32* namemap_find(const NameMap* m, NameId name) {
  HashSlot* s = hashtable_first(&m->table, name.u + 1);
  return s->tag != 0 ? &s->val : NULL;
}

// Token kinds:
// - X(name, display) for non-keywords
// - KW(name, spelling) for keywords
// - TY(name, spelling) for builtin type keywords
//
// Note: builtin types are [TK_FIRST_TYPE..TK_LAST_TYPE] (so have to be
// contiguous) for comparisons in the parser. Keywords and builtin types are
// last, starting at TK_FIRST_KEYWORD.
#define LEX_TOKENS(X, KW, TY)       \
  X(EOS, "<eof>")                   \
  X(NEWLINE, "<newline>")           \
  X(INDENT, "<indent>")             \
  X(DEDENT, "<dedent>")             \
  X(NAME, "<name>")                 \
  X(TYPENAME, "<typename>")         \
  X(TYPEPARAM, "<typeparam>")       \
  X(PROTOCOL, "<protocol>")         \
  X(INTLIT, "<int>")                \
  X(FLOATLIT, "<float>")            \
  X(CODEPOINTLIT, "<codepoint>")    \
  X(STRING, "<string>")             \
  X(STRING_BEGIN, "<string-begin>") \
  X(STRING_MID, "<string-mid>")     \
  X(STRING_END, "<string-end>")     \
  X(LPAREN, "(")                    \
  X(RPAREN, ")")                    \
  X(LSQUARE, "[")                   \
  X(RSQUARE, "]")                   \
  X(AT_LSQUARE, "@[")               \
  X(BANG_LSQUARE, "![")             \
  X(LBRACE, "{")                    \
  X(RBRACE, "}")                    \
  X(COMMA, ",")                     \
  X(COLON, ":")                     \
  X(DOT, ".")                       \
  X(PLUS, "+")                      \
  X(MINUS, "-")                     \
  X(STAR, "*")                      \
  X(SLASH, "/")                     \
  X(PERCENT, "%")                   \
  X(AMP, "&")                       \
  X(PIPE, "|")                      \
  X(CARET, "^")                     \
  X(TILDE, "~")                     \
  X(LT, "<")                        \
  X(GT, ">")                        \
  X(LE, "<=")                       \
  X(GE, ">=")                       \
  X(EQEQ, "==")                     \
  X(NE, "!=")                       \
  X(SHL, "<<")                      \
  X(SHR, ">>")                      \
  X(EQ, "=")                        \
  X(PLUSEQ, "+=")                   \
  X(MINUSEQ, "-=")                  \
  X(STAREQ, "*=")                   \
  X(SLASHEQ, "/=")                  \
  X(PERCENTEQ, "%=")                \
  X(AMPEQ, "&=")                    \
  X(PIPEEQ, "|=")                   \
  X(CARETEQ, "^=")                  \
  X(SHLEQ, "<<=")                   \
  X(SHREQ, ">>=")                   \
  KW(ALIGNOF, "alignof")            \
  KW(AND, "and")                    \
  KW(AS, "as")                      \
  KW(BREAK, "break")                \
  KW(CAST, "cast")                  \
  KW(CHECK, "check")                \
  KW(CONTINUE, "continue")          \
  KW(DEF, "def")                    \
  KW(ELIF, "elif")                  \
  KW(ELSE, "else")                  \
  KW(FALSE, "false")                \
  KW(FOR, "for")                    \
  KW(FOREIGN, "foreign")            \
  KW(GLOBAL, "global")              \
  KW(IF, "if")                      \
  KW(IMPORT, "import")              \
  KW(IN, "in")                      \
  KW(NOT, "not")                    \
  KW(NULL, "null")                  \
  KW(OFFSETOF, "offsetof")          \
  KW(ON, "on")                      \
  KW(OR, "or")                      \
  KW(OWN, "own")                    \
  KW(PASS, "pass")                  \
  KW(PRINT, "print")                \
  KW(RETURN, "return")              \
  KW(SIZEOF, "sizeof")              \
  KW(STRUCT, "struct")              \
  KW(TRUE, "true")                  \
  KW(USES, "uses")                  \
  KW(WITH, "with")                  \
  TY(BOOL, "bool")                  \
  TY(CODEPOINT, "codepoint")        \
  TY(F32, "f32")                    \
  TY(F64, "f64")                    \
  TY(I8, "i8")                      \
  TY(I16, "i16")                    \
  TY(I32, "i32")                    \
  TY(I64, "i64")                    \
  TY(INT, "int")                    \
  TY(STR, "str")                    \
  TY(U8, "u8")                      \
  TY(U16, "u16")                    \
  TY(U32, "u32")                    \
  TY(U64, "u64")

// clang-format off
typedef enum TokenKind {
#define LEX_ENUM_(name, str) TK_##name,
  LEX_TOKENS(LEX_ENUM_, LEX_ENUM_, LEX_ENUM_)
#undef LEX_ENUM_
  TK_NUM_KINDS,
  TK_FIRST_KEYWORD = TK_ALIGNOF,
  TK_FIRST_TYPE = TK_BOOL,
  TK_LAST_TYPE = TK_U64,
} TokenKind;
// clang-format on

// Protocol methods are the methods the compiler calls, as 'for' calls $next.
// The set is closed, so the lexer only makes a TK_PROTOCOL from one of these
// spellings. Ctx has each as name_D<name>. misc/vim/syntax/luv.vim has the
// same list, and misc/makedoc.py has the operators.
// - W(name, spelling) for words
// - OP(name, spelling) for operators
//
// Note: the lexer uses the first operator that matches, so an operator has to
// come before any operator that's a prefix of it ("$<=" before "$<").
#define PROTOCOLS(W, OP)   \
  W(iter, "$iter")         \
  W(iter_ptr, "$iterptr")  \
  W(next, "$next")         \
  W(enter, "$enter")       \
  W(exit, "$exit")         \
  W(len, "$len")           \
  W(str, "$str")           \
  W(copy, "$copy")         \
  W(contains, "$contains") \
  W(hash, "$hash")         \
  OP(eq, "$==")            \
  OP(lt, "$<")             \
  OP(index, "$[]")         \
  OP(add, "$+")

// Paths

// Returns the length of the directory part of path[0..len), including its
// final '/', or 0 if there isn't one.
u32 path_dir_len(const u8* path, u32 len);

// Returns the file name in path, and its length without .luv in *len.
const char* path_stem(const char* path, u32* len);

// Returns an error message if path[0..len) isn't allowed as an import path, or
// NULL if it is.
const char* path_import_is_invalid(const u8* path, u32 len);

// Removes each ".." in path[0..len) along with the component before it, in
// place, and returns the new length. A ".." with nothing before it to remove is
// kept, so a path above the root is still a consistent name. path can't have
// empty or '.' components.
u32 path_normalize(u8* path, u32 len);

// Lexer
//
// The lexer is pull-style. The parser calls lex_next() to get a token into
// ls->pos.t. There is no token buffer and no "peek". The grammar was finessed (and
// occasionally slightly hacked) so that the parser never needs to see more
// than a single token.

// Maximum nesting of ${ } string interpolation.
#define LEX_MAX_INTERP 16

// Require input buffers to be padded with >= LEX_PADDING 0 bytes so that the
// lexer can read without bounds checking.
#define LEX_PADDING 16

// Literal suffixes (e.g. 123i32, 1.5f64). Stored in the bottom nibble of
// Token.flags (TF_SUFFIX_MASK).
typedef enum NumSuffix {
  SUF_NONE,
  SUF_I8,
  SUF_I16,
  SUF_I32,
  SUF_I64,
  SUF_U8,
  SUF_U16,
  SUF_U32,
  SUF_U64,
  SUF_F32,
  SUF_F64,
} NumSuffix;

enum {
  TF_SUFFIX_MASK = 0x0f,

  // Set on STRING* tokens that contained escapes. The de-escaped data is in
  // Ctx.strs at Token.v.str. Otherwise, the content is a view of the source
  // buffer at Token.v.slice.
  TF_ESCAPED = 0x10,
};

typedef struct Token {
  u8 kind;   // TokenKind
  u8 flags;  // TF_*
  u16 pad_;

  // Normally, this is the token's start. This is the only position
  // information saved, errors have to rederive line/col when necessary. For
  // STRING*, loc is the delimiter (either a '"', or the last character of the
  // previous interpolation).
  SrcLoc loc;

  union {
    u64 i;        // kind=INTLIT (always unsigned, sign comes from unary minus), CODEPOINTLIT
    double f;     // kind=FLOATLIT
    NameId name;  // kind=NAME/TYPENAME/TYPEPARAM/keywords
    u32 str;      // kind=STRING* and flags TF_ESCAPED: index into Ctx.strs
    struct {      // kind=STRING* and flags !TF_ESCAPED: content in the source buffer
      SrcLoc start;
      u32 len;
    } slice;
  } v;
} Token;

// Token is written in place into LexState.t. There is only ever a single token,
// so the size only currently matters to keep it in L1 as much as possible.
static_assert(sizeof(Token) == 16, "unexpected Token size");

// Interned identifier or keyword.
typedef struct Name {
  const u8* str;  // points into a source buffer (or static, for keywords)
  u32 len;
  u8 kind;        // TK_NAME, TK_TYPENAME, TK_TYPEPARAM, TK_PROTOCOL, or a keyword kind
  bool is_const;  // kind=TK_NAME: an ALL_CAPS constant
  void* binding;  // parser: current symbol for this name, or NULL
} Name;

// Decoded copy of a string literal that contained escapes.
typedef struct StrRef {
  u32 off;  // into Ctx.strbytes
  u32 len;
} StrRef;

// A source file. buf is followed by LEX_PADDING zero bytes, and must outlive
// the Ctx, because interned names point into it.
typedef struct FileBuf {
  const char* filename;  // for errors
  const u8* buf;
  const u8* end;  // buf + len
} FileBuf;

// The value for a name in Module.globals. The parser packs the kind of global
// into it, and for constants, where the value is.
typedef u32 GlobalInfo;

// Indices in Ctx.modules. The prelude is parsed before the root module, and
// the root module's imports follow it.
enum {
  MODULE_PRELUDE,
  MODULE_ROOT,
};

// A source file, and what's kept from parsing it for the rest of the
// compilation. Modules are owned by the Ctx.
typedef struct Module {
  // The path relative to the root module's directory, without .luv.
  NameId name;
  u32 index;    // in Ctx.modules
  FileBuf src;  // filename is freed with the Ctx, but buf isn't
  // Until it's been parsed. Importing a module that's still loading is an
  // import cycle.
  bool loading;
  NameMap globals;  // NameId -> GlobalInfo
  // The name that each import is bound to -> index in Ctx.modules.
  NameMap imports;
} Module;

// Values of LexPos.pending that aren't a count of DEDENTs. There are never any
// DEDENTs pending inside a string.
enum {
  // The current token ends at a '$' that's followed by a name.
  LEX_PENDING_INTERP_NAME = 0x7fffffff,
  // The current token is the name after a '$'.
  LEX_PENDING_INTERP_STRING = 0x7ffffffe,
};

// The part of LexState that changes as the lexer advances, other than the
// interpolation stack. A checkpoint is a copy of it.
typedef struct LexPos {
  const u8* p;  // cursor
  Token t;
  u32 indent;         // current block level, in units of 4 spaces
  u32 pending;        // number of DEDENTs still to be returned, or LEX_PENDING_*
  u32 bracket_depth;  // > 0: newlines are whitespace
  u8 interp_sp;       // number of open ${ in interp_stack
} LexPos;

typedef struct LexState {
  Ctx* ctx;
  FileBuf src;
  // bracket_depth at each open ${. Only the depth is in LexPos. Entries below
  // a mark's top are still open when it's restored, and lex_rewind() restores
  // the top one.
  u32 interp_stack[LEX_MAX_INTERP];
  LexPos pos;
} LexState;

// It's an error for the first line with content to be indented. The first
// token isn't read until lex_next() is called.
void lex_init(LexState* ls, Ctx* ctx, const FileBuf* src);

void lex_next(LexState* ls);

// The tables in Ctx that the lexer adds to aren't restored by lex_rewind().
// Re-lexing a name gives the same NameId, but re-lexing an escaped string adds
// a duplicate to Ctx.strs.
void lex_mark(const LexState* ls, LexPos* mark);
void lex_rewind(LexState* ls, const LexPos* mark);

// Whether a and b are at the same place with the same current token. Escaped
// strings are compared by content, because re-lexing one gives it a new index.
bool lex_same_pos_for_testing(const LexState* ls, const LexPos* a, const LexPos* b);

const char* tok_kind_name(TokenKind kind);

// Allocates the intern table and interns the keywords. Returns false if
// allocation fails.
void lex_intern_init(Ctx* ctx);

// Interns s, which must be followed by at least 7 readable bytes (as source
// text is, because of LEX_PADDING). The Name points to s, so s has to live as
// long as ctx.
NameId lex_intern_padded(Ctx* ctx, const u8* s, u32 len);

// Like lex_intern_padded(), but s doesn't have to outlive the call. It's only
// copied if it isn't already interned.
NameId lex_intern_copy(Ctx* ctx, const u8* s, u32 len);

// Interns a NUL-terminated s of at most 64 bytes that isn't padded, such as
// a string literal. s has to live as long as ctx.
NameId lex_intern_safe(Ctx* ctx, const char* s);

// Content of a STRING* token (not NUL-terminated).
const u8* lex_str(const LexState* ls, const Token* t, u32* len);

// IL
//
// The IL for one function at a time. Instructions are appended to a flat
// array, and operands refer to other instructions and to constants by index.

// op:8 | ty:8 | a:24 | b:24
typedef u64 Ins;

// A reference to an instruction or a constant, in the low 24 bits. If
// REF_INS is set, the other 23 bits are an index in IlFunc.ins. Otherwise
// they're an index in IlFunc.consts + 1, so that 0 means no operand. For
// example:
//   0x000000  no operand
//   0x000001  the first constant, IlFunc.consts.items[0]
//   0x000002  the second constant, IlFunc.consts.items[1]
//   0x800000  the first instruction, IlFunc.ins.items[0], dumped as %0
//   0x7fffff  REF_UNDEF
//   0x800000  the first instruction, IlFunc.ins.items[0], dumped as %0
//   0x800005  IlFunc.ins.items[5], dumped as %5
typedef u32 Ref;
#define REF_INS (1u << 23)

// A value that is never read, dumped as undef. It's only a phi operand, for a
// slot that has no value on the path from that predecessor, such as a local
// that's first stored inside a loop, at the loop's header. Definite
// assignment means no LOAD can see it. It's the largest constant Ref, so the
// limit on the number of constants is one lower than it would otherwise be.
#define REF_UNDEF (REF_INS - 1)

static inline bool il_ref_is_const(Ref r) {
  return r != 0 && r != REF_UNDEF && !(r & REF_INS);
}

// What an instruction's a or b field holds. A Ref of 0 is no operand, so a
// REF operand can be left out, as in RET with no value. Every operand that
// isn't a REF is below REF_INS, so an operand with that bit set is always an
// instruction.
typedef enum IlOperand {
  OPND_NONE,
  OPND_REF,
  OPND_BLOCK,  // an index in IlFunc.blocks
  OPND_SLOT,   // an index in IlFunc.slots
  OPND_AGG,    // an index in Ctx.aggs
  // A number, such as a PARAM's index, or a CALL's number of arguments in the
  // EXTs that follow it.
  OPND_NUM,
} IlOperand;

// X(name, a, b, has_result), where a and b are IlOperands without OPND_.
// EXTs hold the operands that don't fit in the instruction before them: a
// CALL's arguments, a CALLENV's environment and arguments, or a COPY's AggId
// in a.
//
// CALLENV is a CALL that also passes an environment, which is its first
// operand in the EXTs, before the arguments. It's passed in a scratch
// register that isn't one of the C convention's arguments, so a function that
// doesn't read it can be called with either.
//
// Aggregates are always addresses, and passing or returning one by value is
// marked so that the ABI step can lower it for each target:
// - An argument is an ARGAGG of its address. The callee gets the address of
//   its own copy from PARAMAGG, so it can't see later changes to the
//   original.
// - A call that returns an aggregate has a RESULTAGG of the memory to write
//   the result to as its first argument. It isn't one of the callee's
//   parameters. Depending on the target and the aggregate, it becomes a
//   hidden pointer argument, or stores of the result registers after the
//   call.
// - A function that returns an aggregate has IlFunc.ret IT_AGG, and its RET
//   has the address of the value to return. That becomes a copy through the
//   hidden pointer, or loads into the result registers.
//
// A shift only uses the low bits of its count, which can be an integer of
// either width.
//
// DIV and REM truncate toward zero. Dividing by zero, or the
// minimum signed value by -1, isn't defined.
//
// On floats, ADD, SUB, MUL, DIV and NEG are the IEEE 754 operations, rounded to
// the instruction's type.
//
// A float compare with a NaN operand is false, except for NE, which is true.
// So a float compare can't be inverted, as `not (a < b)` isn't `a >= b`.
//
// SEXT8, ZEXT8, SEXT16 and ZEXT16 extend the low bits of an i32 to all of it,
// so that narrow arithmetic wraps at its own width.
//
// FEXT extends an f32 to f64.
//
// FTRUNC rounds an f64 to f32, giving an infinity if it's out of range.
//
// ITOF and UTOF round an i64 to the instruction's float type, reading it as
// signed or unsigned. FTOI and FTOU truncate an f64 toward zero to a signed or
// unsigned integer of b bits, extended to the instruction's type as narrow
// values are. Out of range values saturate to the nearest end of the range,
// and NaN gives 0.
//
// TRUNC is the low 32 bits of an i64.
//
// ALLOC is the address of space for a count of values from the current arena.
// The count is a, b is 1 if the space is zeroed, and an EXT holds the size
// and the alignment of each value as constants. The backend expands it into a
// bump of the arena and a call to the runtime when the arena needs more
// committed, or when the count is negative or the size overflows.
//
// CTX is the address of the running thread's context, which is in a register
// that's reserved in all luv code. Its layout is only known to the compiler
// and the runtime. It's where the current arena is found.
//
// PHI is a phi node. Its first ref is a chain to the next phi for the block.
// Its second ref is the first of the actual refs that are merged by the phi
// node. It is followed by floor(N/2) EXTs that contain the rest of the refs
// being merged at this node, where N is the number of predecessors for the
// block. This means that there is at least 1 EXT following every PHI because a
// phi node is only created when there's at least 2 predecessors with different
// values. The first ref chain links to the next phi in the block, which can
// appear anywhere in the instruction stream (including outside of the extent of
// the instruction range of the block it belongs to). This complexity is to
// simplify and unify storage management so as to be able to treat phis as
// regular ops in the stream. They're dumped by following the chain (the block
// points to the first one), and otherwise skipped.

#define IL_OPS(X)              \
  X(NOP, NONE, NONE, false)    \
  X(ADD, REF, REF, true)       \
  X(SUB, REF, REF, true)       \
  X(MUL, REF, REF, true)       \
  X(DIV, REF, REF, true)       \
  X(UDIV, REF, REF, true)      \
  X(REM, REF, REF, true)       \
  X(UREM, REF, REF, true)      \
  X(AND, REF, REF, true)       \
  X(OR, REF, REF, true)        \
  X(XOR, REF, REF, true)       \
  X(SHL, REF, REF, true)       \
  X(SHR, REF, REF, true)       \
  X(SAR, REF, REF, true)       \
  X(MAX, REF, REF, true)       \
  X(MIN, REF, REF, true)       \
  X(UMAX, REF, REF, true)      \
  X(UMIN, REF, REF, true)      \
  X(EQ, REF, REF, true)        \
  X(NE, REF, REF, true)        \
  X(LT, REF, REF, true)        \
  X(LE, REF, REF, true)        \
  X(GT, REF, REF, true)        \
  X(GE, REF, REF, true)        \
  X(ULT, REF, REF, true)       \
  X(ULE, REF, REF, true)       \
  X(UGT, REF, REF, true)       \
  X(UGE, REF, REF, true)       \
  X(SEXT32, REF, NONE, true)   \
  X(ZEXT32, REF, NONE, true)   \
  X(SEXT8, REF, NONE, true)    \
  X(ZEXT8, REF, NONE, true)    \
  X(SEXT16, REF, NONE, true)   \
  X(ZEXT16, REF, NONE, true)   \
  X(FEXT, REF, NONE, true)     \
  X(FTRUNC, REF, NONE, true)   \
  X(ITOF, REF, NONE, true)     \
  X(UTOF, REF, NONE, true)     \
  X(FTOI, REF, NUM, true)      \
  X(FTOU, REF, NUM, true)      \
  X(TRUNC, REF, NONE, true)    \
  X(NEG, REF, NONE, true)      \
  X(SLOT, SLOT, NONE, true)    \
  X(LOAD, REF, NONE, true)     \
  X(STORE, REF, REF, false)    \
  X(ZERO, REF, AGG, false)     \
  X(COPY, REF, REF, false)     \
  X(BLOCK, BLOCK, NONE, false) \
  X(JMP, BLOCK, NONE, false)   \
  X(BR, REF, BLOCK, false)     \
  X(RET, REF, NONE, false)     \
  X(TRAP, NONE, NONE, false)   \
  X(PHI, REF, REF, true)       \
  X(PARAM, NUM, NONE, true)    \
  X(PARAMAGG, NUM, AGG, true)  \
  X(ARGAGG, REF, AGG, true)    \
  X(RESULTAGG, REF, AGG, true) \
  X(CALL, REF, NUM, true)      \
  X(CALLENV, REF, NUM, true)   \
  X(CTX, NONE, NONE, true)     \
  X(ALLOC, REF, NUM, true)     \
  X(EXT, REF, REF, false)      \
  X(EXTAGG, AGG, NONE, false)

// clang-format off
typedef enum IlOp {
#define IL_ENUM_(name, a, b, has_result) OP_##name,
  IL_OPS(IL_ENUM_)
#undef IL_ENUM_
  OP_NUM_OPS,
} IlOp;
// clang-format on

static_assert(OP_NUM_OPS <= 256, "IlOp doesn't fit in Ins");

// Narrower integers than i32 are only the type of slots, memory accesses, and
// extensions. Signedness is part of the operation, not the type.
typedef enum IlType {
  IT_VOID,
  IT_I8,
  IT_U8,
  IT_I16,
  IT_U16,
  IT_I32,
  IT_I64,
  IT_F32,
  IT_F64,
  // Only the type of a constant, whose value is a symbol index. It's used as
  // an i64 address.
  IT_SYM,
  // Only the type of a constant, whose value is an index in Ctx.data. It's
  // used as an i64 address.
  IT_DATA,
  // Only the type of a slot that holds an aggregate. The slot's agg says which.
  IT_AGG,
  IT_NUM_TYPES,
} IlType;

static_assert(IT_NUM_TYPES <= 256, "IlType doesn't fit in Ins");

static inline Ins ins_make(IlOp op, IlType ty, Ref a, Ref b) {
  ASSERT(a < (1u << 24) && b < (1u << 24));
  return (u64)op | (u64)ty << 8 | (u64)a << 16 | (u64)b << 40;
}
static inline IlOp ins_op(Ins i) {
  return (IlOp)(i & 0xff);
}
static inline IlType ins_type(Ins i) {
  return (IlType)(i >> 8 & 0xff);
}
static inline Ref ins_a(Ins i) {
  return (Ref)(i >> 16 & 0xffffff);
}
static inline Ref ins_b(Ins i) {
  return (Ref)(i >> 40);
}

// An index in Ctx.syms.
typedef struct SymId {
  u32 u;
} SymId;

// A function that IL constants can refer to. Functions in different modules
// can have the same name, so module is part of the symbol. It's NULL for
// foreign functions and the root module's. Methods of different types can
// also have the same name, so a method's symbol includes its receiver's type
// name. receiver.u is SYM_NO_RECEIVER for other functions. Nested functions
// in different functions can have the same name too, so a nested function's
// symbol is qualified by its enclosing function's, parent. parent.u is
// SYM_NO_PARENT for functions that aren't nested.
typedef struct Sym {
  NameId name;
  NameId receiver;
  const Module* module;
  SymId parent;
} Sym;

#define SYM_NO_RECEIVER UINT32_MAX
#define SYM_NO_PARENT UINT32_MAX

// All return the new symbol's index.
SymId ctx_sym_add(Ctx* ctx, NameId name, const Module* module);
SymId ctx_method_sym_add(Ctx* ctx, NameId receiver, NameId name, const Module* module);
SymId ctx_nested_sym_add(Ctx* ctx, SymId parent, NameId name);

// Index of an AggInfo in Ctx.aggs.
typedef struct AggId {
  u32 u;
} AggId;

// An index in IlFunc.slots.
typedef struct SlotId {
  u32 u;
} SlotId;

// An index in IlFunc.blocks.
typedef struct BlockId {
  u32 u;
} BlockId;

// An index in Ctx.data.
typedef struct DataId {
  u32 u;
} DataId;

#define AGG_NONE UINT32_MAX

// A piece of the function's frame, which holds a local.
typedef struct IlSlot {
  NameId name;  // name.u is IL_SLOT_UNNAMED for a compiler temporary
  IlType type;
  AggId agg;  // AGG_NONE unless type is IT_AGG
  // The index in IlFunc.loops of the last loop the slot was added to the
  // stored list of, or 0. Loops begin in index order, so the slot is in an
  // open loop's list exactly when this is at least the loop's index.
  u32 loop_stamp;
  // Set if the slot's address is used for anything other than a LOAD or STORE
  // of it, so that it has to stay in memory. Aggregates are always escaped.
  bool escaped;
} IlSlot;

#define IL_SLOT_UNNAMED UINT32_MAX

typedef struct IlBlock {
  // The index in IlFunc.ins of the block's BLOCK, or IL_BLOCK_UNSTARTED if
  // it hasn't been started yet.
  u32 start;
  // The block's predecessors are IlFunc.preds.items[preds_first] onwards,
  // once il_build_preds() has run. They're in the order of the blocks they
  // come from.
  u32 preds_first;
  u32 num_preds;
  // If the block is a loop's header (where the loop's back edges go) this is
  // set to the loop's index in IlFunc.loops.
  u32 loop;
  // Ref to the first PHI of the block. Subsequent phis for the block are
  // chained via the ins_a field of the PHI op.
  Ref first_phi;
} IlBlock;

typedef struct IlLoop {
  u32 parent;  // the index in IlFunc.loops of the enclosing loop
  BlockId header;
  // The slots stored in the loop, including in loops inside it, in the order of
  // their first stores. They're a list through IlFunc.loop_stores. The list is
  // not contiguous, so walking starts at stored_first and advances by
  // IlLoopStore.next until it's 0.
  u32 stored_first;

  // Maintained during building to insert at the end of the list in store order.
  u32 stored_last;
} IlLoop;

typedef struct IlLoopStore {
  SlotId slot;
  u32 next;  // the next entry in the loop's list, or 0 at the end
} IlLoopStore;

typedef struct IlEdge {
  BlockId from;
  BlockId to;
} IlEdge;

// A statement's instructions are from its ins up to the next entry's. A
// statement that emits nothing has an entry with the same ins as the next.
typedef struct IlSourcePos {
  u32 ins;     // index in IlFunc.ins of the statement's first instruction
  SrcLoc loc;  // of the statement
} IlSourcePos;

typedef struct IlFunc {
  Ctx* ctx;
  SymId sym;
  IlType ret;
  AggId ret_agg;  // what's returned if ret is IT_AGG, else AGG_NONE
  // The block that every failed check goes to, which only traps. It's
  // declared by the first il_check(), and started by il_end_checks(). It's 0
  // until then, which is never the trap block, because block 0 is the entry.
  BlockId trap_block;
  VEC(Ins) ins;  // ins.items[i] is the instruction at REF_INS | i
  // The constant at i + 1 is consts.items[i], and its type is const_types.items[i].
  VEC(u64) consts;
  VEC(u8) const_types;  // IlType
  // Interns constants, so that equal constants have the same Ref. A hash
  // table slot's tag is from the hash of the value and type, and its val is
  // the index in consts.
  HashTable const_map;
  VEC(IlBlock) blocks;
  BlockId cur_block;  // the block that's last started
  // Each jump, branch, and fall through into a new block, in the order
  // they're emitted.
  VEC(IlEdge) edges;
  VEC(BlockId) preds;
  // loops.items[0] is a placeholder, so that 0 is no loop in IlLoop.parent and
  // cur_loop. The others are in the order they begin.
  VEC(IlLoop) loops;
  // loop_stores.items[0] is a placeholder, so that 0 is the end of a list.
  VEC(IlLoopStore) loop_stores;
  u32 cur_loop;  // the innermost loop being emitted
  VEC(IlSlot) slots;
  // An entry for each statement, in the order they start.
  VEC(IlSourcePos) source_pos;
  // Whether the SSA pass has been run on this function.
  bool is_ssa;
} IlFunc;

#define IL_BLOCK_UNSTARTED UINT32_MAX

// A BlockId.u for a block that hasn't been declared yet.
#define IL_BLOCK_NONE UINT32_MAX

typedef struct IlData {
  u32 off;  // into Ctx.databytes, unless zero
  u32 len;
  u32 align;
  u32 relocs_first;  // into Ctx.relocs
  u32 relocs_num;
  bool writable;  // in writable memory, such as a global's storage
  bool zero;      // len zero bytes, which aren't stored in Ctx.databytes
} IlData;

// The IL_RELOC_SIZE bytes at off in an IlData are the address of sym's function
// if is_sym, and otherwise of data. The bytes in the image are zero until the
// data is placed in memory.
typedef struct IlReloc {
  u32 off;
  union {
    DataId data;
    SymId sym;
  };
  bool is_sym;
} IlReloc;

#define IL_RELOC_SIZE 8

// A DataId.u for no data.
#define DATA_NONE UINT32_MAX

// What each target's ABI needs to know to pass or return an aggregate. SysV
// x64 reads the size and the SSE bits, arm64 the size and the HFA bits, and
// Win64 only the size.
typedef enum AggAbi {
  // All of the scalars in the first eightbyte of an aggregate of at most 16
  // bytes are floats. SysV passes such an eightbyte in an xmm register.
  AGG_SSE0 = 1 << 0,
  AGG_SSE1 = 1 << 1,  // Similarly, the second eightbyte.
  // The aggregate is 1 to 4 scalars that are all f32 or all f64. arm64 passes
  // each of them in its own v register.
  AGG_HFA_F32 = 1 << 2,
  AGG_HFA_F64 = 1 << 3,
} AggAbi;

typedef struct AggInfo {
  u32 size;
  u8 align_log2;
  u8 abi;  // AggAbi bits
} AggInfo;

// The largest aggregate that can have any AggAbi bits, which is an HFA of
// four f64s. Larger aggregates are classified by their size alone.
#define AGG_MAX_CLASSIFIED 32

// A scalar in an aggregate, with nested aggregates and arrays flattened.
typedef struct AggLeaf {
  u32 offset;
  IlType type;  // as it's stored in memory
} AggLeaf;

extern const char* const il_op_names[];
extern const u8 il_op_operands[][2];
extern const bool il_op_has_result[];

static inline IlOp il_op_swap_compare(IlOp op) {
  // clang-format off
  switch (op) {
    case OP_LT: return OP_GT;
    case OP_GT: return OP_LT;
    case OP_LE: return OP_GE;
    case OP_GE: return OP_LE;
    case OP_ULT: return OP_UGT;
    case OP_UGT: return OP_ULT;
    case OP_ULE: return OP_UGE;
    case OP_UGE: return OP_ULE;
    case OP_EQ: return OP_EQ;
    case OP_NE: return OP_NE;
    default: ASSERT(false && "not reached");
  }
  // clang-format on
  return op;
}

// Returns whether op ends a block without continuing into the next one. It has
// to be the last instruction of its block.
static inline bool il_op_never_falls_through(IlOp op) {
  return op == OP_JMP || op == OP_RET || op == OP_TRAP;
}

void il_init(IlFunc* f, Ctx* ctx);
void il_free(IlFunc* f);

// Empties f for the next function, keeping its allocations.
void il_reset(IlFunc* f, SymId sym, IlType ret);

Ref il_emit(IlFunc* f, IlOp op, IlType ty, Ref a, Ref b);

// ty is IT_I32 or IT_I64. An i32 constant is stored sign-extended, so that
// both its signed and unsigned spellings are the same constant.
Ref il_const_int(IlFunc* f, IlType ty, u64 v);

// ty is IT_F32 or IT_F64. An f32 constant is v rounded to f32.
Ref il_const_float(IlFunc* f, IlType ty, double v);

Ref il_const_sym(IlFunc* f, SymId sym);

Ref il_const_data(IlFunc* f, DataId data);

// Returns a copy of the len bytes at s, which will be placed at a multiple of
// align. relocs are unordered, and the bytes under each one in s must be zero.
DataId il_data_add(Ctx* ctx,
                   const u8* s,
                   u32 len,
                   u32 align,
                   bool writable,
                   const IlReloc* relocs,
                   u32 num_relocs);

// Returns data of len zero bytes, which will be placed at a multiple of align.
DataId il_data_add_zero(Ctx* ctx, u32 len, u32 align, bool writable);

// Emits a CALL followed by an EXT for each two of the n args. ty is IT_VOID
// if the call has no result.
Ref il_call(IlFunc* f, IlType ty, Ref callee, const Ref* args, u32 n);

// Emits a CALLENV, which is a CALL with env before the n args in the EXTs.
Ref il_call_env(IlFunc* f, IlType ty, Ref callee, Ref env, const Ref* args, u32 n);

// Emits a COPY of the aggregate at src to dst, followed by an EXT with agg.
void il_copy(IlFunc* f, Ref dst, Ref src, AggId agg);

// Emits an ALLOC of count values of size and align, followed by an EXT with
// the size and align.
Ref il_alloc(IlFunc* f, bool zeroed, Ref count, u64 size, u64 align);

// Replaces the count of an ALLOC from il_alloc(), for a count that isn't known
// until after the allocation is emitted.
void il_alloc_set_count(IlFunc* f, Ref alloc, Ref count);

// Returns a new block, which can be jumped to before it's started.
BlockId il_block_declare(IlFunc* f);

// Starts block b at the end of the instructions.
void il_block_start(IlFunc* f, BlockId b);

void il_jump(IlFunc* f, BlockId b);

// Goes to block b if cond is 0, and otherwise continues into a new block,
// because a branch is always the last instruction of its block.
void il_branch(IlFunc* f, Ref cond, BlockId b);

// Traps if ok is 0, and otherwise continues into a new block.
void il_check(IlFunc* f, Ref ok);

// Finishes the function after its last instruction is emitted, and in debug
// builds, checks what was recorded while building it against the IL.
void il_func_end(IlFunc* f);

// Begins a loop inside the current one, and starts header as its header.
void il_loop_begin(IlFunc* f, BlockId header);

// Without lookahead, the parser can't tell a 'for'/'in' loop from a loop on
// a condition until il_loop_begin() has already started the header. A
// 'for'/'in' loop calls this after its setup to make a new block the header,
// which leaves the first one as a block that runs once before the loop.
void il_loop_move_header(IlFunc* f, BlockId old_header, BlockId header);

void il_loop_end(IlFunc* f);

// Stores v to slot, and adds slot to the stored list of each open loop that
// doesn't have it yet.
void il_slot_store(IlFunc* f, IlType ty, Ref v, SlotId slot);

// Returns a new slot holding a value of type ty. il_slot_addr() gives its
// address, which LOAD and STORE use.
SlotId il_slot_add(IlFunc* f, IlType ty, NameId name);

SlotId il_slot_add_agg(IlFunc* f, AggId agg, NameId name);

// Returns slot's address, for a LOAD or STORE of the slot's type.
Ref il_slot_addr(IlFunc* f, SlotId slot);

// Returns slot's address for any other use, which marks it escaped.
Ref il_slot_addr_escaped(IlFunc* f, SlotId slot);

// Records that a statement at loc in the source starts at the next
// instruction.
void il_source_pos(IlFunc* f, SrcLoc loc);

// Called with IL text in pieces, which aren't NUL-terminated.
typedef void (*IlWriteFn)(void* user, const char* text, size_t len);

// Writes the text form of f's instructions. src is the source that the
// locations in f->source_pos are in.
void il_dump(const IlFunc* f, const u8* src, IlWriteFn write, void* user);

// Writes the text form of Ctx.data[i].
void il_dump_data(const Ctx* ctx, u32 i, IlWriteFn write, void* user);

// Writes the text form of Ctx.aggs[i].
void il_dump_agg(const Ctx* ctx, u32 i, IlWriteFn write, void* user);

// Writes sym's name, in pieces. A function in an imported module is prefixed
// with the module's path, as in sub/util.helper, so that names from different
// modules can't clash. A method is also prefixed with its receiver, as in
// sub/util.Stuff.get. A nested function is prefixed with its enclosing function
// and '`', as in main`inner. A '.' there could clash with a module's function,
// as for a root module function prelude with a nested _range.
void il_sym_name(const Ctx* ctx, SymId sym, IlWriteFn write, void* user);

// Adds an aggregate that's made of the num_leaves scalars at leaves. The
// leaves are only read if size <= AGG_MAX_CLASSIFIED.
AggId il_agg_add(Ctx* ctx, u32 size, u32 align, const AggLeaf* leaves, u32 num_leaves);

//
// ssa.c
//

// TODO: probably top bit of block instead of separate enum
typedef enum BlockLookupState {
  BLS_DISCOVER,
  BLS_POPULATE,
} BlockLookupState;

typedef struct BlockAndState {
  BlockLookupState state;
  BlockId block;
  BlockId start;  // only when BLS_POPULATE
} BlockAndState;

typedef struct Ssa {
  VEC(Ins) out;  // the final buffer, swapped with IlFunc.ins at the end

  // Indexed by original pre-SSA index. Holds the Ref that should be used where
  // the result of that instruction is needed in the new stream.
  VEC(Ref) map;

  // Maps from SlotId to index to be used in blockvals. UINT32_MAX means the
  // slot isn't promoted.
  VEC(u32) slot_to_promoted_slot;

  // The value of each promoted slot at the end of each block, at
  // (promoted_index * num_blocks) + block. 0 means no value yet.
  VEC(Ref) blockvals;

  // Each block's last phi so far, to append to its chain. Only valid when
  // the associated block's IlBlock.first_phi is non-zero.
  VEC(Ref) last_phi;

  // Scratch spaces while looking in predecessors for values of slots.
  VEC(BlockAndState) lookup_worklist;
  VEC(Ref) scratch_phi_values;

  // The rest is for the code generator. It's about the function that ssa_run was
  // last called on, and the indexes are of the instructions in its output.

  // The number of operands that are this instruction's value. This includes the
  // operands of instructions whose own results are never used.
  VEC(u32) num_uses;

  // Whether the instruction's value is used in a block other than the one that
  // defines it. A phi's operand is used at the end of the predecessor that it's
  // for. This is always true for a phi, since its value is set in the
  // predecessors.
  VEC(bool) crosses_blocks;

  // The index of each CALL and CALLENV, in order.
  VEC(u32) calls;
} Ssa;

void ssa_run(Ctx* ctx, IlFunc* func);

#if BUILD_DEBUG
// Checks the IL produced by ssa_run() for func. Returns a description of the
// first problem found, or NULL if there are none.
const char* ssa_check_debug(const IlFunc* func);
#endif

// Returns the file at path followed by LEX_PADDING zero bytes, or NULL if it
// can't be read. The buffer belongs to the caller, and has to stay valid until
// the Ctx is freed. user is Ctx.user.
typedef u8* (*LoadFileFn)(void* user, const char* path, size_t* len);

// Called with each function's IL. f is reused for the next function after it
// returns. src is the source of the module that f is in.
typedef void (*FuncDoneFn)(Ctx* ctx, const IlFunc* f, const u8* src);

// Called with each aggregate when it's added, which is before any function
// that uses it is done.
typedef void (*AggDoneFn)(Ctx* ctx, AggId agg);

// A message about a location in source text. src is the text of file, and it
// can be NULL for an error that isn't about any one location, such as a file
// that can't be read.
typedef struct Diagnostic {
  char msg[256];
  const char* file;
  const u8* src;
  SrcLoc loc;
} Diagnostic;

// A function's code in Obj.text.
typedef struct ObjFunc {
  SymId sym;
  u32 off;
} ObjFunc;

// A reference in Obj.text to sym's function if is_sym, and otherwise to data.
// The 4 bytes at off are S + A - (P + 4), where S is the address of the function
// or data, A is addend, and P is the address of the 4 bytes. This is a call's or
// jmp's rel32, or a memory operand's offset from rip. Until they're relocated,
// the 4 bytes hold A, as they do in a COFF object.
typedef struct ObjReloc {
  u32 off;
  i32 addend;
  union {
    SymId sym;
    DataId data;
  };
  bool is_sym;
} ObjReloc;

// The machine code made by the backend. The rest of an object file, such as
// the symbols and data, is read from Ctx.
typedef struct Obj {
  VEC(u8) text;
  VEC(ObjReloc) text_relocs;
  // The functions in text, in the order they were emitted.
  VEC(ObjFunc) funcs;
} Obj;

// The most bytes of code that a function can have. A function's IL can have
// up to 8M instructions, and this allows 8 bytes for each.
#define X64_CODE_SIZE (64u << 20)

// x64's general purpose registers, numbered as in their encodings.
typedef enum X64Reg {
  X64_RAX,
  X64_RCX,
  X64_RDX,
  X64_RBX,
  X64_RSP,
  X64_RBP,
  X64_RSI,
  X64_RDI,
  X64_R8,
  X64_R9,
  X64_R10,
  X64_R11,
  X64_R12,
  X64_R13,
  X64_R14,
  X64_R15,
  X64_REG_COUNT,
  X64_REG_NONE = 0xff,
} X64Reg;

typedef enum X64MoveKind {
  X64_MOVE_REG,
  X64_MOVE_INT,
  X64_MOVE_DATA_ADDR,
  X64_MOVE_STACK_PARAM,
} X64MoveKind;

// A move of a register, a constant, or a parameter passed on the stack to dest.
typedef struct X64Move {
  X64MoveKind kind;
  X64Reg dest;
  IlType type;
  union {
    X64Reg src;     // X64_MOVE_REG
    i64 imm;        // X64_MOVE_INT
    DataId data;    // X64_MOVE_DATA_ADDR
    u32 param_num;  // X64_MOVE_STACK_PARAM
  };
} X64Move;

// The code generator's temporary data, for the function being generated.
typedef struct X64 {
  // A buffer of X64_CODE_SIZE bytes, allocated for the first function. The
  // code is written backwards: each instruction is written at lower addresses
  // than the one that follows it. The function's code so far is from
  // code[pos] to code[X64_CODE_SIZE - 1].
  u8* code;
  u32 pos;
  // The relocations in the code. Each one's off is the index in code of its 4
  // bytes.
  VEC(ObjReloc) relocs;

  // Total frame size used including temporaries for calls and slot storage.
  // Those are calculated at function start before walking the instruction
  // stream, but value spill homes are added as needed, so frame_size can grow
  // during the instruction walk.
  i32 frame_size;

  // Offset from rsp by SlotId.
  VEC(i32) slot_offsets;

  // Indexed by [Ref & ~REF_INS], maps to an X64Reg or X64_REG_NONE if none.
  VEC(u8) value_to_reg;

  // Indexed by [Ref & ~REF_INS]. Offset from rsp for the home of any value
  // that's been spilled, or X64_NOT_SPILLED.
  VEC(i32) value_to_spillhome;

  // 1 << X64Reg is set when the register is in use.
  u64 free_regs;

  // The index of the value in each register that isn't in free_regs.
  u32 reg_to_value[16];

  // 1 << X64Reg is set when the instruction that's being written needs the
  // register for itself (i.e. for a something like rep stosb where there's
  // instruction set restrictions), or has an operand in it (it's already been
  // selected for A, so it can't also be used for a temp, or for another operand
  // in the instruction). This is, it can't be used for another value, and the
  // value can't be spilled while its bit is set.
  u64 instruction_regs;

  // 1 << X64Reg is set when the function has used the register. The nonvolatile
  // ones have to be saved by the prologue.
  u64 used_regs;

  // Moves that run before the instruction that's being written, in order.
  X64Move moves[16];
  u32 num_moves;
} X64;

// The sections in an object, in the order they're written. All of them are
// always written, even if they're empty.
typedef enum CoffSectionId {
  COFF_TEXT,
  COFF_RDATA,
  COFF_DATA,
  COFF_BSS,
  COFF_NUM_SECTIONS,
} CoffSectionId;

typedef struct CoffSection {
  u32 size;
  u32 align;
  u32 num_relocs;
  VEC(u8) relocs;
} CoffSection;

// The object writer's temporary data. The relocations, symbol table, and
// string table are built here before they're written.
typedef struct Coff {
  CoffSection sections[COFF_NUM_SECTIONS];
  // The offset of each IlData in its section, indexed by DataId.
  VEC(u32) data_offs;
  // The index in symbols of the symbol for DataId 0. The rest are after it, in
  // order.
  u32 first_data_symbol;
  // The name of the function whose symbol is being added.
  VEC(char) name;
  VEC(u8) symbols;
  VEC(u8) strings;
  // The index in symbols of each function's symbol, indexed by SymId. It's 0
  // for a function that has no symbol, since index 0 is .text's symbol.
  VEC(u32) sym_indexes;
} Coff;

// Compiler context, which owns all allocations. There's one per compilation,
// and it can't be shared between threads.
struct Ctx {
  jmp_buf* on_error;  // must be set (via setjmp) before lexing

  // Filled in before the longjmp to on_error. The note is a second location
  // for the same error, if its src isn't NULL.
  Diagnostic err;
  Diagnostic err_note;

  // Strings made by ctx_err_str() for the arguments of an error message.
  char err_scratch[1024];
  u32 err_scratch_used;

  // The builtins that the parser types itself, the methods that 'for' calls,
  // and the fields of prelude types that the compiler reads and writes.
  NameId name_copy;
  NameId name_hash;
  NameId name_len;
  NameId name_max;
  NameId name_min;
  NameId name_new;
  NameId name_move;
  NameId name_range;
  NameId name__alloc_uninit;
  NameId name__debug_str;
  NameId name__alloc_zeroed;
  NameId name__arena_get_current;
  NameId name__arena_set_current;
#define CTX_PROTOCOL_NAME_(name, str) NameId name_D##name;
  PROTOCOLS(CTX_PROTOCOL_NAME_, CTX_PROTOCOL_NAME_)
#undef CTX_PROTOCOL_NAME_
  NameId name__data;
  NameId name__len;
  NameId name__cap;
  NameId name_append;
  NameId name__append_i64;
  NameId name__append_u64;
  NameId name__append_f64;
  NameId name__append_f32;
  NameId name__append_bool;
  NameId name__append_codepoint;
  NameId name__append_quoted_codepoint;
  NameId name__append_ptr;
  NameId name__append_quoted;
  NameId name__dup_out_of;
  NameId name__write_line;
  NameId name__pause;
  NameId name__resume;

  // Intern table. A slot's tag is from the hash of the name, and its val is
  // the index in names.
  HashTable name_table;
  VEC(Name) names;
  // Padded buffers that Names point into, for names that aren't in any
  // source, such as module names and the instances in method symbols.
  // They're separate allocations because Names point into them.
  VEC(u8*) name_bufs;

  // Decoded copies of string literals that contained escapes.
  VEC(StrRef) strs;
  VEC(u8) strbytes;

  // Every module that's been loaded, and the index of each by canonical name.
  VEC(Module*) modules;
  NameMap module_ids;

  // Reads the root module and imported files. It can't be NULL.
  LoadFileFn load_file;
  // Passed to load_file, and for on_func and on_agg to use.
  void* user;

  // Gets the IL from parse_file_emit(). It's not called if it's NULL.
  FuncDoneFn on_func;
  AggDoneFn on_agg;

  // Don't run the SSA pass after the front end.
  bool no_ssa_pass;

  // The SSA pass's temporary data.
  Ssa ssa;

  // Functions that IL constants can refer to, by index.
  VEC(Sym) syms;

  // Read-only bytes, such as string literals, that IL constants can refer to
  // by index.
  VEC(IlData) data;
  VEC(u8) databytes;
  VEC(IlReloc) relocs;
  // The number of entries of data that have been printed as IL text.
  u32 data_printed;

  // The layout of each struct type, indexed by AggId.
  VEC(AggInfo) aggs;

  // Empty unless the output is an object.
  Obj obj;
  X64 x64;
  Coff coff;
};

bool ctx_init(Ctx* ctx);
void ctx_free(Ctx* ctx);

// Line and column are 1-based, or 0 if d has no src. They're found by scanning
// from the start of the buffer, so this is only suitable for the error path.
void diagnostic_location(const Diagnostic* d, u32* line, u32* col);

// Formats a string for use as an argument of the next ctx_error(). Errors
// are terminal, so the strings are never freed, and the space is only reused
// once ctx_error() has formatted the message. When the space runs out, the
// result is a fixed string saying so.
const char* ctx_err_str(Ctx* ctx, const char* fmt, ...);

// Records the error in ctx and longjmps to ctx->on_error.
NORETURN void ctx_error(Ctx* ctx,
                        const char* file,
                        const u8* src,
                        SrcLoc loc,
                        const char* fmt,
                        ...);

// Reports that the token kind `what` was expected instead of the current
// token, which is described by `found`. If the `who` that it would close is on
// an earlier line, the message says which.
NORETURN void ctx_error_unclosed(const LexState* ls,
                                 TokenKind what,
                                 TokenKind who,
                                 SrcLoc who_loc,
                                 const char* found);

// Recursive-descent parser. The only lookahead is the lexer's current token.
// There's no backtracking and no token buffer. It only accepts or rejects.
//
// Returns normally if the file is syntactically valid. On the first syntax
// error, the message and location are stored in ctx (see Ctx.err) and it
// longjmps to ctx->on_error.
//
// path is the root module of a program, which is read with ctx->load_file,
// as imports are. Canonical module names are relative to its directory, so a
// Ctx can only be used to parse one root. It has to use '/' to separate
// directories, as import paths do.
void parse_file(Ctx* ctx, const char* path);

// The same as parse_file(), and also emits IL for each function.
void parse_file_emit(Ctx* ctx, const char* path);

// Called with an object file's bytes, in pieces.
typedef void (*ObjWriteFn)(void* user, const u8* bytes, size_t len);

// Appends func's code to ctx->obj.text, and func to ctx->obj.funcs.
void x64_func(Ctx* ctx, const IlFunc* func);

// The width of an operation. A 32-bit operation sets the upper 32 bits of a
// register that it writes to zero.
typedef enum X64Size {
  X64_SIZE_32,
  X64_SIZE_64,
  X64_SIZE_NONE,
} X64Size;

// The arithmetic operations that share the same encodings, numbered as in the
// ModRM reg field of their forms with an immediate. CMP sets the flags as SUB
// does, without changing the destination.
typedef enum X64Alu {
  X64_ADD = 0,
  X64_OR = 1,
  X64_AND = 4,
  X64_SUB = 5,
  X64_XOR = 6,
  X64_CMP = 7,
} X64Alu;

// The shift operations, numbered as the opcode extensions in their ModRM bytes.
typedef enum X64Shift {
  X64_SHL = 4,
  X64_SHR = 5,
  X64_SAR = 7,
} X64Shift;

// The conditions that setcc, cmovcc, and jcc test, numbered as in their opcodes. After
// a cmp, B, AE, BE, and A are for unsigned operands, and L, GE, LE, and G are for
// signed ones. Flipping the low bit inverts the condition.
typedef enum X64Cond {
  X64_COND_O,
  X64_COND_NO,
  X64_COND_B,
  X64_COND_AE,
  X64_COND_E,
  X64_COND_NE,
  X64_COND_BE,
  X64_COND_A,
  X64_COND_S,
  X64_COND_NS,
  X64_COND_P,
  X64_COND_NP,
  X64_COND_L,
  X64_COND_GE,
  X64_COND_LE,
  X64_COND_G,
} X64Cond;

// The index in X64.code of a back jump's 4 byte offset, until it's patched. It's
// a struct so that it can't be mixed up with a jump's target.
typedef struct X64PatchId {
  u32 u;
} X64PatchId;

// A memory operand at the address in base plus disp, or if is_data, at data's
// address plus disp. Data is addressed relative to rip, with a relocation, and
// base isn't used.
typedef struct X64Mem {
  X64Reg base;
  i32 disp;
  DataId data;
  bool is_data;
} X64Mem;

// Returns the number of bytes that func's calls need at the lowest addresses of
// its frame, for the home space and the arguments passed on the stack. It's 0 if
// there are no calls. ssa is the SSA pass's results for func.
u32 x64_outgoing_size(const Ssa* ssa, const IlFunc* func);

// Gets ctx->x64 ready for a new function's code.
void x64_ensure_init(Ctx* ctx);

// Each of these writes one instruction, at the addresses just lower than the
// code written so far.
void x64_mov_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src);
// dst = dst op src.
void x64_alu_rr(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Reg src);
// Sets the flags for a & b. With the same register for both, E is true if it's 0.
void x64_test_rr(Ctx* ctx, X64Size size, X64Reg a, X64Reg b);
// dst = imm, with the shortest encoding. For a 32-bit move, imm must fit in
// 32 bits, as either an i32 or a u32, and the upper 32 bits of dst are zeroed.
void x64_mov_ri(Ctx* ctx, X64Size size, X64Reg dst, i64 imm);
// dst = dst op imm, with the shortest encoding. For a 64-bit operation, imm is
// sign-extended.
void x64_alu_ri(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, i32 imm);
// dst = the value at src.
void x64_mov_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src);
// Stores src at dst.
void x64_mov_mr(Ctx* ctx, X64Size size, X64Mem dst, X64Reg src);
// Stores the low 8 or 16 bits of src at dst.
void x64_mov_mr8(Ctx* ctx, X64Mem dst, X64Reg src);
void x64_mov_mr16(Ctx* ctx, X64Mem dst, X64Reg src);
// dst = the address of src.
void x64_lea(Ctx* ctx, X64Reg dst, X64Mem src);
// dst = dst op the value at src.
void x64_alu_rm(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Mem src);
// dst = dst * src.
void x64_imul_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src);
// dst = src * imm. For a 64-bit operation, imm is sign-extended.
void x64_imul_rri(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src, i32 imm);
// Sets edx or rdx to the sign extension of eax or rax (cdq or cqo), for idiv.
void x64_cqo(Ctx* ctx, X64Size size);
// reg = -reg.
void x64_neg(Ctx* ctx, X64Size size, X64Reg reg);
// Divides edx:eax or rdx:rax by src, unsigned for div and signed for idiv. The
// quotient is in eax or rax, and the remainder is in edx or rdx.
void x64_div(Ctx* ctx, X64Size size, X64Reg src);
void x64_idiv(Ctx* ctx, X64Size size, X64Reg src);
// dst = dst op cl. Only the low 5 or 6 bits of cl are used, for a 32 or 64-bit
// operation.
void x64_shift_cl(Ctx* ctx, X64Shift op, X64Size size, X64Reg dst);
// dst = dst op count. count must be less than the size in bits.
void x64_shift_ri(Ctx* ctx, X64Shift op, X64Size size, X64Reg dst, u32 count);
// Sets the low 8 bits of dst to 1 if cond is true, or 0 if not. The other bits
// of dst are unchanged.
void x64_setcc(Ctx* ctx, X64Cond cond, X64Reg dst);
// dst = src if cond is true. A 32-bit operation zeroes the upper 32 bits of dst
// even if cond is false.
void x64_cmovcc(Ctx* ctx, X64Cond cond, X64Size size, X64Reg dst, X64Reg src);
// dst = the low 8 or 16 bits of src, zero-extended to 64 bits.
void x64_movzx8(Ctx* ctx, X64Reg dst, X64Reg src);
void x64_movzx16(Ctx* ctx, X64Reg dst, X64Reg src);
// dst = the low 8 or 16 bits of src, sign-extended to size. A 32-bit operation
// zeroes the upper 32 bits of dst.
void x64_movsx8(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src);
void x64_movsx16(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src);
// dst = the low 32 bits of src, sign-extended to 64 bits.
void x64_movsxd(Ctx* ctx, X64Reg dst, X64Reg src);
// dst = the 8 or 16 bits at src, zero-extended to 64 bits.
void x64_movzx8_rm(Ctx* ctx, X64Reg dst, X64Mem src);
void x64_movzx16_rm(Ctx* ctx, X64Reg dst, X64Mem src);
// dst = the 8 or 16 bits at src, sign-extended to size. A 32-bit operation
// zeroes the upper 32 bits of dst.
void x64_movsx8_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src);
void x64_movsx16_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src);
// Stores al in each of the rcx bytes at rdi. Afterwards, rcx is 0, and rdi is
// the address after the last byte.
void x64_rep_stosb(Ctx* ctx);
// Copies rcx bytes from rsi to rdi. Afterwards, rcx is 0, and rsi and rdi are the
// addresses after the last bytes.
void x64_rep_movsb(Ctx* ctx);
void x64_push(Ctx* ctx, X64Reg reg);
void x64_pop(Ctx* ctx, X64Reg reg);
void x64_ret(Ctx* ctx);
// Traps. Used where execution must not continue.
void x64_ud2(Ctx* ctx);
// Calls sym, with a relocation.
void x64_call(Ctx* ctx, SymId sym);
// Jumps forward, to code that's already written. target is the index in
// ctx->x64.code of the instruction to jump to, which was ctx->x64.pos just after
// it was written. x64_jcc() only jumps if cond is true.
void x64_jmp(Ctx* ctx, u32 target);
void x64_jcc(Ctx* ctx, X64Cond cond, u32 target);
// Jumps back, to code that isn't written yet. The result is passed to
// x64_patch_back() just after the instruction to jump to is written.
X64PatchId x64_jmp_back(Ctx* ctx);
X64PatchId x64_jcc_back(Ctx* ctx, X64Cond cond);
void x64_patch_back(Ctx* ctx, X64PatchId patch);

// Writes the program compiled into ctx as a COFF object for x64 Windows. Only
// ctx->coff is changed.
void coff_write(Ctx* ctx, ObjWriteFn write, void* user);

static inline const Name* lex_name(const Ctx* ctx, NameId id) {
  return &ctx->names.items[id.u];
}

static inline const AggInfo* il_agg(const Ctx* ctx, AggId id) {
  return &ctx->aggs.items[id.u];
}
