#include "front_end.h"

void exp_set_addr(ExpDesc* e, Ref base, u32 offset) {
  e->kind = EK_ADDR;
  e->base = base;
  e->offset = offset;
}

// bool and integers up to 32 bits are i32, and the other integers are i64.
IlType il_type_of(Parser* p, TypeId t) {
  if (type_is_pointer(p, t)) {
    return IT_I64;
  }
  switch (t.u) {
    case TY_VOID:
      return IT_VOID;
    case TY_BOOL:
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_U8:
    case TY_U16:
    case TY_U32:
    case TY_CODEPOINT:
      return IT_I32;
    case TY_I64:
    case TY_U64:
      return IT_I64;
    case TY_F32:
      return IT_F32;
    case TY_F64:
      return IT_F64;
    default:
      ASSERT(false && "type without an IL type");
      return IT_VOID;
  }
}

// The IL op for an arithmetic operator on integers.
IlOp il_arith_op(BinOpr op, bool is_unsigned) {
  switch (op) {
    case OPR_ADD:
      return OP_ADD;
    case OPR_SUB:
      return OP_SUB;
    case OPR_MUL:
      return OP_MUL;
    case OPR_DIV:
      return is_unsigned ? OP_UDIV : OP_DIV;
    case OPR_MOD:
      return is_unsigned ? OP_UREM : OP_REM;
    case OPR_BAND:
      return OP_AND;
    case OPR_BOR:
      return OP_OR;
    case OPR_BXOR:
      return OP_XOR;
    case OPR_SHL:
      return OP_SHL;
    case OPR_SHR:
      return is_unsigned ? OP_SHR : OP_SAR;
    default:
      ASSERT(false && "not an arithmetic operator");
      return OP_NUM_OPS;
  }
}

// The IL op for a comparison of integers, bools or pointers. Narrow integers
// are kept extended to i32, so the compare is the same for every width.
IlOp il_compare_op(BinOpr op, bool is_unsigned) {
  switch (op) {
    case OPR_EQ:
      return OP_EQ;
    case OPR_NE:
      return OP_NE;
    case OPR_LT:
      return is_unsigned ? OP_ULT : OP_LT;
    case OPR_LE:
      return is_unsigned ? OP_ULE : OP_LE;
    case OPR_GT:
      return is_unsigned ? OP_UGT : OP_GT;
    case OPR_GE:
      return is_unsigned ? OP_UGE : OP_GE;
    default:
      ASSERT(false && "not a comparison");
      return OP_NUM_OPS;
  }
}

// Returns the address of a new unnamed slot of agg, for a temporary.
Ref emit_agg_temp(Parser* p, AggId agg) {
  return il_slot_addr(&p->il, il_slot_add_agg(&p->il, agg, (NameId){IL_SLOT_UNNAMED}));
}

Ref emit_offset_addr(Parser* p, Ref base, u32 offset) {
  if (offset == 0) {
    return base;
  }
  return il_emit(&p->il, OP_ADD, IT_I64, base, il_const_int(&p->il, IT_I64, offset));
}

Ref emit_addr(Parser* p, const ExpDesc* e) {
  return emit_offset_addr(p, e->base, e->offset);
}

// Returns the address of the aggregate that e is.
Ref emit_agg_addr(Parser* p, const ExpDesc* e) {
  if (e->kind == EK_LOCAL) {
    return il_slot_addr(&p->il, e->slot);
  }
  if (e->kind == EK_ADDR) {
    return emit_addr(p, e);
  }
  if (e->kind == EK_CONST_DATA) {
    // Every use of the address only reads through it, so constant data is
    // used in place.
    return il_const_data(&p->il, e->data);
  }
  if (e->type.u == TY_NULL) {
    // null is only an aggregate as a function value, which is all zeros.
    AggId agg = func_agg(p);
    Ref temp = emit_agg_temp(p, agg);
    il_emit(&p->il, OP_ZERO, IT_VOID, temp, agg.u);
    return temp;
  }
  ASSERT(false && "aggregate without an address");
  return 0;
}

// Gives the struct or array of type t at addr its initial value.
void emit_agg_init(Parser* p, Ref addr, TypeId t) {
  AggId agg = type_agg(p, t);
  DataId image = type_info(p, t)->image;
  if (image.u == DATA_NONE) {
    il_emit(&p->il, OP_ZERO, IT_VOID, addr, agg.u);
  } else {
    il_copy(&p->il, addr, il_const_data(&p->il, image), agg);
  }
}

