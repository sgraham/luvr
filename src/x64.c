#include "luvr.h"

static const u64 RAX_BIT = 1ull << X64_RAX;
static const u64 RCX_BIT = 1ull << X64_RCX;
static const u64 RDX_BIT = 1ull << X64_RDX;
static const u64 RBX_BIT = 1ull << X64_RBX;
static const u64 RSP_BIT = 1ull << X64_RSP;
static const u64 RBP_BIT = 1ull << X64_RBP;
static const u64 RSI_BIT = 1ull << X64_RSI;
static const u64 RDI_BIT = 1ull << X64_RDI;
static const u64 R8_BIT = 1ull << X64_R8;
static const u64 R9_BIT = 1ull << X64_R9;
static const u64 R10_BIT = 1ull << X64_R10;
static const u64 R11_BIT = 1ull << X64_R11;
static const u64 R12_BIT = 1ull << X64_R12;
static const u64 R13_BIT = 1ull << X64_R13;
static const u64 R14_BIT = 1ull << X64_R14;
static const u64 R15_BIT = 1ull << X64_R15;

#define X64_NOT_SPILLED ((i32)-1)

// An instruction's result which is the index in IlFunc.ins.
typedef struct Value {
  u32 u;
} Value;

u32 x64_outgoing_size(const Ssa* ssa, const IlFunc* func) {
  u32 max_args = 0;
  for (u32 i = 0; i < ssa->calls.num; ++i) {
    Ins ins = func->ins.items[ssa->calls.items[i]];
    // The environment isn't in an argument's position.
    u32 num_args = ins_op(ins) == OP_CALLENV ? ins_b(ins) - 1 : ins_b(ins);
    // The first 4 are in registers, but still have 8 bytes each of home space,
    // even when there are fewer arguments than that.
    num_args = num_args > 4 ? num_args : 4;
    max_args = num_args > max_args ? num_args : max_args;
  }
  return 8 * max_args;
}

void x64_ensure_init(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  if (!x64->code) {
    // The OS gives a large allocation's pages physical memory when they're
    // first written to, so this uses about as much as the largest function's
    // code.
    x64->code = ctx_realloc(ctx, NULL, X64_CODE_SIZE);
  }
  x64->pos = X64_CODE_SIZE;
}

static void x64_func_begin(Ctx* ctx, const IlFunc* func) {
  X64* x64 = &ctx->x64;
  x64_ensure_init(ctx);

  u32 num_ins = func->ins.num;

  vec_ensure_capacity(ctx, &x64->value_to_reg, num_ins);
  x64->value_to_reg.num = num_ins;
  memset(x64->value_to_reg.items, 0xff, sizeof(x64->value_to_reg.items[0]) * num_ins);

  vec_ensure_capacity(ctx, &x64->value_to_spillhome, num_ins);
  x64->value_to_spillhome.num = num_ins;
  memset(x64->value_to_spillhome.items, 0xff, sizeof(x64->value_to_spillhome.items[0]) * num_ins);

  u32 outgoing_size = x64_outgoing_size(&ctx->ssa, func);

  // Calculate the stack offset for each non-promoted slot.
  vec_ensure_capacity(ctx, &x64->slot_offsets, func->slots.num);
  x64->slot_offsets.num = func->slots.num;
  i32 off = outgoing_size;
  for (u32 i = 0; i < func->slots.num; ++i) {
    IlSlot* slot = &func->slots.items[i];
    if (!slot->escaped) {
      continue;
    }
    u32 size = 8;
    u32 align = size;
    if (slot->type == IT_AGG) {
      AggInfo* agg = &ctx->aggs.items[slot->agg.u];
      size = agg->size;
      align = 1u << agg->align_log2;
    }
    off = align_up(off, align);
    x64->slot_offsets.items[i] = off;
    off += size;
  }
  x64->frame_size = align_up(off, 8);

  // rsp is the only register that values can't be assigned to.
  x64->free_regs = 0xffff & ~RSP_BIT;
  x64->used_regs = 0;
  x64->instruction_regs = 0;
  x64->num_moves = 0;
}

// Writes bytes at the addresses just lower than the code written so far.
static void put_instr(Ctx* ctx, const u8* bytes, u32 len) {
  X64* x64 = &ctx->x64;
  if (len > x64->pos) {
    ctx_error(ctx, NULL, NULL, (SrcLoc){0}, "Function too large.");
  }
  x64->pos -= len;
  memcpy(x64->code + x64->pos, bytes, len);
}

// Adds a relocation for the 4 bytes at reloc.off in the instruction that was
// just written by put_instr().
static void add_reloc(Ctx* ctx, ObjReloc reloc) {
  X64* x64 = &ctx->x64;
  reloc.off += x64->pos;
  *vec_push(ctx, &x64->relocs) = reloc;
}

// Returns the REX prefix for an instruction with registers reg and rm in its
// ModRM byte. W makes it a 64-bit operation, and R and B are bit 3 of reg's
// and rm's numbers, which the ModRM byte only has the low 3 bits of.
static u8 x64_rex(X64Size size, X64Reg reg, X64Reg rm) {
  return (u8)(0x40 | (size == X64_SIZE_64) << 3 | (reg >> 3) << 2 | rm >> 3);
}

// Writes the start of an instruction with a register in the ModRM byte's rm
// field to bytes, and returns its length. reg is either a register or the
// opcode extension written as /n in the manuals. An opcode greater than 0xFF is
// the two byte opcode 0x0F, opcode & 0xFF.
static u32 x64_encode_rr(u8* bytes, u32 opcode, X64Size size, u32 reg, X64Reg rm) {
  u32 len = 0;
  // A REX prefix with none of its bits set changes nothing for these
  // instructions, so it's left out.
  u8 rex = x64_rex(size, (X64Reg)reg, rm);
  if (rex != 0x40) {
    bytes[len++] = rex;
  }
  if (opcode > 0xFF) {
    bytes[len++] = 0x0F;
  }
  bytes[len++] = (u8)opcode;
  // A mod field of 3 makes rm a register rather than memory.
  bytes[len++] = (u8)(0xC0 | (reg & 7) << 3 | (rm & 7));
  return len;
}

// Writes the low size bytes of imm to bytes, least significant first, and
// returns size.
static u32 x64_encode_imm(u8* bytes, u64 imm, u32 size) {
  for (u32 i = 0; i < size; ++i) {
    bytes[i] = (u8)(imm >> (8 * i));
  }
  return size;
}

// Writes an instruction with a register in the ModRM byte's reg field and a
// memory operand to bytes, and returns its length, which is at most 9. opcode is
// as for x64_encode_rr(). The instruction has to be written with put_instr_rm().
static u32 x64_encode_rm(u8* bytes, u32 opcode, X64Size size, X64Reg reg, X64Mem mem) {
  ASSERT(!mem.is_data || mem.base == 0);
  u32 len = 0;
  u8 rex = x64_rex(size, reg, mem.base);
  if (rex != 0x40) {
    bytes[len++] = rex;
  }
  if (opcode > 0xFF) {
    bytes[len++] = 0x0F;
  }
  bytes[len++] = (u8)opcode;
  if (mem.is_data) {
    // A mod of 0 and an rm of 5 means a 4 byte displacement from rip.
    bytes[len++] = (u8)((reg & 7) << 3 | 5);
    len += x64_encode_imm(bytes + len, (u64)mem.disp, 4);
    return len;
  }
  // The ModRM byte's mod field is the size of the displacement: 0 for none, 1
  // for 1 byte, and 2 for 4 bytes. With mod 0, an rm of 5 (rbp or r13) means
  // a 4 byte displacement from rip instead, so those always have at least a 1
  // byte displacement.
  u32 mod;
  if (mem.disp == 0 && (mem.base & 7) != X64_RBP) {
    mod = 0;
  } else if (mem.disp >= INT8_MIN && mem.disp <= INT8_MAX) {
    mod = 1;
  } else {
    mod = 2;
  }
  bytes[len++] = (u8)(mod << 6 | (reg & 7) << 3 | (mem.base & 7));
  // An rm of 4 (rsp or r12) means there's a SIB byte for base + index *
  // scale. 0x24 is base 4 and no index.
  if ((mem.base & 7) == X64_RSP) {
    bytes[len++] = 0x24;
  }
  if (mod == 1) {
    len += x64_encode_imm(bytes + len, (u64)mem.disp, 1);
  } else if (mod == 2) {
    len += x64_encode_imm(bytes + len, (u64)mem.disp, 4);
  }
  return len;
}

