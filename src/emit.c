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
  return il_slot_add(&p->il, il_mem_type_of(p, t), name);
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
    count.cv.i = ci_from_u64(type_info(p, t)->Arr.count);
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

static void emit_swap_il(Parser* p) {
  u32 index = p->func_depth - 1;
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
    store_le(&p->image.items[offset], ci_lo(defval->cv.i), type_size(p, t));
  } else if (type_is_float(t)) {
    double v = const_as_f64(defval);
    store_le(&p->image.items[offset], float_bits(v, /*is_f32=*/t.u == TY_F32), type_size(p, t));
  } else {
    // A pointer or function constant here is null, which is all zeros.
    ASSERT(type_is_pointer(p, t) || type_is_function(p, t));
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

// Makes e a use of the global variable g, whose type is already in e.
void emit_global_var_use(Parser* p, ExpDesc* e, const GlobalVar* g) {
  exp_set_addr(e, il_const_data(&p->il, g->data), 0);
}

// Adds the image of an instance, if any of its fields have images. An instance
// can be made while a struct body is building its own image, so it's built
// after the end of p->image.
void emit_instance_image(Parser* p, TypeId inst, u32 size, u32 align) {
  const TypeInfo* info = type_info(p, inst);
  bool has_image = false;
  for (u32 i = 0; i < info->St.num_fields; ++i) {
    has_image |= type_has_image(p, p->fields.items[info->St.first_field + i].type);
  }
  if (!has_image) {
    return;
  }
  u32 base = image_begin(p, size);
  for (u32 i = 0; i < info->St.num_fields; ++i) {
    const Field* f = &p->fields.items[info->St.first_field + i];
    image_add_field(p, f->type, base + f->offset);
  }
  type_info(p, inst)->image = image_end(p, base, align, /*writable=*/false);
}

// Emits whatever is needed to make e one value of type t, and returns its Ref.
// t has already been checked against e's type. If e is an untyped constant
// it will take on t's type.
Ref emit_to_ref(Parser* p, const ExpDesc* e, TypeId t) {
  IlType ty = il_type_of(p, t);
  if (e->kind == EK_CONST && t.u == TY_BOOL) {
    return il_const_int(&p->il, ty, e->cv.b);
  }
  if (e->kind == EK_CONST && (type_is_integer(t) || t.u == TY_CODEPOINT || type_is_pointer(p, t))) {
    return il_const_int(&p->il, ty, ci_lo(e->cv.i));
  }
  if (e->kind == EK_CONST && type_is_float(t)) {
    return il_const_float(&p->il, ty, const_as_f64(e));
  }
  if (e->kind == EK_LOCAL) {
    Ref addr = il_slot_addr(&p->il, e->slot);
    return il_emit(&p->il, OP_LOAD, il_mem_type_of(p, e->type), addr, 0);
  }
  if (e->kind == EK_ADDR) {
    return il_emit(&p->il, OP_LOAD, il_mem_type_of(p, e->type), emit_addr(p, e), 0);
  }
  ASSERT(e->kind == EK_REF && e->ref != 0);
  return e->ref;
}

static void emit_assign_to_addr(Parser* p, const ExpDesc* dst, const ExpDesc* e) {
  if (type_is_aggregate(p, dst->type)) {
    Ref src = emit_agg_addr(p, e);
    il_copy(&p->il, emit_addr(p, dst), src, type_agg(p, dst->type));
    return;
  }
  Ref v = emit_to_ref(p, e, dst->type);
  il_emit(&p->il, OP_STORE, il_mem_type_of(p, dst->type), v, emit_addr(p, dst));
}

void emit_assign(Parser* p, const ExpDesc* dst, const ExpDesc* e) {
  if (dst->kind != EK_LOCAL) {
    emit_assign_to_addr(p, dst, e);
    return;
  }
  if (type_is_aggregate(p, dst->type)) {
    Ref addr = il_slot_addr(&p->il, dst->slot);
    il_copy(&p->il, addr, emit_agg_addr(p, e), type_agg(p, dst->type));
    return;
  }
  Ref v = emit_to_ref(p, e, dst->type);
  il_slot_store(&p->il, il_mem_type_of(p, dst->type), v, dst->slot);
}

// Gives the new local l its initial value, which is v, or if v is NULL, the
// zero or default value of l's type.
void emit_local_init(Parser* p, const Local* l, const ExpDesc* v) {
  if (!v && type_is_aggregate(p, l->type)) {
    emit_agg_init(p, il_slot_addr(&p->il, l->slot), l->type);
    return;
  }
  ExpDesc zero = {.type = l->type, .kind = EK_CONST};
  ExpDesc dst = {.type = l->type, .kind = EK_LOCAL, .slot = l->slot};
  emit_assign(p, &dst, v ? v : &zero);
}

// l's type has to be set first.
void emit_local_slot(Parser* p, Local* l) {
  l->slot = emit_slot_add(p, l->type, l->name);
}

// Makes e a use of l, whose type is already in e. A constant is loaded
// separately, since it's the same in both builds.
void emit_local_use(Parser* p, ExpDesc* e, const Local* l, NameId name) {
  if (l->kind == LK_VAR || l->kind == LK_WITH_AS) {
    e->kind = EK_LOCAL;
    e->slot = l->slot;
  } else if (l->kind == LK_PARAM && type_is_aggregate(p, l->type)) {
    exp_set_addr(e, l->ref, 0);
  } else if (l->kind == LK_PARAM) {
    e->kind = EK_REF;
    e->ref = l->ref;
  } else if (l->kind == LK_CAPTURE_VALUE) {
    exp_set_addr(e, p->capture_block, l->offset);
  } else if (l->kind == LK_CAPTURE_REF) {
    Ref addr = emit_offset_addr(p, p->capture_block, l->offset);
    exp_set_addr(e, il_emit(&p->il, OP_LOAD, IT_I64, addr, 0), 0);
  } else if (l->kind == LK_FUNC) {
    e->kind = EK_FUNC;
    e->sym = l->sym;
    e->capture_block = 0;
    if (l->is_definition && l->capture_block.u != CAPTURE_BLOCK_NONE) {
      e->capture_block = il_slot_addr(&p->il, l->capture_block);
    } else if (!l->is_definition && l->block_offset != CAPTURE_BLOCK_NONE) {
      Ref addr = emit_offset_addr(p, p->capture_block, l->block_offset);
      e->capture_block = il_emit(&p->il, OP_LOAD, IT_I64, addr, 0);
    }
  } else if (l->kind == LK_GLOBAL) {
    GlobalInfo global = module_global_info(p->mod, name);
    if ((GlobalKind)(global & GLOBAL_KIND_MASK) == GK_VAR) {
      emit_global_var_use(p, e, &p->global_vars.items[global >> GLOBAL_KIND_BITS]);
    }
  }
}

void emit_func_use(ExpDesc* e, const GlobalFunc* gf) {
  e->kind = EK_FUNC;
  e->sym = gf->sym;
  e->capture_block = 0;
}

// Makes e, a function without captures, its value {code, env} as constant
// data, as a string literal is. env is null for a luv function. Each use is
// separate data, since a global's initializer can become its storage.
void emit_func_value(Parser* p, ExpDesc* e, bool is_foreign) {
  u8 image[16] = {0};
  store_le(&image[8], is_foreign ? FUNC_ENV_FOREIGN : 0, 8);
  IlReloc reloc = {.off = 0, .is_sym = true, .sym = e->sym};
  e->data = il_data_add(p->ls.ctx, image, sizeof(image), 8, /*writable=*/false, &reloc, 1);
  e->kind = EK_CONST_DATA;
}

void emit_source_pos(Parser* p, SrcLoc at) {
  il_source_pos(&p->il, at);
}

// An aggregate result is written to a new temporary, and the call's value is
// the temporary, as for a struct literal. The RESULTAGG of its address goes
// before the arguments. It's emitted before them, which doesn't matter because
// the callee only writes to it when it returns.
void emit_call_begin(Parser* p, CallEmit* call, TypeId ret) {
  call->first = 0;
  call->agg_result = 0;
  if (type_is_aggregate(p, ret) && type_has_layout(p, ret)) {
    AggId agg = type_agg(p, ret);
    call->agg_result = emit_agg_temp(p, agg);
    call->args[0] = il_emit(&p->il, OP_RESULTAGG, IT_I64, call->agg_result, agg.u);
    call->first = 1;
  }
}

// Emits argument e, which is the index'th, and has already been checked
// against its parameter's type t.
void emit_arg(Parser* p, CallEmit* call, u32 index, const ExpDesc* e, TypeId t, SrcLoc at) {
  if (index >= MAX_CALL_ARGS) {
    error_at(p, at, "Calls can't have more than %d arguments.", MAX_CALL_ARGS);
  }
  Ref* arg = &call->args[call->first + index];
  if (type_is_aggregate(p, t)) {
    Ref addr = emit_agg_addr(p, e);
    *arg = il_emit(&p->il, OP_ARGAGG, IT_I64, addr, type_agg(p, t).u);
  } else {
    *arg = emit_to_ref(p, e, t);
  }
}

// Makes e the result of calling the function e with num_args arguments. e's
// type has already been changed to the result's.
void emit_call_end(Parser* p, const CallEmit* call, ExpDesc* e, u32 num_args) {
  IlType ty = call->agg_result ? IT_VOID : il_type_of(p, e->type);
  const Ref* args = call->args;
  u32 n = call->first + num_args;
  Ref result;
  if (e->kind == EK_FUNC) {
    result = il_call(&p->il, ty, il_const_sym(&p->il, e->sym), args, n);
  } else {
    result = il_call_env(&p->il, ty, call->code, call->env, args, n);
  }
  if (call->agg_result) {
    exp_set_addr(e, call->agg_result, 0);
  } else {
    e->ref = result;
    e->kind = EK_REF;
  }
}

// Makes e the method to call. Foreign methods don't have symbols yet.
void emit_method_use(Parser* p, ExpDesc* e, const Method* method) {
  if (method->sym.u == FUNC_NO_SYM) {
    error_at(p, (SrcLoc){0}, "This method call isn't supported yet.");
  }
  e->kind = EK_FUNC;
  e->sym = method->sym;
  e->capture_block = 0;
}

// Calls method on the value at self, with arg as its argument if it isn't
// NULL, and makes e the result.
static void emit_method_call(Parser* p,
                             ExpDesc* e,
                             const Method* method,
                             Ref self,
                             const ExpDesc* arg,
                             SrcLoc at) {
  const TypeInfo* info = type_info(p, method->type);
  TypeId ret = info->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  call.args[call.first] = self;
  u32 num_args = 1;
  if (arg) {
    emit_arg(p, &call, 1, arg, p->param_types.items[info->Func.first_param + 1], at);
    num_args = 2;
  }
  *e = (ExpDesc){.type = ret};
  emit_method_use(p, e, method);
  emit_call_end(p, &call, e, num_args);
}

// Calls the prelude method of t named name, which always exists. t isn't
// an instance, so the method doesn't need to be instantiated.
static void emit_prelude_method_call(Parser* p,
                                     ExpDesc* e,
                                     TypeId t,
                                     NameId name,
                                     Ref self,
                                     const ExpDesc* arg,
                                     SrcLoc at) {
  ASSERT(!type_is_instance(p, t));
  const Method* method = method_find(p, t, name);
  ASSERT(method);
  emit_method_call(p, e, method, self, arg, at);
}

// Makes e the strs e and rhs joined, from the prelude's str.$+.
static void emit_str_add(Parser* p, ExpDesc* e, const ExpDesc* rhs, SrcLoc at) {
  Ref self = emit_agg_addr(p, e);
  emit_prelude_method_call(p, e, ty_str, p->ls.ctx->name_Dadd, self, rhs, at);
}

// Calls $exit on with's manager, passing $enter's result if $exit
// takes it.
void emit_with_exit(Parser* p, const With* with) {
  const TypeInfo* info = type_info(p, with->exit.type);
  ExpDesc result;
  const ExpDesc* arg = NULL;
  if (info->Func.num_params == 2) {
    TypeId t = p->param_types.items[info->Func.first_param + 1];
    result = (ExpDesc){.type = t, .kind = EK_LOCAL, .slot = with->result};
    arg = &result;
  }
  ExpDesc unused;
  emit_method_call(p, &unused, &with->exit, with->manager, arg, with->at);
}

// Calls $exit on each enclosing 'with', innermost first, up to but not
// including until.
static void emit_with_exits(Parser* p, const With* until) {
  for (const With* w = p->with; w != until; w = w->outer) {
    emit_with_exit(p, w);
  }
}

// Returns from the current function with e, or with no value if e is NULL.
// The value is evaluated before the $exit of each enclosing 'with' is
// called.
void emit_return(Parser* p, const ExpDesc* e) {
  if (!e) {
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, IT_VOID, 0, 0);
  } else if (p->il.ret == IT_AGG) {
    // The caller's RESULTAGG isn't visible here until the ABI step makes it a
    // hidden pointer or the result registers, so the RET has the address of
    // the value.
    Ref addr = emit_agg_addr(p, e);
    // An $exit could change the value in place, so it's copied first.
    if (p->with) {
      AggId agg = type_agg(p, p->ret_type);
      Ref temp = emit_agg_temp(p, agg);
      il_copy(&p->il, temp, addr, agg);
      addr = temp;
    }
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, IT_AGG, addr, 0);
  } else {
    Ref v = emit_to_ref(p, e, p->ret_type);
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, p->il.ret, v, 0);
  }
}

