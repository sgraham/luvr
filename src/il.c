#include "luvr.h"

const char* const il_op_names[] = {
#define IL_NAME_(name, a, b, has_result) #name,
    IL_OPS(IL_NAME_)
#undef IL_NAME_
};

const u8 il_op_operands[][2] = {
#define IL_OPERANDS_(name, a, b, has_result) {OPND_##a, OPND_##b},
    IL_OPS(IL_OPERANDS_)
#undef IL_OPERANDS_
};

const bool il_op_has_result[] = {
#define IL_HAS_RESULT_(name, a, b, has_result) has_result,
    IL_OPS(IL_HAS_RESULT_)
#undef IL_HAS_RESULT_
};

static const char* const il_type_names[] = {
    [IT_VOID] = "void",  //
    [IT_I8] = "i8",      //
    [IT_U8] = "u8",      //
    [IT_I16] = "i16",    //
    [IT_U16] = "u16",    //
    [IT_I32] = "i32",    //
    [IT_I64] = "i64",    //
    [IT_F32] = "f32",    //
    [IT_F64] = "f64",    //
    [IT_SYM] = "sym",    //
    [IT_DATA] = "data",  //
    [IT_AGG] = "agg",    //
};

void il_init(IlFunc* f, Ctx* ctx) {
  memset(f, 0, sizeof(*f));
  f->ctx = ctx;
  hashtable_init(ctx, &f->const_map, 64);
  *vec_push(ctx, &f->loops) = (IlLoop){0};
  *vec_push(ctx, &f->loop_stores) = (IlLoopStore){0};
}

void il_free(IlFunc* f) {
  free(f->ins.items);
  free(f->consts.items);
  free(f->const_types.items);
  hashtable_free(&f->const_map);
  free(f->blocks.items);
  free(f->edges.items);
  free(f->preds.items);
  free(f->loops.items);
  free(f->loop_stores.items);
  free(f->slots.items);
  free(f->source_pos.items);
  memset(f, 0, sizeof(*f));
}

void il_reset(IlFunc* f, SymId sym, IlType ret) {
  f->sym = sym;
  f->ret = ret;
  f->ret_agg = (AggId){AGG_NONE};
  f->ins.num = 0;
  f->consts.num = 0;
  f->const_types.num = 0;
  hashtable_clear(&f->const_map);
  f->blocks.num = 0;
  f->cur_block = (BlockId){0};
  f->edges.num = 0;
  f->preds.num = 0;
  f->loops.num = 1;
  f->loop_stores.num = 1;
  f->cur_loop = 0;
  f->slots.num = 0;
  f->source_pos.num = 0;
  f->trap_block = (BlockId){0};
}

static NORETURN void il_error_too_large(IlFunc* f) {
  ctx_error(f->ctx, NULL, NULL, (SrcLoc){0}, "Function too large.");
}

#if BUILD_DEBUG
// Returns the slot that r is the address of, or UINT32_MAX if r isn't a SLOT.
static u32 il_slot_of_addr_debug(const IlFunc* f, Ref r) {
  if (!(r & REF_INS) || ins_op(f->ins.items[r & ~REF_INS]) != OP_SLOT) {
    return UINT32_MAX;
  }
  return ins_a(f->ins.items[r & ~REF_INS]);
}

// A STORE of a slot's type straight to the slot has to go through
// il_slot_store(), so that the slot is on the stored list of each loop it's
// in.
static void il_check_not_slot_store_debug(const IlFunc* f, IlOp op, IlType ty, Ref b) {
  if (op != OP_STORE) {
    return;
  }
  u32 slot = il_slot_of_addr_debug(f, b);
  ASSERT((slot == UINT32_MAX || f->slots.items[slot].type != ty) &&
         "a store to a slot should use il_slot_store()");
}
#endif

static Ref il_append(IlFunc* f, IlOp op, IlType ty, Ref a, Ref b) {
  if (f->ins.num >= REF_INS) {
    il_error_too_large(f);
  }
  // A function starts with a block, and a terminator has to be the last
  // instruction of its block, so that the edges recorded for the block match
  // its instructions.
  ASSERT(op == OP_BLOCK ||
         (f->ins.num > 0 && !il_op_never_falls_through(ins_op(f->ins.items[f->ins.num - 1]))));
  *vec_push(f->ctx, &f->ins) = ins_make(op, ty, a, b);
  return REF_INS | (f->ins.num - 1);
}

Ref il_emit(IlFunc* f, IlOp op, IlType ty, Ref a, Ref b) {
#if BUILD_DEBUG
  il_check_not_slot_store_debug(f, op, ty, b);
#endif
  return il_append(f, op, ty, a, b);
}

