#include "luvr.h"

// Character classes

enum {
  C_IDSTART = 1,  // [A-Za-z_]
  C_IDCHAR = 2,   // [A-Za-z0-9_]
  C_DIGIT = 4,    // [0-9]
  C_UPPER = 8,    // [A-Z]
  C_LOWER = 16,   // [a-z]
  C_HEX = 32,     // [0-9A-Fa-f]
  C_STOP = 64,    // ["$\\\n\r\0], where the scan of a string's content stops
};

// Bytes >= 0x80 are 0 because identifiers are ASCII-only. UTF-8 is only
// allowed in strings and comments.
static const u8 cclass[256] = {
    64, 0,  0,  0,  0,  0,  0,  0,  0,  0,  64, 0,  0,  64, 0,  0,   // 00-0f
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   // 10-1f
    0,  0,  64, 0,  64, 0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   // 20-2f
    38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 0,  0,  0,  0,  0,  0,   // 30-3f
    0,  43, 43, 43, 43, 43, 43, 11, 11, 11, 11, 11, 11, 11, 11, 11,  // 40-4f
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 0,  64, 0,  0,  3,   // 50-5f
    0,  51, 51, 51, 51, 51, 51, 19, 19, 19, 19, 19, 19, 19, 19, 19,  // 60-6f
    19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 0,  0,  0,  0,  0,   // 70-7f
};

#define IS(c, cls) (cclass[(u8)(c)] & (cls))

// Token names

static const char* const token_names[TK_NUM_KINDS] = {
#define LEX_STR_(name, str) str,
    LEX_TOKENS(LEX_STR_, LEX_STR_, LEX_STR_)
#undef LEX_STR_
};

const char* tok_kind_name(TokenKind kind) {
  return (kind >= 0 && kind < TK_NUM_KINDS) ? token_names[kind] : "<?>";
}

static inline SrcLoc lex_loc(const LexState* ls, const u8* at) {
  return (SrcLoc){(u32)(at - ls->src.buf)};
}

#define lex_error(ls, at, ...) \
  ctx_error((ls)->ctx, (ls)->src.filename, (ls)->src.buf, lex_loc((ls), (at)), __VA_ARGS__)

// Interning. The table is intentionally simple so that it's a baseline to
// benchmark alternatives against.

static u64 mix64(u64 h) {
  h ^= h >> 32;
  h *= 0xd6e8feb86659fd93ull;
  h ^= h >> 32;
  return h;
}

// Reads up to 7 bytes past s+len, which is safe for names in the source
// because of LEX_PADDING. The extra bytes are masked off, so the result only
// depends on s[0..len).
static u64 hash_ident(const u8* s, u32 len) {
  u64 h = HASH_GOLDEN ^ len;
  while (len >= 8) {
    u64 w;
    memcpy(&w, s, 8);
    h = (h ^ w) * 0xff51afd7ed558ccdull;
    s += 8;
    len -= 8;
  }
  if (len) {
    u64 w;
    memcpy(&w, s, 8);
    w &= ~0ull >> (64 - 8 * len);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
  }
  return mix64(h);
}

// Keyword spellings and other C strings aren't padded, so they're copied into
// a padded buffer.
static u64 hash_ident_safe(const char* s, u32 len) {
  u8 tmp[64 + 8] = {0};
  ASSERT(len <= 64);
  memcpy(tmp, s, len);
  return hash_ident(tmp, len);
}

// Types are recognized lexically, so the parser never needs a symbol table
// to tell `Stuff s` from `stuff(s)`. A single capital letter is a type
// parameter. Otherwise, after any leading underscores, an identifier is a type
// if it's a single capital letter, or starts with a capital and contains a
// lowercase letter. Everything else (lowercase first letter, ALL_CAPS
// constants, only underscores) is a name. The kind is stored in the Name, so
// this is only done once per distinct identifier.
static TokenKind classify_ident(const u8* s, u32 len, bool* is_const) {
  *is_const = false;
  if (len == 1 && IS(s[0], C_UPPER)) {
    return TK_TYPEPARAM;
  }
  u32 i = 0;
  while (i < len && s[i] == '_') {
    ++i;
  }
  if (i == len || !IS(s[i], C_UPPER)) {
    return TK_NAME;
  }
  if (i + 1 == len) {
    return TK_TYPENAME;
  }
  for (u32 j = i + 1; j < len; ++j) {
    if (IS(s[j], C_LOWER)) {
      return TK_TYPENAME;
    }
  }
  *is_const = true;
  return TK_NAME;
}

static bool name_is(const Name* n, const u8* s, u32 len) {
  return n->len == len && memcmp(n->str, s, len) == 0;
}

static u32 intern(Ctx* ctx, const u8* s, u32 len, u64 h, TokenKind kind_if_new) {
  HashTable* t = &ctx->name_table;
  u32 tag = hashtable_tag(h);
  HashSlot* slot;
  hashtable_find(t, tag, slot, name_is(&ctx->names.items[slot->val], s, len));
  if (slot->tag != 0) {
    return slot->val;
  }
  u32 idx = ctx->names.num;
  Name* n = vec_push(ctx, &ctx->names);
  n->str = s;
  n->len = len;
  n->is_const = false;
  n->kind = (u8)(kind_if_new ? kind_if_new : classify_ident(s, len, &n->is_const));
  n->binding = NULL;
  hashtable_insert(ctx, t, slot, tag, idx);
  return idx;
}