// Writes an instruction that ends with the bytes from x64_encode_rm() for mem,
// and adds a relocation if mem is data.
static void put_instr_rm(Ctx* ctx, const u8* bytes, u32 len, X64Mem mem) {
  put_instr(ctx, bytes, len);
  if (mem.is_data) {
    // The instruction's last 4 bytes are the offset from rip. The linker adds
    // the distance to the data to them.
    add_reloc(ctx, (ObjReloc){.off = len - 4, .addend = mem.disp, .data = mem.data});
  }
}

static void x64_op_rm(Ctx* ctx, u32 opcode, X64Size size, X64Reg reg, X64Mem mem) {
  u8 bytes[9];
  u32 len = x64_encode_rm(bytes, opcode, size, reg, mem);
  put_instr_rm(ctx, bytes, len, mem);
}

// Writes an instruction with two register operands, reg in the ModRM byte's
// reg field and rm in its rm field. opcode is as for x64_encode_rr().
static void x64_op_rr(Ctx* ctx, u32 opcode, X64Size size, X64Reg reg, X64Reg rm) {
  u8 bytes[4];
  u32 len = x64_encode_rr(bytes, opcode, size, reg, rm);
  put_instr(ctx, bytes, len);
}

// Writes an instruction as x64_op_rr() does, with rm as an 8-bit register.
static void x64_op_rr8(Ctx* ctx, u32 opcode, X64Size size, X64Reg reg, X64Reg rm) {
  u8 bytes[5];
  u32 len = 0;
  // Without a REX prefix, 8-bit registers 4 to 7 are ah, ch, dh, and bh. With
  // one, even with none of its bits set, they're spl, bpl, sil, and dil.
  if (rm >= X64_RSP && x64_rex(size, reg, rm) == 0x40) {
    bytes[len++] = 0x40;
  }
  len += x64_encode_rr(bytes + len, opcode, size, reg, rm);
  put_instr(ctx, bytes, len);
}

void x64_mov_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  ASSERT(dst < X64_REG_COUNT);
  ASSERT(src < X64_REG_COUNT);
  x64_op_rr(ctx, 0x89, size, src, dst);  // mov r/m, r
}

void x64_alu_rr(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Reg src) {
  ASSERT(dst < X64_REG_COUNT);
  ASSERT(src < X64_REG_COUNT);
  // The "op r/m, r" forms of these operations are opcodes 8 * op + 1.
  x64_op_rr(ctx, (u8)(op << 3 | 1), size, src, dst);
}

void x64_test_rr(Ctx* ctx, X64Size size, X64Reg a, X64Reg b) {
  ASSERT(a < X64_REG_COUNT);
  ASSERT(b < X64_REG_COUNT);
  x64_op_rr(ctx, 0x85, size, b, a);  // test r/m, r
}

void x64_mov_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x8B, size, dst, src);  // mov r, r/m
}

void x64_mov_mr(Ctx* ctx, X64Size size, X64Mem dst, X64Reg src) {
  x64_op_rm(ctx, 0x89, size, src, dst);  // mov r/m, r
}

void x64_mov_mr8(Ctx* ctx, X64Mem dst, X64Reg src) {
  u8 bytes[10];
  u32 len = 0;
  // As in x64_op_rr8(), 8-bit registers 4 to 7 need a REX prefix.
  if (src >= X64_RSP && x64_rex(X64_SIZE_32, src, dst.base) == 0x40) {
    bytes[len++] = 0x40;
  }
  len += x64_encode_rm(bytes + len, 0x88, X64_SIZE_32, src, dst);
  put_instr_rm(ctx, bytes, len, dst);
}

void x64_mov_mr16(Ctx* ctx, X64Mem dst, X64Reg src) {
  u8 bytes[10];
  // This prefix makes a 32-bit operation 16 bits. It has to be before REX.
  bytes[0] = 0x66;
  u32 len = 1 + x64_encode_rm(bytes + 1, 0x89, X64_SIZE_32, src, dst);
  put_instr_rm(ctx, bytes, len, dst);
}

void x64_lea(Ctx* ctx, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x8D, X64_SIZE_64, dst, src);
}

void x64_alu_rm(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Mem src) {
  // The "op r, r/m" forms of these operations are opcodes 8 * op + 3.
  x64_op_rm(ctx, (u8)(op << 3 | 3), size, dst, src);
}

void x64_mov_ri(Ctx* ctx, X64Size size, X64Reg dst, i64 imm) {
  u8 bytes[10];
  u32 len = 0;
  ASSERT(size == X64_SIZE_64 || (imm >= INT32_MIN && imm <= UINT32_MAX));
  // A 32-bit move zeroes the upper 32 bits of dst, so it's also the shortest
  // 64-bit move of any value that fits in a u32.
  if (size == X64_SIZE_32 || (u64)imm <= UINT32_MAX) {
    // mov r32, imm32 has the register's number in the opcode, and no ModRM
    // byte, so REX.B is the only bit that might be needed.
    u8 rex = x64_rex(X64_SIZE_32, X64_RAX, dst);
    if (rex != 0x40) {
      bytes[len++] = rex;
    }
    bytes[len++] = (u8)(0xB8 + (dst & 7));
    len += x64_encode_imm(bytes + len, (u64)imm, 4);
  } else if (imm >= INT32_MIN && imm <= INT32_MAX) {
    len = x64_encode_rr(bytes, 0xC7, size, 0, dst);  // mov r/m64, imm32
    len += x64_encode_imm(bytes + len, (u64)imm, 4);
  } else {
    bytes[len++] = x64_rex(X64_SIZE_64, X64_RAX, dst);
    bytes[len++] = (u8)(0xB8 + (dst & 7));  // mov r64, imm64
    len += x64_encode_imm(bytes + len, (u64)imm, 8);
  }
  put_instr(ctx, bytes, len);
}

void x64_alu_ri(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, i32 imm) {
  u8 bytes[7];
  u32 len;
  // 0x83 is "op r/m, imm8", with imm8 sign-extended, and 0x81 is
  // "op r/m, imm32". Both have op in the ModRM byte's reg field. With eax or
  // rax, there's an imm32 form that's 1 byte shorter.
  if (imm >= INT8_MIN && imm <= INT8_MAX) {
    len = x64_encode_rr(bytes, 0x83, size, op, dst);
    len += x64_encode_imm(bytes + len, (u64)imm, 1);
  } else if (dst == X64_RAX) {
    // "op eax, imm32" is opcode 8 * op + 5, with no ModRM byte.
    len = 0;
    if (size == X64_SIZE_64) {
      bytes[len++] = 0x48;  // REX.W
    }
    bytes[len++] = (u8)(op << 3 | 5);
    len += x64_encode_imm(bytes + len, (u64)imm, 4);
  } else {
    len = x64_encode_rr(bytes, 0x81, size, op, dst);
    len += x64_encode_imm(bytes + len, (u64)imm, 4);
  }
  put_instr(ctx, bytes, len);
}

void x64_imul_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x0FAF, size, dst, src);  // imul r, r/m
}

void x64_imul_rri(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src, i32 imm) {
  u8 bytes[7];
  u32 len;
  if (imm >= INT8_MIN && imm <= INT8_MAX) {
    len = x64_encode_rr(bytes, 0x6B, size, dst, src);  // imul r, r/m, imm8
    len += x64_encode_imm(bytes + len, (u64)imm, 1);
  } else {
    len = x64_encode_rr(bytes, 0x69, size, dst, src);  // imul r, r/m, imm32
    len += x64_encode_imm(bytes + len, (u64)imm, 4);
  }
  put_instr(ctx, bytes, len);
}

void x64_cqo(Ctx* ctx, X64Size size) {
  u8 bytes[2];
  u32 len = 0;
  if (size == X64_SIZE_64) {
    bytes[len++] = 0x48;  // REX.W
  }
  bytes[len++] = 0x99;
  put_instr(ctx, bytes, len);
}

void x64_rep_stosb(Ctx* ctx) {
  static const u8 rep_stosb[] = {0xF3, 0xAA};
  put_instr(ctx, rep_stosb, sizeof(rep_stosb));
}