static Ref il_const(IlFunc* f, IlType ty, u64 v) {
  // Constants are interned so that each value and type has only one Ref. Then
  // operands can be compared by Ref alone, both when looking for common
  // subexpressions and when folding.
  u32 tag = hashtable_tag_of_key(v ^ ty);
  HashSlot* s;
  hashtable_find(&f->const_map, tag, s,
                 f->consts.items[s->val] == v && f->const_types.items[s->val] == ty);
  if (s->tag != 0) {
    return s->val + 1;
  }
  if (f->consts.num >= REF_UNDEF - 1) {
    il_error_too_large(f);
  }
  u32 idx = f->consts.num;
  *vec_push(f->ctx, &f->consts) = v;
  *vec_push(f->ctx, &f->const_types) = (u8)ty;
  hashtable_insert(f->ctx, &f->const_map, s, tag, idx);
  return idx + 1;
}

Ref il_const_int(IlFunc* f, IlType ty, u64 v) {
  ASSERT(ty == IT_I32 || ty == IT_I64);
  if (ty == IT_I32) {
    v = (u64)(int32_t)v;
  }
  return il_const(f, ty, v);
}

Ref il_const_float(IlFunc* f, IlType ty, double v) {
  ASSERT(ty == IT_F32 || ty == IT_F64);
  return il_const(f, ty, float_bits(v, /*is_f32=*/ty == IT_F32));
}

Ref il_const_sym(IlFunc* f, SymId sym) {
  return il_const(f, IT_SYM, sym.u);
}

Ref il_const_data(IlFunc* f, DataId data) {
  return il_const(f, IT_DATA, data.u);
}

DataId il_data_add(Ctx* ctx,
                   const u8* s,
                   u32 len,
                   u32 align,
                   bool writable,
                   const IlReloc* relocs,
                   u32 num_relocs) {
  *vec_push(ctx, &ctx->data) = (IlData){.off = ctx->databytes.num,
                                        .len = len,
                                        .align = align,
                                        .relocs_first = ctx->relocs.num,
                                        .relocs_num = num_relocs,
                                        .writable = writable};
  if (len != 0) {
    vec_reserve(ctx, &ctx->databytes, len);
    memcpy(&ctx->databytes.items[ctx->databytes.num], s, len);
    ctx->databytes.num += len;
  }
  if (num_relocs != 0) {
    vec_reserve(ctx, &ctx->relocs, num_relocs);
    // The copy is kept in order of offset, which the dumper and the overlap
    // check need. There are only a few, so an insertion sort is enough.
    IlReloc* dst = &ctx->relocs.items[ctx->relocs.num];
    for (u32 i = 0; i < num_relocs; ++i) {
      ASSERT(relocs[i].off + IL_RELOC_SIZE <= len);
      ASSERT(memcmp(&s[relocs[i].off], (const u8[IL_RELOC_SIZE]){0}, IL_RELOC_SIZE) == 0);
      u32 j = i;
      for (; j > 0 && dst[j - 1].off > relocs[i].off; --j) {
        dst[j] = dst[j - 1];
      }
      dst[j] = relocs[i];
    }
    for (u32 i = 1; i < num_relocs; ++i) {
      ASSERT(dst[i].off >= dst[i - 1].off + IL_RELOC_SIZE);
    }
    ctx->relocs.num += num_relocs;
  }
  return (DataId){ctx->data.num - 1};
}

DataId il_data_add_zero(Ctx* ctx, u32 len, u32 align, bool writable) {
  *vec_push(ctx, &ctx->data) = (IlData){.len = len,
                                        .align = align,
                                        .relocs_first = ctx->relocs.num,
                                        .writable = writable,
                                        .zero = true};
  return (DataId){ctx->data.num - 1};
}

Ref il_call(IlFunc* f, IlType ty, Ref callee, const Ref* args, u32 n) {
  Ref call = il_emit(f, OP_CALL, ty, callee, n);
  for (u32 i = 0; i < n; i += 2) {
    il_emit(f, OP_EXT, IT_VOID, args[i], i + 1 < n ? args[i + 1] : 0);
  }
  return call;
}

Ref il_call_env(IlFunc* f, IlType ty, Ref callee, Ref env, const Ref* args, u32 n) {
  Ref call = il_emit(f, OP_CALLENV, ty, callee, n + 1);
  il_emit(f, OP_EXT, IT_VOID, env, n > 0 ? args[0] : 0);
  for (u32 i = 1; i < n; i += 2) {
    il_emit(f, OP_EXT, IT_VOID, args[i], i + 1 < n ? args[i + 1] : 0);
  }
  return call;
}

