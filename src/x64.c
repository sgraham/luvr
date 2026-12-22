#include "luvr.h"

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

void x64_func_begin(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  if (!x64->code) {
    // The OS gives a large allocation's pages physical memory when they're
    // first written to, so this uses about as much as the largest function's
    // code.
    x64->code = ctx_realloc(ctx, NULL, X64_CODE_SIZE);
  }
  x64->pos = X64_CODE_SIZE;
}

// Writes bytes at the addresses just lower than the code written so far.
static void x64_put(Ctx* ctx, const u8* bytes, u32 len) {
  X64* x64 = &ctx->x64;
  if (len > x64->pos) {
    ctx_error(ctx, NULL, NULL, (SrcLoc){0}, "Function too large.");
  }
  x64->pos -= len;
  memcpy(x64->code + x64->pos, bytes, len);
}

// Adds a relocation to sym for the 4 bytes at off in the instruction that was
// just written by x64_put().
static void x64_reloc(Ctx* ctx, u32 off, SymId sym) {
  X64* x64 = &ctx->x64;
  *vec_push(ctx, &x64->relocs) = (ObjReloc){.off = x64->pos + off, .sym = sym};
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
static u32 x64_encode_imm(u8* bytes, uint64_t imm, u32 size) {
  for (u32 i = 0; i < size; ++i) {
    bytes[i] = (u8)(imm >> (8 * i));
  }
  return size;
}

// Writes an instruction with a one byte opcode, a register in the ModRM byte's
// reg field, and a memory operand.
static void x64_op_rm(Ctx* ctx, u8 opcode, X64Size size, X64Reg reg, X64Mem mem) {
  u8 bytes[8];
  u32 len = 0;
  u8 rex = x64_rex(size, reg, mem.base);
  if (rex != 0x40) {
    bytes[len++] = rex;
  }
  bytes[len++] = opcode;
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
    len += x64_encode_imm(bytes + len, (uint64_t)mem.disp, 1);
  } else if (mod == 2) {
    len += x64_encode_imm(bytes + len, (uint64_t)mem.disp, 4);
  }
  x64_put(ctx, bytes, len);
}

// Writes an instruction with two register operands, reg in the ModRM byte's
// reg field and rm in its rm field. opcode is as for x64_encode_rr().
static void x64_op_rr(Ctx* ctx, u32 opcode, X64Size size, X64Reg reg, X64Reg rm) {
  u8 bytes[4];
  u32 len = x64_encode_rr(bytes, opcode, size, reg, rm);
  x64_put(ctx, bytes, len);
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
  x64_put(ctx, bytes, len);
}

void x64_mov_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x89, size, src, dst);  // mov r/m, r
}

void x64_alu_rr(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Reg src) {
  // The "op r/m, r" forms of these operations are opcodes 8 * op + 1.
  x64_op_rr(ctx, (u8)(op << 3 | 1), size, src, dst);
}

void x64_mov_rm(Ctx* ctx, X64Size size, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x8B, size, dst, src);  // mov r, r/m
}

void x64_mov_mr(Ctx* ctx, X64Size size, X64Mem dst, X64Reg src) {
  x64_op_rm(ctx, 0x89, size, src, dst);  // mov r/m, r
}

void x64_lea(Ctx* ctx, X64Reg dst, X64Mem src) {
  x64_op_rm(ctx, 0x8D, X64_SIZE_64, dst, src);
}

void x64_alu_rm(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Mem src) {
  // The "op r, r/m" forms of these operations are opcodes 8 * op + 3.
  x64_op_rm(ctx, (u8)(op << 3 | 3), size, dst, src);
}

