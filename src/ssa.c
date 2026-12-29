#include "luvr.h"

static inline Ref remap_operand(const Ref* map, Ref operand) {
  // block, slot, and agg ids are limited to fit in 23 bits so anything that has
  // REF_INS set is a Ref (so we don't need to check the type of the operand,
  // the bit check is enough).
  return (operand & REF_INS) ? map[operand & ~REF_INS] : operand;
}

static inline Ref get_block_val(Ref* slot_row, BlockId block) {
  return slot_row[block.u];
}

static inline void set_block_val(Ref* slot_row, BlockId block, Ref val) {
  slot_row[block.u] = val;
}

// Returns the slot's row of blockvals, or NULL if the slot isn't promoted.
static inline Ref* get_promoted_slot_row(Ssa* ssa, IlFunc* func, SlotId slot) {
  u32 promoted_index = ssa->slot_to_promoted_slot.items[slot.u];
  if (promoted_index == UINT32_MAX) {
    return NULL;
  }
  return &ssa->blockvals.items[promoted_index * func->blocks.num];
}

// Returns the row of blockvals for the slot that addr is the address of, or
// NULL if addr isn't the address of a promoted slot.
static inline Ref* get_promoted_slot_row_of_addr(Ssa* ssa, IlFunc* func, Ref addr) {
  if (!(addr & REF_INS)) {
    return NULL;
  }
  Ins ins = func->ins.items[addr & ~REF_INS];
  if (ins_op(ins) != OP_SLOT) {
    return NULL;
  }
  return get_promoted_slot_row(ssa, func, (SlotId){ins_a(ins)});
}

static inline bool is_promoted_slot(Ssa* ssa, SlotId slot) {
  return ssa->slot_to_promoted_slot.items[slot.u] != UINT32_MAX;
}

// Appends ins to the new stream, with no uses yet.
static Ref push_ins(Ctx* ctx, Ssa* ssa, Ins ins) {
  Ref ret = REF_INS | ssa->out.num;
  *vec_push(ctx, &ssa->out) = ins;
  *vec_push(ctx, &ssa->num_uses) = 0;
  *vec_push(ctx, &ssa->crosses_blocks) = false;
  return ret;
}

// Records a use of operand by an instruction in the block that starts at
// user_block_start. Operands that aren't an instruction's result are ignored.
static inline void record_use(Ssa* ssa, Ref operand, u32 user_block_start) {
  if (!(operand & REF_INS)) {
    return;
  }
  u32 def = operand & ~REF_INS;
  ++ssa->num_uses.items[def];
  // A value is defined before it's used, so it's either defined in the user's
  // block, or before the start of it. The exception is a join's phi, which can be
  // in the instructions of any block, but create_phi sets crosses_blocks for all
  // phis.
  if (def < user_block_start) {
    ssa->crosses_blocks.items[def] = true;
  }
}