void il_copy(IlFunc* f, Ref dst, Ref src, AggId agg) {
  il_emit(f, OP_COPY, IT_VOID, dst, src);
  il_emit(f, OP_EXTAGG, IT_VOID, agg.u, 0);
}

Ref il_alloc(IlFunc* f, bool zeroed, Ref count, u64 size, u64 align) {
  Ref r = il_emit(f, OP_ALLOC, IT_I64, count, zeroed);
  il_emit(f, OP_EXT, IT_VOID, il_const_int(f, IT_I64, size), il_const_int(f, IT_I64, align));
  return r;
}

void il_alloc_set_count(IlFunc* f, Ref alloc, Ref count) {
  Ins* ins = &f->ins.items[alloc & ~REF_INS];
  ASSERT(ins_op(*ins) == OP_ALLOC);
  *ins = ins_make(OP_ALLOC, ins_type(*ins), count, ins_b(*ins));
}

BlockId il_block_declare(IlFunc* f) {
  // Block numbers are stored in an operand, so they have to be below REF_INS.
  if (f->blocks.num >= REF_INS) {
    il_error_too_large(f);
  }
  *vec_push(f->ctx, &f->blocks) = (IlBlock){.start = IL_BLOCK_UNSTARTED};
  return (BlockId){f->blocks.num - 1};
}

static void il_edge_add(IlFunc* f, BlockId to) {
  *vec_push(f->ctx, &f->edges) = (IlEdge){f->cur_block, to};
}

void il_block_start(IlFunc* f, BlockId b) {
  ASSERT(f->blocks.items[b.u].start == IL_BLOCK_UNSTARTED);
  // The block before continues into b unless it ended in a terminator. A BR
  // continues into the next block when it isn't taken.
  if (f->ins.num > 0 && !il_op_never_falls_through(ins_op(f->ins.items[f->ins.num - 1]))) {
    il_edge_add(f, b);
  }
  f->blocks.items[b.u].start = f->ins.num;
  f->cur_block = b;
  il_emit(f, OP_BLOCK, IT_VOID, b.u, 0);
}

void il_jump(IlFunc* f, BlockId b) {
  il_edge_add(f, b);
  il_emit(f, OP_JMP, IT_VOID, b.u, 0);
}

void il_branch(IlFunc* f, Ref cond, BlockId b) {
  il_edge_add(f, b);
  il_emit(f, OP_BR, IT_VOID, cond, b.u);
  il_block_start(f, il_block_declare(f));
}

void il_check(IlFunc* f, Ref ok) {
  if (f->trap_block.u == 0) {
    ASSERT(f->blocks.num > 0 && "should already have a block");
    f->trap_block = il_block_declare(f);
  }
  il_branch(f, ok, f->trap_block);
}

// Starts the block that failed checks trap in, if there were any. It's after
// the function's last instruction, so that it's out of the way of the code
// that runs.
static void il_end_checks(IlFunc* f) {
  if (f->trap_block.u != 0) {
    il_block_start(f, f->trap_block);
    il_emit(f, OP_TRAP, IT_VOID, 0, 0);
  }
}

// Sorts the edges into each block's predecessors.
static void il_build_preds(IlFunc* f) {
  for (u32 i = 0; i < f->edges.num; ++i) {
    IlEdge edge = f->edges.items[i];
    f->blocks.items[edge.to.u].num_preds++;
  }
  u32 first = 0;
  for (u32 i = 0; i < f->blocks.num; ++i) {
    IlBlock* block = &f->blocks.items[i];
    block->preds_first = first;
    first += block->num_preds;
    block->num_preds = 0;
  }
  vec_reserve(f->ctx, &f->preds, f->edges.num);
  f->preds.num = f->edges.num;
  for (u32 i = 0; i < f->edges.num; ++i) {
    IlEdge edge = f->edges.items[i];
    IlBlock* to = &f->blocks.items[edge.to.u];
    f->preds.items[to->preds_first + to->num_preds++] = edge.from;
  }
}

void il_loop_begin(IlFunc* f, BlockId header) {
  *vec_push(f->ctx, &f->loops) = (IlLoop){.parent = f->cur_loop, .header = header};
  f->cur_loop = f->loops.num - 1;
  il_block_start(f, header);
  f->blocks.items[header.u].loop = f->cur_loop;
}

void il_loop_move_header(IlFunc* f, BlockId old_header, BlockId header) {
  f->blocks.items[old_header.u].loop = 0;
  il_block_start(f, header);
  f->blocks.items[header.u].loop = f->cur_loop;
  f->loops.items[f->cur_loop].header = header;
}

void il_loop_end(IlFunc* f) {
  f->cur_loop = f->loops.items[f->cur_loop].parent;
}