// Context

void lex_intern_init(Ctx* ctx) {
  hashtable_init(ctx, &ctx->name_table, 1u << 12);
  vec_reserve(ctx, &ctx->names, 1u << 10);
  // Keywords and builtin types are in the same table, so one lookup is
  // enough to get both whether it's reserved and the Name. The table
  // is initialized with enough capacity that this can't rehash or grow.
  static const struct {
    const char* s;
    u8 kind;
  } kws[] = {
#define LEX_NONE_(name, str)
#define LEX_KW_(name, str) {str, TK_##name},
      LEX_TOKENS(LEX_NONE_, LEX_KW_, LEX_KW_)
#undef LEX_NONE_
#undef LEX_KW_
  };
  for (size_t i = 0; i < COUNTOF(kws); ++i) {
    u32 len = (u32)strlen(kws[i].s);
    intern(ctx, (const u8*)kws[i].s, len, hash_ident_safe(kws[i].s, len), kws[i].kind);
  }
#define LEX_PROTOCOL_INTERN_(name, str)                                     \
  ctx->name_D##name = (NameId){intern(ctx, (const u8*)str, sizeof(str) - 1, \
                                      hash_ident_safe(str, sizeof(str) - 1), TK_PROTOCOL)};
  PROTOCOLS(LEX_PROTOCOL_INTERN_, LEX_PROTOCOL_INTERN_)
#undef LEX_PROTOCOL_INTERN_
  ctx->name_copy = lex_intern_safe(ctx, "copy");
  ctx->name_hash = lex_intern_safe(ctx, "hash");
  ctx->name_len = lex_intern_safe(ctx, "len");
  ctx->name_max = lex_intern_safe(ctx, "max");
  ctx->name_min = lex_intern_safe(ctx, "min");
  ctx->name_new = lex_intern_safe(ctx, "new");
  ctx->name_move = lex_intern_safe(ctx, "move");
  ctx->name_range = lex_intern_safe(ctx, "range");
  ctx->name__alloc_uninit = lex_intern_safe(ctx, "_alloc_uninit");
  ctx->name__debug_str = lex_intern_safe(ctx, "_debug_str");
  ctx->name__alloc_zeroed = lex_intern_safe(ctx, "_alloc_zeroed");
  ctx->name__arena_get_current = lex_intern_safe(ctx, "_arena_get_current");
  ctx->name__arena_set_current = lex_intern_safe(ctx, "_arena_set_current");
  ctx->name__data = lex_intern_safe(ctx, "_data");
  ctx->name__len = lex_intern_safe(ctx, "_len");
  ctx->name__cap = lex_intern_safe(ctx, "_cap");
  ctx->name_append = lex_intern_safe(ctx, "append");
  ctx->name__append_i64 = lex_intern_safe(ctx, "_append_i64");
  ctx->name__append_u64 = lex_intern_safe(ctx, "_append_u64");
  ctx->name__append_f64 = lex_intern_safe(ctx, "_append_f64");
  ctx->name__append_f32 = lex_intern_safe(ctx, "_append_f32");
  ctx->name__append_bool = lex_intern_safe(ctx, "_append_bool");
  ctx->name__append_codepoint = lex_intern_safe(ctx, "_append_codepoint");
  ctx->name__append_quoted_codepoint = lex_intern_safe(ctx, "_append_quoted_codepoint");
  ctx->name__append_ptr = lex_intern_safe(ctx, "_append_ptr");
  ctx->name__append_quoted = lex_intern_safe(ctx, "_append_quoted");
  ctx->name__dup_out_of = lex_intern_safe(ctx, "_dup_out_of");
  ctx->name__write_line = lex_intern_safe(ctx, "_write_line");
}

NameId lex_intern_padded(Ctx* ctx, const u8* s, u32 len) {
  return (NameId){intern(ctx, s, len, hash_ident(s, len), 0)};
}

NameId lex_intern_copy(Ctx* ctx, const u8* s, u32 len) {
  u32 idx = intern(ctx, s, len, hash_ident(s, len), 0);
  Name* n = &ctx->names.items[idx];
  if (n->str == s) {
    u8* copy = (u8*)ctx_calloc(ctx, len + LEX_PADDING, 1);
    memcpy(copy, s, len);
    *vec_push(ctx, &ctx->name_bufs) = copy;
    n->str = copy;
  }
  return (NameId){idx};
}

NameId lex_intern_safe(Ctx* ctx, const char* s) {
  u32 len = (u32)strlen(s);
  return (NameId){intern(ctx, (const u8*)s, len, hash_ident_safe(s, len), 0)};
}

// Decoded string storage

static void strbytes_append(Ctx* ctx, const u8* s, size_t n) {
  if (n == 0) {
    return;
  }
  vec_reserve(ctx, &ctx->strbytes, n);
  memcpy(ctx->strbytes.items + ctx->strbytes.num, s, n);
  ctx->strbytes.num += (u32)n;
}

static u32 strs_add(Ctx* ctx, u32 off, u32 len) {
  StrRef* r = vec_push(ctx, &ctx->strs);
  r->off = off;
  r->len = len;
  return ctx->strs.num - 1;
}