// Operands that aren't known yet are 0 in values, and are set by
// set_phi_operand later. The caller records the uses of those.
static Ref create_phi(Ctx* ctx,
                      Ssa* ssa,
                      IlFunc* func,
                      BlockId block,
                      IlType slot_type,
                      Ref* values) {
  // A slot's type is its size in memory, but a phi is a value, and those are at
  // least i32. A value stored to a narrow slot is always in range for the slot's
  // type, so loading it would give the same i32, and it can be used directly.
  bool is_narrow = slot_type >= IT_I8 && slot_type <= IT_U16;
  IlType type = is_narrow ? IT_I32 : slot_type;

  IlBlock* blockp = &func->blocks.items[block.u];

  u32 nargs = blockp->num_preds;
  ASSERT(nargs > 1);

  Ref ret = push_ins(ctx, ssa, ins_make(OP_PHI, type, 0, values[0]));
  for (u32 i = 1; i < nargs; i += 2) {
    push_ins(ctx, ssa, ins_make(OP_EXT, IT_VOID, values[i], i + 1 < nargs ? values[i + 1] : 0));
  }
  ssa->crosses_blocks.items[ret & ~REF_INS] = true;
  // An operand is used at the end of the predecessor that it's for.
  for (u32 i = 0; i < nargs; ++i) {
    BlockId pred = func->preds.items[blockp->preds_first + i];
    record_use(ssa, values[i], func->blocks.items[pred.u].start);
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

static Ref lookup_preds(Ctx* ctx, Ssa* ssa, IlFunc* func, BlockId initial, Ref* row, IlType type) {
  Ref value = UINT32_MAX;
  *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_DISCOVER, initial, {0}};

  while (ssa->lookup_worklist.num > 0) {
    BlockAndState bas = ssa->lookup_worklist.items[ssa->lookup_worklist.num - 1];
    --ssa->lookup_worklist.num;

    if (bas.state == BLS_DISCOVER) {
      // Walk straight up single-pred chains without pushing to worklist.
      BlockId cur = bas.block;

      // 0 isn't a valid Ref, so this lets us determine below whether we exited
      // the loop because of the number of preds, or because we found a value.
      while ((value = get_block_val(row, cur)) == 0 &&
             (func->blocks.items[cur.u].num_preds == 1 || func->blocks.items[cur.u].loop)) {
        // Walk up single pred blocks. Loop headers count as single pred too,
        // because their second and beyond preds are always back edges which
        // have phis created at the beginning of processing the loop header.
        cur = func->preds.items[func->blocks.items[cur.u].preds_first];
      }

      // Reaching the entry block without a value is only possible for a header
      // phi's operand, for a slot that's first stored inside the loop. Definite
      // assignment means that value is never read. It's treated as if it were
      // stored in the entry block, so the blocks walked through are set to it
      // below, as they would be for any other value.
      if (!value && func->blocks.items[cur.u].num_preds == 0) {
        value = REF_UNDEF;
        set_block_val(row, cur, value);
      }

      if (value) {
        // If we found a value, then set that on all the blocks that we just
        // walked up.
        for (BlockId to_set = bas.block; to_set.u != cur.u;
             to_set = func->preds.items[func->blocks.items[to_set.u].preds_first]) {
          set_block_val(row, to_set, value);
        }
      } else {
        // Otherwise, we stopped because we hit a join, not because we found a
        // value. Populate the top (the join), and the block we started the walk
        // from, after discovering all of the join's pred values.

        BlockId join = cur;

        // When the walk reaches the entry block without a value, the value is
        // REF_UNDEF, so a walk that ends without a value always ends at a join.
        ASSERT(func->blocks.items[join.u].num_preds > 1);

        *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_POPULATE, join, bas.block};

        u32 num_preds = func->blocks.items[join.u].num_preds;
        u32 preds_first = func->blocks.items[join.u].preds_first;
        for (u32 i = num_preds; i-- > 0;) {
          BlockId pred = func->preds.items[preds_first + i];
          *vec_push(ctx, &ssa->lookup_worklist) = (BlockAndState){BLS_DISCOVER, pred, {0}};
        }
      }
    } else if (bas.state == BLS_POPULATE) {
      u32 num_preds = func->blocks.items[bas.block.u].num_preds;

      vec_ensure_capacity(ctx, &ssa->scratch_phi_values, num_preds);
      ssa->scratch_phi_values.num = num_preds;

      u32 preds_first = func->blocks.items[bas.block.u].preds_first;
      for (u32 i = 0; i < num_preds; ++i) {
        BlockId pred = func->preds.items[preds_first + i];
        ssa->scratch_phi_values.items[i] = get_block_val(row, pred);
        ASSERT(ssa->scratch_phi_values.items[i] != 0);
      }

      bool trivial = true;
      for (u32 i = 1; i < num_preds; ++i) {
        if (ssa->scratch_phi_values.items[i] != ssa->scratch_phi_values.items[0]) {
          trivial = false;
          break;
        }
      }

      if (trivial) {
        value = ssa->scratch_phi_values.items[0];
      } else {
        value = create_phi(ctx, ssa, func, bas.block, type, ssa->scratch_phi_values.items);
      }

      set_block_val(row, bas.block, value);
      for (BlockId cur = bas.start; cur.u != bas.block.u;
           cur = func->preds.items[func->blocks.items[cur.u].preds_first]) {
        set_block_val(row, cur, value);
      }
    }
  }

  return value;
}