// The open loops are cur_loop and its parents, which have decreasing indices,
// so the ones that don't have the slot yet are those above its stamp.
static void il_loop_add_store(IlFunc* f, SlotId slot) {
  IlSlot* s = &f->slots.items[slot.u];
  for (u32 id = f->cur_loop; id > s->loop_stamp; id = f->loops.items[id].parent) {
    *vec_push(f->ctx, &f->loop_stores) = (IlLoopStore){.slot = slot};
    u32 entry = f->loop_stores.num - 1;
    IlLoop* loop = &f->loops.items[id];
    if (loop->stored_first == 0) {
      loop->stored_first = entry;
    } else {
      f->loop_stores.items[loop->stored_last].next = entry;
    }
    loop->stored_last = entry;
  }
  s->loop_stamp = f->cur_loop;
}

void il_slot_store(IlFunc* f, IlType ty, Ref v, SlotId slot) {
  il_append(f, OP_STORE, ty, v, il_slot_addr(f, slot));
  if (f->cur_loop > f->slots.items[slot.u].loop_stamp) {
    il_loop_add_store(f, slot);
  }
}

#if BUILD_DEBUG
// Marks the slot that r is the address of, if it's a SLOT, unless the use is
// a LOAD or STORE of the slot's type.
static void il_scan_slot_use_debug(const IlFunc* f, Ref r, bool direct, IlType ty, bool* escaped) {
  u32 slot = il_slot_of_addr_debug(f, r);
  if (slot == UINT32_MAX) {
    return;
  }
  if (!direct || ty != f->slots.items[slot].type) {
    escaped[slot] = true;
  }
}

// Does a debug pass on slots to make sure they're marked escaped iff the IL
// uses the slot for something other than LOAD/STORE. A missing escape means
// later promotion to SSA values would be broken.
static void il_check_escaped_debug(const IlFunc* f) {
  bool* escaped = calloc(f->slots.num + 1, sizeof(bool));
  for (u32 i = 0; i < f->ins.num; ++i) {
    Ins ins = f->ins.items[i];
    IlOp op = ins_op(ins);
    if (il_op_operands[op][0] == OPND_REF) {
      il_scan_slot_use_debug(f, ins_a(ins), op == OP_LOAD, ins_type(ins), escaped);
    }
    if (il_op_operands[op][1] == OPND_REF) {
      il_scan_slot_use_debug(f, ins_b(ins), op == OP_STORE, ins_type(ins), escaped);
    }
  }
  for (u32 i = 0; i < f->slots.num; ++i) {
    const IlSlot* s = &f->slots.items[i];
    ASSERT(s->escaped == (escaped[i] || s->type == IT_AGG) && "escaped flag doesn't match the IL");
  }
  free(escaped);
}

// Checks the shape of the CFG that the SSA pass relies on. The entry block is
// the first in ins and has no predecessors. Every other block that was started
// has at least one, since unreachable statements are an error. A loop
// header's first predecessor is the only one before it in ins, and the rest
// are back edges, which can be from the header itself.
static void il_check_cfg_debug(const IlFunc* f) {
  ASSERT(ins_op(f->ins.items[0]) == OP_BLOCK && ins_a(f->ins.items[0]) == 0);
  for (u32 i = 0; i < f->blocks.num; ++i) {
    const IlBlock* b = &f->blocks.items[i];
    if (b->start == IL_BLOCK_UNSTARTED) {
      ASSERT(b->num_preds == 0 && "edge to a block that was never started");
      continue;
    }
    if (i == 0) {
      ASSERT(b->num_preds == 0 && "entry block has predecessors");
    } else {
      ASSERT(b->num_preds > 0 && "unreachable block");
    }
    if (b->loop == 0) {
      continue;
    }
    const BlockId* preds = &f->preds.items[b->preds_first];
    ASSERT(f->blocks.items[preds[0].u].start < b->start &&
           "loop header's first pred isn't before it");
    for (u32 j = 1; j < b->num_preds; ++j) {
      ASSERT(f->blocks.items[preds[j].u].start >= b->start &&
             "loop header has a second forward pred");
    }
  }
}
#endif

// A header's first predecessor is the block before the loop, and any others
// are back edges. A loop with no back edge isn't a loop, so its header is made
// an ordinary block.
static void il_clear_loops_without_back_edges(IlFunc* f) {
  for (u32 i = 1; i < f->loops.num; ++i) {
    IlBlock* header = &f->blocks.items[f->loops.items[i].header.u];
    if (header->num_preds < 2) {
      header->loop = 0;
    }
  }
}

void il_func_end(IlFunc* f) {
  il_end_checks(f);
  il_build_preds(f);
  il_clear_loops_without_back_edges(f);
#if BUILD_DEBUG
  il_check_escaped_debug(f);
  il_check_cfg_debug(f);
#endif
}

