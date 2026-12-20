#include "luvr.h"

void x64_func(Ctx* ctx, const IlFunc* func) {
  (void)func;
  // There's no code generator yet, so every function returns 0.
  static const u8 body[] = {
      0x31, 0xC0,  // xor eax, eax
      0xC3,        // ret
  };
  Obj* obj = &ctx->obj;
  vec_reserve(ctx, &obj->text, sizeof(body));
  memcpy(obj->text.items + obj->text.num, body, sizeof(body));
  obj->text.num += sizeof(body);
}
