// libFuzzer target for the front end, built by `m f` (Linux only). Each input
// is the root module of a program, and is parsed with checking and then again
// with emission. Inputs that found bugs are kept in test/fuzz.

#include "luvr.h"

#define FUZZ_PATH "fuzz.luv"

static const u8* fuzz_data;
static size_t fuzz_size;

// Imports of anything other than the root fail, so that the result only
// depends on the input.
static u8* fuzz_load_file(const char* path, size_t* len) {
  if (strcmp(path, FUZZ_PATH) != 0) {
    return NULL;
  }
  u8* buf = (u8*)malloc(fuzz_size + LEX_PADDING);
  if (!buf) {
    return NULL;
  }
  memcpy(buf, fuzz_data, fuzz_size);
  memset(buf + fuzz_size, 0, LEX_PADDING);
  *len = fuzz_size;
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

int LLVMFuzzerTestOneInput(const u8* data, size_t size) {
  fuzz_data = data;
  fuzz_size = size;
  fuzz_parse(parse_file);
  fuzz_parse(parse_file_emit);
  return 0;
}