const u8* lex_str(const LexState* ls, const Token* t, u32* len) {
  if (t->flags & TF_ESCAPED) {
    const StrRef* r = &ls->ctx->strs.items[t->v.str];
    *len = r->len;
    return ls->ctx->strbytes.items + r->off;
  }
  *len = t->v.slice.len;
  return ls->src.buf + t->v.slice.start.u;
}

// Layout. Each logical line boundary is a NEWLINE if the indent is unchanged,
// an INDENT if it's one level deeper, or one DEDENT per level if it's
// shallower. Indentation is fixed at 4 spaces. Newlines inside brackets are
// whitespace.

// p is at the start of a line. Lines that are blank or only a comment are
// skipped, regardless of their indentation. Returns the first non-space byte
// of the next line with content (or end), with the start of that line in
// *bol.
static const u8* next_content_line(LexState* ls, const u8* p, const u8** bol) {
  for (;;) {
    const u8* q = p;
    while (*q == ' ') {
      ++q;
    }
    if (*q == '\n') {
      p = q + 1;
      continue;
    }
    if (*q == '#') {
      const u8* nl = (const u8*)memchr(q, '\n', (size_t)(ls->src.end - q));
      if (!nl) {
        *bol = ls->src.end;
        return ls->src.end;
      }
      p = nl + 1;
      continue;
    }
    *bol = p;
    return q;
  }
}

static void lex_eof(LexState* ls, Token* t) {
  t->loc = lex_loc(ls, ls->src.end);
  ls->pos.p = ls->src.end;
  if (ls->pos.indent) {
    ls->pos.pending = ls->pos.indent - 1;
    ls->pos.indent = 0;
    t->kind = TK_DEDENT;
  } else {
    t->kind = TK_EOS;
  }
}

// nl points at a '\n' outside brackets.
static void lex_layout(LexState* ls, Token* t, const u8* nl) {
  const u8* bol;
  const u8* q = next_content_line(ls, nl + 1, &bol);
  if (q >= ls->src.end) {
    lex_eof(ls, t);
    return;
  }
  if (*q == '\t') {
    lex_error(ls, q, "Indentation must use spaces, not tabs.");
  }
  if (*q == '\r') {
    lex_error(ls, q, "Source contains a carriage return.");
  }
  u32 n = (u32)(q - bol);
  if (n & 3) {
    lex_error(ls, q, "Indentation must be a multiple of 4 spaces.");
  }
  u32 level = n >> 2;
  ls->pos.p = q;
  if (level == ls->pos.indent) {
    t->kind = TK_NEWLINE;
    t->loc = lex_loc(ls, nl);
  } else if (level == ls->pos.indent + 1u) {
    ls->pos.indent = level;
    t->kind = TK_INDENT;
    t->loc = lex_loc(ls, q);
  } else if (level > ls->pos.indent) {
    lex_error(ls, q, "Unexpected indent of more than one level.");
  } else {
    ls->pos.pending = ls->pos.indent - level - 1;
    ls->pos.indent = level;
    t->kind = TK_DEDENT;
    t->loc = lex_loc(ls, q);
  }
}

// Numbers

static NumSuffix parse_suffix(const u8* s, u32 len) {
  if (len == 2) {
    if (s[0] == 'i' && s[1] == '8') {
      return SUF_I8;
    }
    if (s[0] == 'u' && s[1] == '8') {
      return SUF_U8;
    }
    return SUF_NONE;
  }
  if (len != 3) {
    return SUF_NONE;
  }
  static const struct {
    char s[4];
    u8 suf;
  } sufs[] = {
      {"i16", SUF_I16}, {"i32", SUF_I32}, {"i64", SUF_I64}, {"u16", SUF_U16},
      {"u32", SUF_U32}, {"u64", SUF_U64}, {"f32", SUF_F32}, {"f64", SUF_F64},
  };
  for (size_t i = 0; i < COUNTOF(sufs); ++i) {
    if (memcmp(s, sufs[i].s, 3) == 0) {
      return sufs[i].suf;
    }
  }
  return SUF_NONE;
}

static int digit_value(u8 c) {
  if (c <= '9') {
    return c - '0';
  }
  return (c | 0x20) - 'a' + 10;
}