SlotId il_slot_add(IlFunc* f, IlType ty, NameId name) {
  // Slot numbers are stored in an operand, so they have to be below REF_INS.
  if (f->slots.num >= REF_INS) {
    il_error_too_large(f);
  }
  IlSlot* s = vec_push(f->ctx, &f->slots);
  *s = (IlSlot){.name = name, .type = ty, .agg = {AGG_NONE}};
  return (SlotId){f->slots.num - 1};
}

SlotId il_slot_add_agg(IlFunc* f, AggId agg, NameId name) {
  ASSERT(agg.u != AGG_NONE);
  SlotId slot = il_slot_add(f, IT_AGG, name);
  f->slots.items[slot.u].agg = agg;
  f->slots.items[slot.u].escaped = true;
  return slot;
}

Ref il_slot_addr(IlFunc* f, SlotId slot) {
  return il_emit(f, OP_SLOT, IT_I64, slot.u, 0);
}

Ref il_slot_addr_escaped(IlFunc* f, SlotId slot) {
  f->slots.items[slot.u].escaped = true;
  return il_slot_addr(f, slot);
}

void il_source_pos(IlFunc* f, SrcLoc loc) {
  IlSourcePos* p = vec_push(f->ctx, &f->source_pos);
  p->ins = f->ins.num;
  p->loc = loc;
}

// IL text is built in buf and passed to write in pieces, rather than calling
// write for each token.
typedef struct IlText {
  IlWriteFn write;
  void* user;
  u32 len;
  char buf[4096];
} IlText;

static void il_text_flush(IlText* out) {
  if (out->len) {
    out->write(out->user, out->buf, out->len);
    out->len = 0;
  }
}

static void il_text_bytes(IlText* out, const void* bytes, size_t len) {
  if (len > sizeof(out->buf) - out->len) {
    il_text_flush(out);
    if (len > sizeof(out->buf)) {
      out->write(out->user, (const char*)bytes, len);
      return;
    }
  }
  memcpy(out->buf + out->len, bytes, len);
  out->len += (u32)len;
}

static void il_text_char(IlText* out, char c) {
  il_text_bytes(out, &c, 1);
}

static void il_text_str(IlText* out, const char* s) {
  il_text_bytes(out, s, strlen(s));
}

// Only for short pieces, such as numbers and type names. Text of any length
// goes through il_text_bytes().
static void il_text_fmt(IlText* out, const char* fmt, ...) {
  char piece[128];
  va_list args;
  va_start(args, fmt);
  int len = vsnprintf(piece, sizeof(piece), fmt, args);
  va_end(args);
  ASSERT(len >= 0 && (size_t)len < sizeof(piece));
  il_text_bytes(out, piece, (size_t)len);
}

// Writes the line of src that contains loc.
static void il_dump_source_line(const u8* src, SrcLoc loc, IlText* out) {
  const u8* start = src + loc.u;
  while (start > src && start[-1] != '\n') {
    --start;
  }
  const u8* end = src + loc.u;
  while (*end != '\n' && *end != 0) {
    ++end;
  }
  il_text_str(out, "  ; ");
  il_text_bytes(out, start, (size_t)(end - start));
  il_text_char(out, '\n');
}

static void il_dump_float(IlType ty, u64 bits, IlText* out) {
  double v;
  if (ty == IT_F32) {
    u32 narrow_bits = (u32)bits;
    float narrow;
    memcpy(&narrow, &narrow_bits, sizeof(narrow));
    v = narrow;
  } else {
    memcpy(&v, &bits, sizeof(v));
  }
  char buf[FLOAT_STR_MAX];
  float_as_str_precise_slow(buf, v, /*is_f32=*/ty == IT_F32);
  il_text_str(out, buf);
}

static void il_dump_sym_name(const Ctx* ctx, SymId sym, IlText* out) {
  const Sym* s = &ctx->syms.items[sym.u];
  if (s->parent.u != SYM_NO_PARENT) {
    il_dump_sym_name(ctx, s->parent, out);
    il_text_char(out, '`');
  }
  if (s->module) {
    const Name* module = lex_name(ctx, s->module->name);
    il_text_bytes(out, module->str, module->len);
    il_text_char(out, '.');
  }
  if (s->receiver.u != SYM_NO_RECEIVER) {
    const Name* receiver = lex_name(ctx, s->receiver);
    il_text_bytes(out, receiver->str, receiver->len);
    il_text_char(out, '.');
  }
  const Name* name = lex_name(ctx, s->name);
  il_text_bytes(out, name->str, name->len);
}