// Called after a binary operator and before its right operand, so that the
// left operand is evaluated first. Constants are kept so they can be folded.
void emit_infix(Parser* p, ExpDesc* e) {
  if (e->kind != EK_LOCAL && e->kind != EK_ADDR) {
    return;
  }
  if (!type_is_aggregate(p, e->type)) {
    e->ref = emit_to_ref(p, e, e->type);
    e->kind = EK_REF;
    return;
  }
  // The right operand could change an aggregate in place, so it's copied
  // before the right operand is evaluated.
  AggId agg = type_agg(p, e->type);
  Ref temp = emit_agg_temp(p, agg);
  il_copy(&p->il, temp, emit_agg_addr(p, e), agg);
  exp_set_addr(e, temp, 0);
}

// Called after the left operand of 'and' or 'or'. The right operand is only
// evaluated when the left one hasn't determined the final result.
void emit_logical_begin(Parser* p, BinOpr op, const ExpDesc* e, LogicalJoin* join) {
  Ref left = emit_to_ref(p, e, ty_bool);
  join->slot = emit_slot_add(p, ty_bool, (NameId){IL_SLOT_UNNAMED});
  join->end = il_block_declare(&p->il);
  il_slot_store(&p->il, il_mem_type_of(p, ty_bool), left, join->slot);
  if (op == OPR_AND) {
    il_branch(&p->il, left, join->end);
  } else {
    BlockId right = il_block_declare(&p->il);
    il_branch(&p->il, left, right);
    il_jump(&p->il, join->end);
    il_block_start(&p->il, right);
  }
}

void emit_logical_end(Parser* p, const ExpDesc* rhs, const LogicalJoin* join) {
  Ref right = emit_to_ref(p, rhs, ty_bool);
  il_slot_store(&p->il, il_mem_type_of(p, ty_bool), right, join->slot);
  il_block_start(&p->il, join->end);
}

// Makes e the value of the 'and' or 'or' that join was used for.
void emit_logical_result(ExpDesc* e, const LogicalJoin* join) {
  e->kind = EK_LOCAL;
  e->slot = join->slot;
}