void x64_rep_movsb(Ctx* ctx) {
  static const u8 rep_movsb[] = {0xF3, 0xA4};
  put_instr(ctx, rep_movsb, sizeof(rep_movsb));
}

// Writes one of the instructions with opcode 0xF7 and one register operand.
// ext is the opcode extension in the ModRM byte's reg field.
static void x64_op_f7(Ctx* ctx, u32 ext, X64Size size, X64Reg reg) {
  u8 bytes[3];
  u32 len = x64_encode_rr(bytes, 0xF7, size, ext, reg);
  put_instr(ctx, bytes, len);
}

void x64_neg(Ctx* ctx, X64Size size, X64Reg reg) {
  x64_op_f7(ctx, 3, size, reg);
}

void x64_div(Ctx* ctx, X64Size size, X64Reg src) {
  x64_op_f7(ctx, 6, size, src);
}

void x64_idiv(Ctx* ctx, X64Size size, X64Reg src) {
  x64_op_f7(ctx, 7, size, src);
}

void x64_shift_cl(Ctx* ctx, X64Shift op, X64Size size, X64Reg dst) {
  u8 bytes[3];
  u32 len = x64_encode_rr(bytes, 0xD3, size, op, dst);  // op r/m, cl
  put_instr(ctx, bytes, len);
}

void x64_shift_ri(Ctx* ctx, X64Shift op, X64Size size, X64Reg dst, u32 count) {
  ASSERT(count < (size == X64_SIZE_64 ? 64u : 32u));
  u8 bytes[4];
  u32 len;
  if (count == 1) {
    len = x64_encode_rr(bytes, 0xD1, size, op, dst);  // op r/m, 1
  } else {
    len = x64_encode_rr(bytes, 0xC1, size, op, dst);  // op r/m, imm8
    len += x64_encode_imm(bytes + len, count, 1);
  }
  put_instr(ctx, bytes, len);
}

void x64_setcc(Ctx* ctx, X64Cond cond, X64Reg dst) {
  // The ModRM byte's reg field isn't used, so it's 0.
  x64_op_rr8(ctx, 0x0F90 + cond, X64_SIZE_32, X64_RAX, dst);
}

void x64_cmovcc(Ctx* ctx, X64Cond cond, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x0F40 + cond, size, dst, src);
}

void x64_movzx8(Ctx* ctx, X64Reg dst, X64Reg src) {
  x64_op_rr8(ctx, 0x0FB6, X64_SIZE_32, dst, src);
}

void x64_movzx16(Ctx* ctx, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x0FB7, X64_SIZE_32, dst, src);
}

void x64_movsx8(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr8(ctx, 0x0FBE, size, dst, src);
}

void x64_movsx16(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x0FBF, size, dst, src);
}

void x64_movsxd(Ctx* ctx, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x63, X64_SIZE_64, dst, src);
}

void x64_movzx8_rm(Ctx* ctx, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x0FB6, X64_SIZE_32, dst, src);
}

void x64_movzx16_rm(Ctx* ctx, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x0FB7, X64_SIZE_32, dst, src);
}

void x64_movsx8_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x0FBE, size, dst, src);
}

void x64_movsx16_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x0FBF, size, dst, src);
}

// push and pop are always 64 bits. Their opcode has the low 3 bits of the
// register's number, and REX.B has bit 3.
static void x64_push_pop(Ctx* ctx, u8 opcode, X64Reg reg) {
  u8 bytes[2];
  u32 len = 0;
  if (reg >= X64_R8) {
    bytes[len++] = 0x41;
  }
  bytes[len++] = (u8)(opcode + (reg & 7));
  put_instr(ctx, bytes, len);
}

void x64_push(Ctx* ctx, X64Reg reg) {
  x64_push_pop(ctx, 0x50, reg);
}

void x64_pop(Ctx* ctx, X64Reg reg) {
  x64_push_pop(ctx, 0x58, reg);
}

void x64_ret(Ctx* ctx) {
  static const u8 ret[] = {0xC3};
  put_instr(ctx, ret, sizeof(ret));
}

void x64_ud2(Ctx* ctx) {
  static const u8 ud2[] = {0x0F, 0x0B};
  put_instr(ctx, ud2, sizeof(ud2));
}

// Writes an instruction with a one byte opcode and a 4 byte offset to sym.
static void x64_op_sym(Ctx* ctx, u8 opcode, SymId sym) {
  u8 bytes[5] = {opcode};
  put_instr(ctx, bytes, sizeof(bytes));
  add_reloc(ctx, (ObjReloc){.off = 1, .sym = sym, .is_sym = true});
}

void x64_call(Ctx* ctx, SymId sym) {
  x64_op_sym(ctx, 0xE8, sym);
}

// Returns the distance to target from the end of the next instruction to be
// written, which is what a jump's offset is relative to.
static u32 x64_jump_dist(Ctx* ctx, u32 target) {
  ASSERT(target >= ctx->x64.pos);
  return target - ctx->x64.pos;
}

void x64_jmp(Ctx* ctx, u32 target) {
  u8 bytes[5];
  u32 len = 0;
  u32 dist = x64_jump_dist(ctx, target);
  if (dist <= INT8_MAX) {
    bytes[len++] = 0xEB;  // jmp rel8
    len += x64_encode_imm(bytes + len, dist, 1);
  } else {
    bytes[len++] = 0xE9;  // jmp rel32
    len += x64_encode_imm(bytes + len, dist, 4);
  }
  put_instr(ctx, bytes, len);
}

void x64_jcc(Ctx* ctx, X64Cond cond, u32 target) {
  u8 bytes[6];
  u32 len = 0;
  u32 dist = x64_jump_dist(ctx, target);
  if (dist <= INT8_MAX) {
    bytes[len++] = (u8)(0x70 + cond);  // jcc rel8
    len += x64_encode_imm(bytes + len, dist, 1);
  } else {
    bytes[len++] = 0x0F;
    bytes[len++] = (u8)(0x80 + cond);  // jcc rel32
    len += x64_encode_imm(bytes + len, dist, 4);
  }
  put_instr(ctx, bytes, len);
}

// The distance back isn't known when the jump is written, so these always use
// rel32.
X64PatchId x64_jmp_back(Ctx* ctx) {
  static const u8 jmp[] = {0xE9, 0, 0, 0, 0};
  put_instr(ctx, jmp, sizeof(jmp));
  return (X64PatchId){ctx->x64.pos + 1};
}

X64PatchId x64_jcc_back(Ctx* ctx, X64Cond cond) {
  u8 bytes[6] = {0x0F, (u8)(0x80 + cond)};
  put_instr(ctx, bytes, sizeof(bytes));
  return (X64PatchId){ctx->x64.pos + 2};
}

void x64_patch_back(Ctx* ctx, X64PatchId patch) {
  X64* x64 = &ctx->x64;
  // The offset is negative, and relative to the end of its 4 bytes.
  x64_encode_imm(x64->code + patch.u, x64->pos - (patch.u + 4), 4);
}

// The registers that a function has to restore before it returns, other than
// rsp.
#define X64_NONVOLATILE_REGS \
  (RBX_BIT | RBP_BIT | RSI_BIT | RDI_BIT | R12_BIT | R13_BIT | R14_BIT | R15_BIT)

// The registers that can have different values after a call.
#define X64_VOLATILE_REGS \
  (RAX_BIT | RCX_BIT | RDX_BIT | R8_BIT | R9_BIT | R10_BIT | R11_BIT)

typedef struct X64Frame {
  u64 pushed_regs;  // 1 << X64Reg is set for each.
  u32 size;         // How much is subtracted from rsp after the pushes.
} X64Frame;

static X64Frame x64_frame(const X64* x64) {
  X64Frame frame = {
      .pushed_regs = x64->used_regs & X64_NONVOLATILE_REGS,
      .size = x64->frame_size,
  };
  if (frame.pushed_regs == 0 && frame.size == 0) {
    return frame;
  }
  // rsp has to be a multiple of 16 in the function's body. The caller's rsp was
  // a multiple of 16 when it called this function, and the call pushed the 8
  // byte return address, so the pushes and frame.size have to make up the rest.
  u32 pushed_size = 8;
  for (X64Reg reg = X64_RAX; reg <= X64_R15; ++reg) {
    pushed_size += (frame.pushed_regs >> reg & 1) * 8;
  }
  frame.size += (pushed_size + frame.size) % 16;
  // The stack grows a page at a time, when the page after the last one is
  // touched, so a larger frame would have to touch each of its pages in order.
  CHECK(frame.size < 4096);
  return frame;
}

