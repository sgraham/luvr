#include "luvr.h"

static Ref remap_operand(Ssa* ssa, IlOperand op_type, Ref operand) {
  if (operand == 0 || op_type != OPND_REF || il_ref_is_const(operand)) {
    return operand;
  }
  return ssa->map.items[operand & ~REF_INS];
}

void ssa_run(Ctx* ctx, IlFunc* func) {
#if 0
  const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
  fprintf(stderr, "--- @%.*s\n", name->len, name->str);
  if (memcmp((const char*)name->str, "main", 4) != 0) {
    return;
  }
#endif

  Ssa* ssa = &ctx->ssa;
  u32 in_num = func->ins.num;
  vec_reserve(ctx, &ssa->out, in_num);
  vec_reserve(ctx, &ssa->map, in_num);
  ssa->map.num = in_num;
#if BUILD_DEBUG
  memset(ssa->map.items, 0xff, sizeof(Ref) * in_num);
#endif
  u32 cur_block = UINT32_MAX;
  u32 pos = 0;
#if 0
  for (u32 i = 0; i < func->source_pos.num; ++i) {
    fprintf(stderr, "source_pos: %u @ %u\n", func->source_pos.items[i].ins,
            func->source_pos.items[i].loc.u);
  }
#endif

  for (u32 i = 0; i < func->ins.num; ++i) {
    Ins out;
    Ins in = func->ins.items[i];
    IlOp op = ins_op(in);
    //fprintf(stderr, "%%%04u = %s\n", i, il_op_names[op]);
    if (op == OP_BLOCK) {
      cur_block = ins_a(in);
      IlBlock* block = &func->blocks.items[cur_block];
      block->start = ssa->out.num;
      if (block->loop) {
        fprintf(stderr, "todo; BLOCK loop phis\n");
      }
      out = in;
    } else {
      // These might be single instructions, or might be EXT trailers on longer
      // instructions (CALL, CALLENV, ALLOC, COPY currently). For CALL/CALLENV,
      // EXT's operands are REF/REF. For ALLOC, the EXT holds the size and
      // alignment of the allocation which won't have the high bit set. And for
      // COPY the EXT contains an AggId, which also won't have the high bit set.
      // So, nothing in EXT has REF_INS set, so we can just remap all operands
      // thorugh remap_operand because it ignores zero and non-REF_INS-bit-set.
      Ref a = remap_operand(ssa, il_op_operands[op][0], ins_a(in));
      Ref b = remap_operand(ssa, il_op_operands[op][1], ins_b(in));
      out = ins_make(op, ins_type(in), a, b);
    }
    if (il_op_has_result[op]) {
      ssa->map.items[i] = REF_INS | ssa->out.num;
    }
    for (; pos < func->source_pos.num && func->source_pos.items[pos].ins == i; ++pos) {
      func->source_pos.items[pos].ins = ssa->out.num;
    }
    *vec_push(ctx, &ssa->out) = out;

#if BUILD_DEBUG
    if (op == OP_BLOCK) {
      *vec_push(ctx, &ssa->out) = ins_make(OP_NOP, IT_VOID, 0, 0);
    }
#endif
  }

  vec_swap(Ins, func->ins, ssa->out);
  vec_clear(&ssa->out);
  vec_clear(&ssa->map);
  vec_clear(&ssa->defs);
  hashtable_clear(&ssa->def_map);
  vec_clear(&ssa->last_phi);
}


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