// Makes e the 'not' of the bool e.
void emit_not(Parser* p, ExpDesc* e) {
  ASSERT(e->type.u == TY_BOOL);
  // A bool is 0 or 1.
  Ref v = emit_to_ref(p, e, ty_bool);
  e->ref = il_emit(&p->il, OP_XOR, IT_I32, v, il_const_int(&p->il, IT_I32, 1));
  e->kind = EK_REF;
}

// Makes e the comparison of e and rhs as t, unless they can't be compared yet.
void emit_compare(Parser* p, BinOpr op, TypeId t, ExpDesc* e, const ExpDesc* rhs) {
  if (type_is_function(p, t)) {
    emit_func_equal(p, e, rhs);
    if (op == OPR_NE) {
      emit_not(p, e);
    }
    return;
  }
  bool is_pointer = type_is_pointer(p, t);
  bool is_codepoint = t.u == TY_CODEPOINT;
  ASSERT(t.u == TY_BOOL || type_is_integer(t) || type_is_float(t) || is_pointer || is_codepoint);
  Ref left = emit_to_ref(p, e, t);
  Ref right = emit_to_ref(p, rhs, t);
  IlOp cmp = il_compare_op(op, type_is_unsigned(t) || is_pointer || is_codepoint);
  e->kind = EK_REF;
  e->ref = il_emit(&p->il, cmp, il_type_of(p, t), left, right);
}

// Makes e the result of the arithmetic operator op on e and rhs as t, unless
// it can't be emitted yet. A shift count keeps its own type.
void emit_arith(Parser* p, BinOpr op, TypeId t, ExpDesc* e, SrcLoc e_at, const ExpDesc* rhs) {
  if (t.u == TY_STR) {
    emit_str_add(p, e, rhs, e_at);
    return;
  }
  ASSERT(type_is_integer(t) || type_is_float(t));
  bool is_shift = op == OPR_SHL || op == OPR_SHR;
  Ref left = emit_to_ref(p, e, t);
  Ref right = emit_to_ref(p, rhs, is_shift ? type_concrete(rhs->type) : t);
  IlOp il_op = il_arith_op(op, type_is_unsigned(t));
  Ref v = il_emit(&p->il, il_op, il_type_of(p, t), left, right);
  // The other ops can't take an in range value out of range.
  bool can_carry =
      il_op == OP_ADD || il_op == OP_SUB || il_op == OP_MUL || il_op == OP_DIV || il_op == OP_SHL;
  if (can_carry && type_is_integer(t)) {
    v = emit_extend_narrow(p, v, t);
  }
  e->kind = EK_REF;
  e->ref = v;
}

// Makes e its own address.
void emit_addr_of(Parser* p, ExpDesc* e) {
  if (e->kind == EK_LOCAL) {
    e->ref = il_slot_addr_escaped(&p->il, e->slot);
    e->kind = EK_REF;
  } else if (e->kind == EK_ADDR) {
    e->ref = emit_addr(p, e);
    e->kind = EK_REF;
  } else {
    ASSERT(e->kind == EK_REF && e->ref == 0);
  }
}

// Makes e the unary '-' of the signed integer or float e.
void emit_neg(Parser* p, ExpDesc* e) {
  TypeId t = e->type;
  IlType ty = il_type_of(p, t);
  Ref v = il_emit(&p->il, OP_NEG, ty, emit_to_ref(p, e, t), 0);
  if (type_is_integer(t)) {
    v = emit_extend_narrow(p, v, t);
  }
  e->kind = EK_REF;
  e->ref = v;
}

// Makes e the '~' of the integer e.
void emit_complement(Parser* p, ExpDesc* e) {
  TypeId t = e->type;
  IlType ty = il_type_of(p, t);
  // Only the bits of t's width are flipped, so that a narrow unsigned value
  // stays zero-extended.
  int bits = type_int_bits(t);
  u64 mask = type_is_unsigned(t) && bits < 32 ? (1ull << bits) - 1 : ~0ull;
  Ref v = emit_to_ref(p, e, t);
  e->ref = il_emit(&p->il, OP_XOR, ty, v, il_const_int(&p->il, ty, mask));
  e->kind = EK_REF;
}

void emit_deref(Parser* p, ExpDesc* e) {
  ASSERT(type_has_layout(p, type_info(p, e->type)->Ptr.pointee));
  exp_set_addr(e, emit_to_ref(p, e, e->type), 0);
}

void emit_loop_begin(Parser* p, Loop* loop) {
  loop->head = il_block_declare(&p->il);
  loop->exit = il_block_declare(&p->il);
  il_loop_begin(&p->il, loop->head);
}

// A false condition leaves the loop.
void emit_loop_cond(Parser* p, const Loop* loop, Ref condition) {
  il_branch(&p->il, condition, loop->exit);
}

// ends is whether the loop never exits.
void emit_loop_end(Parser* p, const Loop* loop, Flow flow, bool ends) {
  // The end of the body goes back to the head, unless the body always ends in
  // a return (or a break or continue, which jump themselves).
  if (flow == FLOW_FALLS_THROUGH) {
    il_jump(&p->il, loop->head);
  }
  il_loop_end(&p->il);
  // Nothing jumps to the exit of a 'for:' without a break, so it's declared
  // but never started.
  if (!ends) {
    il_block_start(&p->il, loop->exit);
  }
}

// kind is TK_BREAK or TK_CONTINUE. Both leave the body of each 'with' inside
// the loop.
void emit_loop_jump(Parser* p, const Loop* loop, TokenKind kind) {
  emit_with_exits(p, loop->with);
  il_jump(&p->il, kind == TK_BREAK ? loop->exit : loop->head);
}

// Trap on failed check. No message until there's more debuggin data in the
// binary. A constant false check still traps when it's reached.
void emit_check_stat(Parser* p, const ExpDesc* e) {
  if (e->kind != EK_CONST || !e->cv.b) {
    il_check(&p->il, emit_to_ref(p, e, ty_bool));
  }
}

// Returns the block that a false condition goes to, which the caller starts.
BlockId emit_branch_if_false(Parser* p, Ref condition) {
  BlockId target = {0};
  target = il_block_declare(&p->il);
  il_branch(&p->il, condition, target);
  return target;
}

// After an if branch's suite. A suite that falls through jumps to *end, which
// is declared when it's first needed. Then next_branch starts.
void emit_if_branch_end(Parser* p, Flow flow, BlockId* end, BlockId next_branch) {
  if (flow == FLOW_FALLS_THROUGH) {
    if (end->u == IL_BLOCK_NONE) {
      *end = il_block_declare(&p->il);
    }
    il_jump(&p->il, *end);
  }
  il_block_start(&p->il, next_branch);
}

// The else suite, or the last condition being false, continues into the end
// block, if any branch needed one.
void emit_if_end(Parser* p, BlockId end) {
  if (end.u != IL_BLOCK_NONE) {
    il_block_start(&p->il, end);
  }
}

// Returns the address of a comprehension's list, which is zeroed before its
// loop. The element type isn't known yet, but every List{T} has the same layout.
Ref emit_comprehension_begin(Parser* p) {
  AggId agg = type_agg(p, p->untyped_list);
  Ref list = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, list, agg.u);
  return list;
}

// A false condition skips the element, and goes on to the next.
void emit_comprehension_filter(Parser* p, const Loop* loop, Ref condition) {
  il_branch(&p->il, condition, loop->head);
}

// Makes e the comprehension's list, whose type is already in e.
void emit_comprehension_end(ExpDesc* e, Ref list) {
  exp_set_addr(e, list, 0);
}

// Allocates space for count values of type t from the current arena.
void emit_alloc(Parser* p, ExpDesc* e, bool zeroed, TypeId t, const ExpDesc* count) {
  ASSERT(type_has_layout(p, t));
  Ref n = emit_to_ref(p, count, ty_i64);
  e->ref = il_alloc(&p->il, zeroed, n, type_size(p, t), type_align(p, t));
  e->kind = EK_REF;
}