static void x64_prologue(Ctx* ctx, X64Frame frame) {
  if (frame.size > 0) {
    x64_alu_ri(ctx, X64_SUB, X64_SIZE_64, X64_RSP, frame.size);
  }
  for (X64Reg reg = X64_R15 + 1; reg-- > X64_RAX;) {
    if (frame.pushed_regs >> reg & 1) {
      x64_push(ctx, reg);
    }
  }
}

// The unwinder recognizes an epilogue by its instructions, so there can't be
// anything else in it.
static void x64_epilogue(Ctx* ctx, X64Frame frame) {
  x64_ret(ctx);
  for (X64Reg reg = X64_RAX; reg <= X64_R15; ++reg) {
    if (frame.pushed_regs >> reg & 1) {
      x64_pop(ctx, reg);
    }
  }
  if (frame.size > 0) {
    x64_alu_ri(ctx, X64_ADD, X64_SIZE_64, X64_RSP, frame.size);
  }
}

// Appends the code that's been written to ctx->obj.text, with its relocations
// converted to offsets in ctx->obj.text.
static void x64_append_to_obj(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  Obj* obj = &ctx->obj;
  u32 start = obj->text.num;
  u32 len = X64_CODE_SIZE - x64->pos;
  if (len == 0) {
    // An empty function's body has no code.
    return;
  }
  vec_reserve(ctx, &obj->text, len);
  memcpy(obj->text.items + start, x64->code + x64->pos, len);
  obj->text.num += len;
  for (u32 i = 0; i < x64->relocs.num; ++i) {
    ObjReloc reloc = x64->relocs.items[i];
    reloc.off = start + reloc.off - x64->pos;
    *vec_push(ctx, &obj->text_relocs) = reloc;
  }
  vec_clear(&x64->relocs);
  x64->pos = X64_CODE_SIZE;
}

static bool value_has_reg(X64* x64, Value val) {
  ASSERT(val.u < x64->value_to_reg.num);
  return x64->value_to_reg.items[val.u] != X64_REG_NONE;
}

static X64Reg value_get_reg(X64* x64, Value val) {
  ASSERT(value_has_reg(x64, val));
  return x64->value_to_reg.items[val.u];
}

static bool value_is_param(const IlFunc* func, Value val, u32* param_num) {
  ASSERT(val.u < func->ins.num);
  Ins ins = func->ins.items[val.u];
  if (ins_op(ins) == OP_PARAM) {
    if (param_num) {
      *param_num = ins_a(ins);
    }
    return true;
  }
  return false;
}

static void value_assign_reg(X64* x64, Value val, X64Reg reg) {
  ASSERT(x64->value_to_reg.items[val.u] == X64_REG_NONE);
  x64->value_to_reg.items[val.u] = reg;
  x64->reg_to_value[reg] = val.u;
  x64->free_regs &= ~(1ull << reg);
  x64->used_regs |= 1ull << reg;
}

static void value_release_reg(X64* x64, Value val) {
  X64Reg reg = x64->value_to_reg.items[val.u];
  ASSERT(reg != X64_REG_NONE);
  ASSERT(x64->reg_to_value[reg] == val.u);
  x64->value_to_reg.items[val.u] = X64_REG_NONE;
  x64->free_regs |= 1ull << reg;
}
static bool value_has_spillhome(X64* x64, Value val) {
  return x64->value_to_spillhome.items[val.u] != X64_NOT_SPILLED;
}

static X64Mem value_spillhome_mem(X64* x64, Value val) {
  ASSERT(value_has_spillhome(x64, val));
  return (X64Mem){.base = X64_RSP, .disp = x64->value_to_spillhome.items[val.u]};
}

static X64Reg x64_param_reg(u32 param_num) {
  ASSERT(param_num < 4);
  static const X64Reg arrival[] = {X64_RCX, X64_RDX, X64_R8, X64_R9};
  return arrival[param_num];
}

// The order registers are allocated in. Parameter arrival registers come after
// RAX, R10, and R11, to avoid mucking with those unnecessarily. The nonvolatile
// registers are last because they have to be saved.
static const X64Reg x64_reg_order[] = {
    X64_RAX, X64_R10, X64_R11, X64_RCX, X64_RDX, X64_R8,  X64_R9,  X64_RBX,
    X64_RBP, X64_RSI, X64_RDI, X64_R12, X64_R13, X64_R14, X64_R15,
};

static inline bool reg_is_free(X64* x64, X64Reg reg) {
  u64 bit = 1ull << reg;
  return (x64->free_regs & bit) && !(x64->instruction_regs & bit);
}

static X64Reg free_preferred(X64* x64, const IlFunc* func, Value val) {
  u32 param_num;
  if (value_is_param(func, val, &param_num) && param_num < 4) {
    X64Reg reg = x64_param_reg(param_num);
    if (reg_is_free(x64, reg)) {
      return reg;
    }
  }
  return X64_REG_NONE;
}

static Value choose_value_to_spill(X64* x64) {
  u64 regs = 0xffff & ~(RSP_BIT | x64->free_regs | x64->instruction_regs);
  ASSERT(regs != 0 && "every register needed?");
  u32 first = UINT32_MAX;
  for (X64Reg reg = X64_RAX; reg < X64_REG_COUNT; ++reg) {
    if (regs & (1ull << reg) && x64->reg_to_value[reg] < first) {
      first = x64->reg_to_value[reg];
    }
  }
  return (Value){first};
}

static void value_spill(Ctx* ctx, Value val) {
  X64* x64 = &ctx->x64;
  if (!value_has_spillhome(x64, val)) {
    x64->value_to_spillhome.items[val.u] = x64->frame_size;
    x64->frame_size += 8;
  }
  X64Reg reg = value_get_reg(x64, val);
  value_release_reg(x64, val);
  // We're walking backwards, so copy the value into the register here which
  // will be the reload in forward order.
  x64_mov_rm(ctx, X64_SIZE_64, reg, value_spillhome_mem(x64, val));
}

static X64Reg find_free_register(X64* x64) {
  for (u32 i = 0; i < COUNTOF(x64_reg_order); ++i) {
    X64Reg reg = x64_reg_order[i];
    if (reg_is_free(x64, reg)) {
      return reg;
    }
  }
  return X64_REG_NONE;
}

static X64Reg find_free_register_or_spill(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  X64Reg reg = find_free_register(x64);
  if (reg == X64_REG_NONE) {
    Value val = choose_value_to_spill(x64);
    reg = value_get_reg(x64, val);
    value_spill(ctx, val);
  }
  return reg;
}

static X64Reg value_get_or_assign_reg(Ctx* ctx, const IlFunc* func, Value val) {
  X64* x64 = &ctx->x64;
  if (!value_has_reg(x64, val)) {
    X64Reg preferred = free_preferred(x64, func, val);
    value_assign_reg(x64, val,
                     preferred != X64_REG_NONE ? preferred : find_free_register_or_spill(ctx));
  }

  X64Reg reg = value_get_reg(x64, val);
  x64->instruction_regs |= 1ull << reg;
  return reg;
}

// Which registers have to be saved isn't known until all of the function's body
// has been written. The epilogue runs after the body, so it can't be written to
// x64->code before it, and is appended separately.
static void x64_func_end(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  X64Frame frame = x64_frame(x64);
  x64_prologue(ctx, frame);
  x64_append_to_obj(ctx);
  x64_epilogue(ctx, frame);
  x64_append_to_obj(ctx);
}

// Replaces the function's code with a ud2, for a function that uses an operation
// that doesn't have code generation yet.
static void x64_func_end_unsupported(Ctx* ctx) {
  x64_ud2(ctx);
  x64_append_to_obj(ctx);
}

typedef enum OperandKind {
  OPERAND_VALUE,
  OPERAND_INT,
  OPERAND_DATA_ADDR,
} OperandKind;

typedef struct Operand {
  OperandKind kind;
  IlType type;  // IT_I64 for OPERAND_DATA_ADDR.
  union {
    Value val;    // OPERAND_VALUE
    i64 imm;      // OPERAND_INT
    DataId data;  // OPERAND_DATA_ADDR
  };
} Operand;