SlotId emit_slot_add(Parser* p, TypeId t, NameId name) {
  if (type_is_aggregate(p, t) && type_has_layout(p, t)) {
    return il_slot_add_agg(&p->il, type_agg(p, t), name);
  }
  return il_slot_add(&p->il, il_type_of(p, t), name);
}

// Integers narrower than 64 bits are i32s. Extends v to i64 if it's narrower.
Ref emit_extend_if_necessary(Parser* p, Ref v, TypeId t) {
  if (type_int_bits(t) == 64) {
    return v;
  }
  return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT32 : OP_SEXT32, IT_I64, v, 0);
}

// i8, u8, i16 and u16 are kept extended to i32. Extends the low bits of v
// again after arithmetic that might have carried into the high bits.
Ref emit_extend_narrow(Parser* p, Ref v, TypeId t) {
  int bits = type_int_bits(t);
  if (bits == 8) {
    return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT8 : OP_SEXT8, IT_I32, v, 0);
  }
  if (bits == 16) {
    return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT16 : OP_SEXT16, IT_I32, v, 0);
  }
  return v;
}

Ref emit_load_word(Parser* p, Ref addr, u32 offset) {
  return il_emit(&p->il, OP_LOAD, IT_I64, emit_offset_addr(p, addr, offset), 0);
}

// Makes e whether the function values e and rhs are equal, which is when both
// their code and environment are. A value is null if its code is, so only that
// is compared against null.
void emit_func_equal(Parser* p, ExpDesc* e, const ExpDesc* rhs) {
  IlOp eq = il_compare_op(OPR_EQ, /*is_unsigned=*/true);
  Ref zero = il_const_int(&p->il, IT_I64, 0);
  if (e->type.u == TY_NULL || rhs->type.u == TY_NULL) {
    bool left_null = e->type.u == TY_NULL;
    Ref addr = left_null ? emit_agg_addr(p, rhs) : emit_agg_addr(p, e);
    e->ref = il_emit(&p->il, eq, IT_I64, emit_load_word(p, addr, 0), zero);
  } else {
    Ref left = emit_agg_addr(p, e);
    Ref right = emit_agg_addr(p, rhs);
    Ref code_eq =
        il_emit(&p->il, eq, IT_I64, emit_load_word(p, left, 0), emit_load_word(p, right, 0));
    Ref env_eq =
        il_emit(&p->il, eq, IT_I64, emit_load_word(p, left, 8), emit_load_word(p, right, 8));
    e->ref = il_emit(&p->il, OP_AND, IT_I32, code_eq, env_eq);
  }
  e->kind = EK_REF;
  e->type = ty_bool;
}

// Integers of 32 bits or less are extended in an i32 by their own signedness.
Ref emit_int_cast(Parser* p, Ref v, TypeId from, TypeId t) {
  int from_bits = type_int_bits(from);
  int to_bits = type_int_bits(t);
  if (to_bits == 64) {
    return emit_extend_if_necessary(p, v, from);
  }
  if (from_bits == 64) {
    v = il_emit(&p->il, OP_TRUNC, IT_I32, v, 0);
  }
  // A narrower value is already extended correctly for t, unless it's signed
  // and t isn't.
  bool is_extended = from_bits < to_bits && (type_is_unsigned(from) || !type_is_unsigned(t));
  return is_extended ? v : emit_extend_narrow(p, v, t);
}

// The number of elements of the array, List, Slice, MutSlice, or str of type
// t at base + offset. An array's is a constant, and the others' is their _len.
ExpDesc exp_element_count(Parser* p, TypeId t, Ref base, u32 offset) {
  ExpDesc count = {.type = ty_i64, .kind = EK_CONST};
  if (type_is_array(p, t)) {
    count.cv.i = type_info(p, t)->Arr.count;
  } else {
    const Field* f = struct_field(p, t, p->ls.ctx->name__len);
    exp_set_addr(&count, base, offset + f->offset);
  }
  return count;
}

// Traps unless a cmp b, where cmp is an unsigned compare, so that a negative
// a fails too. Two constants were already checked when compiling.
void emit_check(Parser* p, IlOp cmp, Ref a, Ref b) {
  if (il_ref_is_const(a) && il_ref_is_const(b)) {
    return;
  }
  il_check(&p->il, il_emit(&p->il, cmp, IT_I64, a, b));
}

void emit_swap_il(Parser* p) {
  u32 index = p->func_depth - 2;
  if (index == p->il_outer.num) {
    il_init(vec_push(p->ls.ctx, &p->il_outer), p->ls.ctx);
  }
  IlFunc tmp = p->il_outer.items[index];
  p->il_outer.items[index] = p->il;
  p->il = tmp;
}