static u32 find_index_of_pred_in_block(IlFunc* func, BlockId look_in, BlockId to_find) {
  IlBlock* block = &func->blocks.items[look_in.u];

  // This function is intended for searching for where backedges need to patch
  // their phis, which should never be index 0 because that's the forward
  // predecessor.
  ASSERT(func->preds.items[block->preds_first].u != to_find.u);

  for (u32 i = 1; block->num_preds; ++i) {
    if (func->preds.items[block->preds_first + i].u == to_find.u) {
      return i;
    }
  }

  ASSERT(false && "not reached");
  return 0;
}

#if BUILD_DEBUG
// Returns operand argi of the PHI at index. Operand 0 is the PHI's b, and the
// rest are two to each EXT after it.
static Ref ssa_phi_operand_debug(const IlFunc* func, u32 index, u32 argi) {
  if (argi == 0) {
    return ins_b(func->ins.items[index]);
  }
  Ins ext = func->ins.items[index + (argi + 1) / 2];
  return argi % 2 == 0 ? ins_b(ext) : ins_a(ext);
}

// Returns whether operand is a value that can be used at instruction user: a
// constant, or the result of an earlier instruction. If forward is true, a
// later instruction's result is also accepted.
static bool ssa_operand_defined_debug(const IlFunc* func, Ref operand, u32 user, bool forward) {
  if (il_ref_is_const(operand)) {
    return operand <= func->consts.num;
  }
  if (!(operand & REF_INS)) {
    return false;
  }
  u32 index = operand & ~REF_INS;
  return (index < user || (forward && index < func->ins.num)) &&
         il_op_has_result[ins_op(func->ins.items[index])];
}

// Checks each block's phi chain. A join's phis are made by a lookup, so they
// can be in any block's instructions. in_chain has an entry for each
// instruction, and starts all false.
static const char* ssa_check_phis_debug(const IlFunc* func, bool* in_chain) {
  for (u32 b = 0; b < func->blocks.num; ++b) {
    const IlBlock* block = &func->blocks.items[b];
    u32 num_preds = block->num_preds;
    for (Ref phi = block->first_phi; phi; phi = ins_a(func->ins.items[phi & ~REF_INS])) {
      u32 index = phi & ~REF_INS;
      if (!(phi & REF_INS) || index >= func->ins.num || ins_op(func->ins.items[index]) != OP_PHI) {
        return "a phi chain links to something that isn't a PHI";
      }
      // This is also what stops a PHI linked twice from making a chain that
      // never ends.
      if (in_chain[index]) {
        return "a PHI is in a phi chain twice";
      }
      in_chain[index] = true;
      // The PHI is followed by exactly num_exts EXTs.
      u32 num_exts = num_preds / 2;
      for (u32 j = 1; j <= num_exts + 1; ++j) {
        bool is_ext = index + j < func->ins.num && ins_op(func->ins.items[index + j]) == OP_EXT;
        if (is_ext != (j <= num_exts)) {
          return "a PHI's operand count isn't its block's number of predecessors";
        }
      }
      Ref first = ssa_phi_operand_debug(func, index, 0);
      bool all_same = true;
      for (u32 argi = 0; argi < num_preds; ++argi) {
        Ref operand = ssa_phi_operand_debug(func, index, argi);
        if (operand == 0) {
          return "a PHI has a missing operand";
        }
        // A header's back edges are from blocks after it, so their operands
        // can be defined after the PHI. The forward edge's value, and every
        // value at a join, was found before the PHI was made. REF_UNDEF is
        // only possible as a PHI's operand.
        bool forward = block->loop && argi > 0;
        if (operand != REF_UNDEF && !ssa_operand_defined_debug(func, operand, index, forward)) {
          return "a PHI's operand isn't defined";
        }
        all_same = all_same && operand == first;
      }
      // A header's phis are made before its back edges are walked, so they
      // can turn out to have the same value on every edge.
      if (all_same && !block->loop) {
        return "a join's PHI has the same operand from every predecessor";
      }
    }
  }
  for (u32 i = 0; i < func->ins.num; ++i) {
    if (ins_op(func->ins.items[i]) == OP_PHI && !in_chain[i]) {
      return "a PHI isn't in any phi chain";
    }
  }
  return NULL;
}

