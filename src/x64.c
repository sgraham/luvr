#include "luvr.h"

static void x64_bytes(Ctx* ctx, const u8* bytes, u32 len) {
  Obj* obj = &ctx->obj;
  vec_reserve(ctx, &obj->text, len);
  memcpy(obj->text.items + obj->text.num, bytes, len);
  obj->text.num += len;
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

  // There's no code generator yet. A function that calls another by name
  // jumps to the first one, so that there's a relocation to it. Every other
  // function returns 0.
  SymId callee;
  if (!x64_first_callee(func, &callee)) {
    static const u8 body[] = {
        0x31, 0xC0,  // xor eax, eax
        0xC3,        // ret
    };
    x64_bytes(ctx, body, sizeof(body));
    return;
  }
  static const u8 body[] = {
      0xE9, 0, 0, 0, 0,  // jmp rel32
  };
  *vec_push(ctx, &obj->text_relocs) = (ObjReloc){.off = obj->text.num + 1, .sym = callee};
  x64_bytes(ctx, body, sizeof(body));
}