// Appends the scalars of t, which is at offset, with structs and arrays
// flattened. t's size can be at most AGG_MAX_CLASSIFIED, so that leaves has
// room even if every scalar is a byte.
void type_agg_leaves(Parser* p, TypeId t, u32 offset, AggLeaf* leaves, u32* num_leaves) {
  if (type_is_struct(p, t)) {
    const TypeInfo* info = type_info(p, t);
    for (u32 i = 0; i < info->St.num_fields; ++i) {
      const Field* f = &p->fields.items[info->St.first_field + i];
      type_agg_leaves(p, f->type, offset + f->offset, leaves, num_leaves);
    }
  } else if (type_is_array(p, t)) {
    TypeId elem = type_info(p, t)->Arr.elem;
    u32 elem_size = type_size(p, elem);
    for (u32 i = 0; i < type_info(p, t)->Arr.count; ++i) {
      type_agg_leaves(p, elem, offset + i * elem_size, leaves, num_leaves);
    }
  } else if (type_is_function(p, t)) {
    leaves[(*num_leaves)++] = (AggLeaf){offset, IT_I64};
    leaves[(*num_leaves)++] = (AggLeaf){offset + 8, IT_I64};
  } else {
    leaves[(*num_leaves)++] = (AggLeaf){offset, il_mem_type_of(p, t)};
  }
}

// The type that a scalar is loaded and stored as.
IlType il_mem_type_of(Parser* p, TypeId t) {
  if (t.u == TY_F32) {
    return IT_F32;
  }
  if (t.u == TY_F64) {
    return IT_F64;
  }
  bool is_unsigned = t.u == TY_BOOL || type_is_unsigned(t);
  switch (type_size(p, t)) {
    case 1:
      return is_unsigned ? IT_U8 : IT_I8;
    case 2:
      return is_unsigned ? IT_U16 : IT_I16;
    case 4:
      return IT_I32;
    default:
      ASSERT(type_size(p, t) == 8);
      return IT_I64;
  }
}

static void sym_name_append(Parser* p, const char* s, u32 len) {
  vec_reserve(p->ls.ctx, &p->sym_name, len);
  memcpy(&p->sym_name.items[p->sym_name.num], s, len);
  p->sym_name.num += len;
}

static void sym_name_append_name(Parser* p, NameId name) {
  const Name* n = lex_name(p->ls.ctx, name);
  sym_name_append(p, (const char*)n->str, n->len);
}

static void sym_name_append_args(Parser* p, TypeId inst);

// Appends t as it's written in source, but without spaces, so that symbols
// are one token in the IL dump. Struct names are qualified by their module,
// other than the root's, because two modules can define structs with the same
// name. A function type's return type follows a '~' instead of a space, as in
// def~int(int).
static void sym_name_append_type(Parser* p, TypeId t) {
  ASSERT(!(t.u & TY_DEPENDENT));
  const TypeInfo* info = type_info(p, t);
  if (type_is_function(p, t)) {
    sym_name_append(p, "def", 3);
    if (info->Func.ret.u != TY_VOID) {
      sym_name_append(p, "~", 1);
      sym_name_append_type(p, info->Func.ret);
    }
    sym_name_append(p, "(", 1);
    for (u32 i = 0; i < info->Func.num_params; ++i) {
      if (i > 0) {
        sym_name_append(p, ",", 1);
      }
      sym_name_append_type(p, p->param_types.items[info->Func.first_param + i]);
    }
    sym_name_append(p, ")", 1);
  } else if (type_is_pointer(p, t)) {
    sym_name_append(p, "*", 1);
    sym_name_append_type(p, info->Ptr.pointee);
  } else if (type_is_array(p, t)) {
    char count[16];
    int len = snprintf(count, sizeof(count), "[%u]", info->Arr.count);
    sym_name_append(p, count, (u32)len);
    sym_name_append_type(p, info->Arr.elem);
  } else if (type_is_instance(p, t)) {
    sym_name_append_type(p, info->Inst.generic);
    sym_name_append_args(p, t);
  } else if (t.u == TY_STR) {
    sym_name_append(p, "str", 3);
  } else if (type_is_struct(p, t) || type_is_generic(p, t)) {
    if (info->St.module != MODULE_ROOT) {
      sym_name_append_name(p, p->ls.ctx->modules.items[info->St.module]->name);
      sym_name_append(p, ".", 1);
    }
    sym_name_append_name(p, info->St.name);
  } else {
    // A builtin type's string is a literal, so it doesn't use up the error
    // string space.
    const char* s = type_str(p, t);
    sym_name_append(p, s, (u32)strlen(s));
  }
}

