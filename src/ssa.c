#include "luvr.h"

static Ref remap_operand(Ssa* ssa, IlOperand op_type, Ref operand) {
  if (op_type != OPND_REF || !(operand & REF_INS)) {
    return operand;
  }
  ASSERT(ssa->map.items[operand & ~REF_INS] != UINT32_MAX);
  return ssa->map.items[operand & ~REF_INS];
}

void ssa_run(Ctx* ctx, IlFunc* func) {
#if 0
  const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
  fprintf(stderr, "--- @%.*s\n", name->len, name->str);
  if (name->len != 4 || memcmp((const char*)name->str, "main", 4) != 0) {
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
  u32 pos = 0;

  for (u32 i = 0; i < in_num; ++i) {
    for (; pos < func->source_pos.num && func->source_pos.items[pos].ins == i; ++pos) {
      func->source_pos.items[pos].ins = ssa->out.num;
    }

    Ins in = func->ins.items[i];
    IlOp op = ins_op(in);

    if (il_op_has_result[op]) {
      ssa->map.items[i] = REF_INS | ssa->out.num;
    }

    Ins out;
    if (op == OP_BLOCK) {
      IlBlock* block = &func->blocks.items[ins_a(in)];
      block->start = ssa->out.num;
      out = in;
    } else {
      Ref a = remap_operand(ssa, il_op_operands[op][0], ins_a(in));
      Ref b = remap_operand(ssa, il_op_operands[op][1], ins_b(in));
      out = ins_make(op, ins_type(in), a, b);
    }
    *vec_push(ctx, &ssa->out) = out;

#if 1
    if (op == OP_BLOCK) {
      // Temporary to test phi dumping. Only ever one phi, so the first |a| is
      // 0, and we're not careful about not filling only the used slots of the
      // EXTs (so the |b| of the last one may have a value that is unused.)
      IlBlock* block = &func->blocks.items[ins_a(in)];
      if (block->num_preds >= 2) {
        block->first_phi = REF_INS | ssa->out.num;
        *vec_push(ctx, &ssa->out) =
            ins_make(OP_PHI, IT_I64, 0, il_const_int(func, IT_I64, 100 * i));
        for (u32 j = 0; j < block->num_preds / 2; ++j) {
          *vec_push(ctx, &ssa->out) =
              ins_make(OP_EXT, IT_VOID, il_const_int(func, IT_I64, 100 * i + 1),
                       il_const_int(func, IT_I64, 100 * i + 2));
        }
      }

      // Temporary to force offsets to move when doing a plain copy so that we can
      // be somewhat more confident that the remapping is actually happening
      // properly.
      *vec_push(ctx, &ssa->out) = ins_make(OP_NOP, IT_VOID, 0, 0);
    }
#endif
  }
  ASSERT(pos == func->source_pos.num);

  vec_swap(Ins, func->ins, ssa->out);
  vec_clear(&ssa->out);
  vec_clear(&ssa->map);
  vec_clear(&ssa->defs);
  hashtable_clear(&ssa->def_map);
  vec_clear(&ssa->last_phi);
}