// Allocates space for one t, and returns its address.
static Ref emit_alloc_one(Parser* p, bool zeroed, TypeId t) {
  ExpDesc one = {.type = ty_i64, .kind = EK_CONST, .cv.i = ci_from_i64(1)};
  ExpDesc ptr;
  emit_alloc(p, &ptr, zeroed, t, &one);
  return ptr.ref;
}

// The literal is built in a temporary, because most uses of it, such as an
// argument or a field of another literal, have nowhere else to build it. The
// exception is new's operand, which is built in new's allocation.
void emit_struct_literal_begin(Parser* p, LiteralEmit* lit, TypeId st, bool in_new) {
  ASSERT(type_is_struct(p, st) && type_has_layout(p, st));
  if (p->const_context) {
    lit->image = image_begin(p, type_size(p, st));
    image_add_field(p, st, lit->image);
  } else if (in_new) {
    lit->temp = emit_alloc_one(p, /*zeroed=*/false, st);
    emit_agg_init(p, lit->temp, st);
  } else {
    lit->temp = emit_agg_temp(p, type_info(p, st)->agg);
    emit_agg_init(p, lit->temp, st);
  }
}

// Every element is stored, so the temporary doesn't need initializing. A
// constant's image starts empty and grows with each element, so that too many
// elements are an error after the literal rather than a write past its end.
void emit_array_literal_begin(Parser* p, LiteralEmit* lit, TypeId t) {
  ASSERT(type_has_layout(p, t));
  if (p->const_context) {
    lit->image = image_begin(p, 0);
  } else {
    lit->temp = emit_agg_temp(p, type_agg(p, t));
  }
  lit->elem_size = type_size(p, type_info(p, t)->Arr.elem);
}

static void emit_literal_store(Parser* p,
                               const LiteralEmit* lit,
                               TypeId t,
                               const ExpDesc* v,
                               u32 offset) {
  if (p->const_context) {
    image_add_const(p, t, v, lit->image + offset);
  } else if (lit->temp) {
    ExpDesc dst = {.type = t, .kind = EK_ADDR, .base = lit->temp, .offset = offset};
    emit_assign_to_addr(p, &dst, v);
  }
}

void emit_field_store(Parser* p, const LiteralEmit* lit, const Field* f, const ExpDesc* v) {
  emit_literal_store(p, lit, f->type, v, f->offset);
}

void emit_element_store(Parser* p,
                        const LiteralEmit* lit,
                        TypeId elem,
                        const ExpDesc* v,
                        u32 index) {
  u32 offset = index * lit->elem_size;
  if (p->const_context) {
    image_extend(p, lit->image + offset + lit->elem_size);
  }
  emit_literal_store(p, lit, elem, v, offset);
}

// Makes e the finished literal of type t. A constant literal's kind has
// already been set.
void emit_literal_end(Parser* p, const LiteralEmit* lit, ExpDesc* e, TypeId t) {
  if (p->const_context) {
    e->data = image_end(p, lit->image, type_align(p, t), /*writable=*/false);
  } else {
    exp_set_addr(e, lit->temp, 0);
  }
}

// The storage is allocated once, with no spare capacity, and each element is
// stored directly into it. The count isn't known until the ']', so the
// allocation's count is set by emit_list_literal_end(). lit->temp is
// the storage rather than the literal, which is only built at the end.
void emit_list_literal_begin(Parser* p, LiteralEmit* lit, TypeId elem) {
  if (!type_has_layout(p, elem)) {
    return;
  }
  // A negative count is an error in the runtime, so a count that isn't set
  // fails at the allocation rather than allowing stores past it.
  ExpDesc num = {.type = ty_i64, .kind = EK_CONST, .cv.i = ci_from_i64(-1)};
  ExpDesc data;
  emit_alloc(p, &data, /*zeroed=*/false, elem, &num);
  lit->temp = data.ref;
  lit->elem_size = type_size(p, elem);
}

static void emit_named_field_store(Parser* p, Ref agg, TypeId t, NameId name, const ExpDesc* v) {
  const Field* f = struct_field(p, t, name);
  ASSERT(f);
  ExpDesc dst = {.type = f->type, .kind = EK_ADDR, .base = agg, .offset = f->offset};
  emit_assign_to_addr(p, &dst, v);
}

// Makes e a temporary of the List type t that holds the stored elements.
void emit_list_literal_end(Parser* p, const LiteralEmit* lit, ExpDesc* e, TypeId t, u32 count) {
  ASSERT(count == 0 || lit->temp);
  AggId agg = type_agg(p, t);
  Ref list = emit_agg_temp(p, agg);
  exp_set_addr(e, list, 0);
  // An empty literal is the zero value, which has no storage until an append.
  if (count == 0) {
    il_emit(&p->il, OP_ZERO, IT_VOID, list, agg.u);
    return;
  }
  il_alloc_set_count(&p->il, lit->temp, il_const_int(&p->il, IT_I64, count));
  TypeId data_type = type_pointer_to(p, type_list_elem(p, t));
  ExpDesc data = {.type = data_type, .kind = EK_REF, .ref = lit->temp};
  ExpDesc num = {.type = ty_i64, .kind = EK_CONST, .cv.i = ci_from_u64(count)};
  emit_named_field_store(p, list, t, p->ls.ctx->name__data, &data);
  emit_named_field_store(p, list, t, p->ls.ctx->name__len, &num);
  emit_named_field_store(p, list, t, p->ls.ctx->name__cap, &num);
}

// Returns the address of a zeroed Dict t for a literal's pairs to be added
// to.
Ref emit_dict_literal_begin(Parser* p, TypeId t) {
  AggId agg = type_agg(p, t);
  Ref dict = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, dict, agg.u);
  return dict;
}

void emit_dict_literal_end(ExpDesc* e, Ref dict) {
  exp_set_addr(e, dict, 0);
}

// Foreign methods don't have symbols yet.
void emit_method_instance_sym(Parser* p, MethodInstance* mi) {
  if (p->methods.items[mi->method].is_foreign) {
    mi->sym = (SymId){FUNC_NO_SYM};
    return;
  }
  Ctx* ctx = p->ls.ctx;
  u32 module = type_info(p, type_info(p, mi->inst)->Inst.generic)->Gen.module;
  mi->sym =
      ctx_method_sym_add(ctx, instance_sym_name(p, mi->inst), p->methods.items[mi->method].name,
                         module == MODULE_ROOT ? NULL : ctx->modules.items[module]);
}

// Loads the code and environment of callee if it's a function value, or passes
// the address of the capture block if it's a nested function that captures.
// Either is before the arguments, so this is called before them.
void emit_callee(Parser* p, CallEmit* call, const ExpDesc* callee) {
  if (callee->kind != EK_FUNC) {
    Ref value = emit_agg_addr(p, callee);
    call->code = emit_load_word(p, value, 0);
    call->env = emit_load_word(p, value, 8);
  } else if (callee->capture_block) {
    call->args[call->first++] = callee->capture_block;
  }
}

// Makes e the cast of e to t. A cast between pointers and u64 doesn't change e.
void emit_cast(Parser* p, ExpDesc* e, TypeId t, bool is_bitcast) {
  TypeId from = codepoint_as_u32(e->type);
  t = codepoint_as_u32(t);
  if (is_bitcast || from.u == t.u) {
    return;
  }
  // castable() leaves only numbers.
  IlType ty = il_type_of(p, t);
  Ref v = emit_to_ref(p, e, from);
  if (type_is_float(from) && type_is_float(t)) {
    v = il_emit(&p->il, t.u == TY_F64 ? OP_FEXT : OP_FTRUNC, ty, v, 0);
  } else if (type_is_float(t)) {
    // ITOF and UTOF only convert from i64, which every integer type other
    // than u64 fits in as a signed value.
    v = emit_extend_if_necessary(p, v, from);
    v = il_emit(&p->il, from.u == TY_U64 ? OP_UTOF : OP_ITOF, ty, v, 0);
  } else if (type_is_float(from)) {
    // FTOI and FTOU only convert from f64. Extending an f32 is exact.
    if (from.u == TY_F32) {
      v = il_emit(&p->il, OP_FEXT, IT_F64, v, 0);
    }
    IlOp op = type_is_unsigned(t) ? OP_FTOU : OP_FTOI;
    v = il_emit(&p->il, op, ty, v, (Ref)type_int_bits(t));
  } else {
    v = emit_int_cast(p, v, from, t);
  }
  e->kind = EK_REF;
  e->ref = v;
}

