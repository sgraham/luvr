#include "luvr.h"

static Ref remap_operand(Ssa* ssa, IlOperand op_type, Ref operand) {
  if (op_type != OPND_REF || !(operand & REF_INS)) {
    return operand;
  }
  ASSERT(ssa->map.items[operand & ~REF_INS] != UINT32_MAX);
  return ssa->map.items[operand & ~REF_INS];
}

#define DECLARE_AND_FIND_DEF_MAP_KEY(t, hs, b, s)            \
  u32 t = hashtable_tag_of_key((u64)block.u << 32 | slot.u); \
  HashSlot* hs;                                              \
  hashtable_find(                                            \
      &ssa->def_map, t, hs,                                  \
      ssa->defs.items[(hs)->val].block.u == (b).u && ssa->defs.items[(hs)->val].slot.u == (s).u)

static void def_map_set(Ctx* ctx, Ssa* ssa, BlockId block, SlotId slot, Ref value) {
  DECLARE_AND_FIND_DEF_MAP_KEY(tag, hashslot, block, slot);
  if (hashslot->tag) {
    ssa->defs.items[hashslot->val].value = value;
  } else {
    u32 idx = ssa->defs.num;
    *vec_push(ctx, &ssa->defs) = (SsaDef){block, slot, value};
    hashtable_insert(ctx, &ssa->def_map, hashslot, tag, idx);
  }
}

static bool def_map_contains(Ssa* ssa, BlockId block, SlotId slot) {
  DECLARE_AND_FIND_DEF_MAP_KEY(tag, hashslot, block, slot);
  return hashslot->tag != 0;
}

static bool def_map_get(Ssa* ssa, BlockId block, SlotId slot, Ref* into) {
  DECLARE_AND_FIND_DEF_MAP_KEY(tag, hashslot, block, slot);
  if (hashslot->tag == 0) {
    return false;
  }
  *into = ssa->defs.items[hashslot->val].value;
  return true;
}