static_assert(sizeof(Operand) == 16, "size");

static Operand decode_operand(const IlFunc* func, Ref ref) {
  ASSERT(ref != 0 && ref != REF_UNDEF);
  if (ref & REF_INS) {
    Value val = {ref & ~REF_INS};
    return (Operand){.kind = OPERAND_VALUE, .type = ins_type(func->ins.items[val.u]), .val = val};
  }
  u32 index = ref - 1;
  u64 bits = func->consts.items[index];
  IlType type = func->const_types.items[index];
  if (type == IT_DATA) {
    return (Operand){.kind = OPERAND_DATA_ADDR, .type = IT_I64, .data = {(u32)bits}};
  }
  // Symbols are only used as the target of a call, which doesn't decode them.
  ASSERT(type != IT_SYM);
  return (Operand){.kind = OPERAND_INT, .type = type, .imm = (i64)bits};
}

// Returns whether the operand can be the immediate of an instruction.
static bool operand_fits_in_imm(Operand opnd) {
  return opnd.kind == OPERAND_INT && opnd.imm >= INT32_MIN && opnd.imm <= INT32_MAX;
}

static X64Size x64_size(IlType type) {
  ASSERT(type >= IT_I8 && type <= IT_I64);
  return type == IT_I64 ? X64_SIZE_64 : X64_SIZE_32;
}

static X64Alu il_op_to_x64_alu_op(IlOp il_op) {
  // clang-format off
  switch (il_op) {
    case OP_ADD: return X64_ADD;
    case OP_SUB: return X64_SUB;
    case OP_XOR: return X64_XOR;
    case OP_AND: return X64_AND;
    case OP_OR: return X64_OR;
    default: ASSERT(false && "todo");
  }
  // clang-format on
  return -1;
}

// A register or an immediate, for instructions that can have either.
typedef struct X64Src {
  X64Reg reg;  // X64_REG_NONE for an immediate.
  i32 imm;
} X64Src;

static void add_move(X64* x64, X64Move move) {
  if (move.kind == X64_MOVE_REG && move.src == move.dest) {
    return;
  }
  ASSERT(x64->num_moves < COUNTOF(x64->moves));
  for (u32 i = 0; i < x64->num_moves; ++i) {
    ASSERT(x64->moves[i].dest != move.dest);
  }
  x64->moves[x64->num_moves++] = move;
}

static i32 popcount(u64 v) {
#if COMPILER_MSVC
  return (i32)__popcnt64(v);
#else
  return (i32)__builtin_popcountll(v);
#endif
}

static i32 frame_offset_for_param(X64Frame* frame, u32 param_num) {
  ASSERT(param_num >= 4 && "should be in register?");
  i32 offset = frame->size;
  offset += 8 * popcount(frame->pushed_regs);
  offset += 8;  // return address?
  offset += 8 * (i32)param_num;
  return offset;
}

static void write_move(Ctx* ctx, X64Move move) {
  X64Size size = x64_size(move.type);
  switch (move.kind) {
    case X64_MOVE_REG:
      x64_mov_rr(ctx, size, move.dest, move.src);
      break;
    case X64_MOVE_INT:
      x64_mov_ri(ctx, size, move.dest, move.imm);
      break;
    case X64_MOVE_DATA_ADDR:
      x64_lea(ctx, move.dest, (X64Mem){.data = move.data, .is_data = true});
      break;
    case X64_MOVE_STACK_PARAM: {
      // It's a little sus to use x64_frame here, but ok. The frame size for
      // call temporaries and slots is figured out at function start, and spill
      // homes are added later during the walk. But, those are all finished by
      // the time we're getting OP_PARAMs which are the first (last walked)
      // thing in the function.
      X64Frame frame = x64_frame(&ctx->x64);
      x64_mov_rm(ctx, size, move.dest,
                 (X64Mem){.base = X64_RSP, .disp = frame_offset_for_param(&frame, move.param_num)});
      break;
    }
  }
}

// Returns whether any of the moves that haven't been written yet writes to reg.
static bool any_move_writes_to(const X64* x64, X64Reg reg) {
  for (u32 i = 0; i < x64->num_moves; ++i) {
    if (x64->moves[i].dest == reg) {
      return true;
    }
  }
  return false;
}

// Returns the index of a move that can run after all of the others. The other
// moves run before it, so none of them can write to its source. Only a register
// can be written to by another move, so any other kind can always be last.
static u32 find_last_move(const X64* x64) {
  // If there's more than one, the last one added is used, so that moves that
  // don't affect each other run in the order they were added.
  for (u32 i = x64->num_moves; i-- > 0;) {
    X64Move move = x64->moves[i];
    if (move.kind != X64_MOVE_REG || !any_move_writes_to(x64, move.src)) {
      return i;
    }
  }
  return UINT32_MAX;
}

// Returns a register to break a cycle of moves with.
static X64Reg find_move_temp(X64* x64) {
  static const X64Reg temps[] = {X64_RAX, X64_R10, X64_R11};
  for (u32 i = 0; i < COUNTOF(temps); ++i) {
    if ((x64->free_regs & (1ull << temps[i])) && !any_move_writes_to(x64, temps[i])) {
      return temps[i];
    }
  }
  ASSERT(false && "no register to break a cycle of moves with");
  return X64_REG_NONE;
}

// Writes the moves added for an instruction, and ends its reservations. This is
// called after the instruction is written, so that the moves run before it.
//
// The moves have to work as if they all ran at the same time, so that each one
// gets the value that its source had before any of them ran. For example, if a
// function's parameters b and c arrive in rdx and r8, and have to be moved to r8
// and r10, c has to be moved first, because moving b overwrites it:
//
//   mov r10, r8
//   mov r8, rdx
//
// The code is written backwards, so each time around the loop writes the move
// that runs last out of the ones that are left.
static void write_moves(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  while (x64->num_moves > 0) {
    u32 last = find_last_move(x64);

    // If there's a move that can be ordered before all the others, then do it,
    // and look for the next one.
    if (last != UINT32_MAX) {
      write_move(ctx, x64->moves[last]);
      // Keep the rest in the order they were added.
      --x64->num_moves;
      memmove(&x64->moves[last], &x64->moves[last + 1], sizeof(X64Move) * (x64->num_moves - last));
      continue;
    }

    // If there wasn't one, then there's a cycle, so break it by picking the
    // first one to introduce a temporary. TODO: This will have to get fancier
    // once we compile phis because then 0 could be a reader of something that's
    // in a cycle, but changing its dest wouldn't break the cycle.
    X64Move* move = &x64->moves[0];
    X64Reg temp = find_move_temp(x64);
    x64_mov_rr(ctx, x64_size(move->type), move->dest, temp);
    move->dest = temp;
  }
  x64->instruction_regs = 0;
}

// Releases d's register, but reserves it for the instruction that's being
// written. This is for instructions that write to the result's register before
// all of their operands have been read, so none of the operands can be given it.
// If it's only written at the end, value_release_reg() is enough. This has to be
// before any other reservations, so that reserve_specific_regs() doesn't treat d
// as a value that has to be kept.
static void value_release_and_reserve_reg(X64* x64, Value d) {
  ASSERT(x64->instruction_regs == 0);
  x64->instruction_regs |= 1ull << value_get_reg(x64, d);
  value_release_reg(x64, d);
}

// Reserves the registers in the mask regs, for instructions that can only use
// those. If there's a value in one of them that's used later, it's kept in
// another register during the instruction, and moved back after it. The result's
// register can already be reserved, because it can be one of regs.
static void reserve_specific_regs(Ctx* ctx, u64 regs) {
  X64* x64 = &ctx->x64;
  x64->instruction_regs |= regs;
  for (X64Reg reg = X64_RAX; reg <= X64_R15; ++reg) {
    if ((regs & ~x64->free_regs) & (1ull << reg)) {
      Value val = {x64->reg_to_value[reg]};
      X64Reg other = find_free_register(x64);
      if (other == X64_REG_NONE) {
        value_spill(ctx, val);
      } else {
        value_release_reg(x64, val);
        value_assign_reg(x64, val, other);
        x64_mov_rr(ctx, X64_SIZE_64, reg, value_get_reg(x64, val));
      }
    }
  }
}