// Range checks for integer suffixes are done in the parser, so that unary
// minus can be folded first (-128i8). The lexer only rejects values that don't
// fit in a u64.
static const u8* lex_number(LexState* ls, Token* t, const u8* p) {
  const u8* start = p;
  u64 v = 0;
  bool overflow = false;
  bool is_float = false;
  t->loc = lex_loc(ls, p);

  if (p[0] == '0' && (p[1] == 'x' || p[1] == 'o' || p[1] == 'b')) {
    u32 base = p[1] == 'x' ? 16 : p[1] == 'o' ? 8 : 2;
    p += 2;
    int ndigits = 0;
    for (;; ++p) {
      u8 c = *p;
      if (c == '_') {
        continue;
      }
      if (!IS(c, C_HEX)) {
        break;
      }
      u32 d = (u32)digit_value(c);
      if (d >= base) {
        break;
      }
      if (v > (UINT64_MAX - d) / base) {
        overflow = true;
      }
      v = v * base + d;
      ++ndigits;
    }
    if (!ndigits) {
      lex_error(ls, start, "Missing digits after '0%c'.", start[1]);
    }
  } else {
    for (;; ++p) {
      u8 c = *p;
      if (c == '_') {
        continue;
      }
      if (!IS(c, C_DIGIT)) {
        break;
      }
      u32 d = c - '0';
      if (v > (UINT64_MAX - d) / 10) {
        overflow = true;
      }
      v = v * 10 + d;
    }
    // A float requires digits on both sides of the '.', so `1.foo()` is a
    // method call on an int, and `1.` and `.5` aren't floats.
    if (*p == '.' && IS(p[1], C_DIGIT)) {
      is_float = true;
      ++p;
      while (IS(*p, C_DIGIT) || *p == '_') {
        ++p;
      }
    }
    if ((*p == 'e' || *p == 'E') &&
        (IS(p[1], C_DIGIT) || ((p[1] == '+' || p[1] == '-') && IS(p[2], C_DIGIT)))) {
      is_float = true;
      p += 2;
      while (IS(*p, C_DIGIT) || *p == '_') {
        ++p;
      }
    }
  }

  const u8* num_end = p;
  NumSuffix suf = SUF_NONE;
  if (IS(*p, C_IDCHAR)) {
    const u8* s = p;
    while (IS(*p, C_IDCHAR)) {
      ++p;
    }
    suf = parse_suffix(s, (u32)(p - s));
    bool hex_like = start[0] == '0' && (start[1] == 'x' || start[1] == 'o' || start[1] == 'b');
    if (suf == SUF_NONE || (is_float && suf < SUF_F32) || (hex_like && suf >= SUF_F32)) {
      lex_error(ls, s, "Invalid suffix '%.*s' on number.", (int)(p - s), (const char*)s);
    }
    if (suf >= SUF_F32) {
      is_float = true;  // 1f32 is a float
    }
  }

  t->flags = suf;
  if (is_float) {
    // strtod doesn't accept '_' or the suffix, so they're dropped in a copy.
    // strtod uses the C locale's decimal point, so the host must not call
    // setlocale(LC_NUMERIC).
    char tmp[128];
    size_t n = 0;
    for (const u8* q = start; q < num_end; ++q) {
      if (*q == '_') {
        continue;
      }
      if (n >= sizeof(tmp) - 1) {
        lex_error(ls, start, "Float literal is too long.");
      }
      tmp[n++] = (char)*q;
    }
    tmp[n] = 0;
    t->kind = TK_FLOATLIT;
    t->v.f = strtod(tmp, NULL);
  } else {
    if (overflow) {
      lex_error(ls, start, "Integer literal is too large for 64 bits.");
    }
    t->kind = TK_INTLIT;
    t->v.i = v;
  }
  return p;
}

// Strings: "..." with escapes, and $name, ${ }, and \( ) interpolation

static void utf8_append(Ctx* ctx, u32 cp) {
  u8 b[4];
  size_t n;
  if (cp < 0x80) {
    b[0] = (u8)cp;
    n = 1;
  } else if (cp < 0x800) {
    b[0] = (u8)(0xc0 | (cp >> 6));
    b[1] = (u8)(0x80 | (cp & 0x3f));
    n = 2;
  } else if (cp < 0x10000) {
    b[0] = (u8)(0xe0 | (cp >> 12));
    b[1] = (u8)(0x80 | ((cp >> 6) & 0x3f));
    b[2] = (u8)(0x80 | (cp & 0x3f));
    n = 3;
  } else {
    b[0] = (u8)(0xf0 | (cp >> 18));
    b[1] = (u8)(0x80 | ((cp >> 12) & 0x3f));
    b[2] = (u8)(0x80 | ((cp >> 6) & 0x3f));
    b[3] = (u8)(0x80 | (cp & 0x3f));
    n = 4;
  }
  strbytes_append(ctx, b, n);
}

// q points at a backslash that is not `\(`. Appends the decoded escape and
// returns the position after it.
static FORCE_INLINE const u8* decode_escape(LexState* ls, const u8* q) {
  Ctx* ctx = ls->ctx;
  u8 c = q[1];
  u8 out;
  switch (c) {
    case 'n':
      out = '\n';
      break;
    case 't':
      out = '\t';
      break;
    case 'r':
      out = '\r';
      break;
    case '\\':
      out = '\\';
      break;
    case '"':
      out = '"';
      break;
    case '\'':
      out = '\'';
      break;
    case '$':
      out = '$';
      break;
    case '0':
      out = 0;
      break;
    case 'x': {
      if (!IS(q[2], C_HEX) || !IS(q[3], C_HEX)) {
        lex_error(ls, q, "Escape \\x needs two hex digits.");
      }
      out = (u8)(digit_value(q[2]) * 16 + digit_value(q[3]));
      strbytes_append(ctx, &out, 1);
      return q + 4;
    }
    case 'u': {
      if (q[2] != '{') {
        lex_error(ls, q, "Expected '{' after \\u.");
      }
      const u8* r = q + 3;
      u32 cp = 0;
      int n = 0;
      while (IS(*r, C_HEX)) {
        cp = cp * 16 + (u32)digit_value(*r++);
        if (++n > 6) {
          lex_error(ls, q, "Escape \\u{...} has too many digits.");
        }
      }
      if (*r != '}' || n == 0) {
        lex_error(ls, q, "Malformed \\u{...} escape.");
      }
      if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
        lex_error(ls, q, "Escape \\u{%x} is not a valid code point.", cp);
      }
      utf8_append(ctx, cp);
      return r + 1;
    }
    default:
      lex_error(ls, q, "Invalid escape sequence '\\%c'.", c >= 0x20 && c < 0x7f ? c : '?');
  }
  strbytes_append(ctx, &out, 1);
  return q + 2;
}

