#include "luvr.h"

static Ref remap_operand(Ssa* ssa, IlOperand op_type, Ref operand) {
  if (op_type != OPND_REF || !(operand & REF_INS)) {
    return operand;
  }
  ASSERT(ssa->map.items[operand & ~REF_INS] != UINT32_MAX);
  return ssa->map.items[operand & ~REF_INS];
}

static void def_map_set(Ctx* ctx, Ssa* ssa, BlockId block, SlotId slot, Ref value) {
  u32 tag = hashtable_tag_of_key((u64)block.u | slot.u);
  HashSlot* hashslot;
  hashtable_find(&ssa->def_map, tag, hashslot,
                 ssa->defs.items[hashslot->val].block.u == block.u &&
                     ssa->defs.items[hashslot->val].slot.u == slot.u);
  if (hashslot->tag) {
    ssa->defs.items[hashslot->val].value = value;
  } else {
    u32 idx = ssa->defs.num;
    *vec_push(ctx, &ssa->defs) = (SsaDef){block, slot, value};
    hashtable_insert(ctx, &ssa->def_map, hashslot, tag, idx);
  }
}

static bool def_map_get(Ssa* ssa, BlockId block, SlotId slot, Ref* into) {
  u32 tag = hashtable_tag_of_key((u64)block.u | slot.u);
  HashSlot* hashslot;
  hashtable_find(&ssa->def_map, tag, hashslot,
                 ssa->defs.items[hashslot->val].block.u == block.u &&
                     ssa->defs.items[hashslot->val].slot.u == slot.u);
  if (hashslot->tag == 0) {
    return false;
  }
  *into = ssa->defs.items[hashslot->val].value;
  return true;
}

static bool promotions_disabled;

static inline bool is_promoted_slot(IlFunc* func, SlotId slot) {
  if (promotions_disabled) {
    return false;
  }
  if (slot.u == UINT32_MAX) {
    return false;
  }
  return !func->slots.items[slot.u].escaped;
}

static SlotId ref_to_slot(IlFunc* func, Ref ref) {
  if (!(ref & REF_INS) || ins_op(func->ins.items[ref & ~REF_INS]) != OP_SLOT) {
    return (SlotId){UINT32_MAX};
  }
  return (SlotId){ins_a(func->ins.items[ref & ~REF_INS])};
}

static Ref lookup_preds_rec(Ctx* ctx, Ssa* ssa, IlFunc* func, BlockId block, SlotId slot) {
  Ref value;
  if (def_map_get(ssa, block, slot, &value)) {
    return value;
  }
  if (block.u == 0) {
    ASSERT(false && "uninitialized read");
    return 0;
  }
  IlBlock* blockp = &func->blocks.items[block.u];
  ASSERT(blockp->num_preds == 1);
  BlockId pred_block = func->preds.items[blockp->preds_first];
  value = lookup_preds_rec(ctx, ssa, func, pred_block, slot);
  def_map_set(ctx, ssa, block, slot, value);
  return value;
}

void ssa_run(Ctx* ctx, IlFunc* func) {
#if 0
  const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
  fprintf(stderr, "--- @%.*s\n", name->len, name->str);
  if (name->len != 4 || memcmp((const char*)name->str, "main", 4) != 0) {
    return;
  }
#endif

#if 1
  // Temporary while working on promotions.
  promotions_disabled = false;
  for (u32 i = 0; i < func->blocks.num; ++i) {
    if (func->blocks.items[i].num_preds >= 2) {
      promotions_disabled = true;
      break;
    }
  }
#endif

  Ssa* ssa = &ctx->ssa;
  u32 in_num = func->ins.num;
  vec_reserve(ctx, &ssa->out, in_num);
  vec_reserve(ctx, &ssa->map, in_num);
  vec_reserve(ctx, &ssa->defs, 128);
  ssa->map.num = in_num;
#if BUILD_DEBUG
  memset(ssa->map.items, 0xff, sizeof(Ref) * in_num);
#endif
  u32 pos = 0;
  BlockId cur_block = {UINT32_MAX};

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
    switch (op) {
      case OP_BLOCK: {
        cur_block.u = ins_a(in);
        IlBlock* block = &func->blocks.items[cur_block.u];
        block->start = ssa->out.num;
        out = in;
        break;
      }
      case OP_SLOT: {
        if (is_promoted_slot(func, (SlotId){ins_a(in)})) {
          continue;
        }
        goto def;
      }
      case OP_STORE: {
        ASSERT(cur_block.u != UINT32_MAX);
        SlotId slot = ref_to_slot(func, ins_b(in));
        if (is_promoted_slot(func, slot)) {
          Ref val = remap_operand(ssa, OPND_REF, ins_a(in));
          def_map_set(ctx, ssa, cur_block, slot, val);
          continue;
        }
        goto def;
      }
      case OP_LOAD: {
        ASSERT(cur_block.u != UINT32_MAX);
        SlotId slot = ref_to_slot(func, ins_a(in));
        if (is_promoted_slot(func, slot)) {
          ssa->map.items[i] = lookup_preds_rec(ctx, ssa, func, cur_block, slot);
          continue;
        }
        goto def;
      }
      default:
      def: {
        Ref a = remap_operand(ssa, il_op_operands[op][0], ins_a(in));
        Ref b = remap_operand(ssa, il_op_operands[op][1], ins_b(in));
        out = ins_make(op, ins_type(in), a, b);
        break;
      }
    }
    *vec_push(ctx, &ssa->out) = out;

#if 0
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