void x64_mov_ri(Ctx* ctx, X64Size size, X64Reg dst, int64_t imm) {
  u8 bytes[10];
  u32 len = 0;
  ASSERT(size == X64_SIZE_64 || (imm >= INT32_MIN && imm <= UINT32_MAX));
  // A 32-bit move zeroes the upper 32 bits of dst, so it's also the shortest
  // 64-bit move of any value that fits in a u32.
  if (size == X64_SIZE_32 || (uint64_t)imm <= UINT32_MAX) {
    // mov r32, imm32 has the register's number in the opcode, and no ModRM
    // byte, so REX.B is the only bit that might be needed.
    u8 rex = x64_rex(X64_SIZE_32, X64_RAX, dst);
    if (rex != 0x40) {
      bytes[len++] = rex;
    }
    bytes[len++] = (u8)(0xB8 + (dst & 7));
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 4);
  } else if (imm >= INT32_MIN && imm <= INT32_MAX) {
    len = x64_encode_rr(bytes, 0xC7, size, 0, dst);  // mov r/m64, imm32
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 4);
  } else {
    bytes[len++] = x64_rex(X64_SIZE_64, X64_RAX, dst);
    bytes[len++] = (u8)(0xB8 + (dst & 7));  // mov r64, imm64
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 8);
  }
  x64_put(ctx, bytes, len);
}

void x64_alu_ri(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, i32 imm) {
  u8 bytes[7];
  u32 len;
  // 0x83 is "op r/m, imm8", with imm8 sign-extended, and 0x81 is
  // "op r/m, imm32". Both have op in the ModRM byte's reg field. With eax or
  // rax, there's an imm32 form that's 1 byte shorter.
  if (imm >= INT8_MIN && imm <= INT8_MAX) {
    len = x64_encode_rr(bytes, 0x83, size, op, dst);
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 1);
  } else if (dst == X64_RAX) {
    // "op eax, imm32" is opcode 8 * op + 5, with no ModRM byte.
    len = 0;
    if (size == X64_SIZE_64) {
      bytes[len++] = 0x48;  // REX.W
    }
    bytes[len++] = (u8)(op << 3 | 5);
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 4);
  } else {
    len = x64_encode_rr(bytes, 0x81, size, op, dst);
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 4);
  }
  x64_put(ctx, bytes, len);
}

void x64_imul_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x0FAF, size, dst, src);  // imul r, r/m
}

void x64_imul_rri(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src, i32 imm) {
  u8 bytes[7];
  u32 len;
  if (imm >= INT8_MIN && imm <= INT8_MAX) {
    len = x64_encode_rr(bytes, 0x6B, size, dst, src);  // imul r, r/m, imm8
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 1);
  } else {
    len = x64_encode_rr(bytes, 0x69, size, dst, src);  // imul r, r/m, imm32
    len += x64_encode_imm(bytes + len, (uint64_t)imm, 4);
  }
  x64_put(ctx, bytes, len);
}

void x64_cqo(Ctx* ctx, X64Size size) {
  u8 bytes[2];
  u32 len = 0;
  if (size == X64_SIZE_64) {
    bytes[len++] = 0x48;  // REX.W
  }
  bytes[len++] = 0x99;
  x64_put(ctx, bytes, len);
}