// A function in an imported module is prefixed with the module's path, as in
// @sub/util.helper, so that names from different modules can't clash. A
// method is also prefixed with its receiver, as in @sub/util.Stuff.get. A
// nested function is prefixed with its enclosing function and '`', as in
// @main`inner. A '.' there could clash with a module's function, as for a
// root module function prelude with a nested _range.
static void il_dump_sym(const Ctx* ctx, SymId sym, IlText* out) {
  il_text_char(out, '@');
  il_dump_sym_name(ctx, sym, out);
}

static void il_dump_ref(const IlFunc* f, Ref r, IlText* out) {
  if (r == REF_UNDEF) {
    il_text_str(out, "undef");
    return;
  }
  if (r & REF_INS) {
    il_text_fmt(out, "%%%u", r & ~REF_INS);
    return;
  }
  u32 idx = r - 1;
  u64 v = f->consts.items[idx];
  if (f->const_types.items[idx] == IT_SYM) {
    il_dump_sym(f->ctx, (SymId){(u32)v}, out);
    return;
  }
  if (f->const_types.items[idx] == IT_DATA) {
    il_text_fmt(out, "@.dat%" PRIu64, v);
    return;
  }
  if (f->const_types.items[idx] == IT_F32 || f->const_types.items[idx] == IT_F64) {
    il_dump_float(f->const_types.items[idx], v, out);
    return;
  }
  il_text_fmt(out, "%" PRId64, (int64_t)v);
}

static void il_dump_phi(const IlFunc* f, const IlBlock* b, u32 at, IlText* out) {
  Ins ins = f->ins.items[at];
  IlType ty = ins_type(ins);
  il_text_bytes(out, "  ", 2);
  il_dump_ref(f, at | REF_INS, out);
  il_text_fmt(out, " = PHI %s", il_type_names[ty]);
  for (u32 i = 0; i < b->num_preds; ++i) {
    BlockId from_block = f->preds.items[b->preds_first + i];
    il_text_fmt(out, " :%u|", from_block.u);
    u32 chain_pos = i + 1;
    ins = f->ins.items[at + chain_pos / 2];
    il_dump_ref(f, chain_pos % 2 ? ins_b(ins) : ins_a(ins), out);
  }
  il_text_char(out, '\n');
}

// The comment after the label is only for reading, since all of it can be
// found from the instructions.
static void il_dump_block(const IlFunc* f, BlockId id, IlText* out) {
  il_text_fmt(out, ":%u", id.u);
  const IlBlock* b = &f->blocks.items[id.u];
  const char* sep = "  ; ";
  if (b->num_preds > 0) {
    il_text_fmt(out, "%spreds", sep);
    for (u32 i = 0; i < b->num_preds; ++i) {
      il_text_fmt(out, " :%u", f->preds.items[b->preds_first + i].u);
    }
    sep = ", ";
  }
  if (b->loop != 0) {
    const IlLoop* loop = &f->loops.items[b->loop];
    il_text_fmt(out, "%sloop header storing", sep);
    if (loop->stored_first == 0) {
      il_text_str(out, " nothing");
    }
    for (u32 e = loop->stored_first; e != 0; e = f->loop_stores.items[e].next) {
      il_text_fmt(out, " $%u", f->loop_stores.items[e].slot.u);
    }
  }
  il_text_char(out, '\n');

  for (Ref cur_phi = b->first_phi; cur_phi;) {
    u32 phi_index = cur_phi & ~REF_INS;
    il_dump_phi(f, b, phi_index, out);
    cur_phi = ins_a(f->ins.items[phi_index]);
  }
}