// Returns the address of the struct that e, a pointer, auto-dereferences to.
// Each pointer but the last is loaded through to get the next one, and the
// last one's value is the address.
static Ref emit_through_pointers(Parser* p, const ExpDesc* e) {
  Ref ptr = emit_to_ref(p, e, e->type);
  for (TypeId t = type_info(p, e->type)->Ptr.pointee; type_is_pointer(p, t);
       t = type_info(p, t)->Ptr.pointee) {
    ptr = il_emit(&p->il, OP_LOAD, IT_I64, ptr, 0);
  }
  return ptr;
}

void emit_field(Parser* p, ExpDesc* e, const Field* f) {
  if (type_is_pointer(p, e->type)) {
    exp_set_addr(e, emit_through_pointers(p, e), f->offset);
  } else if (type_is_struct(p, e->type) && e->kind == EK_LOCAL) {
    // A field of a struct local is in the local's slot, so the slot's address
    // is the base.
    exp_set_addr(e, il_slot_addr(&p->il, e->slot), f->offset);
  } else if (type_is_struct(p, e->type) && e->kind == EK_CONST_DATA) {
    // A field of constant data is read from its image.
    exp_set_addr(e, il_const_data(&p->il, e->data), f->offset);
  } else {
    // A field of a nested struct is in the same memory as the outer struct, so
    // only the offset changes.
    ASSERT(type_is_struct(p, e->type) && e->kind == EK_ADDR);
    e->offset += f->offset;
  }
}

// Returns the address of the pointer, array, list, slice or str e that's
// indexed, with a constant offset from it in *offset. Returns 0 if it isn't
// emitted.
Ref emit_index_base(Parser* p, ExpDesc* e, u32* offset) {
  *offset = 0;
  if (type_is_pointer(p, e->type)) {
    return emit_to_ref(p, e, e->type);
  }
  if (!type_is_array(p, e->type) && !type_is_list_or_slice(p, e->type) && e->type.u != TY_STR) {
    return 0;
  }
  if (e->kind == EK_LOCAL) {
    return il_slot_addr(&p->il, e->slot);
  }
  if (e->kind == EK_CONST_DATA) {
    return il_const_data(&p->il, e->data);
  }
  if (e->kind == EK_ADDR) {
    *offset = e->offset;
    return e->base;
  }
  return 0;
}

// Makes elem the element at index idx of the pointer or array at base +
// offset, from emit_index_base(). Its type has already been changed to the
// element's. A constant index that fits is kept in the offset, so that a field
// of the element adds to it.
void emit_index(Parser* p, ExpDesc* elem, Ref base, u32 offset, const ExpDesc* idx) {
  ASSERT(base != 0 && type_has_layout(p, elem->type));
  u32 size = type_size(p, elem->type);
  exp_set_addr(elem, base, offset);
  if (idx->kind == EK_CONST) {
    // Addresses wrap at 64 bits, so computing in u64 gives the same address
    // as the add would, even when the index is negative or the product wraps.
    u64 total = offset + ci_lo(idx->cv.i) * size;
    if (total <= UINT32_MAX) {
      elem->offset = (u32)total;
    } else {
      Ref delta = il_const_int(&p->il, IT_I64, total);
      elem->base = il_emit(&p->il, OP_ADD, IT_I64, base, delta);
      elem->offset = 0;
    }
    return;
  }
  Ref delta = emit_extend_if_necessary(p, emit_to_ref(p, idx, idx->type), idx->type);
  if (size != 1) {
    delta = il_emit(&p->il, OP_MUL, IT_I64, delta, il_const_int(&p->il, IT_I64, size));
  }
  elem->base = il_emit(&p->il, OP_ADD, IT_I64, base, delta);
}

static Ref emit_bound_to_i64(Parser* p, const ExpDesc* bound) {
  if (bound->kind == EK_CONST) {
    return il_const_int(&p->il, IT_I64, ci_lo(bound->cv.i));
  }
  return emit_extend_if_necessary(p, emit_to_ref(p, bound, bound->type), bound->type);
}

// Returns the _data of the List, Slice, MutSlice, or str of type t at base +
// offset, from emit_index_base(), which is the address of its elements.
// Returns 0 if base is 0.
Ref emit_load_data(Parser* p, TypeId t, Ref base, u32 offset) {
  if (base == 0) {
    return 0;
  }
  const Field* f = struct_field(p, t, p->ls.ctx->name__data);
  ExpDesc data = {.type = f->type, .kind = EK_ADDR, .base = base};
  data.offset = offset + f->offset;
  return emit_to_ref(p, &data, data.type);
}

// Traps unless idx is less than the number of elements of the array, List,
// Slice, MutSlice, or str of type t at base + offset. A non-constant idx is
// replaced by its i64 value, so that it isn't extended again when it's used.
void emit_index_check(Parser* p, TypeId t, Ref base, u32 offset, ExpDesc* idx) {
  if (base == 0) {
    return;
  }
  ExpDesc count = exp_element_count(p, t, base, offset);
  Ref i = emit_bound_to_i64(p, idx);
  emit_check(p, OP_ULT, i, emit_bound_to_i64(p, &count));
  if (idx->kind != EK_CONST) {
    idx->type = ty_i64;
    idx->kind = EK_REF;
    idx->ref = i;
  }
}

// Makes e a temporary of its type, which is a Slice of the array, list, or
// slice of type t at base + offset, from emit_index_base(), or a str if t is
// a str. A start or end that's left out is NULL.
void emit_slice(Parser* p,
                ExpDesc* e,
                TypeId t,
                Ref base,
                u32 offset,
                const ExpDesc* start,
                const ExpDesc* end) {
  ASSERT(base != 0);
  TypeId elem = t.u == TY_STR ? ty_u8 : type_first_arg(p, e->type);
  // The elements are at elems + elems_offset, and there are count of them.
  // The _len of a list, slice, or str is only loaded if it's needed.
  Ref elems = base;
  u32 elems_offset = offset;
  ExpDesc count = exp_element_count(p, t, base, offset);
  if (!type_is_array(p, t)) {
    elems = emit_load_data(p, t, base, offset);
    elems_offset = 0;
  }
  ExpDesc zero = {.type = ty_i64, .kind = EK_CONST};
  const ExpDesc* lo = start ? start : &zero;
  const ExpDesc* hi = end ? end : &count;
  // The bounds have to be 0 <= start <= end <= count. A bound that's left
  // out is in range already.
  Ref from = emit_bound_to_i64(p, lo);
  Ref to = emit_bound_to_i64(p, hi);
  if (end) {
    emit_check(p, OP_ULE, to, emit_bound_to_i64(p, &count));
  }
  if (start) {
    emit_check(p, OP_ULE, from, to);
  }
  ExpDesc first = {.type = elem};
  emit_index(p, &first, elems, elems_offset, lo);
  ExpDesc data = {.type = type_pointer_to(p, elem), .kind = EK_REF};
  data.ref = emit_addr(p, &first);
  ExpDesc len = {.type = ty_i64, .kind = EK_CONST};
  if (lo->kind == EK_CONST && hi->kind == EK_CONST) {
    // Both bounds are non-negative i64s, so this can't overflow.
    ci_sub_ovf(hi->cv.i, lo->cv.i, &len.cv.i);
  } else {
    len.kind = EK_REF;
    len.ref = il_emit(&p->il, OP_SUB, IT_I64, to, from);
  }
  Ref slice = emit_agg_temp(p, type_agg(p, e->type));
  emit_named_field_store(p, slice, e->type, p->ls.ctx->name__data, &data);
  emit_named_field_store(p, slice, e->type, p->ls.ctx->name__len, &len);
  exp_set_addr(e, slice, 0);
}