static Ref def_map_get_or_die(Ssa* ssa, BlockId block, SlotId slot) {
  DECLARE_AND_FIND_DEF_MAP_KEY(tag, hashslot, block, slot);
  ASSERT(hashslot->tag != 0);
  return ssa->defs.items[hashslot->val].value;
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

static Ref create_phi(Ctx* ctx, Ssa* ssa, IlFunc* func, BlockId block, IlType type, Ref* values) {
  IlBlock* blockp = &func->blocks.items[block.u];

  u32 nargs = blockp->num_preds;
  ASSERT(nargs > 1);

  Ref ret = REF_INS | ssa->out.num;
  *vec_push(ctx, &ssa->out) = ins_make(OP_PHI, type, 0, values[0]);
  for (u32 i = 1; i < nargs; i += 2) {
    *vec_push(ctx, &ssa->out) =
        ins_make(OP_EXT, IT_VOID, values[i], i + 1 < nargs ? values[i + 1] : 0);
  }

  if (blockp->first_phi == 0) {
    blockp->first_phi = ret;
  } else {
    // Patch a of PHI to point at this next element in the chain.
    Ref lastphi = ssa->last_phi.items[block.u];
    Ins* ins = &ssa->out.items[lastphi & ~REF_INS];
    ASSERT(ins_op(*ins) == OP_PHI);
    *ins = ins_make(OP_PHI, ins_type(*ins), ret, ins_b(*ins));
  }
  ssa->last_phi.items[block.u] = ret;

  return ret;
}

static void set_phi_operand(Ssa* ssa, Ref phi, u32 argi, Ref value) {
  Ins* ins = &ssa->out.items[phi & ~REF_INS];
  ASSERT(ins_op(*ins) == OP_PHI);
  if (argi == 0) {
    *ins = ins_make(OP_PHI, ins_type(*ins), ins_a(*ins), value);
  } else {
    ins += (argi + 1) / 2;
    bool is_b = argi % 2 == 0;
    if (is_b) {
      *ins = ins_make(OP_EXT, IT_VOID, ins_a(*ins), value);
    } else {
      *ins = ins_make(OP_EXT, IT_VOID, value, ins_b(*ins));
    }
  }
}

static Ref create_empty_phi(Ctx* ctx, Ssa* ssa, IlFunc* func, BlockId block, IlType type) {
  IlBlock* blockp = &func->blocks.items[block.u];

  u32 nargs = blockp->num_preds;
  ASSERT(nargs > 1);

  Ref ret = REF_INS | ssa->out.num;
  *vec_push(ctx, &ssa->out) = ins_make(OP_PHI, type, 0, 0);
  for (u32 i = 1; i < nargs; i += 2) {
    *vec_push(ctx, &ssa->out) = ins_make(OP_EXT, IT_VOID, 0, 0);
  }

  if (blockp->first_phi == 0) {
    blockp->first_phi = ret;
  } else {
    // Patch a of PHI to point at this next element in the chain.
    Ref lastphi = ssa->last_phi.items[block.u];
    Ins* ins = &ssa->out.items[lastphi & ~REF_INS];
    ASSERT(ins_op(*ins) == OP_PHI);
    *ins = ins_make(OP_PHI, ins_type(*ins), ret, ins_b(*ins));
  }
  ssa->last_phi.items[block.u] = ret;

  return ret;
}

// TODO: seems to be a lot of redundant hash lookups
static Ref lookup_preds(Ctx* ctx, Ssa* ssa, IlFunc* func, BlockId initial, SlotId slot) {
  Ref value = UINT32_MAX;
  if (!def_map_get(ssa, initial, slot, &value)) {
    *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_DISCOVER, initial};
  }

  while (ssa->lookup_worklist.num > 0) {
    BlockAndState bas = ssa->lookup_worklist.items[ssa->lookup_worklist.num - 1];
    --ssa->lookup_worklist.num;

    if (bas.state == BLS_DISCOVER) {
      // Walk straight up single-pred chains without pushing to worklist. 
      BlockId cur = bas.block;
      value = 0;
      while (!def_map_get(ssa, cur, slot, &value) &&
             func->blocks.items[cur.u].num_preds == 1) {
        cur = func->preds.items[func->blocks.items[cur.u].preds_first];
      }

      if (value) {
        // If we found a value, then set that on all the blocks that we just
        // walked up.
        for (cur = bas.block; func->blocks.items[cur.u].num_preds == 1;
             cur = func->preds.items[func->blocks.items[cur.u].preds_first]) {
          def_map_set(ctx, ssa, cur, slot, value);
        }
      } else {
        // Otherwise, we stopped because we hit a join, not because we found a
        // value. Populate the top (the join), and the block we started the walk
        // from, after discovering all of the join's pred values.
        *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_POPULATE, cur, bas.block};

        u32 num_preds = func->blocks.items[cur.u].num_preds;
        u32 preds_first = func->blocks.items[cur.u].preds_first;
        for (u32 i = num_preds; i-- > 0; ) {
          BlockId pred = func->preds.items[preds_first + i];
          if (!def_map_contains(ssa, pred, slot)) {
            *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_DISCOVER, pred};
          }
        }
      }
    } else if (bas.state == BLS_POPULATE) {
      u32 num_preds = func->blocks.items[bas.block.u].num_preds;
      
      ssa->lookup_phi_values.num = 0;
      vec_reserve(ctx, &ssa->lookup_phi_values, num_preds);
      ssa->lookup_phi_values.num = num_preds;

      u32 preds_first = func->blocks.items[bas.block.u].preds_first;
      for (u32 i = 0; i < num_preds; ++i) {
        BlockId pred = func->preds.items[preds_first + i];
        ssa->lookup_phi_values.items[i] = def_map_get_or_die(ssa, pred, slot);
      }

      bool trivial = true;
      for (u32 i = 1; i < num_preds; ++i) {
        if (ssa->lookup_phi_values.items[i] != ssa->lookup_phi_values.items[0]) {
          trivial = false;
          break;
        }
      }

      if (trivial) {
        value = ssa->lookup_phi_values.items[0];
      } else {
        value = create_phi(ctx, ssa, func, bas.block, func->slots.items[slot.u].type,
                           ssa->lookup_phi_values.items);
      }

      def_map_set(ctx, ssa, bas.block, slot, value);
      for (BlockId cur = bas.start; func->blocks.items[cur.u].num_preds == 1;
           cur = func->preds.items[func->blocks.items[cur.u].preds_first]) {
        def_map_set(ctx, ssa, cur, slot, value);
      }
    }
  }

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
  promotions_disabled = func->loops.num > 1;