// delim is the opening '"' (cont is false), or the last character of an
// interpolation (cont is true). Reads up to the closing '"' or the next
// interpolation. Content without escapes isn't copied, and is referenced as a
// slice of the source.
static const u8* lex_string(LexState* ls, Token* t, const u8* delim, bool cont) {
  Ctx* ctx = ls->ctx;
  const u8* s = delim + 1;
  const u8* q = s;
  const u8* run = s;  // start of not-yet-copied bytes (escaped mode)
  bool escaped = false;
  u32 bstart = 0;
  t->loc = lex_loc(ls, delim);
  for (;;) {
    while (!IS(*q, C_STOP)) {
      ++q;
    }
    u8 c = *q;
    if (c == '"' || c == '$' || (c == '\\' && q[1] == '(')) {
      break;
    }
    if (c == '\\') {
      if (!escaped) {
        escaped = true;
        bstart = ctx->strbytes.num;
      }
      strbytes_append(ctx, run, (size_t)(q - run));
      q = decode_escape(ls, q);
      run = q;
      continue;
    }
    if (c == '\r') {
      lex_error(ls, q, "Source contains a carriage return.");
    }
    if (c == '\n' || (c == 0 && q >= ls->src.end)) {
      lex_error(ls, delim,
                cont ? "Unterminated string after interpolation." : "Unterminated string.");
    }
    ++q;
  }
  if (escaped) {
    strbytes_append(ctx, run, (size_t)(q - run));
    t->flags = TF_ESCAPED;
    t->v.str = strs_add(ctx, bstart, ctx->strbytes.num - bstart);
  } else {
    t->v.slice.start = lex_loc(ls, s);
    t->v.slice.len = (u32)(q - s);
  }
  if (*q == '"') {
    t->kind = cont ? TK_STRING_END : TK_STRING;
    return q + 1;
  }
  t->kind = cont ? TK_STRING_MID : TK_STRING_BEGIN;
  if (*q == '$' && q[1] != '{') {
    if (!IS(q[1], C_IDSTART)) {
      lex_error(ls, q, "Expected a name or '{' after '$'.");
    }
    ls->pos.pending = LEX_PENDING_INTERP_NAME;
    return q + 1;
  }
  // At a ${ or \(, so the string continues after the matching '}' or ')'.
  if (ls->pos.interp_sp == LEX_MAX_INTERP) {
    lex_error(ls, q, "String interpolation is nested too deeply.");
  }
  ls->interp_stack[ls->pos.interp_sp++] = ls->pos.bracket_depth;
  ++ls->pos.bracket_depth;
  return q + 2;
}

// p is the name after a '$' in a string. It's an error for the name to be
// followed by what would be more of an expression elsewhere, since "$p.x" could
// be misread as "${p.x}".
static const u8* lex_interp_name(LexState* ls, Token* t, const u8* p) {
  const u8* end = p + 1;
  while (IS(*end, C_IDCHAR)) {
    ++end;
  }
  u32 len = (u32)(end - p);
  u32 idx = intern(ls->ctx, p, len, hash_ident(p, len), 0);
  if (ls->ctx->names.items[idx].kind != TK_NAME) {
    lex_error(ls, p, "Only a name can follow '$' without braces.");
  }
  if (*end == '[' || *end == '(' || (*end == '.' && IS(end[1], C_IDSTART))) {
    lex_error(ls, end, "Only a name can follow '$' without braces.");
  }
  t->kind = TK_NAME;
  t->loc = lex_loc(ls, p);
  t->v.name = (NameId){idx};
  return end;
}

// open is the opening """. Reads up to the closing """. There are no escapes
// and no interpolation, so the content is always a slice of the source.
//
// If a delimiter is the only thing on its line other than spaces, the rest of
// that line isn't part of the content, and neither is the newline between it
// and the content. For example, this is the same as """  a""":
//
//     x = """
//       a
//     """
static const u8* lex_raw_string(LexState* ls, Token* t, const u8* open) {
  const u8* start = open + 3;
  const u8* end = start;
  for (;;) {
    end = (const u8*)memchr(end, '"', (size_t)(ls->src.end - end));
    if (!end) {
      lex_error(ls, open, "Unterminated string.");
    }
    if (end[1] == '"' && end[2] == '"') {
      break;
    }
    ++end;
  }
  const u8* close = end;

  const u8* cr = (const u8*)memchr(start, '\r', (size_t)(close - start));
  if (cr) {
    lex_error(ls, cr, "Source contains a carriage return.");
  }
  if (ls->pos.interp_sp) {
    const u8* nl = (const u8*)memchr(start, '\n', (size_t)(close - start));
    if (nl) {
      lex_error(ls, nl, "Newlines aren't allowed inside string interpolation.");
    }
  }

  const u8* q = start;
  while (*q == ' ') {
    ++q;
  }
  if (*q == '\n') {
    start = q + 1;
  }
  q = close;
  while (q > start && q[-1] == ' ') {
    --q;
  }
  if (q[-1] == '\n') {
    // If there's nothing between the delimiters' lines, this is the newline
    // before start, which was already skipped.
    end = q > start ? q - 1 : start;
  }

  t->kind = TK_STRING;
  t->loc = lex_loc(ls, open);
  t->v.slice.start = lex_loc(ls, start);
  t->v.slice.len = (u32)(end - start);
  return close + 3;
}

