#include "luvr.h"

void x64_func(Ctx* ctx, const IlFunc* func) {
  Obj* obj = &ctx->obj;
  *vec_push(ctx, &obj->funcs) = (ObjFunc){.sym = func->sym, .off = obj->text.num};

  // There's no code generator yet, so every function returns 0.
  static const u8 body[] = {
      0x31, 0xC0,  // xor eax, eax
      0xC3,        // ret
  };
  vec_reserve(ctx, &obj->text, sizeof(body));
  memcpy(obj->text.items + obj->text.num, body, sizeof(body));
  obj->text.num += sizeof(body);
}