// Checks that each operand of an instruction is defined before it. A PHI's
// operands, in the PHI and the EXTs after it, are checked with its chain
// instead.
static const char* ssa_check_operands_debug(const IlFunc* func) {
  bool in_phi = false;
  for (u32 i = 0; i < func->ins.num; ++i) {
    Ins in = func->ins.items[i];
    IlOp op = ins_op(in);
    in_phi = op == OP_PHI || (in_phi && op == OP_EXT);
    if (in_phi) {
      continue;
    }
    Ref operands[2] = {ins_a(in), ins_b(in)};
    for (u32 k = 0; k < 2; ++k) {
      if (il_op_operands[op][k] != OPND_REF || operands[k] == 0) {
        continue;
      }
      if (operands[k] == REF_UNDEF) {
        return "REF_UNDEF is used by an instruction other than a PHI";
      }
      if (!ssa_operand_defined_debug(func, operands[k], i, false)) {
        return "an operand isn't defined before it's used";
      }
    }
  }
  return NULL;
}

const char* ssa_check_debug(const IlFunc* func) {
  for (u32 i = 0; i < func->ins.num; ++i) {
    Ins in = func->ins.items[i];
    if (ins_op(in) == OP_SLOT && !func->slots.items[ins_a(in)].escaped) {
      return "a promoted slot's SLOT is left";
    }
    // Each block's instructions, including its phis, are from its BLOCK up to
    // its terminator.
    if (i > 0 && il_op_never_falls_through(ins_op(func->ins.items[i - 1])) &&
        ins_op(in) != OP_BLOCK) {
      return "an instruction is after its block's terminator";
    }
  }
  // A block that the walk didn't reach would keep its start in the raw IL.
  for (u32 i = 0; i < func->blocks.num; ++i) {
    u32 start = func->blocks.items[i].start;
    if (start == IL_BLOCK_UNSTARTED) {
      continue;
    }
    if (start >= func->ins.num || ins_op(func->ins.items[start]) != OP_BLOCK ||
        ins_a(func->ins.items[start]) != i) {
      return "a block's start isn't its BLOCK";
    }
  }
  bool* in_chain = calloc(func->ins.num, sizeof(bool));
  ASSERT(in_chain);
  const char* problem = ssa_check_phis_debug(func, in_chain);
  free(in_chain);
  if (problem) {
    return problem;
  }
  return ssa_check_operands_debug(func);
}
#endif

// Fills slot_to_promoted_slot for mapping SlotId to which row of blockvals it
// uses. blockvals is cleared.
static void init_blockvals(Ctx* ctx, Ssa* ssa, IlFunc* func) {
  vec_ensure_capacity(ctx, &ssa->slot_to_promoted_slot, func->slots.num);
  ssa->slot_to_promoted_slot.num = func->slots.num;
  u32 num_promoted = 0;
  for (u32 i = 0; i < func->slots.num; ++i) {
    if (!func->slots.items[i].escaped) {
      ssa->slot_to_promoted_slot.items[i] = num_promoted++;
    } else {
      ssa->slot_to_promoted_slot.items[i] = UINT32_MAX;
    }
  }

  u64 dense_map_size = (u64)func->blocks.num * num_promoted;
  if (dense_map_size > 64 << 20) {
    ctx_error(ctx, NULL, NULL, (SrcLoc){0}, "Function too large.");
  }
  vec_ensure_capacity(ctx, &ssa->blockvals, dense_map_size);
  ssa->blockvals.num = (u32)dense_map_size;
  memset(ssa->blockvals.items, 0, sizeof(Ref) * dense_map_size);
}

