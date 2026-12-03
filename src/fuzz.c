// libFuzzer target for the front end, built by `m f` (Linux only). Each input
// is a program, and is parsed with checking and then again with emission. The
// whole input is also lexed on its own to check rewinding at every bracket.
// Inputs that found bugs are kept in test/fuzz.
//
// An input can hold several modules. A line starting with FUZZ_MARKER starts
// the file named by the rest of the line, which continues up to the next
// marker. Everything before the first marker is the root module. The markers
// are comments, so an input with a single module is an ordinary source file.

#include "luvr.h"

#define FUZZ_PATH "fuzz.luv"
#define FUZZ_MARKER "#=== "

static const u8* fuzz_data;
static size_t fuzz_size;

// Returns the first marker at or after pos, which is at the start of a line,
// or end if there isn't one.
static const u8* fuzz_next_marker(const u8* pos, const u8* end) {
  size_t marker_len = strlen(FUZZ_MARKER);
  for (;;) {
    if ((size_t)(end - pos) >= marker_len && memcmp(pos, FUZZ_MARKER, marker_len) == 0) {
      return pos;
    }
    const u8* nl = (const u8*)memchr(pos, '\n', (size_t)(end - pos));
    if (!nl) {
      return end;
    }
    pos = nl + 1;
  }
}

// Returns the start of the line after pos, or end.
static const u8* fuzz_next_line(const u8* pos, const u8* end) {
  const u8* nl = (const u8*)memchr(pos, '\n', (size_t)(end - pos));
  return nl ? nl + 1 : end;
}

// Files are only found in the input, so that the result only depends on the
// input. The first marker for a path is used if there are several.
static u8* fuzz_load_file(const char* path, size_t* len) {
  const u8* end = fuzz_data + fuzz_size;
  const u8* start = NULL;
  if (strcmp(path, FUZZ_PATH) == 0) {
    start = fuzz_data;
  } else {
    size_t path_len = strlen(path);
    for (const u8* m = fuzz_next_marker(fuzz_data, end); m < end;) {
      const u8* name = m + strlen(FUZZ_MARKER);
      const u8* line_end = fuzz_next_line(name, end);
      size_t name_len = (size_t)(line_end - name);
      if (name_len > 0 && line_end[-1] == '\n') {
        --name_len;
      }
      if (name_len == path_len && memcmp(name, path, path_len) == 0) {
        start = line_end;
        break;
      }
      m = fuzz_next_marker(line_end, end);
    }
    if (!start) {
      return NULL;
    }
  }
  size_t size = (size_t)(fuzz_next_marker(start, end) - start);
  u8* buf = (u8*)malloc(size + LEX_PADDING);
  if (!buf) {
    return NULL;
  }
  memcpy(buf, start, size);
  memset(buf + size, 0, LEX_PADDING);
  *len = size;
  return buf;
}

static void fuzz_parse(void (*parse)(Ctx* ctx, const char* path)) {
  Ctx ctx;
  if (!ctx_init(&ctx)) {
    abort();
  }
  ctx.load_file = fuzz_load_file;
  jmp_buf jb;
  ctx.on_error = &jb;
  if (!setjmp(jb)) {
    parse(&ctx, FUZZ_PATH);
  }
  ctx_free(&ctx);
}

static void fuzz_lex_past_close(LexState* ls, u32 depth) {
  for (;;) {
    lex_next(ls);
    if (ls->pos.bracket_depth < depth || ls->pos.t.kind == TK_EOS) {
      break;
    }
  }
}

// ls has just opened a bracket. Lexing past its close, rewinding, and lexing
// past it again has to reach the same state. It's rewound to the bracket
// afterwards so that the brackets nested inside are also checked.
static void fuzz_check_rewind(LexState* ls) {
  u32 depth = ls->pos.bracket_depth;
  LexPos mark, first;
  lex_mark(ls, &mark);
  fuzz_lex_past_close(ls, depth);
  lex_mark(ls, &first);
  lex_rewind(ls, &mark);
  fuzz_lex_past_close(ls, depth);
  if (!lex_same_pos_for_testing(ls, &first, &ls->pos)) {
    fprintf(stderr, "Lexing again after rewinding gave a different state.\n");
    abort();
  }
  lex_rewind(ls, &mark);
}

static void fuzz_lex_rewinds(void) {
  Ctx ctx;
  if (!ctx_init(&ctx)) {
    abort();
  }
  u8* buf = (u8*)malloc(fuzz_size + LEX_PADDING);
  if (!buf) {
    abort();
  }
  memcpy(buf, fuzz_data, fuzz_size);
  memset(buf + fuzz_size, 0, LEX_PADDING);
  jmp_buf jb;
  ctx.on_error = &jb;
  if (!setjmp(jb)) {
    FileBuf src = {FUZZ_PATH, buf, buf + fuzz_size, /*is_static=*/false};
    LexState ls;
    lex_init(&ls, &ctx, &src);
    for (;;) {
      lex_next(&ls);
      TokenKind kind = ls.pos.t.kind;
      if (kind == TK_EOS) {
        break;
      }
      // Not at a \(, because lexing past its ')' closes the interpolation,
      // and a mark can't be restored after that.
      if (kind == TK_LPAREN || kind == TK_LSQUARE || kind == TK_AT_LSQUARE || kind == TK_LBRACE) {
        fuzz_check_rewind(&ls);
      }
    }
  }
  // Interned names can point into buf.
  ctx_free(&ctx);
  free(buf);
}

int LLVMFuzzerTestOneInput(const u8* data, size_t size) {
  fuzz_data = data;
  fuzz_size = size;
  fuzz_parse(parse_file);
  fuzz_parse(parse_file_emit);
  fuzz_lex_rewinds();
  return 0;
}
