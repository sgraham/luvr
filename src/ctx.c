#include "luvr.h"

bool ctx_init(Ctx* ctx) {
  memset(ctx, 0, sizeof(*ctx));
  // Running out of memory is reported with ctx_error(), which needs somewhere
  // to return to before the caller sets on_error.
  jmp_buf jb;
  ctx->on_error = &jb;
  if (setjmp(jb)) {
    ctx_free(ctx);
    return false;
  }
  lex_intern_init(ctx);
  namemap_init(ctx, &ctx->module_ids, 16);
  ctx->on_error = NULL;
  return true;
}

void ctx_free(Ctx* ctx) {
  hashtable_free(&ctx->name_table);
  free(ctx->names.items);
  for (u32 i = 0; i < ctx->name_bufs.num; ++i) {
    free(ctx->name_bufs.items[i]);
  }
  free(ctx->name_bufs.items);
  free(ctx->strs.items);
  free(ctx->strbytes.items);
  free(ctx->ssa.out.items);
  free(ctx->ssa.map.items);
  free(ctx->ssa.slot_to_promoted_slot.items);
  free(ctx->ssa.blockvals.items);
  free(ctx->ssa.last_phi.items);
  free(ctx->ssa.lookup_worklist.items);
  free(ctx->ssa.scratch_phi_values.items);
  free(ctx->ssa.num_uses.items);
  free(ctx->ssa.crosses_blocks.items);
  free(ctx->ssa.calls.items);
  free(ctx->syms.items);
  free(ctx->data.items);
  free(ctx->databytes.items);
  free(ctx->relocs.items);
  free(ctx->aggs.items);
  free(ctx->obj.text.items);
  free(ctx->obj.text_relocs.items);
  free(ctx->obj.funcs.items);
  free(ctx->x64.code);
  free(ctx->x64.relocs.items);
  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    free(ctx->coff.sections[i].relocs.items);
  }
  free(ctx->coff.data_offs.items);
  free(ctx->coff.name.items);
  free(ctx->coff.symbols.items);
  free(ctx->coff.strings.items);
  free(ctx->coff.sym_indexes.items);
  for (u32 i = 0; i < ctx->modules.num; ++i) {
    Module* m = ctx->modules.items[i];
    namemap_free(&m->globals);
    namemap_free(&m->imports);
    free((void*)m->src.filename);
    free(m);
  }
  free(ctx->modules.items);
  namemap_free(&ctx->module_ids);
  memset(ctx, 0, sizeof(*ctx));
}

SymId ctx_sym_add(Ctx* ctx, NameId name, const Module* module) {
  *vec_push(ctx, &ctx->syms) = (Sym){name, {SYM_NO_RECEIVER}, module, {SYM_NO_PARENT}};
  return (SymId){ctx->syms.num - 1};
}

SymId ctx_method_sym_add(Ctx* ctx, NameId receiver, NameId name, const Module* module) {
  *vec_push(ctx, &ctx->syms) = (Sym){name, receiver, module, {SYM_NO_PARENT}};
  return (SymId){ctx->syms.num - 1};
}

SymId ctx_nested_sym_add(Ctx* ctx, SymId parent, NameId name) {
  *vec_push(ctx, &ctx->syms) = (Sym){name, {SYM_NO_RECEIVER}, NULL, parent};
  return (SymId){ctx->syms.num - 1};
}

const char* ctx_err_str(Ctx* ctx, const char* fmt, ...) {
  ASSERT(ctx->err_scratch_used <= sizeof(ctx->err_scratch));
  size_t avail = sizeof(ctx->err_scratch) - ctx->err_scratch_used;
  char* s = ctx->err_scratch + ctx->err_scratch_used;
  va_list ap;
  va_start(ap, fmt);
  int len = vsnprintf(s, avail, fmt, ap);
  va_end(ap);
  // A string that didn't fit isn't kept, so err_scratch_used only ever grows
  // by a complete string and its terminator.
  if (len < 0 || (size_t)len >= avail) {
    return "<out of error string space>";
  }
  ctx->err_scratch_used += (u32)len + 1;
  return s;
}

void ctx_error(Ctx* ctx, const char* file, const u8* src, SrcLoc loc, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(ctx->err.msg, sizeof(ctx->err.msg), fmt, ap);
  va_end(ap);
  ctx->err_scratch_used = 0;
  ctx->err.file = file;
  ctx->err.src = src;
  ctx->err.loc = loc;
  longjmp(*ctx->on_error, 1);
}