// Writes one of the instructions with opcode 0xF7 and one register operand.
// ext is the opcode extension in the ModRM byte's reg field.
static void x64_op_f7(Ctx* ctx, u32 ext, X64Size size, X64Reg reg) {
  u8 bytes[3];
  u32 len = x64_encode_rr(bytes, 0xF7, size, ext, reg);
  x64_put(ctx, bytes, len);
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
  x64_put(ctx, bytes, len);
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
  x64_put(ctx, bytes, len);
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

// push and pop are always 64 bits. Their opcode has the low 3 bits of the
// register's number, and REX.B has bit 3.
static void x64_push_pop(Ctx* ctx, u8 opcode, X64Reg reg) {
  u8 bytes[2];
  u32 len = 0;
  if (reg >= X64_R8) {
    bytes[len++] = 0x41;
  }
  bytes[len++] = (u8)(opcode + (reg & 7));
  x64_put(ctx, bytes, len);
}

void x64_push(Ctx* ctx, X64Reg reg) {
  x64_push_pop(ctx, 0x50, reg);
}

void x64_pop(Ctx* ctx, X64Reg reg) {
  x64_push_pop(ctx, 0x58, reg);
}

void x64_ret(Ctx* ctx) {
  static const u8 ret[] = {0xC3};
  x64_put(ctx, ret, sizeof(ret));
}

void x64_ud2(Ctx* ctx) {
  static const u8 ud2[] = {0x0F, 0x0B};
  x64_put(ctx, ud2, sizeof(ud2));
}

// Writes an instruction with a one byte opcode and a 4 byte offset to sym.
static void x64_op_sym(Ctx* ctx, u8 opcode, SymId sym) {
  u8 bytes[5] = {opcode};
  x64_put(ctx, bytes, sizeof(bytes));
  x64_reloc(ctx, 1, sym);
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
  x64_put(ctx, bytes, len);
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
  x64_put(ctx, bytes, len);
}

// The distance back isn't known when the jump is written, so these always use
// rel32.
X64PatchId x64_jmp_back(Ctx* ctx) {
  static const u8 jmp[] = {0xE9, 0, 0, 0, 0};
  x64_put(ctx, jmp, sizeof(jmp));
  return (X64PatchId){ctx->x64.pos + 1};
}

X64PatchId x64_jcc_back(Ctx* ctx, X64Cond cond) {
  u8 bytes[6] = {0x0F, (u8)(0x80 + cond)};
  x64_put(ctx, bytes, sizeof(bytes));
  return (X64PatchId){ctx->x64.pos + 2};
}

void x64_patch_back(Ctx* ctx, X64PatchId patch) {
  X64* x64 = &ctx->x64;
  // The offset is negative, and relative to the end of its 4 bytes.
  x64_encode_imm(x64->code + patch.u, x64->pos - (patch.u + 4), 4);
}

// Appends the function's code to ctx->obj.text, with its relocations converted
// to offsets in ctx->obj.text.
static void x64_func_end(Ctx* ctx) {
  X64* x64 = &ctx->x64;
  Obj* obj = &ctx->obj;
  u32 start = obj->text.num;
  u32 len = X64_CODE_SIZE - x64->pos;
  vec_reserve(ctx, &obj->text, len);
  memcpy(obj->text.items + start, x64->code + x64->pos, len);
  obj->text.num += len;
  for (u32 i = 0; i < x64->relocs.num; ++i) {
    ObjReloc reloc = x64->relocs.items[i];
    reloc.off = start + reloc.off - x64->pos;
    *vec_push(ctx, &obj->text_relocs) = reloc;
  }
  vec_clear(&x64->relocs);
}

// Sets *callee to the first function that's called by name in func. Returns
// false if there isn't one.
static bool x64_first_callee(const IlFunc* func, SymId* callee) {
  for (u32 i = 0; i < func->ins.num; ++i) {
    Ins ins = func->ins.items[i];
    Ref ref = ins_a(ins);
    if (ins_op(ins) == OP_CALL && il_ref_is_const(ref) &&
        func->const_types.items[ref - 1] == IT_SYM) {
      *callee = (SymId){(u32)func->consts.items[ref - 1]};
      return true;
    }
  }
  return false;
}

void x64_func(Ctx* ctx, const IlFunc* func) {
  Obj* obj = &ctx->obj;
  *vec_push(ctx, &obj->funcs) = (ObjFunc){.sym = func->sym, .off = obj->text.num};
  ASSERT(func->is_ssa);
  x64_func_begin(ctx);
  ctx->x64.outgoing_size = x64_outgoing_size(&ctx->ssa, func);

  // There's no code generator yet. A function that calls another by name
  // jumps to the first one, so that there's a relocation to it. Every other
  // function returns 0. The code is written backwards, so ret is written
  // before xor.
  SymId callee;
  if (x64_first_callee(func, &callee)) {
    x64_op_sym(ctx, 0xE9, callee);  // jmp rel32
  } else {
    x64_ret(ctx);
    x64_alu_rr(ctx, X64_XOR, X64_SIZE_32, X64_RAX, X64_RAX);
  }
  x64_func_end(ctx);
}