// Passes the address of e, the receiver, as self, and makes e the method to
// call. Every receiver is already in memory: one reached through pointers,
// locals and parameters, constant data, and the temporaries for call results
// and struct literals.
void emit_self_arg(Parser* p, CallEmit* call, ExpDesc* e, const Method* method) {
  bool through_pointer = type_is_pointer(p, e->type);
  Ref self = through_pointer ? emit_through_pointers(p, e) : emit_agg_addr(p, e);
  call->args[call->first] = self;
  emit_method_use(p, e, method);
}

// Calls append on the List at list, with v.
void emit_list_append(Parser* p, Ref list, const Method* append, const ExpDesc* v, SrcLoc at) {
  ExpDesc unused;
  emit_method_call(p, &unused, append, list, v, at);
}

// Adds pair to the Dict at dict with its $[], as d[key] = value does.
// $[] returns a pointer to the value.
void emit_dict_store(Parser* p, Ref dict, const Method* index, const DictPair* pair) {
  ExpDesc dst;
  emit_method_call(p, &dst, index, dict, &pair->key, pair->value_at);
  TypeId pointee = type_info(p, dst.type)->Ptr.pointee;
  emit_deref(p, &dst);
  dst.type = pointee;
  emit_assign_to_addr(p, &dst, &pair->value);
}

void emit_interp_begin(Parser* p, Interp* in, SrcLoc at) {
  AggId agg = type_agg(p, p->scratch);
  in->scratch = emit_agg_temp(p, agg);
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name_Denter, in->scratch, NULL, at);
  agg = type_agg(p, p->str_builder);
  in->builder = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, in->builder, agg.u);
}

// Makes the arena that was current before the scratch arena current again, to
// evaluate a piece in.
void emit_interp_pause(Parser* p, const Interp* in, SrcLoc at) {
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name__pause, in->scratch, NULL, at);
}

// Makes the scratch arena current, after a piece has been evaluated.
void emit_interp_resume(Parser* p, const Interp* in, SrcLoc at) {
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name__resume, in->scratch, NULL, at);
}

// Appends the literal part of the current STRING_BEGIN, STRING_MID or
// STRING_END token, if it isn't empty.
void emit_interp_str_piece(Parser* p, const Interp* in, SrcLoc at) {
  u32 len;
  const u8* s = lex_str(&p->ls, &p->ls.pos.t, &len);
  if (len == 0) {
    return;
  }
  ExpDesc piece = {.type = ty_str, .kind = EK_CONST_DATA, .data = emit_str_data(p, s, len)};
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, p->ls.ctx->name_append, in->builder, &piece,
                           at);
}

// Appends the text of e, which is quoted and escaped if quote_str is true.
void emit_interp_value(Parser* p, const Interp* in, const ExpDesc* e, bool quote_str, SrcLoc at) {
  Ctx* ctx = p->ls.ctx;
  TypeId t = type_concrete(e->type);
  NameId name;
  switch ((FixedType)t.u) {
    case TY_BOOL:
      name = ctx->name__append_bool;
      break;
    case TY_CODEPOINT:
      name = quote_str ? ctx->name__append_quoted_codepoint : ctx->name__append_codepoint;
      break;
    case TY_I8:
    case TY_I16:
    case TY_I32:
    case TY_I64:
      name = ctx->name__append_i64;
      break;
    case TY_U8:
    case TY_U16:
    case TY_U32:
    case TY_U64:
      name = ctx->name__append_u64;
      break;
    case TY_F32:
      name = ctx->name__append_f32;
      break;
    case TY_F64:
      name = ctx->name__append_f64;
      break;
    case TY_STR:
      name = quote_str ? ctx->name__append_quoted : ctx->name_append;
      break;
    default:
      ASSERT(type_is_pointer(p, t) || type_is_function(p, t) || t.u == TY_NULL);
      name = ctx->name__append_ptr;
      break;
  }
  ExpDesc arg = *e;
  if (type_is_pointer(p, t)) {
    arg = (ExpDesc){.type = type_pointer_to(p, ty_u8), .kind = EK_REF, .ref = emit_to_ref(p, e, t)};
  } else if (type_is_function(p, t)) {
    // A function value is shown as its code's address, as a pointer is.
    Ref code = emit_load_word(p, emit_agg_addr(p, e), 0);
    arg = (ExpDesc){.type = type_pointer_to(p, ty_u8), .kind = EK_REF, .ref = code};
  } else if (type_is_integer(t)) {
    Ref v = emit_extend_if_necessary(p, emit_to_ref(p, e, t), t);
    arg = (ExpDesc){.type = type_is_unsigned(t) ? ty_u64 : ty_i64, .kind = EK_REF, .ref = v};
  }
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, name, in->builder, &arg, at);
}

// Makes e a copy of the text in the arena that was current before the
// scratch arena, and ends the scratch arena's `with`.
void emit_interp_end(Parser* p, const Interp* in, ExpDesc* e, SrcLoc at) {
  ExpDesc scratch = {.type = type_pointer_to(p, p->scratch), .kind = EK_REF, .ref = in->scratch};
  emit_prelude_method_call(p, e, p->str_builder, p->ls.ctx->name__dup_out_of, in->builder, &scratch,
                           at);
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name_Dexit, in->scratch, NULL, at);
}

// Writes the text and a newline, and ends the scratch arena's `with`.
void emit_print_end(Parser* p, const Interp* in, SrcLoc at) {
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, p->ls.ctx->name__write_line, in->builder,
                           NULL, at);
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name_Dexit, in->scratch, NULL, at);
}

// Makes e a pointer to a new copy of e, which is t. A struct literal that's
// the whole operand was built in its allocation, so it's already there.
void emit_new_given_value(Parser* p, ExpDesc* e, TypeId t) {
  if (e->shape == SH_STRUCT_LITERAL && e->kind == EK_ADDR) {
    e->ref = emit_addr(p, e);
    e->kind = EK_REF;
    return;
  }
  ASSERT(type_has_layout(p, t));
  Ref ptr = emit_alloc_one(p, /*zeroed=*/false, t);
  ExpDesc dst = {.type = t, .kind = EK_ADDR, .base = ptr, .offset = 0};
  emit_assign_to_addr(p, &dst, e);
  e->ref = ptr;
  e->kind = EK_REF;
}

// Makes e a pointer to a new t, which has the value that a variable of type t
// declared without a value has.
void emit_new_given_type(Parser* p, ExpDesc* e, TypeId t) {
  ASSERT(type_has_layout(p, t));
  DataId image = type_is_aggregate(p, t) ? type_info(p, t)->image : (DataId){DATA_NONE};
  if (image.u == DATA_NONE) {
    e->ref = emit_alloc_one(p, /*zeroed=*/true, t);
  } else {
    e->ref = emit_alloc_one(p, /*zeroed=*/false, t);
    il_copy(&p->il, e->ref, il_const_data(&p->il, image), type_agg(p, t));
  }
  e->kind = EK_REF;
}

// The value of e is copied to a temporary before e is zeroed, so the result
// isn't changed by anything that's evaluated after the move.
void emit_move(Parser* p, ExpDesc* e) {
  AggId agg = type_agg(p, e->type);
  Ref src = emit_agg_addr(p, e);
  Ref temp = emit_agg_temp(p, agg);
  il_copy(&p->il, temp, src, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, src, agg.u);
  exp_set_addr(e, temp, 0);
}