// Returns the length of the valid UTF-8 sequence of one code point at s, which
// has len bytes, and sets *cp to it. Returns 0 if there isn't one, including
// for overlong forms and surrogates.
static u32 utf8_decode(const u8* s, u32 len, u32* cp) {
  u8 c = s[0];
  u32 n;
  u32 v;
  u32 min;
  if (c < 0x80) {
    *cp = c;
    return 1;
  } else if ((c & 0xe0) == 0xc0) {
    n = 2;
    v = c & 0x1f;
    min = 0x80;
  } else if ((c & 0xf0) == 0xe0) {
    n = 3;
    v = c & 0x0f;
    min = 0x800;
  } else if ((c & 0xf8) == 0xf0) {
    n = 4;
    v = c & 0x07;
    min = 0x10000;
  } else {
    return 0;
  }
  if (len < n) {
    return 0;
  }
  for (u32 i = 1; i < n; ++i) {
    if ((s[i] & 0xc0) != 0x80) {
      return 0;
    }
    v = v << 6 | (s[i] & 0x3f);
  }
  if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) {
    return 0;
  }
  *cp = v;
  return n;
}

// q points at the opening '\''. The literal's bytes, with escapes decoded,
// are collected in strbytes and then removed, since only the code point is
// kept.
static const u8* lex_codepoint(LexState* ls, Token* t, const u8* q) {
  Ctx* ctx = ls->ctx;
  const u8* open = q++;
  u32 bstart = ctx->strbytes.num;
  t->loc = lex_loc(ls, open);
  while (*q != '\'') {
    if (*q == '\n' || (*q == 0 && q >= ls->src.end)) {
      lex_error(ls, open, "Unterminated codepoint literal.");
    }
    if (*q == '\r') {
      lex_error(ls, q, "Source contains a carriage return.");
    }
    if (*q == '\\') {
      q = decode_escape(ls, q);
    } else {
      strbytes_append(ctx, q++, 1);
    }
  }
  u32 len = ctx->strbytes.num - bstart;
  if (len == 0) {
    lex_error(ls, open, "Empty codepoint literal.");
  }
  u32 cp;
  u32 n = utf8_decode(&ctx->strbytes.items[bstart], len, &cp);
  if (n == 0) {
    lex_error(ls, open, "Codepoint literal isn't valid UTF-8.");
  }
  if (n != len) {
    lex_error(ls, open, "Codepoint literal has more than one code point.");
  }
  ctx->strbytes.num = bstart;
  t->kind = TK_CODEPOINTLIT;
  t->v.i = cp;
  return q + 1;
}

// Main lexer

void lex_init(LexState* ls, Ctx* ctx, const FileBuf* src) {
  memset(ls, 0, sizeof(*ls));
  ls->ctx = ctx;
  ls->src = *src;
  if ((size_t)(src->end - src->buf) >= 0xfffffff0u) {
    ctx_error(ctx, src->filename, NULL, (SrcLoc){0}, "File is larger than the 4 GB limit.");
  }
  const u8* bol;
  const u8* q = next_content_line(ls, src->buf, &bol);
  if (q < ls->src.end && q != bol) {
    lex_error(ls, q, "Unexpected indent on the first line.");
  }
  ls->pos.p = q;
}

#define TOK(k, n)            \
  do {                       \
    t->kind = (k);           \
    t->loc = lex_loc(ls, p); \
    ls->pos.p = p + (n);     \
    return;                  \
  } while (0)

#define OPEN(k)              \
  do {                       \
    ++ls->pos.bracket_depth; \
    TOK(k, 1);               \
  } while (0)

#define CLOSE(k)               \
  do {                         \
    if (ls->pos.bracket_depth) \
      --ls->pos.bracket_depth; \
    TOK(k, 1);                 \
  } while (0)

static const struct {
  const char* s;
  u32 len;
} protocol_operators[] = {
#define LEX_PROTOCOL_NONE_(name, str)
#define LEX_PROTOCOL_OP_(name, str) {str, sizeof(str) - 1},
    PROTOCOLS(LEX_PROTOCOL_NONE_, LEX_PROTOCOL_OP_)
#undef LEX_PROTOCOL_NONE_
#undef LEX_PROTOCOL_OP_
};

