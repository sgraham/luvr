#include "luvr.h"

static_assert(LUVC_PADDING == LEX_PADDING, "LUVC_PADDING doesn't match LEX_PADDING");

static u8* luvc_load_file(void* user, const char* path, size_t* len) {
  const LuvcOptions* opts = (const LuvcOptions*)user;
  return opts->load_file(opts->user, path, len);
}

static void luvc_il_text(void* user, const char* text, size_t len) {
  const LuvcOptions* opts = (const LuvcOptions*)user;
  opts->on_il_text(opts->user, text, len);
}

static void luvc_on_func(Ctx* ctx, const IlFunc* f, const u8* src) {
  // Data is printed before the first function that can refer to it.
  if (ctx->data_printed < ctx->data.num) {
    for (; ctx->data_printed < ctx->data.num; ++ctx->data_printed) {
      il_dump_data(ctx, ctx->data_printed, luvc_il_text, ctx->user);
    }
    luvc_il_text(ctx->user, "\n", 1);
  }
  il_dump(f, src, luvc_il_text, ctx->user);
  luvc_il_text(ctx->user, "\n", 1);
}

static void luvc_on_func_obj(Ctx* ctx, const IlFunc* f, const u8* src) {
  (void)src;
  x64_func(ctx, f);
}

static void luvc_on_agg(Ctx* ctx, AggId agg) {
#if 0
  if (name.u) {
    luvc_il_text(ctx->user, "; ", 2);
    luvc_il_text(ctx->user, (const char*)lex_name(ctx, name)->str, lex_name(ctx, name)->len);
    luvc_il_text(ctx->user, "\n", 1);
  }
#endif
  il_dump_agg(ctx, agg.u, luvc_il_text, ctx->user);
  luvc_il_text(ctx->user, "\n", 1);
}

static void luvc_report(const LuvcOptions* opts,
                        LuvcDiagnosticKind kind,
                        const Diagnostic* d,
                        const char* file) {
  LuvcDiagnostic out = {.kind = kind, .msg = d->msg, .file = file};
  diagnostic_location(d, &out.line, &out.col);
  if (out.line) {
    // The buffer is padded with 0s, so the scan for the end of the line stops
    // even when the location is on the last line.
    const u8* bol = d->src + d->loc.u - (out.col - 1);
    const u8* eol = bol;
    while (*eol != '\n' && *eol != '\r' && *eol != 0) {
      ++eol;
    }
    out.line_text = bol;
    out.line_len = (u32)(eol - bol);
  }
  opts->on_diagnostic(opts->user, &out);
}

bool luvc_compile(const LuvcOptions* opts, const char* path) {
  Ctx ctx;
  if (!ctx_init(&ctx)) {
    Diagnostic oom = {.msg = "Out of memory."};
    luvc_report(opts, LUVC_ERROR, &oom, path);
    return false;
  }
  ctx.load_file = luvc_load_file;
  ctx.user = (void*)opts;
  if (opts->output == LUVC_OUTPUT_COMPILE_TO_IL) {
    ctx.on_func = luvc_on_func;
    ctx.on_agg = luvc_on_agg;
  }
  if (opts->output == LUVC_OUTPUT_OBJECT) {
    ctx.on_func = luvc_on_func_obj;
  }
  ctx.no_ssa_pass = opts->no_ssa_pass;
  jmp_buf jb;
  ctx.on_error = &jb;
  if (setjmp(jb)) {
    luvc_report(opts, LUVC_ERROR, &ctx.err, ctx.err.file ? ctx.err.file : path);
    if (ctx.err_note.src) {
      luvc_report(opts, LUVC_NOTE, &ctx.err_note, ctx.err_note.file);
    }
    ctx_free(&ctx);
    return false;
  }
  if (opts->output != LUVC_OUTPUT_PARSE_ONLY) {
    parse_file_emit(&ctx, path);
  } else {
    parse_file(&ctx, path);
  }
  if (opts->output == LUVC_OUTPUT_OBJECT) {
    coff_write(&ctx, opts->on_obj_bytes, opts->user);
  }
  ctx_free(&ctx);
  return true;
}