// Reserves a register that isn't being used, and returns it.
static X64Reg reserve_unused_reg(Ctx* ctx) {
  X64Reg reg = find_free_register_or_spill(ctx);
  ctx->x64.instruction_regs |= 1ull << reg;
  ctx->x64.used_regs |= 1ull << reg;
  return reg;
}

// Adds a move of a constant operand to reg.
static void add_const_move(X64* x64, Operand opnd, X64Reg reg, IlType type) {
  ASSERT(opnd.kind != OPERAND_VALUE);
  X64Move move = {.dest = reg, .type = type};
  if (opnd.kind == OPERAND_DATA_ADDR) {
    move.kind = X64_MOVE_DATA_ADDR;
    move.data = opnd.data;
  } else {
    move.kind = X64_MOVE_INT;
    move.imm = opnd.imm;
  }
  add_move(x64, move);
}

// Returns a register that has the operand's value in it.
static X64Reg operand_to_any_reg(Ctx* ctx, const IlFunc* func, Operand opnd) {
  if (opnd.kind == OPERAND_VALUE) {
    return value_get_or_assign_reg(ctx, func, opnd.val);
  }
  X64Reg reg = reserve_unused_reg(ctx);
  add_const_move(&ctx->x64, opnd, reg, opnd.type);
  return reg;
}

// Returns an immediate for a constant that fits in one, or a register that has
// the operand's value in it.
static X64Src operand_to_any_reg_or_imm(Ctx* ctx, const IlFunc* func, Operand opnd) {
  if (operand_fits_in_imm(opnd)) {
    return (X64Src){.reg = X64_REG_NONE, .imm = (i32)opnd.imm};
  }
  return (X64Src){.reg = operand_to_any_reg(ctx, func, opnd)};
}

// Puts the operand's value in reg, which has to be reserved.
static void operand_to_specific_reg(Ctx* ctx,
                                    const IlFunc* func,
                                    Operand opnd,
                                    X64Reg reg,
                                    IlType type) {
  X64* x64 = &ctx->x64;
  ASSERT(x64->instruction_regs & (1ull << reg));
  if (opnd.kind != OPERAND_VALUE) {
    add_const_move(x64, opnd, reg, type);
    return;
  }
  // If the value can be computed in reg, there's no need for a move.
  if (!value_has_reg(x64, opnd.val) && free_preferred(x64, func, opnd.val) == X64_REG_NONE) {
    value_assign_reg(x64, opnd.val, reg);
  }
  X64Reg src = value_get_or_assign_reg(ctx, func, opnd.val);
  add_move(x64, (X64Move){.kind = X64_MOVE_REG, .dest = reg, .type = type, .src = src});
}

static X64Mem operand_to_mem(Ctx* ctx, const IlFunc* func, Ref ref) {
  i32 disp = 0;
  while (ref & REF_INS) {
    Ins ins = func->ins.items[ref & ~REF_INS];
    if (ins_op(ins) == OP_SLOT) {
      return (X64Mem){.base = X64_RSP, .disp = disp + ctx->x64.slot_offsets.items[ins_a(ins)]};
    }
    if (ins_op(ins) != OP_ADD) {
      break;
    }
    Operand b = decode_operand(func, ins_b(ins));
    if (!operand_fits_in_imm(b)) {
      break;
    }
    disp += (i32)b.imm;
    ref = ins_a(ins);
  }
  Operand base = decode_operand(func, ref);
  if (base.kind == OPERAND_DATA_ADDR) {
    return (X64Mem){.data = base.data, .is_data = true, .disp = disp};
  }
  return (X64Mem){.base = operand_to_any_reg(ctx, func, base), .disp = disp};
}

static X64Mem mem_at_offset(X64Mem mem, u32 off) {
  mem.disp += (i32)off;
  return mem;
}

static void x64_alu(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Src src) {
  if (src.reg == X64_REG_NONE) {
    x64_alu_ri(ctx, op, size, dst, src.imm);
  } else {
    x64_alu_rr(ctx, op, size, dst, src.reg);
  }
}

static void read_mov_chunk(Ctx* ctx, X64Mem mem, u32 bit, X64Reg reg) {
  switch (bit) {
    // clang-format off
    case 1: x64_movzx8_rm(ctx, reg, mem); break;
    case 2: x64_movzx16_rm(ctx, reg, mem); break;
    case 4: x64_mov_rm(ctx, X64_SIZE_32, reg, mem); break;
    default: x64_mov_rm(ctx, X64_SIZE_64, reg, mem); break;
    // clang-format on
  }
}

static void write_mov_chunk(Ctx* ctx, X64Mem mem, u32 bit, X64Reg reg) {
  switch (bit) {
    // clang-format off
    case 1: x64_mov_mr8(ctx, mem, reg); break;
    case 2: x64_mov_mr16(ctx, mem, reg); break;
    case 4: x64_mov_mr(ctx, X64_SIZE_32, mem, reg); break;
    default: x64_mov_mr(ctx, X64_SIZE_64, mem, reg); break;
    // clang-format on
  }
}

static u32 find_params_end(const IlFunc* func) {
  ASSERT(ins_op(func->ins.items[0]) == OP_BLOCK);
  u32 end = 1;  // The first instruction is the BLOCK.
  while (end < func->ins.num && (ins_op(func->ins.items[end]) == OP_PARAM ||
                                 ins_op(func->ins.items[end]) == OP_PARAMAGG)) {
    ++end;
 }
  return end;
}

static void write_params(Ctx* ctx, const IlFunc* func, u32 params_end) {
  X64* x64 = &ctx->x64;
  ASSERT(ins_op(func->ins.items[0]) == OP_BLOCK);

  // First (backwards-wise), any PARAM with a register needs to be moved from
  // its function param reg or stack location into where it needs to be for code
  // below here, and then the register freed.
  for (u32 i = params_end; i-- > 1;) {
    Ins ins = func->ins.items[i];
    ASSERT(ins_op(ins) != OP_PARAMAGG && "todo");
    u32 param_num = ins_a(ins);
    Value val = {i};
    if (value_has_reg(x64, val)) {
      X64Reg reg = value_get_reg(x64, val);
      value_release_reg(x64, val);
      X64Move move = (X64Move){.dest = reg, .type = ins_type(ins)};
      if (param_num < 4) {
        move.kind = X64_MOVE_REG;
        move.src = x64_param_reg(param_num);
      } else {
        move.kind = X64_MOVE_STACK_PARAM;
        move.param_num = param_num;
      }
      add_move(x64, move);
    }
  }

  // Next, actually execute all those moves (this has to be batched so that
  // they're all performed as if in parallel).
  write_moves(ctx);

  // Now, do all the spillhome copies which can use rax because it's available
  // because we've just entered the function (in reverse order).
  X64Frame frame = x64_frame(x64);
  for (u32 i = params_end; i-- > 1;) {
    Value val = {i};
    u32 param_num;
    if (!value_is_param(func, val, &param_num) || !value_has_spillhome(x64, val)) {
      continue;
    }
    if (param_num < 4) {
      x64_mov_mr(ctx, X64_SIZE_64, value_spillhome_mem(x64, val), x64_param_reg(param_num));
    } else {
      x64_mov_mr(ctx, X64_SIZE_64, value_spillhome_mem(x64, val), X64_RAX);
      x64_mov_rm(ctx, x64_size(ins_type(func->ins.items[i])), X64_RAX,
                 (X64Mem){.base = X64_RSP, .disp = frame_offset_for_param(&frame, param_num)});
    }
  }
}