// Makes e max or min of e and rhs, which aren't both constants.
void emit_minmax(Parser* p, bool is_max, TypeId t, ExpDesc* e, const ExpDesc* rhs) {
  Ref a = emit_to_ref(p, e, t);
  Ref b = emit_to_ref(p, rhs, t);
  IlOp op = is_max ? OP_MAX : OP_MIN;
  if (type_is_unsigned(t)) {
    op = is_max ? OP_UMAX : OP_UMIN;
  }
  e->ref = il_emit(&p->il, op, il_type_of(p, t), a, b);
  e->kind = EK_REF;
}

// The current arena is the context's first field.
void emit_arena_get_current(Parser* p, ExpDesc* e) {
  Ref context = il_emit(&p->il, OP_CTX, IT_I64, 0, 0);
  e->ref = il_emit(&p->il, OP_LOAD, IT_I64, context, 0);
  e->kind = EK_REF;
}

void emit_arena_set_current(Parser* p, ExpDesc* e, const ExpDesc* arg) {
  Ref arena = emit_to_ref(p, arg, arg->type);
  Ref context = il_emit(&p->il, OP_CTX, IT_I64, 0, 0);
  il_emit(&p->il, OP_STORE, IT_I64, arena, context);
  e->ref = 0;
  e->kind = EK_REF;
}

// Makes e's data the image of the current STRING token's str.
void emit_str_literal(Parser* p, ExpDesc* e) {
  u32 len;
  const u8* s = lex_str(&p->ls, &p->ls.pos.t, &len);
  e->data = emit_str_data(p, s, len);
}

// Foreign functions are defined in C, so their symbols are their names, without
// a module.
void emit_func_sym(Parser* p, GlobalFunc* gf, NameId name) {
  Ctx* ctx = p->ls.ctx;
  bool has_module = !p->in_foreign && p->mod != ctx->modules.items[MODULE_ROOT];
  gf->sym = ctx_sym_add(ctx, name, has_module ? p->mod : NULL);
}

void emit_nested_func_sym(Parser* p, Local* l) {
  l->sym = ctx_nested_sym_add(p->ls.ctx, p->il.sym, l->name);
  l->capture_block = (SlotId){CAPTURE_BLOCK_NONE};
  l->is_definition = true;
}

void emit_method_sym(Parser* p, Method* method) {
  Ctx* ctx = p->ls.ctx;
  const Module* module = p->mod == ctx->modules.items[MODULE_ROOT] ? NULL : p->mod;
  NameId receiver = type_info(p, method->receiver)->St.name;
  // A generic method's body is only emitted for each instance of its
  // struct, so the symbols are the instances', not the method's.
  bool has_sym = !p->in_foreign && !type_is_generic(p, method->receiver);
  method->sym =
      has_sym ? ctx_method_sym_add(ctx, receiver, method->name, module) : (SymId){FUNC_NO_SYM};
}

// Lays out the capture block for the captures from locals[first] on, adds it
// to the enclosing function as a slot, and stores the captures in it. Copies
// are stored by value, and & captures by address. The enclosing function's
// code is still being emitted, so this is where the definition is in it.
void emit_capture_block(Parser* p, u32 first, SrcLoc at) {
  // size is a u64 so that a block that doesn't fit in u32 can be detected
  // after all the captures are placed.
  u64 size = 0;
  u32 align = 1;
  for (u32 i = first; i < p->num_locals; ++i) {
    Local* l = &p->locals[i];
    u32 capture_size = 8;
    u32 capture_align = 8;
    if (l->kind == LK_FUNC) {
      // The function itself is known statically, so only the address of its
      // capture block is needed at run time, if it has one.
      const Local* outer = l->shadowed;
      l->sym = outer->sym;
      l->block_offset = CAPTURE_BLOCK_NONE;
      l->is_definition = false;
      u32 outer_block = outer->is_definition ? outer->capture_block.u : outer->block_offset;
      if (outer_block == CAPTURE_BLOCK_NONE) {
        continue;
      }
    } else if (l->kind == LK_CAPTURE_VALUE) {
      ASSERT(type_has_layout(p, l->type));
      capture_size = type_size(p, l->type);
      capture_align = type_align(p, l->type);
    }
    size = align_up_u64(size, capture_align);
    if (l->kind == LK_FUNC) {
      l->block_offset = (u32)size;
    } else {
      l->offset = (u32)size;
    }
    size += capture_size;
    align = capture_align > align ? capture_align : align;
  }
  if (size == 0) {
    return;
  }
  size = align_up_u64(size, align);
  if (size > UINT32_MAX) {
    error_at(p, at, "Captures are too large.");
  }
  // The block is only ever passed by address, so it doesn't need the leaves
  // that classify it for passing by value.
  AggId agg = il_agg_add(p->ls.ctx, (u32)size, align, NULL, 0);
  Local* func = &p->locals[p->func_base - 1];
  func->capture_block = il_slot_add_agg(&p->il, agg, func->name);
  Ref block = il_slot_addr(&p->il, func->capture_block);
  for (u32 i = first; i < p->num_locals; ++i) {
    const Local* l = &p->locals[i];
    if (l->kind == LK_FUNC && l->block_offset == CAPTURE_BLOCK_NONE) {
      continue;
    }
    // Each capture was declared with the same name as the enclosing
    // function's variable that it captures, which is l->shadowed.
    // It's read as a use of the name in the enclosing function would be: a
    // load from its slot, a parameter's value, or, if the enclosing function
    // captured it too, a load from the enclosing function's own capture
    // block. Its local isn't hidden yet, because that happens after the
    // captures are parsed.
    ExpDesc value = {.type = l->type};
    emit_local_use(p, &value, l->shadowed, l->name);
    if (l->kind == LK_FUNC) {
      il_emit(&p->il, OP_STORE, IT_I64, value.capture_block,
              emit_offset_addr(p, block, l->block_offset));
      continue;
    }
    if (l->kind == LK_CAPTURE_REF) {
      ASSERT(value.kind == EK_LOCAL || value.kind == EK_ADDR);
      Ref addr =
          value.kind == EK_LOCAL ? il_slot_addr_escaped(&p->il, value.slot) : emit_addr(p, &value);
      il_emit(&p->il, OP_STORE, IT_I64, addr, emit_offset_addr(p, block, l->offset));
      continue;
    }
    ExpDesc dst = {.type = l->type, .kind = EK_ADDR, .base = block, .offset = l->offset};
    emit_assign_to_addr(p, &dst, &value);
  }
}

// Starts the function, after its signature, with its parameters and captures
// as its only locals. Returns the enclosing function's capture block, to pass
// to emit_func_end().
Ref emit_func_begin(Parser* p, NameId name, bool is_method, bool has_self) {
  SymId sym;
  TypeId ft;
  bool has_captures = false;
  emit_swap_il(p);
  if (p->func_depth > 1) {
    // The nested function's name is declared right before its scope is
    // opened.
    const Local* l = &p->locals[p->func_base - 1];
    ASSERT(l->name.u == name.u && (l->kind & ~LK_HIDDEN) == LK_FUNC);
    sym = l->sym;
    ft = l->type;
    has_captures = l->capture_block.u != CAPTURE_BLOCK_NONE;
  } else if (p->instantiating_method) {
    // The method being instantiated is the next entry in the queue.
    const MethodInstance* mi = &p->method_instances.items[p->num_instantiated];
    sym = mi->sym;
    ft = mi->type;
  } else if (is_method) {
    const Method* method = method_find(p, p->receiver, name);
    sym = method->sym;
    ft = method->type;
  } else {
    GlobalInfo info = module_global_info(p->mod, name);
    const GlobalFunc* gf = &p->global_funcs.items[info >> GLOBAL_KIND_BITS];
    sym = gf->sym;
    ft = gf->type;
  }
  if (type_is_aggregate(p, p->ret_type) && type_has_layout(p, p->ret_type)) {
    il_reset(&p->il, sym, IT_AGG);
    p->il.ret_agg = type_agg(p, p->ret_type);
  } else {
    il_reset(&p->il, sym, il_type_of(p, p->ret_type));
  }
  il_block_start(&p->il, il_block_declare(&p->il));
  Ref outer_capture_block = p->capture_block;
  p->capture_block = 0;
  u32 first_index = 0;
  if (has_captures) {
    p->capture_block = il_emit(&p->il, OP_PARAM, IT_I64, 0, 0);
    first_index = 1;
  }
  // The parameters are the function's first locals, and its captures follow
  // them.
  u32 num_params = type_info(p, ft)->Func.num_params;
  for (u32 i = 0; i < num_params; ++i) {
    Local* l = &p->locals[p->func_base + i];
    u32 index = first_index + i;
    // self is passed as a pointer to the receiver, even when it's a value,
    // and the receiver isn't copied. It's immutable, so the method can't tell
    // the difference.
    if (has_self && i == 0) {
      l->ref = il_emit(&p->il, OP_PARAM, IT_I64, index, 0);
    } else if (type_is_aggregate(p, l->type) && type_has_layout(p, l->type)) {
      l->ref = il_emit(&p->il, OP_PARAMAGG, IT_I64, index, type_agg(p, l->type).u);
    } else {
      l->ref = il_emit(&p->il, OP_PARAM, il_type_of(p, l->type), index, 0);
    }
  }
  return outer_capture_block;
}