static void il_dump_text(const IlFunc* f, const u8* src, IlText* out) {
  il_text_str(out, "func ");
  if (f->ret == IT_AGG) {
    il_text_fmt(out, "#%u ", f->ret_agg.u);
  } else if (f->ret != IT_VOID) {
    il_text_fmt(out, "%s ", il_type_names[f->ret]);
  }
  il_dump_sym(f->ctx, f->sym, out);
  il_text_char(out, '\n');
  for (u32 i = 0; i < f->slots.num; ++i) {
    const IlSlot* s = &f->slots.items[i];
    if (f->is_ssa && !s->escaped) {
      il_text_str(out, "  ; promoted: ");
    } else {
      il_text_str(out, "  ");
    }
    il_text_fmt(out, "slot $%u ", i);
    if (s->escaped) {
      il_text_str(out, "escaped ");
    }
    if (s->type == IT_AGG) {
      il_text_fmt(out, "#%u", s->agg.u);
    } else {
      il_text_str(out, il_type_names[s->type]);
    }
    if (s->name.u != IL_SLOT_UNNAMED) {
      const Name* n = lex_name(f->ctx, s->name);
      il_text_char(out, ' ');
      il_text_bytes(out, n->str, n->len);
    }
    il_text_char(out, '\n');
  }
  u32 pos = 0;
  for (u32 i = 0; i < f->ins.num; ++i) {
    for (; pos < f->source_pos.num && f->source_pos.items[pos].ins == i; ++pos) {
      il_dump_source_line(src, f->source_pos.items[pos].loc, out);
    }
    Ins ins = f->ins.items[i];
    IlOp op = ins_op(ins);
    IlType ty = ins_type(ins);
    if (op == OP_BLOCK) {
      il_dump_block(f, (BlockId){ins_a(ins)}, out);
      continue;
    }
    if (op == OP_EXT || op == OP_EXTAGG) {
      // Already printed on the owning instruction's line.
      continue;
    }
    if (op == OP_PHI) {
      // Printed with its block's label.
      continue;
    }
    il_text_str(out, "  ");
    if (il_op_has_result[op] && ty != IT_VOID) {
      il_text_fmt(out, "%%%u = ", i);
    }
    il_text_str(out, il_op_names[op]);
    // These are always i64 addresses, so their type would only be clutter. A
    // RET of an aggregate is an address too, and the func line says which.
    bool is_addr = op == OP_SLOT || op == OP_PARAMAGG || op == OP_ARGAGG || op == OP_RESULTAGG ||
                   op == OP_CTX || op == OP_ALLOC || ty == IT_AGG;
    if (ty != IT_VOID && !is_addr) {
      il_text_fmt(out, " %s", il_type_names[ty]);
    }
    if (op == OP_CALL || op == OP_CALLENV) {
      il_text_char(out, ' ');
      il_dump_ref(f, ins_a(ins), out);
      for (u32 j = 0; j < ins_b(ins); ++j) {
        Ins ext = f->ins.items[i + 1 + j / 2];
        il_text_char(out, ' ');
        il_dump_ref(f, j % 2 ? ins_b(ext) : ins_a(ext), out);
      }
      il_text_char(out, '\n');
      continue;
    }
    if (op == OP_ALLOC) {
      Ins ext = f->ins.items[i + 1];
      il_text_char(out, ' ');
      il_dump_ref(f, ins_a(ins), out);
      il_text_char(out, ' ');
      il_dump_ref(f, ins_a(ext), out);
      il_text_char(out, ' ');
      il_dump_ref(f, ins_b(ext), out);
      il_text_str(out, ins_b(ins) ? " zero\n" : "\n");
      continue;
    }
    if (op == OP_COPY) {
      il_text_char(out, ' ');
      il_dump_ref(f, ins_a(ins), out);
      il_text_char(out, ' ');
      il_dump_ref(f, ins_b(ins), out);
      il_text_fmt(out, " #%u\n", ins_a(f->ins.items[i + 1]));
      continue;
    }
    u32 operands[2] = {ins_a(ins), ins_b(ins)};
    for (u32 j = 0; j < 2; ++j) {
      IlOperand kind = (IlOperand)il_op_operands[op][j];
      if (kind == OPND_NONE || (kind == OPND_REF && operands[j] == 0)) {
        break;
      }
      il_text_char(out, ' ');
      if (kind == OPND_BLOCK) {
        il_text_fmt(out, ":%u", operands[j]);
      } else if (kind == OPND_SLOT) {
        il_text_fmt(out, "$%u", operands[j]);
      } else if (kind == OPND_AGG) {
        il_text_fmt(out, "#%u", operands[j]);
      } else if (kind == OPND_NUM) {
        il_text_fmt(out, "%u", operands[j]);
      } else {
        il_dump_ref(f, operands[j], out);
      }
    }
    il_text_char(out, '\n');
  }
  // Statements at the end that emitted nothing.
  for (; pos < f->source_pos.num; ++pos) {
    il_dump_source_line(src, f->source_pos.items[pos].loc, out);
  }
}

static bool il_data_is_text(const u8* bytes, u32 len) {
  for (u32 i = 0; i < len; ++i) {
    u8 c = bytes[i];
    if ((c < ' ' || c > '~') && c != '\n' && c != '\t') {
      return false;
    }
  }
  return true;
}

static void il_dump_reloc(const Ctx* ctx, const IlReloc* reloc, IlText* out) {
  il_text_char(out, ' ');
  if (reloc->is_sym) {
    il_dump_sym(ctx, reloc->sym, out);
  } else {
    il_text_fmt(out, "@.dat%u", reloc->data.u);
  }
}

