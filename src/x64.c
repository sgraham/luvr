#include "luvr.h"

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

// Writes an instruction with a one byte opcode and two register operands, reg
// in the ModRM byte's reg field and rm in its rm field.
static void x64_op_rr(Ctx* ctx, u8 opcode, X64Size size, X64Reg reg, X64Reg rm) {
  u8 bytes[3];
  u32 len = 0;
  // A REX prefix with none of its bits set changes nothing for these
  // instructions, so it's left out.
  u8 rex = x64_rex(size, reg, rm);
  if (rex != 0x40) {
    bytes[len++] = rex;
  }
  bytes[len++] = opcode;
  // A mod field of 3 makes rm a register rather than memory.
  bytes[len++] = (u8)(0xC0 | (reg & 7) << 3 | (rm & 7));
  x64_put(ctx, bytes, len);
}

void x64_mov_rr(Ctx* ctx, X64Size size, X64Reg dst, X64Reg src) {
  x64_op_rr(ctx, 0x89, size, src, dst);  // mov r/m, r
}

void x64_alu_rr(Ctx* ctx, X64Alu op, X64Size size, X64Reg dst, X64Reg src) {
  // The "op r/m, r" forms of these operations are opcodes 8 * op + 1.
  x64_op_rr(ctx, (u8)(op << 3 | 1), size, src, dst);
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
  x64_func_begin(ctx);

  // There's no code generator yet. A function that calls another by name
  // jumps to the first one, so that there's a relocation to it. Every other
  // function returns 0. The code is written backwards, so ret is written
  // before xor.
  SymId callee;
  if (x64_first_callee(func, &callee)) {
    static const u8 jmp[] = {0xE9, 0, 0, 0, 0};  // jmp rel32
    x64_put(ctx, jmp, sizeof(jmp));
    x64_reloc(ctx, 1, callee);
  } else {
    x64_ret(ctx);
    x64_alu_rr(ctx, X64_XOR, X64_SIZE_32, X64_RAX, X64_RAX);
  }
  x64_func_end(ctx);
}
