#include "luvr.h"

static Ref remap_operand(Ssa* ssa, IlOperand opnd, Ref old) {
  if (old == 0 || opnd != OPND_REF || il_ref_is_const(old)) {
    return old;
  }
  u32 ref_idx = old & ~REF_INS;
  ASSERT(ref_idx < ssa->raw_to_final.num);
  return ssa->raw_to_final.items[ref_idx] | REF_INS;
}

#if BUILD_DEBUG
static void print_slot_debug(Ctx* ctx, u32 slot_ref, IlSlot* slot, const char* prefix) {
  if (slot->name.u != IL_SLOT_UNNAMED) {
    const Name* name = lex_name(ctx, slot->name);
    fprintf(stderr, "%sSLOT $%d %.*s %s\n", prefix, slot_ref, name->len, name->str,
            slot->escaped ? "escaped" : "promoted");
  } else {
    fprintf(stderr, "%sSLOT $%d %s\n", prefix, slot_ref, slot->escaped ? "escaped" : "promoted");
  }
}
#else
static void print_slot_debug(Ctx* ctx, u32 slot_ref, IlSlot* slot, const char* opname) {
  (void)ctx;
  (void)slot_ref;
  (void)slot;
  (void)opname;
}
#endif

static void copy_no_remap_required(Ctx* ctx, Ssa* ssa, Ins in) {
  *vec_push(ctx, &ssa->raw_to_final) = ssa->out.num;
  *vec_push(ctx, &ssa->out) = in;
}

static void copy_remap_refs(Ctx* ctx, Ssa* ssa, IlOp op, Ins in) {
  Ref a = remap_operand(ssa, il_op_operands[op][0], ins_a(in));
  Ref b = remap_operand(ssa, il_op_operands[op][1], ins_b(in));
  *vec_push(ctx, &ssa->raw_to_final) = ssa->out.num;
  *vec_push(ctx, &ssa->out) = ins_make(op, ins_type(in), a, b);
}


#if 0
static void debug_print_il(void* user, const char* text, size_t len) {
  (void)user;
  fprintf(stderr, "%.*s", (int)len, text);
}
#endif

void ssa_run(Ctx* ctx, IlFunc* func) {
  const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
  fprintf(stderr, "--- @%.*s\n", name->len, name->str);
  //if (strncmp((const char*)name->str, "main", 9) != 0) {
    //return;
  //}

  //il_dump(func, NULL, debug_print_il, NULL);

  Ssa* ssa = &ctx->ssa;
  u32 in_num = func->ins.num;
  vec_ensure_capacity(ctx, &ssa->out, in_num);
  vec_ensure_capacity(ctx, &ssa->raw_to_final, in_num);
  u32 cur_block = UINT32_MAX;

  u32 i = 0;
  Ins in;
  IlOp op;

  for (;;) {
#define GET_NEXT_OR_DONE()             \
  do {                                 \
    if (i == in_num) {                 \
      goto done;                       \
    }                                  \
    in = func->ins.items[i];           \
    op = ins_op(in);                   \
    fprintf(stderr, "%%%04d =   ", i); \
    ++i;                               \
  } while (0)

    GET_NEXT_OR_DONE();

    switch (op) {
      default:
        fprintf(stderr, "%s 0x%x 0x%x\n", il_op_names[op], ins_a(in), ins_b(in));
        copy_remap_refs(ctx, ssa, op, in);
        break;
      case OP_CALLENV:
      case OP_CALL: {
        u32 num_args = ins_b(in);
        fprintf(stderr, "CALL[ENV] n=%d\n", num_args);
        copy_remap_refs(ctx, ssa, op, in);
        for (u32 j = 0; j < num_args; j += 2) {
          GET_NEXT_OR_DONE();
          copy_remap_refs(ctx, ssa, op, in);
        }
        break;
      }
      case OP_ALLOC:
      case OP_COPY:
        fprintf(stderr, "ALLOC|COPY (+1 EXT)\n");
        copy_remap_refs(ctx, ssa, op, in);
        GET_NEXT_OR_DONE();
        copy_no_remap_required(ctx, ssa, in);
        break;
      case OP_BLOCK: {
        cur_block = ins_a(in);
        fprintf(stderr, "BLOCK %d\n", cur_block);
        IlBlock* block = &func->blocks.items[cur_block];
        block->start = ssa->out.num;
        if (block->loop) {
          fprintf(stderr, "todo; BLOCK loop phis\n");
        }
        *vec_push(ctx, &ssa->raw_to_final) = ssa->out.num;
        *vec_push(ctx, &ssa->out) = in;
        break;
      }
      case OP_SLOT: {
        u32 slot_ref = ins_a(in);
        IlSlot* slot = &func->slots.items[slot_ref];
        print_slot_debug(ctx, slot_ref, slot, "");
        *vec_push(ctx, &ssa->raw_to_final) = ssa->out.num;
        *vec_push(ctx, &ssa->out) = in;
        break;
      }
      case OP_STORE: {
        u32 addr_ref = (ins_b(in) & ~REF_INS);
        Ins into_ins = func->ins.items[addr_ref];
        if (ins_op(into_ins) == OP_SLOT) {
          u32 slot_ref = ins_a(into_ins);
          IlSlot* slot = &func->slots.items[slot_ref];
          print_slot_debug(ctx, slot_ref, slot, "STORE ");
          if ((true)) { // slot->escaped) {
            copy_remap_refs(ctx, ssa, OP_STORE, in);
          } else {
#if 0
            u32 tag = hashtable_tag_of_key((u64)cur_block | slot_ref);
            HashSlot* hashslot;
            hashtable_find(&ssa->def_map, tag, hashslot,
                          ssa->defs.items[hashslot->val].block.u == cur_block &&
                              ssa->defs.items[hashslot->val].slot.u == slot_ref);
            ASSERT(hashslot->tag == 0 && "todo");

            u32 idx = ssa->defs.num;
            *vec_push(ctx, &ssa->defs) =
                (SsaDef){(BlockId){cur_block}, (SlotId){slot_ref}, ins_a(in)};
            hashtable_insert(ctx, &ssa->def_map, hashslot, tag, idx);
#endif
          }
        } else {
          copy_no_remap_required(ctx, ssa, in);
          fprintf(stderr, "STORE (non-slot)\n");
        }
        break;
      }
      case OP_LOAD: {
        ASSERT(!il_ref_is_const(ins_b(in)));
        u32 addr_ref = (ins_a(in) & ~REF_INS);
        Ins from_ins = func->ins.items[addr_ref];
        if (ins_op(from_ins) == OP_SLOT) {
          u32 slot_ref = ins_a(from_ins);
          IlSlot* slot = &func->slots.items[slot_ref];
          print_slot_debug(ctx, slot_ref, slot, "LOAD ");
#if 0
          bool promoted = !slot->escaped;
          if (promoted) {
          }
#endif
          copy_no_remap_required(ctx, ssa, in);
        } else {
          fprintf(stderr, "LOAD (non-slot)\n");
          copy_no_remap_required(ctx, ssa, in);
        }
        break;
      }
    }
  }
done:;
  vec_swap(Ins, func->ins, ssa->out);
  vec_clear(&ssa->out);
  vec_clear(&ssa->raw_to_final);
  vec_clear(&ssa->defs);
  hashtable_clear(&ssa->def_map);
  vec_clear(&ssa->last_phi);
}