void x64_func(Ctx* ctx, const IlFunc* func) {
  // TODO: The prelude uses operations that don't have code generation yet.
  if (ctx->syms.items[func->sym.u].module == ctx->modules.items[MODULE_PRELUDE]) {
    return;
  }

  Obj* obj = &ctx->obj;
  *vec_push(ctx, &obj->funcs) = (ObjFunc){.sym = func->sym, .off = obj->text.num};
  ASSERT(func->is_ssa);

  x64_func_begin(ctx, func);

  X64* x64 = &ctx->x64;

  u32 params_end = find_params_end(func);

  for (u32 ins_i = func->ins.num; ins_i-- > params_end;) {
    Ins ins = func->ins.items[ins_i];
    IlOp op = ins_op(ins);
    Value d = {ins_i};

    if (value_has_spillhome(x64, d)) {
      // We're walking backwards, so if we got to a value that has a spillhome,
      // then something later in the function had to evict it, and at that point
      // copied the value *back into* the register that was spilled (so that it
      // was available above that point). So, up here earlier in the function,
      // we need to actually do the spill that copies the value into memory from
      // its register. If we're at the definition here (which is common in
      // simpler cases) then this will be assigning a register for this value,
      // when it writes the move into memory, and then that register will then
      // be immediately released at the LOAD in the switch below.
      //
      // PARAMs are not handled in this loop (whether they have spillhomes or
      // not), only in write_params.
      x64_mov_mr(ctx, X64_SIZE_64, value_spillhome_mem(x64, d),
                 value_get_or_assign_reg(ctx, func, d));
    }

    // Reset which registers are in use for this instruction.
    x64->instruction_regs = 0;

    if (il_op_has_result[op] && !value_has_reg(x64, d) && op != OP_CALL) {
      // If it's not a call, and there's no register assigned for this value
      // (%D) already in reverse order, then it's never used, so we don't need
      // it at all.
      continue;
    }

    X64Reg dst = X64_REG_NONE;
    X64Size size = X64_SIZE_NONE;
    if (il_op_has_result[op] && value_has_reg(x64, d)) {
      dst = value_get_reg(x64, d);
      size = x64_size(ins_type(ins));
    }

    switch (op) {
      case OP_RET: {
        // The body's last instruction ends at the end of x64->code, and the
        // epilogue will be just after it in ctx->obj.text. A RET at the end of
        // the body runs into the epilogue, otherwise we jump to it.
        const u32 epilogue_pos = X64_CODE_SIZE;
        if (x64->pos != epilogue_pos) {
          x64_jmp(ctx, epilogue_pos);
        }
        if (ins_a(ins) == 0) {
          break;
        }

        Operand a = decode_operand(func, ins_a(ins));
        reserve_specific_regs(ctx, RAX_BIT);
        operand_to_specific_reg(ctx, func, a, X64_RAX, a.type);
        break;
      }

      case OP_EQ:
      case OP_NE:
      case OP_LT:
      case OP_LE:
      case OP_GT:
      case OP_GE:
      case OP_ULT:
      case OP_ULE:
      case OP_UGT:
      case OP_UGE: {
        static X64Cond op_to_cond[] = {
            [OP_EQ] = X64_COND_E,    //
            [OP_NE] = X64_COND_NE,   //
            [OP_LT] = X64_COND_L,    //
            [OP_LE] = X64_COND_LE,   //
            [OP_GT] = X64_COND_G,    //
            [OP_GE] = X64_COND_GE,   //
            [OP_ULT] = X64_COND_B,   //
            [OP_ULE] = X64_COND_BE,  //
            [OP_UGT] = X64_COND_A,   //
            [OP_UGE] = X64_COND_AE,  //
        };
        Operand a = decode_operand(func, ins_a(ins));
        Operand b = decode_operand(func, ins_b(ins));
        if (a.kind != OPERAND_VALUE && b.kind == OPERAND_VALUE) {
          Operand tmp = a;
          a = b;
          b = tmp;
          op = il_op_swap_compare(op);
        }
        value_release_reg(x64, d);
        X64Reg a_reg = operand_to_any_reg(ctx, func, a);
        X64Src b_src = operand_to_any_reg_or_imm(ctx, func, b);
        x64_movzx8(ctx, dst, dst);
        x64_setcc(ctx, op_to_cond[op], dst);
        x64_alu(ctx, X64_CMP, size, a_reg, b_src);
        break;
      }

      case OP_SAR:
      case OP_SHR:
      case OP_SHL: {
        Operand a = decode_operand(func, ins_a(ins));
        Operand b = decode_operand(func, ins_b(ins));
        static X64Shift op_to_shift[] = {
            [OP_SHL] = X64_SHL,  //
            [OP_SHR] = X64_SHR,  //
            [OP_SAR] = X64_SAR,  //
        };
        value_release_and_reserve_reg(x64, d);
        if (b.kind == OPERAND_INT) {
          operand_to_specific_reg(ctx, func, a, dst, ins_type(ins));
          x64_shift_ri(ctx, op_to_shift[op], size, dst,
                       (i32)b.imm & (size == X64_SIZE_64 ? 63 : 31));
          break;
        }
        reserve_specific_regs(ctx, RCX_BIT);
        // The count is in rcx, so the result has to be somewhere else until
        // after the shift.
        X64Reg shifted = dst;
        if (dst == X64_RCX) {
          shifted = reserve_unused_reg(ctx);
          x64_mov_rr(ctx, size, dst, shifted);
        }
        operand_to_specific_reg(ctx, func, a, shifted, ins_type(ins));
        operand_to_specific_reg(ctx, func, b, X64_RCX, ins_type(ins));
        x64_shift_cl(ctx, op_to_shift[op], size, shifted);
        break;
      }

      case OP_MAX:
      case OP_MIN:
      case OP_UMIN:
      case OP_UMAX: {
        Operand a = decode_operand(func, ins_a(ins));
        Operand b = decode_operand(func, ins_b(ins));
        value_release_and_reserve_reg(x64, d);
        operand_to_specific_reg(ctx, func, a, dst, ins_type(ins));
        X64Reg b_reg = operand_to_any_reg(ctx, func, b);
        static X64Cond op_to_cond[] = {
            [OP_MIN] = X64_COND_G,
            [OP_MAX] = X64_COND_L,
            [OP_UMIN] = X64_COND_A,
            [OP_UMAX] = X64_COND_B,
        };
        x64_cmovcc(ctx, op_to_cond[op], size, dst, b_reg);
        x64_alu_rr(ctx, X64_CMP, size, dst, b_reg);
        break;
      }

      case OP_SEXT8:
      case OP_SEXT16:
      case OP_SEXT32:
      case OP_ZEXT8:
      case OP_ZEXT16:
      case OP_ZEXT32: {
        value_release_reg(x64, d);
        X64Reg a_reg = operand_to_any_reg(ctx, func, decode_operand(func, ins_a(ins)));
        // clang-format off
        switch (op) {
          case OP_SEXT8: x64_movsx8(ctx, size, dst, a_reg); break;
          case OP_SEXT16: x64_movsx16(ctx, size, dst, a_reg); break;
          case OP_SEXT32: x64_movsxd(ctx, dst, a_reg); break;
          case OP_ZEXT8: x64_movzx8(ctx, dst, a_reg); break;
          case OP_ZEXT16: x64_movzx16(ctx, dst, a_reg); break;
          case OP_ZEXT32: x64_mov_rr(ctx, X64_SIZE_32, dst, a_reg); break;
          default: ASSERT(false && "not reached");
        }
        // clang-format on
        break;
      }

      case OP_TRUNC: {
        value_release_reg(x64, d);
        X64Reg a_reg = operand_to_any_reg(ctx, func, decode_operand(func, ins_a(ins)));
        if (dst != a_reg) {
          x64_mov_rr(ctx, X64_SIZE_32, dst, a_reg);
        }
        break;
      }

      case OP_NEG:
        value_release_and_reserve_reg(x64, d);
        operand_to_specific_reg(ctx, func, decode_operand(func, ins_a(ins)), dst, ins_type(ins));
        x64_neg(ctx, size, dst);
        break;

      case OP_MUL: {
        Operand a = decode_operand(func, ins_a(ins));
        Operand b = decode_operand(func, ins_b(ins));
        if (operand_fits_in_imm(b)) {
          value_release_reg(x64, d);
          X64Reg a_reg = operand_to_any_reg(ctx, func, a);
          x64_imul_rri(ctx, size, dst, a_reg, (i32)b.imm);
        } else {
          value_release_and_reserve_reg(x64, d);
          operand_to_specific_reg(ctx, func, a, dst, ins_type(ins));
          X64Reg b_reg = operand_to_any_reg(ctx, func, b);
          x64_imul_rr(ctx, size, dst, b_reg);
        }
        break;
      }

      case OP_REM:
      case OP_UREM:
      case OP_DIV:
      case OP_UDIV: {
        // The dividend is in rdx:rax. The quotient is written to rax, and the
        // remainder to rdx.
        value_release_and_reserve_reg(x64, d);
        reserve_specific_regs(ctx, RAX_BIT | RDX_BIT);
        operand_to_specific_reg(ctx, func, decode_operand(func, ins_a(ins)), X64_RAX,
                                ins_type(ins));
        X64Reg b_reg = operand_to_any_reg(ctx, func, decode_operand(func, ins_b(ins)));
        X64Reg result = op == OP_DIV || op == OP_UDIV ? X64_RAX : X64_RDX;
        if (dst != result) {
          x64_mov_rr(ctx, size, dst, result);
        }
        if (op == OP_DIV || op == OP_REM) {
          x64_idiv(ctx, size, b_reg);
          x64_cqo(ctx, size);
        } else {
          x64_div(ctx, size, b_reg);
          x64_alu_rr(ctx, X64_XOR, X64_SIZE_32, X64_RDX, X64_RDX);
        }
        break;
      }

      case OP_ADD:
      case OP_SUB:
      case OP_AND:
      case OP_OR:
      case OP_XOR: {
        value_release_and_reserve_reg(x64, d);
        operand_to_specific_reg(ctx, func, decode_operand(func, ins_a(ins)), dst, ins_type(ins));
        X64Src b_src = operand_to_any_reg_or_imm(ctx, func, decode_operand(func, ins_b(ins)));
        x64_alu(ctx, il_op_to_x64_alu_op(op), size, dst, b_src);
        break;
      }

#define SWITCH_TO_REPS 64
#define LOWEST_BIT(x) ((x) & (~(x) + 1))

      case OP_ZERO: {
        ASSERT(!value_has_reg(x64, d));
        u32 bytes = ctx->aggs.items[ins_b(ins)].size;
        if (bytes > SWITCH_TO_REPS) {
          reserve_specific_regs(ctx, RAX_BIT | RCX_BIT | RDI_BIT);
          x64->used_regs |= RDI_BIT;
          operand_to_specific_reg(ctx, func, decode_operand(func, ins_a(ins)), X64_RDI, IT_I64);
          x64_rep_stosb(ctx);
          x64_mov_ri(ctx, X64_SIZE_32, X64_RCX, bytes);
          x64_alu_rr(ctx, X64_XOR, X64_SIZE_32, X64_RAX, X64_RAX);
          break;
        }
        X64Mem into = operand_to_mem(ctx, func, ins_a(ins));
        X64Reg zero_reg = reserve_unused_reg(ctx);
        for (u32 left = bytes; left > 0; ) {
          u32 bytes_to_handle = (left % 8 == 0) ? 8 : LOWEST_BIT(left);
          left -= bytes_to_handle;
          write_mov_chunk(ctx, mem_at_offset(into, left), bytes_to_handle, zero_reg);
        }
        x64_alu_rr(ctx, X64_XOR, X64_SIZE_32, zero_reg, zero_reg);
        break;
      }

      case OP_COPY: {
        ASSERT(!value_has_reg(x64, d));
        Ins next_ins = func->ins.items[ins_i + 1];
        ASSERT(ins_op(next_ins) == OP_EXTAGG);
        u32 bytes = ctx->aggs.items[ins_a(next_ins)].size;

        if (bytes > SWITCH_TO_REPS) {
          reserve_specific_regs(ctx, RCX_BIT | RSI_BIT | RDI_BIT);
          x64->used_regs |= RDI_BIT | RSI_BIT;
          operand_to_specific_reg(ctx, func, decode_operand(func, ins_a(ins)), X64_RDI, IT_I64);
          operand_to_specific_reg(ctx, func, decode_operand(func, ins_b(ins)), X64_RSI, IT_I64);
          x64_rep_movsb(ctx);
          x64_mov_ri(ctx, X64_SIZE_32, X64_RCX, bytes);
          break;;
        }

        X64Mem into = operand_to_mem(ctx, func, ins_a(ins));
        X64Mem from = operand_to_mem(ctx, func, ins_b(ins));
        X64Reg reg = reserve_unused_reg(ctx);
        for (u32 left = bytes; left > 0;) {
          u32 bytes_to_handle = (left % 8 == 0) ? 8 : LOWEST_BIT(left);
          left -= bytes_to_handle;
          write_mov_chunk(ctx, mem_at_offset(into, left), bytes_to_handle, reg);
          read_mov_chunk(ctx, mem_at_offset(from, left), bytes_to_handle, reg);
        }
        break;
      }

#undef LOWEST_BIT
#undef SWITCH_TO_REPS

      case OP_SLOT: {
        SlotId slot = {ins_a(ins)};
        value_release_reg(x64, d);
        x64_lea(ctx, dst, (X64Mem){.base = X64_RSP, .disp = x64->slot_offsets.items[slot.u]});
        break;
      }

      case OP_LOAD: {
        value_release_reg(x64, d);
        X64Mem from = operand_to_mem(ctx, func, ins_a(ins));
        switch (ins_type(ins)) {
          case IT_I8:
            x64_movsx8_rm(ctx, X64_SIZE_32, dst, from);
            break;
          case IT_U8:
            x64_movzx8_rm(ctx, dst, from);
            break;
          case IT_I16:
            x64_movsx16_rm(ctx, X64_SIZE_32, dst, from);
            break;
          case IT_U16:
            x64_movzx16_rm(ctx, dst, from);
            break;
          case IT_I32:
            x64_mov_rm(ctx, X64_SIZE_32, dst, from);
            break;
          case IT_I64:
            x64_mov_rm(ctx, X64_SIZE_64, dst, from);
            break;
          default:
            ASSERT(false && "todo");
            x64_ud2(ctx);
            break;
        }
        break;
      }

      case OP_STORE: {
        ASSERT(!value_has_reg(x64, d));
        Operand a = decode_operand(func, ins_a(ins));
        X64Mem to = operand_to_mem(ctx, func, ins_b(ins));
        X64Reg val = operand_to_any_reg(ctx, func, a);
        switch (ins_type(ins)) {
          case IT_I8:
          case IT_U8:
            x64_mov_mr8(ctx, to, val);
            break;
          case IT_I16:
          case IT_U16:
            x64_mov_mr16(ctx, to, val);
            break;
          case IT_I32:
            x64_mov_mr(ctx, X64_SIZE_32, to, val);
            break;
          case IT_I64:
            x64_mov_mr(ctx, X64_SIZE_64, to, val);
            break;
          default:
            ASSERT(false && "todo");
            x64_ud2(ctx);
            break;
        }
        break;
      }

      case OP_PARAM: {
        ASSERT(false && "shouldn't be processing params in this loop");
        break;
      }

      case OP_CALL: {
        if (dst != X64_REG_NONE) {
          value_release_and_reserve_reg(x64, d);
        }

        // Reserve and eject everything from volatile registers because they're
        // (assumed) clobbered across calls.
        reserve_specific_regs(ctx, X64_VOLATILE_REGS);

        if (dst != X64_REG_NONE && dst != X64_RAX) {
          x64_mov_rr(ctx, size, dst, X64_RAX);
        }

        Ref target = ins_a(ins);
        u32 const_index = target - 1;
        ASSERT(il_ref_is_const(target) && func->const_types.items[const_index] == IT_SYM);
        x64_call(ctx, (SymId){(u32)func->consts.items[const_index]});

        // All of the arguments could need more registers than there are if they
        // were handled as one instruction. Instead, the moves to the argument
        // registers are written first, and then each stack argument is written as
        // if it was a separate STORE that runs before them.
        u32 arg_count = ins_b(ins);
        for (u32 j = 0; j < arg_count; ++j) {
          Ins ext = func->ins.items[ins_i + 1 + j / 2];
          Operand arg = decode_operand(func, j % 2 ? ins_b(ext) : ins_a(ext));
          if (j < 4) {
            operand_to_specific_reg(ctx, func, arg, x64_param_reg(j), arg.type);
          } else {
            if (j == 4) {
              write_moves(ctx);
            }
            X64Reg src = operand_to_any_reg(ctx, func, arg);
            x64_mov_mr(ctx, x64_size(arg.type), (X64Mem){.base = X64_RSP, .disp = 8 * j}, src);
            write_moves(ctx);
          }
        }
        break;
      }

      case OP_BLOCK:
      case OP_EXT:
      case OP_EXTAGG:
        break;

      default:
        fprintf(stderr, "TODO: %u: %s\n", ins_i, il_op_names[ins_op(func->ins.items[ins_i])]);
        x64_func_end_unsupported(ctx);
        return;
    }

    write_moves(ctx);
  }

  write_params(ctx, func, params_end);

  x64_func_end(ctx);
}