// Data is a quoted string when it's all text, and otherwise hex bytes.
static void il_dump_data_text(const Ctx* ctx, u32 i, IlText* out) {
  const IlData* d = &ctx->data.items[i];
  il_text_fmt(out, "data @.dat%u %s align %u", i, d->writable ? "rw" : "ro", d->align);
  if (d->zero) {
    il_text_fmt(out, " zero %u\n", d->len);
    return;
  }
  const u8* bytes = &ctx->databytes.items[d->off];
  if (d->relocs_num != 0 || !il_data_is_text(bytes, d->len)) {
    u32 reloc = d->relocs_first;
    u32 reloc_end = reloc + d->relocs_num;
    for (u32 j = 0; j < d->len; ++j) {
      if (reloc != reloc_end && ctx->relocs.items[reloc].off == j) {
        il_dump_reloc(ctx, &ctx->relocs.items[reloc], out);
        j += IL_RELOC_SIZE - 1;
        ++reloc;
      } else {
        il_text_fmt(out, " %02x", bytes[j]);
      }
    }
    il_text_char(out, '\n');
    return;
  }
  il_text_str(out, " \"");
  for (u32 j = 0; j < d->len; ++j) {
    u8 c = bytes[j];
    if (c == '"' || c == '\\') {
      il_text_fmt(out, "\\%c", c);
    } else if (c == '\n') {
      il_text_str(out, "\\n");
    } else if (c == '\t') {
      il_text_str(out, "\\t");
    } else {
      il_text_char(out, c);
    }
  }
  il_text_str(out, "\"\n");
}

static void il_dump_agg_text(const Ctx* ctx, u32 i, IlText* out) {
  const AggInfo* agg = &ctx->aggs.items[i];
  il_text_fmt(out, "agg #%u size %u align %u", i, agg->size, 1u << agg->align_log2);
  static const char* const abi_names[] = {"sse0", "sse1", "hfa_f32", "hfa_f64"};
  for (u32 bit = 0; bit < COUNTOF(abi_names); ++bit) {
    if (agg->abi & (1u << bit)) {
      il_text_fmt(out, " %s", abi_names[bit]);
    }
  }
  il_text_char(out, '\n');
}

void il_dump(const IlFunc* f, const u8* src, IlWriteFn write, void* user) {
  IlText out = {.write = write, .user = user};
  il_dump_text(f, src, &out);
  il_text_flush(&out);
}

void il_dump_data(const Ctx* ctx, u32 i, IlWriteFn write, void* user) {
  IlText out = {.write = write, .user = user};
  il_dump_data_text(ctx, i, &out);
  il_text_flush(&out);
}

void il_dump_agg(const Ctx* ctx, u32 i, IlWriteFn write, void* user) {
  IlText out = {.write = write, .user = user};
  il_dump_agg_text(ctx, i, &out);
  il_text_flush(&out);
}

static bool il_type_is_float(IlType ty) {
  return ty == IT_F32 || ty == IT_F64;
}

AggId il_agg_add(Ctx* ctx, u32 size, u32 align, const AggLeaf* leaves, u32 num_leaves) {
  ASSERT(align != 0 && (align & (align - 1)) == 0 && align <= 8);
  u8 abi = 0;
  if (size <= AGG_MAX_CLASSIFIED) {
    ASSERT(num_leaves <= size);
    bool has_scalar[2] = {false, false};
    bool has_int[2] = {false, false};
    bool same_type = true;
    for (u32 i = 0; i < num_leaves; ++i) {
      ASSERT(leaves[i].offset < size);
      same_type = same_type && leaves[i].type == leaves[0].type;
      u32 eightbyte = leaves[i].offset / 8;
      if (eightbyte < 2) {
        has_scalar[eightbyte] = true;
        has_int[eightbyte] = has_int[eightbyte] || !il_type_is_float(leaves[i].type);
      }
    }
    if (size <= 16) {
      if (has_scalar[0] && !has_int[0]) {
        abi |= AGG_SSE0;
      }
      if (has_scalar[1] && !has_int[1]) {
        abi |= AGG_SSE1;
      }
    }
    if (same_type && num_leaves >= 1 && num_leaves <= 4) {
      if (leaves[0].type == IT_F32) {
        abi |= AGG_HFA_F32;
      } else if (leaves[0].type == IT_F64) {
        abi |= AGG_HFA_F64;
      }
    }
  }
  u8 align_log2 = 0;
  while ((1u << align_log2) < align) {
    ++align_log2;
  }
  // AggIds are stored in an operand, so they have to be below REF_INS.
  if (ctx->aggs.num >= REF_INS) {
    ctx_error(ctx, NULL, NULL, (SrcLoc){0}, "Program too large.");
  }
  *vec_push(ctx, &ctx->aggs) = (AggInfo){.size = size, .align_log2 = align_log2, .abi = abi};
  AggId id = {ctx->aggs.num - 1};
  if (ctx->on_agg) {
    ctx->on_agg(ctx, id);
  }
  return id;
}
