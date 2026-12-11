#include "front_end.h"

// An error in the body of a method instance is reported where the instance was
// used, because that's where its type arguments come from. The line in the
// body is the note.
NOINLINE NORETURN void error_at(Parser* p, SrcLoc at, const char* fmt, ...) {
  char msg[sizeof(p->ls.ctx->err.msg)];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  Ctx* ctx = p->ls.ctx;
  const FileBuf* src = &p->ls.src;
  if (p->instantiating_method) {
    const MethodInstance* mi = &p->method_instances.items[p->num_instantiated];
    Diagnostic* note = &ctx->err_note;
    snprintf(note->msg, sizeof(note->msg), "In %s.%s.", type_str(p, mi->inst),
             name_str(p, p->methods.items[mi->method].name));
    note->file = src->filename;
    note->src = src->buf;
    note->loc = at;
    src = &mi->used_mod->src;
    at = mi->used_at;
  }
  ctx_error(ctx, src->filename, src->buf, at, "%s", msg);
}

const char* name_str(Parser* p, NameId name) {
  const Name* n = lex_name(p->ls.ctx, name);
  return ctx_err_str(p->ls.ctx, "%.*s", (int)n->len, (const char*)n->str);
}

// Describes a type as it would follow "not".
const char* type_str(Parser* p, TypeId t) {
  // Dependent types are only in the signatures of generic methods and the
  // fields of generic structs. Their bodies are only parsed when instantiated,
  // so errors are never about them.
  ASSERT(!(t.u & TY_DEPENDENT));
  if (type_is_pointer(p, t)) {
    return ctx_err_str(p->ls.ctx, "*%s", type_str(p, type_info(p, t)->Ptr.pointee));
  }
  if (type_is_array(p, t)) {
    const TypeInfo* info = type_info(p, t);
    return ctx_err_str(p->ls.ctx, "[%u]%s", info->Arr.count, type_str(p, info->Arr.elem));
  }
  if (type_is_instance(p, t)) {
    // An instance doesn't have a name, so it's printed as its generic's
    // name followed by its type arguments.
    const TypeInfo* info = type_info(p, t);
    const char* str = type_str(p, info->Inst.generic);
    u32 num_args = type_info(p, info->Inst.generic)->Gen.num_type_params;
    for (u32 i = 0; i < num_args; ++i) {
      TypeId arg = p->instance_args.items[info->Inst.first_arg + i];
      str = ctx_err_str(p->ls.ctx, "%s%s%s", str, i == 0 ? "{" : ", ", type_str(p, arg));
    }
    return ctx_err_str(p->ls.ctx, "%s}", str);
  }
  if (type_is_struct(p, t) || type_is_generic(p, t)) {
    return name_str(p, type_info(p, t)->St.name);
  }
  if (type_is_function(p, t)) {
    const TypeInfo* info = type_info(p, t);
    const char* str = "def";
    if (info->Func.ret.u != TY_VOID) {
      str = ctx_err_str(p->ls.ctx, "def %s", type_str(p, info->Func.ret));
    }
    str = ctx_err_str(p->ls.ctx, "%s(", str);
    for (u32 i = 0; i < info->Func.num_params; ++i) {
      TypeId param = p->param_types.items[info->Func.first_param + i];
      str = ctx_err_str(p->ls.ctx, "%s%s%s", str, i == 0 ? "" : ", ", type_str(p, param));
    }
    return ctx_err_str(p->ls.ctx, "%s)", str);
  }
  switch ((FixedType)t.u) {
    case TY_INVALID:
    case TY_STR:               // a struct, so it's described above
    case TY_FIRST_TYPE_PARAM:  // always dependent
    case TY_LAST_TYPE_PARAM:
    case TY_NUM_FIXED:
      ASSERT(false && "type without a description");
      return "";
    case TY_UNTYPED_INT:
      return "an integer constant";
    case TY_UNTYPED_FLOAT:
      return "a float constant";
    case TY_VOID:
      return "void";
    case TY_BOOL:
      return "bool";
    case TY_NULL:
      return "null";
    case TY_I8:
      return "i8";
    case TY_I16:
      return "i16";
    case TY_I32:
      return "i32";
    case TY_I64:
      return "int";
    case TY_U8:
      return "u8";
    case TY_U16:
      return "u16";
    case TY_U32:
      return "u32";
    case TY_U64:
      return "u64";
    case TY_F32:
      return "f32";
    case TY_F64:
      return "f64";
    case TY_CODEPOINT:
      return "codepoint";
  }
  ASSERT(false && "type without a description");
  return "";
}

const char* token_str(Parser* p) {
  const Token* t = &p->ls.pos.t;
  switch (t->kind) {
    case TK_TYPEPARAM:
      return ctx_err_str(p->ls.ctx, "type parameter '%c'", lex_name(p->ls.ctx, t->v.name)->str[0]);
    case TK_NAME:
    case TK_TYPENAME:
    case TK_PROTOCOL: {
      const Name* n = lex_name(p->ls.ctx, t->v.name);
      return ctx_err_str(p->ls.ctx, "'%.*s'", (int)n->len, (const char*)n->str);
    }
    case TK_INTLIT:
    case TK_FLOATLIT:
      return "number";
    case TK_CODEPOINTLIT:
      return "codepoint";
    case TK_STRING:
    case TK_STRING_BEGIN:
      return "string";
    case TK_NEWLINE:
      return "end of line";
    case TK_INDENT:
      return "indent";
    case TK_DEDENT:
      return "dedent";
    case TK_EOS:
      return "end of file";
    default:
      return ctx_err_str(p->ls.ctx, "'%s'", tok_kind_name(t->kind));
  }
}

const char* int_str(Parser* p, ConstInt v) {
  // A sign, up to 39 digits, and the terminator.
  char buf[41];
  // Negating the minimum wraps to itself, which is its magnitude when read
  // as unsigned.
  ConstInt mag = v;
  if (ci_is_neg(v)) {
    ci_neg_ovf(v, &mag);
  }
  char* s = buf + sizeof(buf) - 1;
  *s = 0;
  for (;;) {
    u64 digit;
    mag = ci_udivmod_u64(mag, 10, &digit);
    *--s = (char)('0' + digit);
    if (ci_is_zero(mag)) {
      break;
    }
  }
  if (ci_is_neg(v)) {
    *--s = '-';
  }
  return ctx_err_str(p->ls.ctx, "%s", s);
}

// The shortest form that reads back as the same double, so that the value
// shown in errors is the one that was written.
const char* float_str(Parser* p, double v) {
  char buf[FLOAT_STR_MAX];
  float_as_str_precise_slow(buf, v, /*is_f32=*/false);
  return ctx_err_str(p->ls.ctx, "%s", buf);
}

const char* const_str(Parser* p, const ExpDesc* e) {
  return type_is_float(e->type) ? float_str(p, e->cv.f) : int_str(p, e->cv.i);
}