static NORETURN void ctx_out_of_memory(Ctx* ctx) {
  ctx_error(ctx, NULL, NULL, (SrcLoc){0}, "Out of memory.");
}

void* ctx_calloc(Ctx* ctx, size_t num, size_t size) {
  void* mem = calloc(num, size);
  if (!mem) {
    ctx_out_of_memory(ctx);
  }
  return mem;
}

void* ctx_realloc(Ctx* ctx, void* mem, size_t size) {
  mem = realloc(mem, size);
  if (!mem) {
    ctx_out_of_memory(ctx);
  }
  return mem;
}

static void src_location(const u8* buf, SrcLoc loc, u32* line, u32* col) {
  u32 ln = 1;
  const u8* bol = buf;
  for (const u8* p = buf; p < buf + loc.u; ++p) {
    if (*p == '\n') {
      ++ln;
      bol = p + 1;
    }
  }
  *line = ln;
  *col = (u32)(buf + loc.u - bol) + 1;
}

void diagnostic_location(const Diagnostic* d, u32* line, u32* col) {
  if (!d->src) {
    *line = *col = 0;
    return;
  }
  src_location(d->src, d->loc, line, col);
}

void ctx_error_unclosed(const LexState* ls,
                        TokenKind what,
                        TokenKind who,
                        SrcLoc who_loc,
                        const char* found) {
  u32 who_line, cur_line, col;
  src_location(ls->src.buf, who_loc, &who_line, &col);
  src_location(ls->src.buf, ls->pos.t.loc, &cur_line, &col);
  if (who_line == cur_line) {
    ctx_error(ls->ctx, ls->src.filename, ls->src.buf, ls->pos.t.loc, "Expected '%s', found %s.",
              tok_kind_name(what), found);
  }
  ctx_error(ls->ctx, ls->src.filename, ls->src.buf, ls->pos.t.loc,
            "Expected '%s' (to close '%s' at line %u), found %s.", tok_kind_name(what),
            tok_kind_name(who), who_line, found);
}

void hashtable_init(Ctx* ctx, HashTable* t, u32 cap) {
  t->slots = (HashSlot*)ctx_calloc(ctx, cap, sizeof(HashSlot));
  t->num = 0;
  t->mask = cap - 1;
}

void hashtable_free(HashTable* t) {
  free(t->slots);
  memset(t, 0, sizeof(*t));
}

void hashtable_clear(HashTable* t) {
  memset(t->slots, 0, ((size_t)t->mask + 1) * sizeof(HashSlot));
  t->num = 0;
}

static void hashtable_grow(Ctx* ctx, HashTable* t) {
  u32 mask = t->mask * 2 + 1;
  // Testing whether each slot is empty is unpredictable at half load. Instead,
  // empty slots are all copied to an extra slot after the end, which stays
  // empty.
  HashSlot* grown = (HashSlot*)ctx_calloc(ctx, (size_t)mask + 2, sizeof(HashSlot));
  for (u32 j = 0; j <= t->mask; ++j) {
    HashSlot s = t->slots[j];
    u32 i = s.tag != 0 ? s.tag & mask : mask + 1;
    while (grown[i].tag != 0) {
      i = (i + 1) & mask;
    }
    grown[i] = s;
  }
  free(t->slots);
  t->slots = grown;
  t->mask = mask;
}

void hashtable_insert(Ctx* ctx, HashTable* t, HashSlot* s, u32 tag, u32 val) {
  ASSERT(s->tag == 0 && tag != 0);
  s->tag = tag;
  s->val = val;
  if (++t->num * 2 > t->mask + 1) {
    hashtable_grow(ctx, t);
  }
}

void namemap_set(Ctx* ctx, NameMap* m, NameId name, u32 val) {
  u32 tag = name.u + 1;
  HashSlot* s = hashtable_first(&m->table, tag);
  if (s->tag != 0) {
    s->val = val;
    return;
  }
  hashtable_insert(ctx, &m->table, s, tag, val);
}

void* vec_grow_(Ctx* ctx, void* v, u32* cap, size_t need, size_t elem_size) {
  size_t c = *cap ? (size_t)*cap * 2 : 16;
  while (c < need) {
    c *= 2;
  }
  if (c > UINT32_MAX) {
    if (need > UINT32_MAX) {
      ctx_out_of_memory(ctx);
    }
    c = UINT32_MAX;
  }
  *cap = (u32)c;
  return ctx_realloc(ctx, v, c * elem_size);
}
