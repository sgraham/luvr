#include "luvr.h"

// Gets the buffer ready for a new function's code.
static void x64_func_begin(Ctx* ctx) {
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
    static const u8 ret[] = {0xC3};
    static const u8 xor_eax[] = {0x31, 0xC0};  // xor eax, eax
    x64_put(ctx, ret, sizeof(ret));
    x64_put(ctx, xor_eax, sizeof(xor_eax));
  }
  x64_func_end(ctx);
}