static void sym_name_append_args(Parser* p, TypeId inst) {
  const TypeInfo* info = type_info(p, inst);
  u32 num_args = type_info(p, info->Inst.generic)->Gen.num_type_params;
  for (u32 i = 0; i < num_args; ++i) {
    sym_name_append(p, i == 0 ? "{" : ",", 1);
    sym_name_append_type(p, p->instance_args.items[info->Inst.first_arg + i]);
  }
  sym_name_append(p, "}", 1);
}

// The receiver of an instance's method symbols is the instance, as in
// Pair{int,sub/util.Box}. The generic's own name has no module prefix, because
// the symbol is already prefixed with the generic's module.
NameId instance_sym_name(Parser* p, TypeId inst) {
  const TypeInfo* generic = type_info(p, type_info(p, inst)->Inst.generic);
  p->sym_name.num = 0;
  sym_name_append_name(p, generic->Gen.name);
  sym_name_append_args(p, inst);
  u32 len = p->sym_name.num;
  vec_reserve(p->ls.ctx, &p->sym_name, LEX_PADDING);
  memset(&p->sym_name.items[len], 0, LEX_PADDING);
  return lex_intern_copy(p->ls.ctx, p->sym_name.items, len);
}

// Writes the low size bytes of bits to dst. Every target is little-endian.
void store_le(u8* dst, u64 bits, u32 size) {
  for (u32 i = 0; i < size; ++i) {
    dst[i] = (u8)(bits >> (8 * i));
  }
}

// Adds the bytes of a string literal, and the image of a str that refers to
// them.
DataId emit_str_data(Parser* p, const u8* s, u32 len) {
  DataId bytes = il_data_add(p->ls.ctx, s, len, 1, /*writable=*/false, NULL, 0);
  u8 image[16] = {0};
  ASSERT(type_size(p, ty_str) == sizeof(image));
  store_le(&image[p->str_len_offset], len, 8);
  IlReloc reloc = {.off = p->str_data_offset, .data = bytes};
  return il_data_add(p->ls.ctx, image, sizeof(image), type_align(p, ty_str), /*writable=*/false,
                     &reloc, 1);
}

#define MAX_CONST_DATA (16u << 20)

// Grows p->image to size bytes with zeros.
void image_extend(Parser* p, u32 size) {
  // An array literal's image starts empty, and items may still be NULL.
  if (size == p->image.num) {
    return;
  }
  // Initial values larger than this should be loaded from a file instead. It's
  // only checked when emitting, so the error is at the current token. p->image
  // can also hold an enclosing image, so nested ones have less room.
  if (size > MAX_CONST_DATA) {
    error_at(p, p->ls.pos.t.loc, "Constant data can't be larger than %u MB.", MAX_CONST_DATA >> 20);
  }
  vec_reserve(p->ls.ctx, &p->image, size - p->image.num);
  memset(&p->image.items[p->image.num], 0, size - p->image.num);
  p->image.num = size;
}

// Starts an image of size zero bytes at the end of p->image, and returns its
// offset. Images of nested literals are built after the one that contains
// them, and removed when they're done.
u32 image_begin(Parser* p, u32 size) {
  u32 base = p->image.num;
  image_extend(p, base + size);
  return base;
}

// Adds the image that starts at base and runs to the end of p->image as data,
// and removes it from p->image. Its relocations are the ones at or after base,
// which are all at the end of p->image_relocs.
DataId image_end(Parser* p, u32 base, u32 align, bool writable) {
  u32 first = p->image_relocs.num;
  while (first > 0 && p->image_relocs.items[first - 1].off >= base) {
    --first;
  }
  u32 num_relocs = p->image_relocs.num - first;
  IlReloc* relocs = num_relocs ? &p->image_relocs.items[first] : NULL;
  for (u32 i = 0; i < num_relocs; ++i) {
    relocs[i].off -= base;
  }
  DataId data = il_data_add(p->ls.ctx, &p->image.items[base], p->image.num - base, align, writable,
                            relocs, num_relocs);
  p->image.num = base;
  p->image_relocs.num = first;
  return data;
}

// Removes the relocations in [lo, hi) of p->image, before something else is
// written there.
static void image_drop_relocs(Parser* p, u32 lo, u32 hi) {
  u32 kept = 0;
  for (u32 i = 0; i < p->image_relocs.num; ++i) {
    IlReloc reloc = p->image_relocs.items[i];
    if (reloc.off < lo || reloc.off >= hi) {
      p->image_relocs.items[kept++] = reloc;
    }
  }
  p->image_relocs.num = kept;
}

