#include "front_end.h"

// A pointer to a dependent type is dependent.
TypeId type_pointer_to(Parser* p, TypeId t) {
  if (type_info(p, t)->ptr.u == TY_INVALID) {
    TypeId pt = {p->types.num | (t.u & TY_DEPENDENT)};
    *vec_push(p->ls.ctx, &p->types) = (TypeInfo){.kind = TYPE_PTR, .Ptr.pointee = t};
    type_info(p, t)->ptr = pt;
  }
  return type_info(p, t)->ptr;
}

static bool array_type_is(Parser* p, TypeId t, TypeId elem, u32 count) {
  const TypeInfo* info = type_info(p, t);
  return info->Arr.elem.u == elem.u && info->Arr.count == count;
}

// [count]elem, which is at `at` for errors. Like pointers, an array of a
// dependent type is dependent.
TypeId type_array_of(Parser* p, TypeId elem, u32 count, SrcLoc at) {
  if (type_has_layout(p, elem) && (u64)count * type_size(p, elem) > UINT32_MAX) {
    error_at(p, at, "Array is too large.");
  }
  u32 tag = hashtable_tag_of_key((u64)elem.u << 32 | count);
  HashSlot* s;
  hashtable_find(&p->array_types, tag, s, array_type_is(p, (TypeId){s->val}, elem, count));
  if (s->tag != 0) {
    return (TypeId){s->val};
  }
  TypeId arr = {p->types.num | (elem.u & TY_DEPENDENT)};
  *vec_push(p->ls.ctx, &p->types) = (TypeInfo){.kind = TYPE_ARRAY,
                                               .agg = {AGG_NONE},
                                               .image = {DATA_NONE},
                                               .Arr.elem = elem,
                                               .Arr.count = count};
  hashtable_insert(p->ls.ctx, &p->array_types, s, tag, arr.u);
  return arr;
}

static bool func_type_is(Parser* p, TypeId t, TypeId ret, const TypeId* params, u32 num_params) {
  const TypeInfo* info = type_info(p, t);
  return info->Func.ret.u == ret.u && info->Func.num_params == num_params &&
         memcmp(&p->param_types.items[info->Func.first_param], params,
                num_params * sizeof(TypeId)) == 0;
}

// Returns the function type with ret and the parameter types in pending_params
// from first_param, which are popped. A function type's parameters are parsed
// onto pending_params rather than param_types, because a parameter's type can be
// a function type itself, whose parameters would be added in the middle.
TypeId type_func(Parser* p, TypeId ret, u32 first_param) {
  const TypeId* params = &p->pending_params.items[first_param];
  u32 num_params = p->pending_params.num - first_param;
  u64 key = ret.u;
  for (u32 i = 0; i < num_params; ++i) {
    key = (key ^ params[i].u) * HASH_GOLDEN;
  }
  u32 tag = hashtable_tag_of_key(key);
  HashSlot* s;
  hashtable_find(&p->func_types, tag, s,
                 func_type_is(p, (TypeId){s->val}, ret, params, num_params));
  p->pending_params.num = first_param;
  if (s->tag != 0) {
    return (TypeId){s->val};
  }
  TypeId ft = {p->types.num};
  *vec_push(p->ls.ctx, &p->types) =
      (TypeInfo){.kind = TYPE_FUNC,
                 .image = {DATA_NONE},
                 .Func = {.ret = ret, .first_param = p->param_types.num, .num_params = num_params}};
  vec_reserve(p->ls.ctx, &p->param_types, num_params);
  memcpy(&p->param_types.items[p->param_types.num], params, num_params * sizeof(TypeId));
  p->param_types.num += num_params;
  hashtable_insert(p->ls.ctx, &p->func_types, s, tag, ft.u);
  return ft;
}

static const AggInfo* struct_agg(Parser* p, TypeId st) {
  return il_agg(p->ls.ctx, type_info(p, st)->agg);
}

// Whether a type's size and alignment are known. They're not for a struct
// until the end of its definition, or for a struct with a field whose layout
// isn't known. An array has a layout if its element type does. Dependent
// types don't have layouts, not even pointers, because generic definitions
// are never laid out or emitted.
bool type_has_layout(Parser* p, TypeId t) {
  if (t.u & TY_DEPENDENT) {
    return false;
  }
  if (type_is_struct(p, t)) {
    return type_info(p, t)->agg.u != AGG_NONE;
  }
  if (type_is_array(p, t)) {
    return type_has_layout(p, type_info(p, t)->Arr.elem);
  }
  if (type_is_integer(t)) {
    return !type_is_untyped(t);
  }
  return type_is_pointer(p, t) || type_is_function(p, t) || t.u == TY_BOOL || t.u == TY_F32 ||
         t.u == TY_F64 || t.u == TY_CODEPOINT;
}

u32 type_size(Parser* p, TypeId t) {
  ASSERT(type_has_layout(p, t));
  if (type_is_integer(t)) {
    return (u32)type_int_bits(t) / 8;
  }
  if (type_is_pointer(p, t)) {
    return 8;
  }
  if (type_is_function(p, t)) {
    return 16;
  }
  if (type_is_struct(p, t)) {
    return struct_agg(p, t)->size;
  }
  if (type_is_array(p, t)) {
    return type_info(p, t)->Arr.count * type_size(p, type_info(p, t)->Arr.elem);
  }
  switch ((FixedType)t.u) {
    case TY_BOOL:
      return 1;
    case TY_F32:
    case TY_CODEPOINT:
      return 4;
    case TY_F64:
      return 8;
    default:
      ASSERT(false && "type without a size");
      return 0;
  }
}

// Scalars are aligned to their size, and arrays to their element type.
u32 type_align(Parser* p, TypeId t) {
  ASSERT(type_has_layout(p, t));
  if (type_is_struct(p, t)) {
    return 1u << struct_agg(p, t)->align_log2;
  }
  if (type_is_array(p, t)) {
    return type_align(p, type_info(p, t)->Arr.elem);
  }
  if (type_is_function(p, t)) {
    return 8;
  }
  return type_size(p, t);
}

const Field* struct_field(Parser* p, TypeId st, NameId name) {
  const TypeInfo* info = type_info(p, st);
  for (u32 i = 0; i < info->St.num_fields; ++i) {
    const Field* f = &p->fields.items[info->St.first_field + i];
    if (f->name.u == name.u) {
      return f;
    }
  }
  return NULL;
}