// Ends the function after its body, and optionally runs the SSA pass, and then
// passes it to Ctx.on_func.
void emit_func_end(Parser* p, Flow flow, Ref outer_capture_block) {
  if (flow == FLOW_FALLS_THROUGH) {
    il_emit(&p->il, OP_RET, IT_VOID, 0, 0);
  }
  il_func_end(&p->il);
  Ctx* ctx = p->ls.ctx;
  if (!ctx->no_ssa_pass) {
    ssa_run(ctx, &p->il);
  }
  if (ctx->on_func) {
    ctx->on_func(ctx, &p->il, p->mod->src.buf);
  }
  emit_swap_il(p);
  p->capture_block = outer_capture_block;
}

// iterable is the iterator, which is $iter's result temporary, or the iterable
// itself if it has $next, so that it's advanced in place. Each pass calls $next
// with the addresses of hidden out slots, and then loads them into the loop
// variables, so that the loop variables aren't address-taken. The head block is
// moved to the call of $next, so that the setup before it only runs once.
void emit_iterate(Parser* p,
                  Loop* loop,
                  ExpDesc* iterable,
                  const ForIter* it,
                  Local* const* vars,
                  u32 num_vars) {
  Ref iter = emit_agg_addr(p, iterable);
  SlotId outs[MAX_TARGETS];
  for (u32 i = 0; i < num_vars; ++i) {
    outs[i] = emit_slot_add(p, it->types[i], (NameId){IL_SLOT_UNNAMED});
  }
  BlockId setup = loop->head;
  loop->head = il_block_declare(&p->il);
  il_loop_move_header(&p->il, setup, loop->head);
  CallEmit next;
  emit_call_begin(p, &next, ty_bool);
  next.args[0] = iter;
  for (u32 i = 0; i < num_vars; ++i) {
    next.args[1 + i] = il_slot_addr_escaped(&p->il, outs[i]);
  }
  ExpDesc more = {.type = ty_bool};
  emit_method_use(p, &more, &it->next);
  emit_call_end(p, &next, &more, num_vars + 1);
  il_branch(&p->il, more.ref, loop->exit);
  for (u32 i = 0; i < num_vars; ++i) {
    ExpDesc out = {.type = it->types[i], .kind = EK_LOCAL, .slot = outs[i]};
    ExpDesc dst = {.type = vars[i]->type};
    emit_local_use(p, &dst, vars[i], vars[i]->name);
    emit_assign(p, &dst, &out);
  }
}

// Calls $enter on the manager e, makes result its result, and returns the
// manager's address. The address is only found once, so $exit runs on the
// same manager even if the body changes what e refers to.
Ref emit_with_enter(Parser* p, ExpDesc* e, const Method* enter_method, ExpDesc* result, SrcLoc at) {
  Ref manager = emit_agg_addr(p, e);
  emit_method_call(p, result, enter_method, manager, NULL, at);
  return manager;
}

void emit_with_begin(With* with, Ref manager, const Method* exit_method, SrcLoc at) {
  with->manager = manager;
  with->exit = *exit_method;
  with->at = at;
}

// Stores $enter's result in a new slot. The slot is l's if l isn't NULL.
void emit_with_result(Parser* p, With* with, Local* l, const ExpDesc* result) {
  NameId name = l ? l->name : (NameId){IL_SLOT_UNNAMED};
  with->result = emit_slot_add(p, result->type, name);
  if (l) {
    l->slot = with->result;
  }
  ExpDesc dst = {.type = result->type, .kind = EK_LOCAL, .slot = with->result};
  emit_assign(p, &dst, result);
}

// Adds the storage of a global of type t, which starts as v, or if v is NULL,
// as t's default. Otherwise it's all zeros which is handled separately and not
// stored.
DataId emit_global_data(Parser* p, TypeId t, const ExpDesc* v, u32 data_mark) {
  ASSERT(type_has_layout(p, t));
  // Data added while v was parsed, such as a literal's image, can't be
  // referred to by anything else, so it becomes the global's storage instead
  // of being copied. Data is only printed before a function, so it hasn't been
  // printed yet.
  if (v && v->kind == EK_CONST_DATA && v->data.u >= data_mark) {
    ASSERT(v->data.u >= p->ls.ctx->data_printed);
    p->ls.ctx->data.items[v->data.u].writable = true;
    return v->data;
  }
  u32 size = type_size(p, t);
  u32 align = type_align(p, t);
  if (!v && !type_has_image(p, t)) {
    return il_data_add_zero(p->ls.ctx, size, align, /*writable=*/true);
  }
  u32 base = image_begin(p, size);
  if (v) {
    image_add_const(p, t, v, base);
  } else {
    image_add_field(p, t, base);
  }
  return image_end(p, base, align, /*writable=*/true);
}

void emit_struct_image_begin(Parser* p) {
  p->image.num = 0;
  p->image_relocs.num = 0;
}

// Adds the field of type t at offset to the image of the struct being
// defined, whose size is now size. Returns whether it has a nonzero image.
bool emit_field_image(Parser* p, TypeId t, u32 offset, u32 size) {
  if (!type_has_image(p, t)) {
    return false;
  }
  image_extend(p, size);
  image_add_field(p, t, offset);
  return true;
}

// Writes a field's default value v into the image of the struct being defined.
void emit_field_default(Parser* p, TypeId t, const ExpDesc* v, u32 offset) {
  image_extend(p, offset + type_size(p, t));
  image_add_const(p, t, v, offset);
}

// Adds the finished image of the struct being defined as its initial value.
void emit_struct_image(Parser* p, TypeInfo* info, u32 size, u32 align) {
  image_extend(p, size);
  info->image = il_data_add(p->ls.ctx, p->image.items, size, align, /*writable=*/false,
                            p->image_relocs.items, p->image_relocs.num);
  p->image.num = 0;
  p->image_relocs.num = 0;
}

void emit_parser_init(Ctx* ctx, Parser* p) {
  // At top level, p->il is an IlFunc that's never finished or passed to
  // Ctx.on_func. The parts of an initializer or array size that aren't
  // constant are emitted into it before the error for them is reported.
  il_init(&p->il, ctx);
  il_block_start(&p->il, il_block_declare(&p->il));
  p->func_agg = (AggId){AGG_NONE};
}

void emit_parser_free(Parser* p) {
  il_free(&p->il);
  for (u32 i = 0; i < p->il_outer.num; ++i) {
    il_free(&p->il_outer.items[i]);
  }
  free(p->il_outer.items);
  free(p->sym_name.items);
  free(p->image.items);
  free(p->image_relocs.items);
}