// Copies data and its relocations to offset in p->image.
static void image_add_data(Parser* p, DataId data, u32 offset) {
  const Ctx* ctx = p->ls.ctx;
  const IlData* d = &ctx->data.items[data.u];
  memcpy(&p->image.items[offset], &ctx->databytes.items[d->off], d->len);
  for (u32 i = 0; i < d->relocs_num; ++i) {
    IlReloc reloc = ctx->relocs.items[d->relocs_first + i];
    reloc.off += offset;
    *vec_push(p->ls.ctx, &p->image_relocs) = reloc;
  }
}

// Writes defval, a constant of type t, at offset in p->image, replacing
// what's there.
void image_add_const(Parser* p, TypeId t, const ExpDesc* defval, u32 offset) {
  image_drop_relocs(p, offset, offset + type_size(p, t));
  if (defval->kind == EK_CONST_DATA) {
    image_add_data(p, defval->data, offset);
  } else if (t.u == TY_BOOL) {
    p->image.items[offset] = defval->cv.b;
  } else if (type_is_integer(t) || t.u == TY_CODEPOINT) {
    store_le(&p->image.items[offset], (u64)defval->cv.i, type_size(p, t));
  } else if (type_is_float(t)) {
    double v = const_as_f64(defval);
    store_le(&p->image.items[offset], float_bits(v, /*is_f32=*/t.u == TY_F32), type_size(p, t));
  } else {
    // A pointer constant is null, which is all zeros.
    ASSERT(type_is_pointer(p, t));
  }
}

// Whether t's initial value isn't all zeros, because it contains a struct
// with an image. Images are only built for these, so that large zeroed types
// don't need large buffers.
bool type_has_image(Parser* p, TypeId t) {
  t = type_strip_arrays(p, t);
  return type_is_struct(p, t) && type_info(p, t)->image.u != DATA_NONE;
}

// Copies the images of any structs in a field of type t to offset in
// p->image.
void image_add_field(Parser* p, TypeId t, u32 offset) {
  if (!type_has_image(p, t)) {
    return;
  }
  if (type_is_array(p, t)) {
    const TypeInfo* info = type_info(p, t);
    u32 first_reloc = p->image_relocs.num;
    image_add_field(p, info->Arr.elem, offset);
    u32 end_reloc = p->image_relocs.num;
    u32 elem_size = type_size(p, info->Arr.elem);
    for (u32 i = 1; i < info->Arr.count; ++i) {
      memcpy(&p->image.items[offset + i * elem_size], &p->image.items[offset], elem_size);
      for (u32 j = first_reloc; j < end_reloc; ++j) {
        IlReloc reloc = p->image_relocs.items[j];
        reloc.off += i * elem_size;
        *vec_push(p->ls.ctx, &p->image_relocs) = reloc;
      }
    }
    return;
  }
  image_add_data(p, type_info(p, t)->image, offset);
}

AggId func_agg(Parser* p) {
  if (p->func_agg.u == AGG_NONE) {
    AggLeaf leaves[] = {{0, IT_I64}, {8, IT_I64}};
    p->func_agg = il_agg_add(p->ls.ctx, 16, 8, leaves, 2);
  }
  return p->func_agg;
}

// Returns the AggId of an aggregate type t. A struct's was added at the end of
// its definition. An array's, or the one shared by function types, is added
// the first time it's needed.
AggId type_agg(Parser* p, TypeId t) {
  if (type_is_function(p, t)) {
    return func_agg(p);
  }
  TypeInfo* info = type_info(p, t);
  if (info->agg.u != AGG_NONE) {
    return info->agg;
  }
  ASSERT(info->kind == TYPE_ARRAY && type_has_layout(p, t));
  u32 size = type_size(p, t);
  AggLeaf leaves[AGG_MAX_CLASSIFIED];
  u32 num_leaves = 0;
  if (size <= AGG_MAX_CLASSIFIED) {
    type_agg_leaves(p, t, 0, leaves, &num_leaves);
  }
  info->agg = il_agg_add(p->ls.ctx, size, type_align(p, t), leaves, num_leaves);
  if (type_has_image(p, t)) {
    u32 base = image_begin(p, size);
    image_add_field(p, t, base);
    info->image = image_end(p, base, type_align(p, t), /*writable=*/false);
  }
  return info->agg;
}
