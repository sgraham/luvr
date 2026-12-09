#include "front_end.h"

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