// The words were interned as TK_PROTOCOL when the Ctx was made, so a word is
// in the set if its Name has that kind. A word that isn't is interned anyway,
// but it's an error, so nothing sees it.
static const u8* lex_protocol(LexState* ls, Token* t, const u8* p) {
  u32 len = 0;
  if (IS(p[1], C_IDSTART)) {
    len = 2;
    while (IS(p[len], C_IDCHAR)) {
      ++len;
    }
  } else {
    for (size_t i = 0; i < COUNTOF(protocol_operators); ++i) {
      if (memcmp(p, protocol_operators[i].s, protocol_operators[i].len) == 0) {
        len = protocol_operators[i].len;
        break;
      }
    }
    if (len == 0) {
      lex_error(ls, p, "Expected a protocol method after '$'.");
    }
  }
  u32 idx = intern(ls->ctx, p, len, hash_ident(p, len), 0);
  if (ls->ctx->names.items[idx].kind != TK_PROTOCOL) {
    lex_error(ls, p, "'%.*s' isn't a protocol method.", (int)len, (const char*)p);
  }
  t->kind = TK_PROTOCOL;
  t->loc = lex_loc(ls, p);
  t->v.name = (NameId){idx};
  return p + len;
}

// Returns whether a closing bracket ends the innermost interpolation, rather
// than closing a bracket inside it. If so, the interpolation is popped.
static FORCE_INLINE bool lex_interp_close(LexState* ls) {
  if (!ls->pos.interp_sp || ls->pos.bracket_depth != ls->interp_stack[ls->pos.interp_sp - 1] + 1u) {
    return false;
  }
  --ls->pos.bracket_depth;
  --ls->pos.interp_sp;
  return true;
}

// Lexes a token that's determined by LexPos.pending, rather than by the next
// character.
static NOINLINE void lex_pending(LexState* ls, Token* t) {
  switch (ls->pos.pending) {
    case LEX_PENDING_INTERP_NAME:
      ls->pos.p = lex_interp_name(ls, t, ls->pos.p);
      ls->pos.pending = LEX_PENDING_INTERP_STRING;
      break;
    case LEX_PENDING_INTERP_STRING:
      ls->pos.pending = 0;
      ls->pos.p = lex_string(ls, t, ls->pos.p - 1, /*cont=*/true);
      break;
    default:
      --ls->pos.pending;
      t->kind = TK_DEDENT;
      break;
  }
}

void lex_next(LexState* ls) {
  Token* t = &ls->pos.t;
  t->flags = 0;
  if (ls->pos.pending) {
    lex_pending(ls, t);
    return;
  }
  const u8* p = ls->pos.p;
  for (;;) {
    switch (*p) {
      case ' ':
        ++p;
        continue;

      case '\r':
        lex_error(ls, p, "Source contains a carriage return.");

      case '\t':
        lex_error(ls, p, "Tab characters are only allowed in strings and comments.");

      case '#': {
        // The '\n' isn't skipped so that it's still seen as a line boundary.
        const u8* nl = (const u8*)memchr(p, '\n', (size_t)(ls->src.end - p));
        p = nl ? nl : ls->src.end;
        continue;
      }

      case '\n':
        if (ls->pos.interp_sp) {
          lex_error(ls, p, "Newlines aren't allowed inside string interpolation.");
        }
        if (ls->pos.bracket_depth) {
          ++p;
          continue;
        }
        lex_layout(ls, t, p);
        return;

      case 0:
        if (p >= ls->src.end) {
          lex_eof(ls, t);
          return;
        }
        lex_error(ls, p, "Source contains a NUL byte.");

      case '(':
        OPEN(TK_LPAREN);
      case '[':
        OPEN(TK_LSQUARE);
      case '{':
        OPEN(TK_LBRACE);
      case ']':
        CLOSE(TK_RSQUARE);
      case '@':
        // A lone '@' is left for decorators.
        if (p[1] == '[') {
          ++ls->pos.bracket_depth;
          TOK(TK_AT_LSQUARE, 2);
        }
        lex_error(ls, p, "Unexpected character '@'.");
      case '}':
        if (lex_interp_close(ls)) {
          ls->pos.p = lex_string(ls, t, p, /*cont=*/true);
          return;
        }
        CLOSE(TK_RBRACE);
      case ')':
        if (lex_interp_close(ls)) {
          ls->pos.p = lex_string(ls, t, p, /*cont=*/true);
          return;
        }
        CLOSE(TK_RPAREN);

      case ',':
        TOK(TK_COMMA, 1);
      case ':':
        TOK(TK_COLON, 1);
      case '~':
        TOK(TK_TILDE, 1);
      case '.':
        if (IS(p[1], C_DIGIT)) {
          lex_error(ls, p, "Float literal needs a digit before '.'.");
        }
        TOK(TK_DOT, 1);

      case '+':
        if (p[1] == '=') {
          TOK(TK_PLUSEQ, 2);
        }
        TOK(TK_PLUS, 1);
      case '-':
        if (p[1] == '=') {
          TOK(TK_MINUSEQ, 2);
        }
        TOK(TK_MINUS, 1);
      case '*':
        if (p[1] == '=') {
          TOK(TK_STAREQ, 2);
        }
        TOK(TK_STAR, 1);
      case '/':
        if (p[1] == '=') {
          TOK(TK_SLASHEQ, 2);
        }
        TOK(TK_SLASH, 1);
      case '%':
        if (p[1] == '=') {
          TOK(TK_PERCENTEQ, 2);
        }
        TOK(TK_PERCENT, 1);
      case '&':
        if (p[1] == '=') {
          TOK(TK_AMPEQ, 2);
        }
        TOK(TK_AMP, 1);
      case '|':
        if (p[1] == '=') {
          TOK(TK_PIPEEQ, 2);
        }
        TOK(TK_PIPE, 1);
      case '^':
        if (p[1] == '=') {
          TOK(TK_CARETEQ, 2);
        }
        TOK(TK_CARET, 1);
      case '=':
        if (p[1] == '=') {
          TOK(TK_EQEQ, 2);
        }
        TOK(TK_EQ, 1);
      case '!':
        if (p[1] == '=') {
          TOK(TK_NE, 2);
        }
        if (p[1] == '[') {
          ++ls->pos.bracket_depth;
          TOK(TK_BANG_LSQUARE, 2);
        }
        lex_error(ls, p, "Unexpected '!'. Use 'not' for logical negation.");
      case '<':
        if (p[1] == '<') {
          if (p[2] == '=') {
            TOK(TK_SHLEQ, 3);
          }
          TOK(TK_SHL, 2);
        }
        if (p[1] == '=') {
          TOK(TK_LE, 2);
        }
        TOK(TK_LT, 1);
      case '>':
        if (p[1] == '>') {
          if (p[2] == '=') {
            TOK(TK_SHREQ, 3);
          }
          TOK(TK_SHR, 2);
        }
        if (p[1] == '=') {
          TOK(TK_GE, 2);
        }
        TOK(TK_GT, 1);

      case '"':
        if (p[1] == '"' && p[2] == '"') {
          ls->pos.p = lex_raw_string(ls, t, p);
          return;
        }
        ls->pos.p = lex_string(ls, t, p, /*cont=*/false);
        return;

      case '$':
        ls->pos.p = lex_protocol(ls, t, p);
        return;

      case '\'':
        ls->pos.p = lex_codepoint(ls, t, p);
        return;

      case '0':
      case '1':
      case '2':
      case '3':
      case '4':
      case '5':
      case '6':
      case '7':
      case '8':
      case '9':
        ls->pos.p = lex_number(ls, t, p);
        return;

      default:
        if (IS(*p, C_IDSTART)) {  // identifier or keyword
          const u8* s = p;
          for (;;) {
            ++p;
            if (!IS(*p, C_IDCHAR)) {
              break;
            }
          }
          u32 len = (u32)(p - s);
          u32 idx = intern(ls->ctx, s, len, hash_ident(s, len), 0);
          t->kind = ls->ctx->names.items[idx].kind;
          t->loc = lex_loc(ls, s);
          t->v.name = (NameId){idx};
          ls->pos.p = p;
          return;
        }
        if (*p >= 0x20 && *p < 0x7f) {
          lex_error(ls, p, "Unexpected character '%c'.", *p);
        }
        lex_error(ls, p, "Unexpected byte 0x%02x.", *p);
    }
  }
}