void ssa_run(Ctx* ctx, IlFunc* func) {
#if 0
  const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
  if (name->len != 4 || memcmp((const char*)name->str, "main", 4) != 0) {
    func->is_ssa = false;
    return;
  }
#endif

  Ssa* ssa = &ctx->ssa;
  u32 in_num = func->ins.num;
  vec_reserve(ctx, &ssa->out, in_num);
  // These are the results for the previous function until they're cleared here.
  vec_clear(&ssa->num_uses);
  vec_clear(&ssa->crosses_blocks);
  vec_clear(&ssa->calls);
  vec_reserve(ctx, &ssa->num_uses, in_num);
  vec_reserve(ctx, &ssa->crosses_blocks, in_num);
  vec_reserve(ctx, &ssa->map, in_num);
  vec_reserve(ctx, &ssa->last_phi, func->blocks.num);
  vec_reserve(ctx, &ssa->lookup_worklist, 256);
  vec_reserve(ctx, &ssa->scratch_phi_values, 64);
  ssa->last_phi.num = func->blocks.num;
  ssa->map.num = in_num;
#if BUILD_DEBUG
  memset(ssa->map.items, 0xff, sizeof(Ref) * in_num);
  memset(ssa->last_phi.items, 0xff, sizeof(Ref) * func->blocks.num);
#endif

  init_blockvals(ctx, ssa, func);

  // These are copied to locals because the walk's stores through pointers could
  // alias the fields they're read from, which would otherwise be reloaded for
  // each instruction. None of them change during the walk.
  Ref* map = ssa->map.items;
  const Ins* in_items = func->ins.items;
  IlSourcePos* source_pos = func->source_pos.items;
  u32 num_source_pos = func->source_pos.num;

  // The raw index of the instruction that source_pos[pos] starts at, or
  // UINT32_MAX at the end.
  u32 pos = 0;
  u32 next_pos_ins = num_source_pos > 0 ? source_pos[0].ins : UINT32_MAX;

  BlockId cur_block = {UINT32_MAX};

  for (u32 i = 0; i < in_num; ++i) {
    while (i == next_pos_ins) {
      source_pos[pos].ins = ssa->out.num;
      ++pos;
      next_pos_ins = pos < num_source_pos ? source_pos[pos].ins : UINT32_MAX;
    }

    Ins in = in_items[i];
    IlOp op = ins_op(in);

    if (op == OP_BLOCK) {
      cur_block.u = ins_a(in);
      IlBlock* block = &func->blocks.items[cur_block.u];
      block->start = ssa->out.num;

      // The BLOCK is copied before the header's phis, so that start is the
      // BLOCK's index, and so that phis made by lookups here are inside the
      // block rather than after the previous block's terminator.
      push_ins(ctx, ssa, in);

      if (block->loop) {
        // For each loop header block, make a phi for each promoted slot that's
        // in the loop's stored list (the front end tracks all stores to slots
        // within its loop body).
        IlLoop* loop = &func->loops.items[block->loop];
        for (u32 j = loop->stored_first; j != 0; j = func->loop_stores.items[j].next) {
          SlotId slot = func->loop_stores.items[j].slot;
          Ref* slot_row = get_promoted_slot_row(ssa, func, slot);
          if (slot_row) {
            // This is the (only) forward predecessor that naturally enters the
            // loop from the top. Because blocks are processed in order, that
            // block will already have the value for the slot. Back edges
            // (jumping to the top of the loop, continues) haven't been
            // processed yet, so the phi creates them with 0 for those preds.
            // They're set once we get to the end of the back-jumping block.
            BlockId pred0 = func->preds.items[block->preds_first];

            IlType slot_type = func->slots.items[slot.u].type;
            // Note, this uses scratch_phi_values.
            Ref pred0val = lookup_preds(ctx, ssa, func, pred0, slot_row, slot_type);

            vec_ensure_capacity(ctx, &ssa->scratch_phi_values, block->num_preds);
            ssa->scratch_phi_values.num = block->num_preds;
            ssa->scratch_phi_values.items[0] = pred0val;

            memset(&ssa->scratch_phi_values.items[1], 0, sizeof(Ref) * (block->num_preds - 1));
            Ref val =
                create_phi(ctx, ssa, func, cur_block, slot_type, ssa->scratch_phi_values.items);
            set_block_val(slot_row, cur_block, val);
          }
        }
      }

      // Skip the (remapping) copy at the end, because we already manually
      // copied the BLOCK before the PHIs to keep them in the proper expected
      // order.
      continue;

    } else if (op == OP_JMP || op == OP_BR) {
      BlockId target = {op == OP_JMP ? ins_a(in) : ins_b(in)};
      IlBlock* target_block = &func->blocks.items[target.u];
      if (target_block->loop) {
        Ref phi = target_block->first_phi;
        // We're jumping from the end of cur_block back up to target. For every
        // promoted slot, set the value of the slot in cur_block in the phi of
        // target that was created when the block started.
        IlLoop* loop = &func->loops.items[target_block->loop];

        // Find the index of cur_block in target's pred list, which tells us
        // which argument of the phi needs to be replaced.
        u32 phi_argi = find_index_of_pred_in_block(func, target, cur_block);

        for (u32 j = loop->stored_first; j != 0; j = func->loop_stores.items[j].next) {
          SlotId slot = func->loop_stores.items[j].slot;
          Ref* slot_row = get_promoted_slot_row(ssa, func, slot);
          if (slot_row) {
            IlType slot_type = func->slots.items[slot.u].type;
            Ref value = lookup_preds(ctx, ssa, func, cur_block, slot_row, slot_type);
            set_phi_operand(ssa, phi, phi_argi, value);
            record_use(ssa, value, func->blocks.items[cur_block.u].start);

            // Step through the phis by following their 'a' chain.
            phi = ins_a(ssa->out.items[phi & ~REF_INS]);
          }
        }
      }
    } else if (op == OP_SLOT && is_promoted_slot(ssa, (SlotId){ins_a(in)})) {
      continue;
    } else if (op == OP_STORE) {
      ASSERT(cur_block.u != UINT32_MAX);
      Ref* slot_row = get_promoted_slot_row_of_addr(ssa, func, ins_b(in));
      if (slot_row) {
        Ref val = remap_operand(map, ins_a(in));
        set_block_val(slot_row, cur_block, val);
        continue;
      }
    } else if (op == OP_LOAD) {
      ASSERT(cur_block.u != UINT32_MAX);
      Ref* slot_row = get_promoted_slot_row_of_addr(ssa, func, ins_a(in));
      if (slot_row) {
        // A promoted slot is only loaded with its own type.
        map[i] = lookup_preds(ctx, ssa, func, cur_block, slot_row, ins_type(in));
        // Definite assignment means a read always finds a stored value.
        ASSERT(map[i] != REF_UNDEF);
        continue;
      }
    }

    // Remap ref operands from pre-SSA to SSA location for all instructions that
    // we didn't skip due to promotion, and update the map.
    Ref a = remap_operand(map, ins_a(in));
    Ref b = remap_operand(map, ins_b(in));
    u32 block_start = func->blocks.items[cur_block.u].start;
    record_use(ssa, a, block_start);
    record_use(ssa, b, block_start);
    if (op == OP_CALL || op == OP_CALLENV) {
      *vec_push(ctx, &ssa->calls) = ssa->out.num;
    }
    Ref ref = push_ins(ctx, ssa, ins_make(op, ins_type(in), a, b));
    if (il_op_has_result[op]) {
      map[i] = ref;
    }
  }
  ASSERT(pos == num_source_pos);

  vec_swap(Ins, func->ins, ssa->out);
  vec_clear(&ssa->out);
  vec_clear(&ssa->map);
  vec_clear(&ssa->last_phi);
  vec_clear(&ssa->lookup_worklist);
  vec_clear(&ssa->scratch_phi_values);

  func->is_ssa = true;

#if BUILD_DEBUG
  const char* problem = ssa_check_debug(func);
  if (problem) {
    const Name* name = lex_name(ctx, ctx->syms.items[func->sym.u].name);
    fprintf(stderr, "SSA pass in @%.*s: %s\n", name->len, name->str, problem);
    ASSERT(!problem);
  }
#endif
}