#if 0
  for (u32 i = 0; i < func->blocks.num; ++i) {
    if (func->blocks.items[i].num_preds >= 2) {
      promotions_disabled = true;
      break;
    }
  }
#endif
#endif

  Ssa* ssa = &ctx->ssa;
  u32 in_num = func->ins.num;
  vec_reserve(ctx, &ssa->out, in_num);
  vec_reserve(ctx, &ssa->map, in_num);
  vec_reserve(ctx, &ssa->defs, 128);
  vec_reserve(ctx, &ssa->last_phi, func->blocks.num);
  vec_reserve(ctx, &ssa->lookup_worklist, 256);
  vec_reserve(ctx, &ssa->lookup_phi_values, 64);
  ssa->last_phi.num = func->blocks.num;
  ssa->map.num = in_num;
#if BUILD_DEBUG
  memset(ssa->map.items, 0xff, sizeof(Ref) * in_num);
  memset(ssa->last_phi.items, 0xff, sizeof(Ref) * func->blocks.num);
#endif
  u32 pos = 0;
  BlockId cur_block = {UINT32_MAX};

  for (u32 i = 0; i < in_num; ++i) {
    for (; pos < func->source_pos.num && func->source_pos.items[pos].ins == i; ++pos) {
      func->source_pos.items[pos].ins = ssa->out.num;
    }

    Ins in = func->ins.items[i];
    IlOp op = ins_op(in);

    if (op == OP_BLOCK) {
      cur_block.u = ins_a(in);
      IlBlock* block = &func->blocks.items[cur_block.u];
      block->start = ssa->out.num;
    } else if (op == OP_SLOT && is_promoted_slot(func, (SlotId){ins_a(in)})) {
      continue;
    } else if (op == OP_STORE) {
      ASSERT(cur_block.u != UINT32_MAX);
      SlotId slot = ref_to_slot(func, ins_b(in));
      if (is_promoted_slot(func, slot)) {
        Ref val = remap_operand(ssa, OPND_REF, ins_a(in));
        def_map_set(ctx, ssa, cur_block, slot, val);
        continue;
      }
    } else if (op == OP_LOAD) {
      ASSERT(cur_block.u != UINT32_MAX);
      SlotId slot = ref_to_slot(func, ins_a(in));
      if (is_promoted_slot(func, slot)) {
        ssa->map.items[i] = lookup_preds(ctx, ssa, func, cur_block, slot);
        continue;
      }
    }

    // Remap ref operands from pre-SSA to SSA location for all instructions that
    // we didn't skip due to promotion, and update the map.
    Ref a = remap_operand(ssa, il_op_operands[op][0], ins_a(in));
    Ref b = remap_operand(ssa, il_op_operands[op][1], ins_b(in));
    if (il_op_has_result[op]) {
      ssa->map.items[i] = REF_INS | ssa->out.num;
    }
    *vec_push(ctx, &ssa->out) = ins_make(op, ins_type(in), a, b);
  }
  ASSERT(pos == func->source_pos.num);

  vec_swap(Ins, func->ins, ssa->out);
  vec_clear(&ssa->out);
  vec_clear(&ssa->map);
  vec_clear(&ssa->defs);
  hashtable_clear(&ssa->def_map);
  vec_clear(&ssa->last_phi);
  vec_clear(&ssa->lookup_worklist);
  vec_clear(&ssa->lookup_phi_values);

  func->is_ssa = true;
}