// Checkpoints

void lex_mark(const LexState* ls, LexPos* mark) {
  *mark = ls->pos;
}

// The current token is lexed before the mark is taken, so if it started an
// interpolation, the stack entry it pushed may have been popped since. Nothing
// is pushed for a $name.
void lex_rewind(LexState* ls, const LexPos* mark) {
  ls->pos = *mark;
  TokenKind k = (TokenKind)mark->t.kind;
  if ((k == TK_STRING_BEGIN || k == TK_STRING_MID) && mark->pending != LEX_PENDING_INTERP_NAME) {
    ls->interp_stack[mark->interp_sp - 1] = mark->bracket_depth - 1;
  }
}

// Fields added to LexPos also need to be compared below.
static_assert(sizeof(LexPos) == 40, "unexpected LexPos size");

bool lex_same_pos_for_testing(const LexState* ls, const LexPos* a, const LexPos* b) {
  if (a->p != b->p || a->indent != b->indent || a->pending != b->pending ||
      a->bracket_depth != b->bracket_depth || a->interp_sp != b->interp_sp) {
    return false;
  }
  const Token* ta = &a->t;
  const Token* tb = &b->t;
  if (ta->kind != tb->kind || ta->flags != tb->flags || ta->loc.u != tb->loc.u) {
    return false;
  }
  // Only the union member that the kind uses is compared, because the rest is
  // left over from earlier tokens.
  switch (ta->kind) {
    case TK_NAME:
    case TK_TYPENAME:
    case TK_TYPEPARAM:
    case TK_PROTOCOL:
      return ta->v.name.u == tb->v.name.u;
    case TK_INTLIT:
    case TK_FLOATLIT:
    case TK_CODEPOINTLIT:
      return ta->v.i == tb->v.i;
    case TK_STRING:
    case TK_STRING_BEGIN:
    case TK_STRING_MID:
    case TK_STRING_END: {
      u32 alen, blen;
      const u8* as = lex_str(ls, ta, &alen);
      const u8* bs = lex_str(ls, tb, &blen);
      return alen == blen && memcmp(as, bs, alen) == 0;
    }
    default:
      return ta->kind < TK_FIRST_KEYWORD || ta->v.name.u == tb->v.name.u;
  }
}
