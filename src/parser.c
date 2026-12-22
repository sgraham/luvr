#include "front_end.h"

#include "prelude.h"

// This file is compiled twice, by parser_check.c with EMIT 0 and by
// parser_emit.c with EMIT 1.
#if !defined(EMIT)
#error "parser.c is only compiled through parser_check.c or parser_emit.c"
#endif
#if EMIT
#define PARSE_FILE parse_file_emit
#else
#define PARSE_FILE parse_file
#endif

static void subexpr(Parser* p, int limit, ExpDesc* e);
static void binop_rest(Parser* p, int limit, ExpDesc* e, SrcLoc start);
static void primary(Parser* p, ExpDesc* e, NameUse use);
static TypeId typespec(Parser* p);
static u32 array_size(Parser* p);
static void index_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc at);
static void for_iterable(Parser* p,
                         ExpDesc* iterable,
                         ForIter* it,
                         u32 num_targets,
                         bool by_pointer);
static void list_element(Parser* p, TypeId elem, ExpDesc* v, SrcLoc at);
static Flow stat(Parser* p);
static void parse_module(Parser* p);

// Token helpers

#define T(p) ((p)->ls.pos.t.kind)

static void next(Parser* p) {
  lex_next(&p->ls);
}

NORETURN static void error_expected(Parser* p, const char* what) {
  error_at(p, p->ls.pos.t.loc, "Expected %s, found %s.", what, token_str(p));
}

static void check(Parser* p, TokenKind kind) {
  if (T(p) != kind) {
    error_expected(p, ctx_err_str(p->ls.ctx, "'%s'", tok_kind_name(kind)));
  }
  next(p);
}

static bool optional(Parser* p, TokenKind kind) {
  if (T(p) != kind) {
    return false;
  }
  next(p);
  return true;
}

// Like check(), but if the closer is missing and the opener was on another
// line, the error includes the opener's line.
static void check_match(Parser* p, TokenKind what, TokenKind who, SrcLoc who_loc) {
  if (T(p) == what) {
    next(p);
    return;
  }
  ctx_error_unclosed(&p->ls, what, who, who_loc, token_str(p));
}

static void check_name(Parser* p, const char* what) {
  if (T(p) != TK_NAME) {
    error_expected(p, what);
  }
  next(p);
}

// Like check_name(), but returns the name, and its location in *at.
static NameId expect_name(Parser* p, const char* what, SrcLoc* at) {
  if (T(p) != TK_NAME) {
    error_expected(p, what);
  }
  NameId name = p->ls.pos.t.v.name;
  *at = p->ls.pos.t.loc;
  next(p);
  return name;
}

// Protocol methods are named with TK_PROTOCOL, which is only a name for a
// method.
static NameId expect_method_name(Parser* p, const char* what, SrcLoc* at) {
  if (T(p) != TK_PROTOCOL) {
    return expect_name(p, what, at);
  }
  NameId name = p->ls.pos.t.v.name;
  *at = p->ls.pos.t.loc;
  next(p);
  return name;
}

// Global table

static GlobalKind module_global_kind(const Module* m, NameId name) {
  return (GlobalKind)(module_global_info(m, name) & GLOBAL_KIND_MASK);
}

static GlobalKind global_kind(Parser* p, NameId name) {
  return module_global_kind(p->mod, name);
}

// The method's body is parsed when it's instantiated, but it sees the global
// variables and constants that existed when it was defined, as it would if it
// had been parsed there. global_vars and global_consts are only appended to,
// and a module's imports are parsed before it, so the globals defined after
// the method are the ones at or past its counts.
static NOINLINE GlobalInfo hide_later_global(Parser* p, GlobalInfo info) {
  GlobalKind kind = (GlobalKind)(info & GLOBAL_KIND_MASK);
  u32 idx = info >> GLOBAL_KIND_BITS;
  if ((kind == GK_VAR && idx >= p->inst_global_vars_end) ||
      (kind == GK_CONST && idx >= p->inst_global_consts_end)) {
    return GK_NONE;
  }
  return info;
}

// Returns the current module's global named name, if it can be seen.
static GlobalInfo visible_global_info(Parser* p, NameId name) {
  GlobalInfo info = module_global_info(p->mod, name);
  if (p->instantiating_method) {
    info = hide_later_global(p, info);
  }
  return info;
}

// Looks for a name that's used, which is in the module's own globals or the
// prelude. Definitions only check the module's globals, so they can shadow
// the prelude.
static FORCE_INLINE GlobalInfo global_info(Parser* p, NameId name) {
  GlobalInfo info = visible_global_info(p, name);
  if (info == GK_NONE && name.u < p->prelude_name_end) {
    info = p->prelude_globals[name.u];
  }
  return info;
}

static void declare_global(Parser* p, NameId name, GlobalInfo info) {
  namemap_set(p->ls.ctx, &p->mod->globals, name, info);
}

// v is the global's initial value, or NULL if it doesn't have one. data_mark
// is the number of data items before v was parsed.
static void declare_global_var(Parser* p, NameId name, TypeId t, const ExpDesc* v, u32 data_mark) {
  GlobalVar g = {.type = t, .data = emit_global_data(p, t, v, data_mark)};
  u32 idx = p->global_vars.num;
  *vec_push(p->ls.ctx, &p->global_vars) = g;
  declare_global(p, name, GK_VAR | (idx << GLOBAL_KIND_BITS));
}

// Makes e a use of the global variable that info refers to.
static void load_global_var(Parser* p, ExpDesc* e, GlobalInfo info) {
  const GlobalVar* g = &p->global_vars.items[info >> GLOBAL_KIND_BITS];
  e->type = g->type;
  emit_global_var_use(p, e, g);
}

// Out of line, since uses of constants are rare compared to variables.
static NOINLINE void load_named_const(Parser* p, ExpDesc* e, const NamedConst* c) {
  e->type = c->type;
  if (type_is_aggregate(p, c->type)) {
    e->kind = EK_CONST_DATA;
#if EMIT
    e->data = c->data;
#endif
  } else {
    e->kind = EK_CONST;
    e->cv = c->cv;
  }
}

// Returns whether e's value is known at compile time, either in e itself or
// as constant data.
static bool exp_is_const(const ExpDesc* e) {
  return e->kind == EK_CONST || e->kind == EK_CONST_DATA;
}

// The shape of a field or element of e, a struct or array value. It's only
// assignable if e is, so a part of a call's result, a literal, or a constant
// isn't.
static Shape exp_part_shape(const ExpDesc* e) {
  if (e->shape == SH_PARAM || e->shape == SH_READ_ONLY_ELEMENT) {
    return e->shape;
  }
  if ((e->shape == SH_NAME || e->shape == SH_LVALUE) && e->kind != EK_CONST_DATA) {
    return SH_LVALUE;
  }
  return SH_VALUE;
}

// Locals
//
// Scope is the whole function: a local is declared by its first assignment
// and is visible from there to the end of the function.

static Name* name_of(Parser* p, NameId name) {
  return &p->ls.ctx->names.items[name.u];
}

static Local* lookup(Parser* p, NameId name) {
  return (Local*)name_of(p, name)->binding;
}

// Only an 'if' or a loop takes assignments back out of the log, so they're only
// logged inside one. That's only to save time, since most declarations are
// outside any of them: logging them too would give the same results.
static void mark_assigned(Parser* p, Local* l) {
  if (!l->assigned) {
    l->assigned = true;
    if (p->open_ifs_or_loops > 0) {
      *vec_push(p->ls.ctx, &p->assigned_log) = (u32)(l - p->locals);
    }
  }
}

// Called at the end of each branch of an 'if', with branch_log_start at the
// start of the branch's entries in the log. Clears the branch's assignments, so that the
// next branch doesn't see them. If the branch falls through, its entries stay
// in the log for definite_assignment_join(). Otherwise they're dropped, since the branch
// doesn't reach the join.
static void definite_assignment_branch_end(Parser* p, u32 branch_log_start, Flow flow) {
  for (u32 i = branch_log_start; i < p->assigned_log.num; ++i) {
    p->locals[p->assigned_log.items[i]].assigned = false;
  }
  if (flow == FLOW_ENDS) {
    p->assigned_log.num = branch_log_start;
  }
}

// Called after a loop, with loop_log_start at the start of the entries that
// the loop's header and body added to the log. The body of a loop with a
// header might not run. A 'for:' loop's body does, but only what's set before
// every 'break' would be set after it, which isn't tracked. So nothing the
// header or body assigned is considered assigned after the loop.
static void definite_assignment_loop_end(Parser* p, u32 loop_log_start) {
  for (u32 i = loop_log_start; i < p->assigned_log.num; ++i) {
    p->locals[p->assigned_log.items[i]].assigned = false;
  }
  p->assigned_log.num = loop_log_start;
}

// Called at the end of an 'if'. The log from if_log_start on holds the entries of
// each branch that falls through, one branch after another. A local is in a
// branch's entries at most once, but it can be in several branches' entries,
// so it can be in the log more than once. For example, in
//
//     if c:
//         x = 1
//         y = 2
//     else:
//         x = 3
//
// the entries are x, y, x. A local is assigned after the 'if' if it's in the
// entries of every branch that falls through, which is fallthroughs branches,
// so x is and y isn't.
static void definite_assignment_join(Parser* p, u32 if_log_start, u32 fallthroughs) {
  // Count how many branches assigned each local. The stamp marks the counts
  // that belong to this join, so they don't have to be cleared first.
  u32 stamp = ++p->join_stamp;
  for (u32 i = if_log_start; i < p->assigned_log.num; ++i) {
    Local* l = &p->locals[p->assigned_log.items[i]];
    if (l->join_stamp != stamp) {
      l->join_stamp = stamp;
      l->join_count = 0;
    }
    ++l->join_count;
  }
  // Replace the entries with the locals that every branch assigned, so that
  // they're in the log for the enclosing branch, if there is one.
  u32 kept = if_log_start;
  for (u32 i = if_log_start; i < p->assigned_log.num; ++i) {
    u32 index = p->assigned_log.items[i];
    Local* l = &p->locals[index];
    // Every branch cleared assigned for its locals, so a local in the log is
    // only marked assigned here if an earlier entry for that variable was kept
    // already. In the example above, this is causing the second x to be removed
    // so that there's only a single x for an enclosing branch.
    if (!l->assigned && l->join_count == fallthroughs) {
      l->assigned = true;
      p->assigned_log.items[kept++] = index;
    }
  }
  p->assigned_log.num = kept;
}

static Local* declare_local(Parser* p, NameId name, SrcLoc at, LocalKind kind) {
  if (p->num_locals == MAX_LOCALS) {
    error_at(p, at, "Too many local variables.");
  }
  Local* l = &p->locals[p->num_locals++];
  l->name = name;
  l->type = ty_invalid;
  Name* n = name_of(p, name);
  l->kind = kind;
  l->has_captures = false;
  l->assigned = false;
  l->shadowed = (Local*)n->binding;
  n->binding = l;
  mark_assigned(p, l);
  return l;
}

// The current function's local for name, ignoring those of enclosing functions.
static Local* lookup_in_func(Parser* p, NameId name) {
  Local* l = lookup(p, name);
  return l && l >= &p->locals[p->func_base] ? l : NULL;
}

// Declares name in the current function with type t, unless it's already one
// of the function's locals. Returns the local, new or existing.
static Local* declare_if_new(Parser* p, NameId name, SrcLoc at, TypeId t) {
  ASSERT(p->func_depth > 0);
  Local* l = lookup_in_func(p, name);
  if (!l) {
    l = declare_local(p, name, at, LK_VAR);
    l->type = t;
  }
  mark_assigned(p, l);
  return l;
}

static void pop_locals(Parser* p, u32 base) {
  for (u32 i = p->num_locals; i-- > base;) {
    const Local* l = &p->locals[i];
    name_of(p, l->name)->binding = l->shadowed;
  }
  p->num_locals = base;
}

// What func_open() saves of the enclosing function, for func_close() to
// restore.
typedef struct OuterFunc {
  u32 func_base;
  u32 assigned_log_num;
  u32 open_ifs_or_loops;
} OuterFunc;

static OuterFunc func_open(Parser* p) {
  OuterFunc outer = {p->func_base, p->assigned_log.num, p->open_ifs_or_loops};
  p->open_ifs_or_loops = 0;
  p->func_base = p->num_locals;
  ++p->func_depth;
  return outer;
}

// Marks the enclosing function's variables, from outer up to the nested
// function's first local, as hidden. Constants and names declared 'global'
// aren't variables of the function, so they stay visible.
static NOINLINE void hide_enclosing(Parser* p, u32 outer) {
  for (u32 i = outer; i < p->func_base; ++i) {
    Local* l = &p->locals[i];
    if (l->kind != LK_GLOBAL && l->kind != LK_CONST) {
      l->kind |= LK_HIDDEN;
    }
  }
}

static NOINLINE void unhide_enclosing(Parser* p, u32 outer) {
  for (u32 i = outer; i < p->func_base; ++i) {
    p->locals[i].kind &= ~LK_HIDDEN;
  }
}

static void func_close(Parser* p, OuterFunc outer) {
  // The function's locals are being popped, so their entries are dropped.
  p->assigned_log.num = outer.assigned_log_num;
  p->open_ifs_or_loops = outer.open_ifs_or_loops;
  pop_locals(p, p->func_base);
  if (p->func_depth > 1) {
    unhide_enclosing(p, outer.func_base);
  }
  p->func_base = outer.func_base;
  --p->func_depth;
}

static bool is_builtin_type(TokenKind kind) {
  return kind >= TK_FIRST_TYPE && kind <= TK_LAST_TYPE;
}

// Tokens that can only start a type, never an expression statement. A NAME
// can start a type too (module.Type), but that case is handled by parsing the
// postfix chain first.
static bool is_type_start(TokenKind kind) {
  return is_builtin_type(kind) || kind == TK_TYPENAME || kind == TK_TYPEPARAM || kind == TK_STAR ||
         kind == TK_LSQUARE || kind == TK_DEF;
}

// A simple statement ends at a NEWLINE, which it consumes, or at a DEDENT or
// end of file, which it leaves for the enclosing block.
static bool block_follow(TokenKind kind) {
  return kind == TK_DEDENT || kind == TK_EOS;
}

static void end_of_stat(Parser* p) {
  if (T(p) == TK_NEWLINE) {
    next(p);
  } else if (!block_follow(T(p))) {
    error_expected(p, "end of line");
  }
}

// Types
//
//   typespec -> '*' typespec
//             | '[' expr ']' typespec
//             | builtin
//             | TypeName [typeargs] | name '.' TypeName [typeargs]

static TypeId type_instance(Parser* p, TypeId generic, const TypeId* args, SrcLoc at);

// Checks that a generic struct's name, which was at `at`, is followed by its
// type arguments.
static void check_type_args_follow(Parser* p, TypeId t, SrcLoc at) {
  if (T(p) != TK_LBRACE && type_is_generic(p, t)) {
    error_at(p, at, "'%s' needs type arguments.", type_str(p, t));
  }
}

// Checks that t is a generic struct that takes num_args type arguments, which
// started at `at`.
static void check_type_arg_count(Parser* p, TypeId t, u32 num_args, SrcLoc at) {
  if (!type_is_generic(p, t)) {
    error_at(p, at, "'%s' doesn't take type arguments.", type_str(p, t));
  }
  u32 want = type_info(p, t)->Gen.num_type_params;
  if (num_args != want) {
    error_at(p, at, "'%s' takes %u type argument%s, not %u.", type_str(p, t), want,
             want == 1 ? "" : "s", num_args);
  }
}

// typeargs -> '{' typespec {',' typespec} '}'
//
// Returns the instance of t, a generic struct, with these type arguments.
static TypeId typeargs(Parser* p, TypeId t) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '{'
  TypeId args[MAX_TYPE_PARAMS];
  u32 num_args = 0;
  for (;;) {
    TypeId arg = typespec(p);
    if (num_args < MAX_TYPE_PARAMS) {
      args[num_args] = arg;
    }
    ++num_args;
    if (!optional(p, TK_COMMA)) {
      break;
    }
  }
  check_match(p, TK_RBRACE, TK_LBRACE, at);
  check_type_arg_count(p, t, num_args, at);
  return type_instance(p, t, args, at);
}

// Declares the type parameter at position in its list, and returns the type
// that it stands for. That's the dependent TYPE_PARAM for the position, or
// while instantiating, the instance's type argument at the position.
static TypeId typeparam(Parser* p, u32 position) {
  if (T(p) != TK_TYPEPARAM) {
    error_expected(p, "type parameter (A-Z)");
  }
  u32 letter = (u32)(name_of(p, p->ls.pos.t.v.name)->str[0] - 'A');
  if (p->type_params & (1u << letter)) {
    error_at(p, p->ls.pos.t.loc, "Duplicate type parameter '%c'.", 'A' + letter);
  }
  p->type_params |= 1u << letter;
  // If we're instantiating a generic method, then we use the concrete type that
  // we know during the rewind (stashed in inst_args) rather than the dependent
  // "T" type from the generic specification.
  p->type_args[letter] =
      p->instantiating_method ? p->inst_args[position] : type_from_param_position(position);
  next(p);
  return p->type_args[letter];
}

// typeparams -> '{' TypeParam {',' TypeParam} '}'
//
// Returns the number of type parameters.
static u32 typeparams(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '{'
  u32 num_params = 0;
  for (;;) {
    typeparam(p, num_params++);
    if (!optional(p, TK_COMMA)) {
      break;
    }
  }
  check_match(p, TK_RBRACE, TK_LBRACE, at);
  return num_params;
}

// Imported modules

// The module that name is bound to by an import, or NULL if it isn't an
// import or a local shadows it.
static const Module* imported_module(Parser* p, NameId name) {
  if (name_of(p, name)->binding) {
    return NULL;
  }
  const u32* idx = namemap_find(&p->mod->imports, name);
  return idx ? p->ls.ctx->modules.items[*idx] : NULL;
}

// Checks that the current token, which follows `mod.`, is a type or variable
// that m defines.
static void check_module_member(Parser* p, const Module* m, NameId mod) {
  NameId name = p->ls.pos.t.v.name;
  GlobalKind kind = module_global_kind(m, name);
  if (T(p) == TK_TYPENAME && kind != GK_TYPE) {
    error_at(p, p->ls.pos.t.loc, "Type '%s' not found in imported module '%s'.", name_str(p, name),
             name_str(p, mod));
  }
  if (T(p) == TK_NAME && kind != GK_VAR && kind != GK_FUNC && kind != GK_CONST) {
    error_at(p, p->ls.pos.t.loc, "Variable '%s' not found in imported module '%s'.",
             name_str(p, name), name_str(p, mod));
  }
}

static TypeId global_type(GlobalInfo info) {
  return (TypeId){info >> GLOBAL_KIND_BITS};
}

// The rest of a module.TypeName type, after the '.'. mod is the module's name,
// and at is its location. Type arguments make a type that isn't known yet.
static TypeId qualified_type_rest(Parser* p, NameId mod, SrcLoc at) {
  const Module* m = imported_module(p, mod);
  if (!m) {
    error_at(p, at, "Undefined module '%s'.", name_str(p, mod));
  }
  if (T(p) != TK_TYPENAME) {
    error_expected(p, "type name after module name");
  }
  check_module_member(p, m, mod);
  TypeId t = global_type(module_global_info(m, p->ls.pos.t.v.name));
  SrcLoc name_at = p->ls.pos.t.loc;
  next(p);
  if (T(p) == TK_LBRACE) {
    return typeargs(p, t);
  }
  check_type_args_follow(p, t, name_at);
  return t;
}

// A generic's signature and field types are parsed once at its definition,
// and substituted for each instance, so an array size there has to be known
// at the definition. See test/errors/generics_array_size_sizeof.luv.
static NOINLINE NORETURN void error_array_size_dependent(Parser* p, SrcLoc at) {
  error_at(p, at, "Array sizes can't depend on type parameters.");
}

// Returns the type that the current token, a type parameter, stands for.
static TypeId check_type_param(Parser* p) {
  const Name* n = name_of(p, p->ls.pos.t.v.name);
  u32 i = (u32)(n->str[0] - 'A');
  if (!(p->type_params & (1u << i))) {
    error_at(p, p->ls.pos.t.loc, "Undefined type parameter '%c'.", 'A' + i);
  }
  TypeId t = p->type_args[i];
  if (p->in_array_size && (t.u & TY_DEPENDENT)) {
    error_array_size_dependent(p, p->ls.pos.t.loc);
  }
  return t;
}

// It's used for every type name, and is small enough to always inline.
static FORCE_INLINE TypeId check_type_name(Parser* p) {
  NameId name = p->ls.pos.t.v.name;
  GlobalInfo info = global_info(p, name);
  if ((info & GLOBAL_KIND_MASK) != GK_TYPE) {
    error_at(p, p->ls.pos.t.loc, "Undefined type '%s'.", name_str(p, name));
  }
  return global_type(info);
}

static TypeId builtin_type(TokenKind kind) {
  switch (kind) {
    case TK_BOOL:
      return ty_bool;
    case TK_STR:
      return ty_str;
    case TK_I8:
      return ty_i8;
    case TK_I16:
      return ty_i16;
    case TK_I32:
      return ty_i32;
    case TK_I64:
    case TK_INT:
      return ty_i64;
    case TK_U8:
      return ty_u8;
    case TK_U16:
      return ty_u16;
    case TK_U32:
      return ty_u32;
    case TK_U64:
      return ty_u64;
    case TK_F32:
      return ty_f32;
    case TK_F64:
      return ty_f64;
    case TK_CODEPOINT:
      return ty_codepoint;
    default:
      ASSERT(false && "not a builtin type");
      return ty_invalid;
  }
}

// Adds a field of type t, which has a layout, to the end of a struct whose
// size and alignment so far are *size and *align. Returns its offset. The
// size is checked after rounding up to the new alignment, so the struct's
// final size also fits, and the field is at `at` for errors.
static u32 struct_place_field(Parser* p, TypeId t, u32* size, u32* align, SrcLoc at) {
  u32 field_align = type_align(p, t);
  u32 new_align = field_align > *align ? field_align : *align;
  u64 offset = align_up_u64(*size, field_align);
  u64 end = offset + type_size(p, t);
  if (align_up_u64(end, new_align) > UINT32_MAX) {
    error_at(p, at, "Struct is too large.");
  }
  *size = (u32)end;
  *align = new_align;
  return (u32)offset;
}

// Gives st, whose fields all have layouts, its agg. size is already rounded up
// to align.
static void struct_add_agg(Parser* p, TypeId st, u32 size, u32 align) {
  AggLeaf leaves[AGG_MAX_CLASSIFIED];
  u32 num_leaves = 0;
  if (size <= AGG_MAX_CLASSIFIED) {
    type_agg_leaves(p, st, 0, leaves, &num_leaves);
  }
  type_info(p, st)->agg = il_agg_add(p->ls.ctx, size, align, leaves, num_leaves);
}

// Returns t with each type parameter replaced by the type argument at its
// position in args. at is where the instance was named, for errors.
static TypeId substitute_types(Parser* p, TypeId t, const TypeId* args, SrcLoc at) {
  if (!(t.u & TY_DEPENDENT)) {
    return t;
  }
  u32 u = t.u & ~TY_DEPENDENT;
  if (u >= TY_FIRST_TYPE_PARAM && u <= TY_LAST_TYPE_PARAM) {
    return args[u - TY_FIRST_TYPE_PARAM];
  }
  // Substituting can create types, which can reallocate the TypeInfo VEC, so
  // these cases have to fully read from info before substituting.
  const TypeInfo* info = type_info(p, t);
  switch (info->kind) {
    case TYPE_PTR:
      return type_pointer_to(p, substitute_types(p, info->Ptr.pointee, args, at));
    case TYPE_ARRAY: {
      TypeId elem = info->Arr.elem;
      u32 count = info->Arr.count;
      return type_array_of(p, substitute_types(p, elem, args, at), count, at);
    }
    case TYPE_INSTANCE: {
      TypeId generic = info->Inst.generic;
      u32 first_arg = info->Inst.first_arg;
      u32 num_args = type_info(p, generic)->Gen.num_type_params;
      TypeId new_args[MAX_TYPE_PARAMS];
      for (u32 i = 0; i < num_args; ++i) {
        new_args[i] = substitute_types(p, p->instance_args.items[first_arg + i], args, at);
      }
      return type_instance(p, generic, new_args, at);
    }
    default:
      ASSERT(!"unexpected dependent type");
      return t;
  }
}

// Returns ft with each type parameter replaced by the type argument at its
// position in args. Function types aren't marked dependent, so
// substitute_types() would return ft itself.
static TypeId substitute_func_type(Parser* p, TypeId ft, const TypeId* args, SrcLoc at) {
  // Substituting can create types, which can reallocate the TypeInfo VEC.
  const TypeInfo* info = type_info(p, ft);
  u32 first = info->Func.first_param;
  u32 num_params = info->Func.num_params;
  TypeId ret = substitute_types(p, info->Func.ret, args, at);
  u32 first_param = p->pending_params.num;
  for (u32 i = 0; i < num_params; ++i) {
    TypeId t = substitute_types(p, p->param_types.items[first + i], args, at);
    *vec_push(p->ls.ctx, &p->pending_params) = t;
  }
  return type_func(p, ret, first_param);
}

static bool type_is_incomplete(Parser* p, TypeId t) {
  for (u32 i = 0; i < p->incomplete.num; ++i) {
    if (p->incomplete.items[i].u == t.u) {
      return true;
    }
  }
  return false;
}

// A function's type is only known at the end of its signature, and is invalid
// until then.
static void check_not_in_own_signature(Parser* p, TypeId t, NameId name, SrcLoc at) {
  if (t.u == TY_INVALID) {
    error_at(p, at, "'%s' can't be used in its own signature.", name_str(p, name));
  }
}

// A struct's layout is only known at the end of its definition, so its own
// field defaults can't use its size or make one.
static void check_complete(Parser* p, TypeId t, SrcLoc at) {
  while (type_is_array(p, t)) {
    t = type_info(p, t)->Arr.elem;
  }
  if (type_is_incomplete(p, t)) {
    error_at(p, at, "%s can't be used in its own definition, except as a pointer.", type_str(p, t));
  }
}

// Copies the type arguments of the instance inst to args. Substituting can
// make instances, which can reallocate instance_args, so a substitution can't
// use them in place.
static void type_copy_args(Parser* p, TypeId inst, TypeId* args) {
  const TypeInfo* info = type_info(p, inst);
  memcpy(args, &p->instance_args.items[info->Inst.first_arg],
         type_info(p, info->Inst.generic)->Gen.num_type_params * sizeof(TypeId));
}

// Fills in the fields of inst, a new instance whose type arguments are all
// concrete, by substituting them into its generic's fields, and lays it out.
static void fill_instance_fields(Parser* p, TypeId inst, SrcLoc at) {
  TypeInfo* info = type_info(p, inst);
  const TypeInfo* generic = type_info(p, info->Inst.generic);
  // A struct has at least one field, so its generic has none until its body
  // ends.
  if (generic->St.num_fields == 0) {
    error_at(p, at, "Can't instantiate '%s' inside its own definition.",
             type_str(p, info->Inst.generic));
  }
  u32 generic_first = generic->St.first_field;
  u32 num_fields = generic->St.num_fields;
  bool is_owning = generic->is_owning;
  TypeId args[MAX_TYPE_PARAMS];
  type_copy_args(p, inst, args);
  // The fields are reserved first, because substituting can make other
  // instances, which add their own fields.
  u32 first = p->fields.num;
  info->St.first_field = first;
  info->St.num_fields = num_fields;
  for (u32 i = 0; i < num_fields; ++i) {
    *vec_push(p->ls.ctx, &p->fields) = (Field){{0}, {0}, 0};
  }
  u32 size = 0;
  u32 align = 1;
  bool known = true;
  *vec_push(p->ls.ctx, &p->incomplete) = inst;
  if (p->incomplete.num > MAX_INSTANCE_DEPTH) {
    error_at(p, at, "Instantiating '%s' nests too deeply.",
             type_str(p, type_info(p, inst)->Inst.generic));
  }
  for (u32 i = 0; i < num_fields; ++i) {
    Field generic_field = p->fields.items[generic_first + i];
    TypeId t = substitute_types(p, generic_field.type, args, at);
    TypeId inner = type_strip_arrays(p, t);
    if (type_is_incomplete(p, inner)) {
      error_at(p, at, "'%s' can't contain itself.", type_str(p, inner));
    }
    // The arguments are concrete, but a field's type can still be without a
    // layout, if it's a struct whose body hasn't ended yet.
    known = known && type_has_layout(p, t);
    u32 offset = known ? struct_place_field(p, t, &size, &align, at) : 0;
    p->fields.items[first + i] = (Field){generic_field.name, t, offset};
    is_owning |= type_is_owning(p, t);
  }
  type_info(p, inst)->is_owning = is_owning;
  --p->incomplete.num;
  if (known) {
    size = align_up(size, align);
    struct_add_agg(p, inst, size, align);
    emit_instance_image(p, inst, size, align);
  }
}

static bool instance_is(Parser* p, TypeId t, TypeId generic, const TypeId* args, u32 num_args) {
  const TypeInfo* info = type_info(p, t);
  return info->Inst.generic.u == generic.u && memcmp(&p->instance_args.items[info->Inst.first_arg],
                                                     args, num_args * sizeof(TypeId)) == 0;
}

// Returns the instance of generic with args, which has as many as generic has
// type parameters. It's made the first time it's named, at `at`. An instance
// with a dependent argument is dependent, and has no fields.
static TypeId type_instance(Parser* p, TypeId generic, const TypeId* args, SrcLoc at) {
  u32 num_args = type_info(p, generic)->Gen.num_type_params;
  u64 key = generic.u;
  bool dependent = false;
  for (u32 i = 0; i < num_args; ++i) {
    key = (key ^ args[i].u) * HASH_GOLDEN;
    dependent |= (args[i].u & TY_DEPENDENT) != 0;
  }
  u32 tag = hashtable_tag_of_key(key);
  HashSlot* s;
  hashtable_find(&p->instances, tag, s, instance_is(p, (TypeId){s->val}, generic, args, num_args));
  if (s->tag != 0) {
    return (TypeId){s->val};
  }
  TypeId inst = {p->types.num | (dependent ? TY_DEPENDENT : 0)};
  *vec_push(p->ls.ctx, &p->types) = (TypeInfo){.kind = TYPE_INSTANCE,
                                               .agg = {AGG_NONE},
                                               .image = {DATA_NONE},
                                               .Inst.generic = generic,
                                               .Inst.first_arg = p->instance_args.num};
  for (u32 i = 0; i < num_args; ++i) {
    *vec_push(p->ls.ctx, &p->instance_args) = args[i];
  }
  // It's added before its fields are filled in, so that a field that points to
  // it finds it.
  hashtable_insert(p->ls.ctx, &p->instances, s, tag, inst.u);
  if (!dependent) {
    fill_instance_fields(p, inst, at);
  }
  return inst;
}

// functype_params -> '(' [typespec {',' typespec}] ')'
//
// Returns the function type with these parameters, which returns ret.
static TypeId functype_params(Parser* p, TypeId ret) {
  SrcLoc lparen = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  u32 first_param = p->pending_params.num;
  if (T(p) != TK_RPAREN) {
    for (;;) {
      TypeId t = typespec(p);
      *vec_push(p->ls.ctx, &p->pending_params) = t;
      if (!optional(p, TK_COMMA)) {
        break;
      }
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, lparen);
  return type_func(p, ret, first_param);
}

// functype -> 'def' [typespec] functype_params
//
// No type starts with '(', so after 'def' it means there's no return type.
static TypeId functype(Parser* p) {
  next(p);  // 'def'
  TypeId ret = T(p) == TK_LPAREN ? ty_void : typespec(p);
  return functype_params(p, ret);
}

// Enters an expression, block, or type, which the parser handles by recursion.
// Each one is left by nesting_exit().
static void nesting_enter(Parser* p, SrcLoc at) {
  if (++p->nesting > MAX_NESTING) {
    error_at(p, at, "Nesting is too deep.");
  }
}

static void nesting_exit(Parser* p) {
  ASSERT(p->nesting > 0);
  --p->nesting;
}

static TypeId typespec(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  nesting_enter(p, at);
  TypeId t;
  switch (T(p)) {
    case TK_STAR:
      next(p);
      t = type_pointer_to(p, typespec(p));
      break;
    case TK_LSQUARE: {
      next(p);
      u32 count = array_size(p);
      check_match(p, TK_RSQUARE, TK_LSQUARE, at);
      t = type_array_of(p, typespec(p), count, at);
      break;
    }
    case TK_TYPEPARAM:
      t = check_type_param(p);
      next(p);
      break;
    case TK_TYPENAME:
      t = check_type_name(p);
      next(p);
      if (T(p) == TK_LBRACE) {
        t = typeargs(p, t);
      } else {
        check_type_args_follow(p, t, at);
      }
      break;
    case TK_NAME: {
      NameId mod = p->ls.pos.t.v.name;
      next(p);
      check(p, TK_DOT);
      t = qualified_type_rest(p, mod, at);
      break;
    }
    case TK_DEF:
      // A C function pointer is one word, and C calling a luv function needs
      // an entry that loads the context, which only the backend can make.
      if (p->in_foreign) {
        error_at(p, at, "Function types in foreign declarations aren't supported yet.");
      }
      t = functype(p);
      break;
    default:
      if (!is_builtin_type(T(p))) {
        error_expected(p, "type");
      }
      if (T(p) == TK_INT && p->in_foreign) {
        error_at(p, at, "Can't use int in a foreign declaration, use i32 or i64.");
      }
      t = builtin_type(T(p));
      next(p);
      break;
  }
  nesting_exit(p);
  return t;
}

// Expressions
//
// Precedence climbing. `not` has lower precedence than comparisons, and
// comparisons don't chain.

// Priority of each binary operator. All are left-associative, so the right
// operand is parsed with the operator's priority as the limit.
static const u8 priority[] = {
    1,                          // or
    2,                          // and
    4,  4,  4,  4, 4, 4, 4, 4,  // comparisons, in, not in
    5,                          // |
    6,                          // ^
    7,                          // &
    8,  8,                      // << >>
    9,  9,                      // + -
    10, 10, 10,                 // * / %
};

enum {
  PRIORITY_NOT = 3,     // unary `not`: binds looser than comparisons
  PRIORITY_UNARY = 11,  // unary - ~ &: binds tighter than any binary operator
};

static BinOpr tok_to_binopr(TokenKind kind) {
  switch (kind) {
    case TK_OR:
      return OPR_OR;
    case TK_AND:
      return OPR_AND;
    case TK_EQEQ:
      return OPR_EQ;
    case TK_NE:
      return OPR_NE;
    case TK_LT:
      return OPR_LT;
    case TK_LE:
      return OPR_LE;
    case TK_GT:
      return OPR_GT;
    case TK_GE:
      return OPR_GE;
    case TK_IN:
      return OPR_IN;
    case TK_NOT:
      return OPR_NOTIN;  // in operator position, `not` must be `not in`
    case TK_PIPE:
      return OPR_BOR;
    case TK_CARET:
      return OPR_BXOR;
    case TK_AMP:
      return OPR_BAND;
    case TK_SHL:
      return OPR_SHL;
    case TK_SHR:
      return OPR_SHR;
    case TK_PLUS:
      return OPR_ADD;
    case TK_MINUS:
      return OPR_SUB;
    case TK_STAR:
      return OPR_MUL;
    case TK_SLASH:
      return OPR_DIV;
    case TK_PERCENT:
      return OPR_MOD;
    default:
      return OPR_NONE;
  }
}

static bool binopr_is_comparison(BinOpr op) {
  return op >= OPR_EQ && op <= OPR_NOTIN;
}

// Whether a value of type `from` can be used, without a cast, where `to` is
// expected. An integer constant can become a float, but not the reverse, even
// when the float constant is integral.
static bool assignable(Parser* p, TypeId from, TypeId to) {
  return (to.u == from.u && from.u != TY_VOID) ||
         (from.u == TY_NULL && (type_is_pointer(p, to) || type_is_function(p, to))) ||
         (from.u == TY_UNTYPED_INT && (type_is_integer(to) || type_is_float(to))) ||
         (from.u == TY_UNTYPED_FLOAT && type_is_float(to));
}

// Whether `cast to(...)` accepts a value of type `from`. Numbers can be cast
// to any numeric type, codepoints to and from integers, and pointers to other
// pointers or to u64.
static bool castable(Parser* p, TypeId from, TypeId to) {
  bool from_num = type_is_integer(from) || type_is_float(from);
  bool to_num = type_is_integer(to) || type_is_float(to);
  bool from_ptr = type_is_pointer(p, from);
  bool to_ptr = type_is_pointer(p, to);
  bool codepoint_int = (from.u == TY_CODEPOINT && type_is_integer(to)) ||
                       (to.u == TY_CODEPOINT && type_is_integer(from));
  return to.u == from.u || (from_num && to_num) || codepoint_int ||
         (from_ptr && (to_ptr || to.u == TY_U64)) || (to_ptr && from.u == TY_U64);
}

// Out of line so that check_assign() is small enough to be inlined.
static NOINLINE NORETURN void assign_type_error(Parser* p, TypeId from, TypeId to, SrcLoc at) {
  error_at(p, at, "Can't assign %s to %s.", type_str(p, from), type_str(p, to));
}

// The size in [N]T has to be a positive constant integer. It's limited to u32,
// like the size in bytes of every type. Zero could be allowed for the last
// field of a struct, like a flexible array member in C, once there's a way to
// allocate the elements after it.
static u32 array_size(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  ExpDesc e;
  bool in_array_size = p->in_array_size;
  p->in_array_size = true;
  subexpr(p, -1, &e);
  p->in_array_size = in_array_size;
  if (e.kind != EK_CONST || !type_is_integer(e.type)) {
    error_at(p, at, "Array size must be a constant integer.");
  }
  if (ci_is_neg(e.cv.i)) {
    error_at(p, at, "Array size can't be negative.");
  }
  if (ci_is_zero(e.cv.i)) {
    error_at(p, at, "Array size can't be zero.");
  }
  if (ci_cmp_i64(e.cv.i, UINT32_MAX) > 0) {
    error_at(p, at, "Array size %s is too large.", int_str(p, e.cv.i));
  }
  return (u32)ci_lo(e.cv.i);
}

// Whether a name that primary() has just parsed is being declared. A
// statement's first name followed by '=' is an assignment target, which
// declares the name if it's new. A loop variable is declared after the
// expression that's iterated. Both can shadow any other name.
static bool name_declares(Parser* p, NameUse use) {
  if (use == NU_STAT_START) {
    return T(p) == TK_EQ;
  }
  return use == NU_LOOP_VAR && (T(p) == TK_IN || T(p) == TK_COMMA);
}

static bool local_is_immutable(const Local* l) {
  return l->kind == LK_PARAM || l->kind == LK_CAPTURE_VALUE || l->kind == LK_WITH_AS;
}

// l is a parameter, a captured copy, or a 'with' name.
static NOINLINE NORETURN void immutable_error(Parser* p, const Local* l, SrcLoc at) {
  if (l->kind == LK_CAPTURE_VALUE) {
    error_at(p, at, "Captured copies are immutable.");
  }
  if (l->kind == LK_WITH_AS) {
    error_at(p, at, "'with' names are immutable.");
  }
  error_at(p, at, "Function parameters are immutable.");
}

// An enclosing function's variable can only be used through a capture. It
// can still be declared again as a new local.
static NOINLINE void check_captured(Parser* p, NameId name, SrcLoc at, NameUse use) {
  if (!name_declares(p, use)) {
    error_at(p, at, "'%s' isn't captured.", name_str(p, name));
  }
}

// A name that isn't a local is checked to be defined, unless the use declares
// it. kind is GK_NONE for a local.
static FORCE_INLINE void check_name_defined(Parser* p,
                                            NameId name,
                                            bool defined,
                                            GlobalKind kind,
                                            SrcLoc at,
                                            NameUse use) {
  if (name_declares(p, use)) {
    return;
  }
  if (!defined) {
    error_at(p, at, "Undefined reference to '%s'.", name_str(p, name));
  }
  if (kind == GK_BUILTIN && T(p) != TK_LPAREN) {
    error_at(p, at, "'%s' must be called.", name_str(p, name));
  }
}

static FORCE_INLINE void check_local_use(Parser* p,
                                         const Local* l,
                                         NameId name,
                                         SrcLoc at,
                                         NameUse use) {
  // Only the parameters in a generic method's signature, such as self, have
  // dependent types. They're only visible in array sizes, where they can't be
  // constant, as in test/errors/generics_array_size_self.luv.
  if (l->type.u & TY_DEPENDENT) {
    error_at(p, at, "Array size must be a constant integer.");
  }
  if (l->kind > LK_CONST) {
    check_captured(p, name, at, use);
  }
  if (l->kind == LK_FUNC) {
    check_not_in_own_signature(p, l->type, name, at);
  }
}

static NOINLINE NORETURN void not_assigned_error(Parser* p,
                                                 const Local* l,
                                                 NameId name,
                                                 SrcLoc at) {
  const char* verb = l->kind == LK_FUNC ? "defined" : "set";
  error_at(p, at, "'%s' isn't %s on every path.", name_str(p, name), verb);
}

// Every use of a local needs it to be assigned, except as the target of '='
// or a loop variable, which assign it. The token after the name has been read.
static FORCE_INLINE void check_assigned(Parser* p,
                                        const Local* l,
                                        NameId name,
                                        SrcLoc at,
                                        NameUse use) {
  if (l->assigned) {
    return;
  }
  bool is_target = (use == NU_STAT_START && T(p) == TK_EQ) ||
                   (use == NU_LOOP_VAR && (T(p) == TK_IN || T(p) == TK_COMMA));
  if (!is_target) {
    not_assigned_error(p, l, name, at);
  }
}

// Parses the '.' after the name of module m, mod, and checks the member that
// follows it, which is left as the current token.
static GlobalInfo module_member(Parser* p, const Module* m, NameId mod) {
  if (T(p) != TK_DOT) {
    error_at(p, p->ls.pos.t.loc, "Expecting '.' after module name.");
  }
  next(p);
  if (T(p) != TK_NAME && T(p) != TK_TYPENAME) {
    error_expected(p, "name after module name");
  }
  check_module_member(p, m, mod);
  return module_global_info(m, p->ls.pos.t.v.name);
}

// A function's name can be declared again as a local that shadows it, as for
// other globals.
static bool func_name_is_value(Parser* p, NameUse use) {
  return T(p) != TK_LPAREN && !name_declares(p, use);
}

// Most uses of a void result are caught as type mismatches. This is for the
// uses that accept any type.
static void check_not_void(Parser* p, const ExpDesc* e, SrcLoc at) {
  if (e->type.u == TY_VOID) {
    error_at(p, at, "Can't use the result of a function with no return type.");
  }
}

// Returns the local that the expression about to be parsed starts with, if it
// starts with a name, so that it can be checked once the expression is parsed.
static const Local* lookup_operand_root(Parser* p) {
  return T(p) == TK_NAME ? lookup(p, p->ls.pos.t.v.name) : NULL;
}

// Whether e is all or part of a parameter that's the callee's own copy, given
// root from lookup_operand_root(). Captured copies, 'with' names, and a value
// self are SH_PARAM too, but they're shared with something else. SH_PARAM
// only comes from a parameter's name, so root is the parameter.
static bool exp_is_own_param(const ExpDesc* e, const Local* root) {
  return e->shape == SH_PARAM && root && root->kind == LK_PARAM && !root->is_value_self;
}

// A value of an owning type that's stored somewhere can't be copied, because
// both copies would refer to the same storage, and growing either one would
// leave the other with storage it no longer owns.
static void check_stored_not_copied(Parser* p, TypeId t, SrcLoc at) {
  if (type_is_owning(p, t)) {
    error_at(p, at, "Can't implicitly copy %s, because it contains an owned pointer.",
             type_str(p, t));
  }
}

static void check_not_copied(Parser* p, const ExpDesc* e, SrcLoc at) {
  bool is_stored = e->shape == SH_NAME || e->shape == SH_LVALUE || e->shape == SH_PARAM ||
                   e->shape == SH_READ_ONLY_ELEMENT;
  if (is_stored) {
    check_stored_not_copied(p, e->type, at);
  }
}

// Checks a value that's stored as a `to`, after its type has been checked.
static void check_store(Parser* p, TypeId to, const ExpDesc* e, SrcLoc at) {
  check_const_conversion(p, to, e, at);
  check_not_copied(p, e, at);
}

// Checks that a value can be stored as a `to`.
static void check_assign(Parser* p, TypeId to, const ExpDesc* e, SrcLoc at) {
  if (!assignable(p, e->type, to)) {
    assign_type_error(p, e->type, to, at);
  }
  check_store(p, to, e, at);
}

// Checks a value that's stored with a type given by the value itself, and
// returns that type.
static TypeId check_store_inferred(Parser* p, const ExpDesc* e, SrcLoc at) {
  check_not_void(p, e, at);
  if (e->type.u == TY_NULL) {
    error_at(p, at, "Can't infer a type from null.");
  }
  TypeId t = type_concrete(e->type);
  check_store(p, t, e, at);
  return t;
}

// Checks argument num, e, against its parameter's type t.
static void check_arg(Parser* p, TypeId t, const ExpDesc* e, u32 num, SrcLoc at) {
  if (!assignable(p, e->type, t)) {
    error_at(p, at, "Argument %u is %s, but the parameter is %s.", num, type_str(p, e->type),
             type_str(p, t));
  }
  check_store(p, t, e, at);
}

// Error messages for arithmetic and bitwise operators, taking the left and
// right operand types in order, except for subtraction, which reads better
// with them swapped.
// clang-format off
static const char* const arith_error[] = {
    [OPR_BOR] = "Can't bitwise or %s with %s.",
    [OPR_BXOR] = "Can't bitwise xor %s with %s.",
    [OPR_BAND] = "Can't bitwise and %s with %s.",
    [OPR_SHL] = "Can't shift %s left by %s.",
    [OPR_SHR] = "Can't shift %s right by %s.",
    [OPR_ADD] = "Can't add %s and %s.",
    [OPR_SUB] = "Can't subtract %s from %s.",
    [OPR_MUL] = "Can't multiply %s by %s.",
    [OPR_DIV] = "Can't divide %s by %s.",
    [OPR_MOD] = "Can't take %s modulo %s.",
};
// clang-format on

// The type of `a op b` for an arithmetic or bitwise op. Operands are numbers
// of the same type, apart from untyped constants. Floats only have +, -, *
// and /. A shift count can be any integer type, and strings can be added.
static TypeId type_for_arith(Parser* p, BinOpr op, TypeId a, TypeId b, SrcLoc at) {
  bool is_shift = op == OPR_SHL || op == OPR_SHR;
  bool is_concat = op == OPR_ADD && a.u == TY_STR && b.u == TY_STR;
  bool same_type = assignable(p, a, b) || assignable(p, b, a);
  bool ints = type_is_integer(a) && type_is_integer(b) && (is_shift || same_type);
  bool floats =
      op >= OPR_ADD && op <= OPR_DIV && same_type && (type_is_float(a) || type_is_float(b));
  if (!is_concat && !ints && !floats) {
    bool swap = op == OPR_SUB;
    error_at(p, at, arith_error[op], type_str(p, swap ? b : a), type_str(p, swap ? a : b));
  }
  if (is_shift || !type_is_untyped(a)) {
    return a;
  }
  // Two constants give a float constant if either is one.
  return type_is_untyped(b) && a.u == TY_UNTYPED_FLOAT ? a : b;
}

// `what` is the start of the error message, naming what needed the bool.
static void expect_bool(Parser* p, const ExpDesc* e, SrcLoc at, const char* what) {
  if (e->type.u != TY_BOOL) {
    error_at(p, at, "%s expects bool, not %s.", what, type_str(p, e->type));
  }
}

// Emission

// Makes e, a pointer, the value that it points to.
static void deref(Parser* p, ExpDesc* e, SrcLoc at) {
  e->shape = SH_LVALUE;
  if (!type_is_pointer(p, e->type)) {
    error_at(p, at, "'*' expects a pointer, not %s.", type_str(p, e->type));
  }
  // Pointer constants can only be null.
  if (e->kind == EK_CONST) {
    error_at(p, at, "Can't dereference a null constant.");
  }
  TypeId pointee = type_info(p, e->type)->Ptr.pointee;
  emit_deref(p, e);
  e->type = pointee;
}

// star_operand -> '*' {'*'} (typespec | primary)
//
// The '*'s are counted first, so that whether it's a type is decided after
// the operand, without lookahead. A type gives a pointer to it in *t, and a
// value gives that many dereferences of it in *e. Returns whether it was a
// type.
static bool star_operand(Parser* p, ExpDesc* e, TypeId* t) {
  u32 stars = 0;
  while (optional(p, TK_STAR)) {
    ++stars;
  }
  TokenKind k = T(p);
  SrcLoc at = p->ls.pos.t.loc;
  if (k != TK_NAME && k != TK_TYPENAME && k != TK_TYPEPARAM && is_type_start(k)) {
    *t = typespec(p);
  } else {
    primary(p, e, NU_EXPR);
    if (e->shape != SH_TYPE) {
      for (u32 i = 0; i < stars; ++i) {
        deref(p, e, at);
      }
      return false;
    }
    *t = e->type;
  }
  for (u32 i = 0; i < stars; ++i) {
    *t = type_pointer_to(p, *t);
  }
  return true;
}

// Unary '-' or '~', which give the operand's type. Constants are folded.
static void unary_arith(Parser* p, bool neg, ExpDesc* e, SrcLoc at) {
  TypeId t = e->type;
  bool is_signed_int = type_is_integer(t) && !type_is_unsigned(t);
  if (neg && !is_signed_int && !type_is_float(t)) {
    error_at(p, at, "'-' expects a signed integer or a float, not %s.", type_str(p, t));
  }
  if (!neg && !type_is_integer(t)) {
    error_at(p, at, "'~' expects an integer, not %s.", type_str(p, t));
  }
  if (e->kind != EK_CONST) {
    if (neg) {
      emit_neg(p, e);
    } else {
      emit_complement(p, e);
    }
    return;
  }
  if (type_is_float(t)) {
    e->cv.f = -e->cv.f;
    return;
  }
  ConstInt r;
  if (!neg) {
    // Complementing a two's complement value of unlimited width gives
    // -x - 1, which is also right for signed types of any width.
    if (type_is_unsigned(t)) {
      r = ci_xor(ci_from_u64(UINT64_MAX >> (64 - type_int_bits(t))), e->cv.i);
    } else {
      r = ci_not(e->cv.i);
    }
  } else if (ci_neg_ovf(e->cv.i, &r)) {
    error_at(p, at, "Constant overflows.");
  }
  check_int_fits(p, r, t, at);
  e->cv.i = r;
}

// subexpr -> (primary | unop subexpr) { binop subexpr }
// where binop is any binary operator with a priority higher than `limit`.
static void subexpr(Parser* p, int limit, ExpDesc* e) {
  SrcLoc start = p->ls.pos.t.loc;
  nesting_enter(p, start);
  switch (T(p)) {
    case TK_NOT: {
      if (limit >= PRIORITY_NOT) {
        error_at(p, p->ls.pos.t.loc, "'not' needs parentheses here.");
      }
      next(p);
      SrcLoc at = p->ls.pos.t.loc;
      subexpr(p, PRIORITY_NOT, e);
      expect_bool(p, e, at, "'not'");
      e->shape = SH_VALUE;
      if (e->kind == EK_CONST && e->type.u == TY_BOOL) {
        e->cv.b = !e->cv.b;
      } else {
        emit_not(p, e);
      }
      e->type = ty_bool;
      break;
    }
    case TK_MINUS:
    case TK_TILDE: {
      bool neg = T(p) == TK_MINUS;
      SrcLoc at = p->ls.pos.t.loc;
      next(p);
      subexpr(p, PRIORITY_UNARY, e);
      unary_arith(p, neg, e, at);
      e->shape = SH_VALUE;
      break;
    }
    case TK_STAR: {
      next(p);
      SrcLoc at = p->ls.pos.t.loc;
      subexpr(p, PRIORITY_UNARY, e);
      deref(p, e, at);
      break;
    }
    case TK_AMP: {
      next(p);
      SrcLoc at = p->ls.pos.t.loc;
      // Only valid if the operand turns out to be a bare name.
      NameId name = p->ls.pos.t.v.name;
      subexpr(p, PRIORITY_UNARY, e);
      if (e->shape == SH_READ_ONLY_ELEMENT) {
        error_at(p, at, "Can't take the address of an element of a Slice or str.");
      }
      if (e->shape == SH_FUNC) {
        error_at(p, at, "Can't take the address of a function.");
      }
      const Local* l = e->shape == SH_NAME ? lookup(p, name) : NULL;
      if ((e->shape != SH_NAME && e->shape != SH_LVALUE) ||
          (l && (l->kind == LK_PARAM || l->kind == LK_CAPTURE_VALUE))) {
        error_at(p, at, "Can't take the address of non-lvalue.");
      }
      if (exp_is_const(e)) {
        error_at(p, at, "Can't take the address of a constant.");
      }
      emit_addr_of(p, e);
      e->shape = SH_VALUE;
      e->type = type_pointer_to(p, e->type);
      break;
    }
    default:
      primary(p, e, NU_EXPR);
      // Declarations and sizeof call primary() themselves to accept types.
      if (e->shape == SH_TYPE) {
        error_at(p, start, "A type isn't a value.");
      }
      break;
  }
  binop_rest(p, limit, e, start);
  nesting_exit(p);
}

// Returns the entry for method, a method of a generic struct, called on inst,
// an instance of the struct. A new entry has the instance's type arguments
// substituted into the method's type. at is the call, for errors in instances
// that substituting creates.
static const MethodInstance* method_instance(Parser* p, u32 method, TypeId inst, SrcLoc at) {
  u32 tag = hashtable_tag_of_key((u64)method << 32 | inst.u);
  HashSlot* slot;
  hashtable_find(&p->method_instance_index, tag, slot,
                 p->method_instances.items[slot->val].method == method &&
                     p->method_instances.items[slot->val].inst.u == inst.u);
  if (slot->tag != 0) {
    return &p->method_instances.items[slot->val];
  }
  TypeId args[MAX_TYPE_PARAMS];
  type_copy_args(p, inst, args);
  TypeId type = substitute_func_type(p, p->methods.items[method].type, args, at);
  const Module* used_mod = p->mod;
  SrcLoc used_at = at;
  if (p->instantiating_method) {
    const MethodInstance* user = &p->method_instances.items[p->num_instantiated];
    used_mod = user->used_mod;
    used_at = user->used_at;
  }
  // Substituting doesn't add entries, so slot is still where this one goes.
  u32 idx = p->method_instances.num;
  MethodInstance* mi = vec_push(p->ls.ctx, &p->method_instances);
  *mi = (MethodInstance){
      .method = method, .inst = inst, .type = type, .used_mod = used_mod, .used_at = used_at};
  emit_method_instance_sym(p, mi);
  hashtable_insert(p->ls.ctx, &p->method_instance_index, slot, tag, idx);
  return mi;
}

// Finds the method named name of t, an instance, under its generic struct, and
// returns it in *method with the instance's type arguments substituted.
static NOINLINE bool instance_method_instantiate(Parser* p,
                                                 TypeId t,
                                                 NameId name,
                                                 SrcLoc at,
                                                 Method* method) {
  const Method* found = method_find(p, type_info(p, t)->Inst.generic, name);
  if (!found) {
    return false;
  }
  *method = *found;
  method->receiver = t;
  const MethodInstance* mi = method_instance(p, (u32)(found - p->methods.items), t, at);
  method->type = mi->type;
#if EMIT
  method->sym = mi->sym;
#endif
  return true;
}

// Finds t's method named name for a call, and returns it in *method. Returns
// false if t isn't a struct or doesn't have the method. Methods of instances
// don't have records of their own, so the method is returned by value instead
// of as a pointer to a record. A pointer to a MethodInstance wouldn't do
// either, because a loop holds its methods across its body, where calls can
// add entries and reallocate them. at is the call, for errors in instances
// that substituting creates.
static bool method_materialize(Parser* p, TypeId t, NameId name, SrcLoc at, Method* method) {
  if (!type_is_struct(p, t)) {
    return false;
  }
  // Instances are handled out of line, so that this is small enough to inline
  // for other structs, such as for each 'for' over a range.
  if (type_is_instance(p, t)) {
    return instance_method_instantiate(p, t, name, at, method);
  }
  const Method* found = method_find(p, t, name);
  if (!found) {
    return false;
  }
  *method = *found;
  return true;
}

// Returns the type of a slice of a t. A str's slice is a str, and anything
// else that can be sliced gives a Slice of its elements.
static TypeId slice_type(Parser* p, TypeId t, SrcLoc at) {
  if (t.u == TY_STR) {
    return t;
  }
  TypeId elem;
  if (type_is_array(p, t)) {
    elem = type_info(p, t)->Arr.elem;
  } else if (type_is_list_or_slice(p, t)) {
    elem = type_first_arg(p, t);
  } else {
    error_at(p, at, "Can't slice %s.", type_str(p, t));
  }
  return type_instance(p, p->slice_generic, &elem, at);
}

// Makes e, a fixed array, a Slice of all of its elements, as e[:] does.
// Arrays can't have methods, so they're iterated and searched through their
// Slice.
static void slice_whole_array(Parser* p, ExpDesc* e, SrcLoc at) {
  u32 offset;
  Ref base = emit_index_base(p, e, &offset);
  TypeId array = e->type;
  e->shape = SH_VALUE;
  e->type = slice_type(p, array, at);
  emit_slice(p, e, array, base, offset, NULL, NULL);
}

// Makes e the result of calling its compare_name protocol with rhs. e has
// already been evaluated, so the operands are still evaluated left to right
// when the caller swaps them.
static void compare_call(Parser* p,
                         ExpDesc* e,
                         SrcLoc e_at,
                         const ExpDesc* rhs,
                         SrcLoc rhs_at,
                         NameId compare_name) {
  Method method;
  if (!method_materialize(p, e->type, compare_name, e_at, &method)) {
    error_at(p, e_at, "%s has no %s.", type_str(p, e->type), name_str(p, compare_name));
  }
  TypeId param = p->param_types.items[type_info(p, method.type)->Func.first_param + 1];
  check_arg(p, param, rhs, 1, rhs_at);
  CallEmit call;
  emit_call_begin(p, &call, ty_bool);
  emit_self_arg(p, &call, e, &method);
  emit_arg(p, &call, 1, rhs, param, rhs_at);
  e->type = ty_bool;
  emit_call_end(p, &call, e, 2);
}

// Makes e, the left operand of 'in', the result of calling the right operand
// container's $contains with it. e has already been evaluated, so the operands
// are still evaluated from left to right.
static void contains_call(Parser* p,
                          ExpDesc* e,
                          SrcLoc e_at,
                          ExpDesc* container,
                          SrcLoc container_at) {
  // The container auto-dereferences any number of pointers, as '.' does.
  while (type_is_pointer(p, container->type)) {
    deref(p, container, container_at);
  }
  if (type_is_array(p, container->type)) {
    slice_whole_array(p, container, container_at);
  }
  Method method;
  if (!method_materialize(p, container->type, p->ls.ctx->name_Dcontains, container_at, &method)) {
    error_at(p, container_at, "%s has no $contains.", type_str(p, container->type));
  }
  const TypeInfo* info = type_info(p, method.type);
  TypeId param = p->param_types.items[info->Func.first_param + 1];
  check_arg(p, param, e, 1, e_at);
  CallEmit call;
  emit_call_begin(p, &call, ty_bool);
  emit_self_arg(p, &call, container, &method);
  emit_arg(p, &call, 1, e, param, container_at);
  container->type = ty_bool;
  emit_call_end(p, &call, container, 2);
  *e = *container;
}

// The { binop subexpr } loop of subexpr(). It's separate so that
// typespec_or_expr() can continue an expression after already parsing a
// primary. `start` is the location of the left operand.
static void binop_rest(Parser* p, int limit, ExpDesc* e, SrcLoc start) {
  BinOpr op = tok_to_binopr(T(p));
  while (op != OPR_NONE && priority[op] > limit) {
    SrcLoc at = p->ls.pos.t.loc;
    next(p);
    emit_infix(p, e);
    if (op == OPR_NOTIN) {
      check(p, TK_IN);
    }
    const char* logical = op == OPR_AND ? "'and'" : op == OPR_OR ? "'or'" : NULL;
    LogicalJoin join = {0};
    if (logical) {
      expect_bool(p, e, at, logical);
      emit_logical_begin(p, op, e, &join);
    }
    SrcLoc rhs_at = p->ls.pos.t.loc;
    ExpDesc rhs;
    subexpr(p, priority[op], &rhs);
    if (logical) {
      expect_bool(p, &rhs, rhs_at, logical);
      emit_logical_end(p, &rhs, &join);
    }
    BinOpr nextop = tok_to_binopr(T(p));
    if (binopr_is_comparison(op) && binopr_is_comparison(nextop)) {
      error_at(p, at, "Comparisons can't be chained. Use 'and' to combine them.");
    }
    if (op >= OPR_EQ && op <= OPR_GE && !assignable(p, rhs.type, e->type) &&
        !assignable(p, e->type, rhs.type)) {
      error_at(p, at, "Can't compare %s and %s.", type_str(p, e->type), type_str(p, rhs.type));
    }
    if (op >= OPR_LT && op <= OPR_GE &&
        (type_is_function(p, e->type) || type_is_function(p, rhs.type))) {
      error_at(p, at, "Function values can't be ordered.");
    }
    bool is_agg = type_is_struct(p, e->type) || type_is_array(p, e->type);
    e->shape = SH_VALUE;
    bool is_compare = op >= OPR_EQ && op <= OPR_GE;
    if ((op == OPR_EQ || op == OPR_NE) && is_agg) {
      compare_call(p, e, start, &rhs, rhs_at, p->ls.ctx->name_Deq);
      if (op == OPR_NE) {
        emit_not(p, e);
      }
    } else if (is_compare && is_agg) {
      NameId lt = p->ls.ctx->name_Dlt;
      // There's only a < protocol function, and we assume total ordering for
      // structs (i.e. nothing like nan). So:
      // <  is direct:      e < rhs
      // >  is swapped:     rhs < e
      // <= is not+swapped: not rhs < e
      // >= is only not:    not e < rhs
      if (op == OPR_LT || op == OPR_GE) {
        compare_call(p, e, start, &rhs, rhs_at, lt);
      } else {
        compare_call(p, &rhs, rhs_at, e, start, lt);
        *e = rhs;
      }
      if (op == OPR_LE || op == OPR_GE) {
        emit_not(p, e);
      }
    } else if (is_compare) {
      TypeId t = type_is_untyped(e->type) ? rhs.type : e->type;
      bool folded = false;
      if (e->kind == EK_CONST || rhs.kind == EK_CONST) {
        check_const_operands(p, op, t, e, start, &rhs, rhs_at, at);
        bool foldable = t.u == TY_BOOL || t.u == TY_NULL || t.u == TY_CODEPOINT ||
                        type_is_integer(t) || type_is_float(t);
        if (e->kind == EK_CONST && rhs.kind == EK_CONST && foldable) {
          e->cv.b = fold_compare(op, e, &rhs);
          folded = true;
        }
      }
      if (t.u == TY_NULL) {
        t = rhs.type;
      }
      if (!folded) {
        emit_compare(p, op, t, e, &rhs);
      }
      e->type = ty_bool;
    } else if (op == OPR_IN || op == OPR_NOTIN) {
      contains_call(p, e, start, &rhs, rhs_at);
      if (op == OPR_NOTIN) {
        emit_not(p, e);
      }
      e->shape = SH_VALUE;
    } else if (logical) {
      // Only 'and' and 'or' of two constants are constant, even when one
      // operand is enough to decide the value.
      if (e->kind == EK_CONST && rhs.kind == EK_CONST && e->type.u == TY_BOOL &&
          rhs.type.u == TY_BOOL) {
        e->cv.b = op == OPR_AND ? e->cv.b && rhs.cv.b : e->cv.b || rhs.cv.b;
      } else {
        emit_logical_result(e, &join);
      }
      e->type = ty_bool;
    } else {
      ASSERT(op >= OPR_BOR && op <= OPR_MOD);
      TypeId t = type_for_arith(p, op, e->type, rhs.type, at);
      bool both_const = e->kind == EK_CONST && rhs.kind == EK_CONST;
      if (!both_const) {
        // A constant shifted by a non-constant count isn't a constant, so it
        // gets the type that a declaration would give the constant.
        t = type_concrete(t);
      }
      if (e->kind == EK_CONST || rhs.kind == EK_CONST) {
        check_const_operands(p, op, t, e, start, &rhs, rhs_at, at);
      }
      if (both_const && t.u != TY_STR) {
        fold_arith(p, op, t, e, &rhs, at);
      } else {
        emit_arith(p, op, t, e, start, &rhs);
      }
      e->type = t;
    }
    op = nextop;
  }
}

// A list, array, or dict literal gets its type from what it's assigned to,
// which is known before it's parsed. Only a literal at the start of the
// expression gets `t`, since that's decided by the first token.
static void expr_expect(Parser* p, TypeId t, ExpDesc* e) {
  if (T(p) == TK_LSQUARE || T(p) == TK_LBRACE) {
    p->literal_expected = t;
  }
  subexpr(p, -1, e);
}

// Returns the condition's value when emitting, and otherwise 0.
static Ref cond_value(Parser* p, ExpDesc* e, SrcLoc at) {
  expect_bool(p, e, at, "Condition");
  return emit_to_ref(p, e, ty_bool);
}

static Ref cond(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  ExpDesc e;
  subexpr(p, -1, &e);
  return cond_value(p, &e, at);
}

// Globals
//
// Locals are looked up first, so they shadow globals.

// Reports an error at `at` if name is already a global.
static void check_not_global(Parser* p, NameId name, SrcLoc at) {
  if (global_kind(p, name) != GK_NONE) {
    const Name* n = name_of(p, name);
    error_at(p, at,
             n->is_const ? "Cannot assign a new value to a constant."
                         : "Cannot re-initialize an existing global.");
  }
}

// Declares a function or type, which can only be defined once.
//
// TODO: This is measurable on dumbbench, which has 1.25M top-level functions.
// Part of it is code layout in funcsig() (moving the error report out of line
// recovers most of that), and part is page faults from growing
// Module.globals.
static void declare_definition(Parser* p, NameId name, SrcLoc at, GlobalInfo info) {
  if (global_kind(p, name) != GK_NONE) {
    error_at(p, at, "Duplicate top-level definition of '%s'.", name_str(p, name));
  }
  declare_global(p, name, info);
}

// Loop variables, which are bound after the expression that's iterated.
typedef struct Targets {
  u32 num_targets;
  NameId name[MAX_TARGETS];
  SrcLoc at[MAX_TARGETS];
} Targets;

// for_targets -> name {',' name}
// The first name has already been parsed.
static void for_targets(Parser* p, Targets* t, NameId first, SrcLoc first_at) {
  t->num_targets = 0;
  NameId name = first;
  SrcLoc at = first_at;
  for (;;) {
    if (t->num_targets == MAX_TARGETS) {
      error_at(p, at, "Too many loop variables.");
    }
    if (name_of(p, name)->is_const) {
      error_at(p, at, "A constant can't be a loop variable.");
    }
    t->name[t->num_targets] = name;
    t->at[t->num_targets] = at;
    ++t->num_targets;
    if (!optional(p, TK_COMMA)) {
      break;
    }
    name = expect_name(p, "loop variable name", &at);
  }
}

// Lexes past the first element of a list literal, without parsing it. Stops at
// a 'for' or ',' in the list itself, or at its ']'. Returns whether it stopped
// at a 'for'.
static bool skim_to_for(Parser* p, u32 depth) {
  for (;;) {
    TokenKind k = T(p);
    if (p->ls.pos.bracket_depth < depth || k == TK_EOS) {
      return false;
    }
    if (p->ls.pos.bracket_depth == depth && (k == TK_FOR || k == TK_COMMA)) {
      return k == TK_FOR;
    }
    next(p);
  }
}

// Returns the prelude method of t named name, which always exists.
static Method prelude_method(Parser* p, TypeId t, NameId name, SrcLoc at) {
  Method method;
  bool found = method_materialize(p, t, name, at, &method);
  ASSERT(found);
  (void)found;
  return method;
}

// Makes e, the receiver, the result of calling method on it, for a protocol
// method that the compiler calls and that has no parameters other than a value
// self, so the receiver can be anything.
static void protocol_call(Parser* p, ExpDesc* e, const Method* method) {
  const TypeInfo* info = type_info(p, method->type);
  CallEmit call;
  emit_call_begin(p, &call, info->Func.ret);
  emit_self_arg(p, &call, e, method);
  e->shape = SH_CALL;
  e->type = info->Func.ret;
  emit_call_end(p, &call, e, 1);
}

// Begins the loop over iterable, after the loop variables are declared.
static void for_iterate(Parser* p,
                        Loop* loop,
                        ExpDesc* iterable,
                        const ForIter* it,
                        Local* const* vars,
                        u32 num_vars) {
  if (it->has_make) {
    protocol_call(p, iterable, &it->make);
  }
  emit_iterate(p, loop, iterable, it, vars, num_vars);
}

// comprehension -> 'for' ['*'] for_targets 'in' expr {'if' expr}
//
// The element comes before the 'for' clause that binds its names. The clauses
// are parsed first, and then the lexer is rewound to parse the element with
// the loop variables bound. Expressions can't declare new names, so there's
// no parser state to be saved.
static void comprehension(Parser* p, ExpDesc* e, TypeId elem_type, const LexPos* elem, SrcLoc at) {
#if BUILD_DEBUG
  LexPos at_for;
  lex_mark(&p->ls, &at_for);
#endif
  u32 base = p->num_locals;
  u32 log_num = p->assigned_log.num;
  Ref list = emit_comprehension_begin(p);
  Loop loop = {0};
  next(p);  // 'for'
  bool by_pointer = optional(p, TK_STAR);
  Targets t;
  SrcLoc first_at;
  NameId first = expect_name(p, "loop variable name", &first_at);
  for_targets(p, &t, first, first_at);
  check(p, TK_IN);
  emit_loop_begin(p, &loop);
  ExpDesc iterable;
  ForIter it;
  for_iterable(p, &iterable, &it, t.num_targets, by_pointer);
  // Loop variables are always new, so they shadow any outer name.
  Local* vars[MAX_TARGETS];
  for (u32 i = 0; i < t.num_targets; ++i) {
    vars[i] = declare_local(p, t.name[i], t.at[i], LK_VAR);
    vars[i]->type = it.types[i];
    emit_local_slot(p, vars[i]);
  }
  for_iterate(p, &loop, &iterable, &it, vars, t.num_targets);
  while (optional(p, TK_IF)) {
    emit_comprehension_filter(p, &loop, cond(p));
  }
  // Nested 'for' clauses are written as nested loops instead, because the
  // order of the clauses is hard to read.
  if (T(p) == TK_FOR) {
    error_at(p, p->ls.pos.t.loc, "A comprehension can only have one 'for'.");
  }
  LexPos end;
  lex_mark(&p->ls, &end);
  lex_rewind(&p->ls, elem);
  SrcLoc elem_at = p->ls.pos.t.loc;
  ExpDesc v;
  list_element(p, elem_type, &v, elem_at);
  if (elem_type.u == TY_INVALID) {
    elem_type = check_store_inferred(p, &v, elem_at);
  }
  e->type = type_instance(p, p->list_generic, &elem_type, at);
  Method append = prelude_method(p, e->type, p->ls.ctx->name_append, elem_at);
  emit_list_append(p, list, &append, &v, elem_at);
  emit_loop_end(p, &loop, FLOW_FALLS_THROUGH, /*ends=*/false);
  if (T(p) != TK_FOR) {
    check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  }
  // Both lexed the same text from elem, so a difference means some lexer state
  // isn't restored by lex_rewind().
  ASSERT(lex_same_pos_for_testing(&p->ls, &at_for, &p->ls.pos));
  lex_rewind(&p->ls, &end);
  // The comprehension's locals are being popped, so their entries are dropped.
  p->assigned_log.num = log_num;
  pop_locals(p, base);
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  emit_comprehension_end(e, list);
}

// An element of a list or array literal, or a key or value of a dict literal,
// checked against `elem` if it's known.
static void list_element(Parser* p, TypeId elem, ExpDesc* v, SrcLoc at) {
  expr_expect(p, elem, v);
  if (elem.u != TY_INVALID) {
    check_assign(p, elem, v, at);
  }
  if (p->const_context && !exp_is_const(v)) {
    error_at(p, at, "Expected a constant expression.");
  }
}

// '[' ']' | '[' expr comprehension ']' | '[' expr {',' expr} [','] ']'
//
// The literal is an array if Parser.literal_expected is an array type, and
// otherwise it's a List. A List's element type is the expected List's, or
// else the first element's. Parser.literal_expected is cleared so that it
// doesn't apply to later literals.
static void list_literal(Parser* p, ExpDesc* e) {
  TypeId expected = p->literal_expected;
  p->literal_expected = ty_invalid;
  SrcLoc at = p->ls.pos.t.loc;
  u32 depth = p->ls.pos.bracket_depth;
  e->shape = SH_VALUE;
  e->type = ty_invalid;
  next(p);
  bool is_array = type_is_array(p, expected);
  TypeId elem_type = is_array ? type_info(p, expected)->Arr.elem : type_list_elem(p, expected);
  bool elem_type_from_first = !is_array && elem_type.u == TY_INVALID;
  if (p->const_context && !is_array) {
    error_at(p, at, "A list can't be a constant yet.");
  }
  u32 count = 0;
  if (T(p) != TK_RSQUARE) {
    LexPos elem;
    lex_mark(&p->ls, &elem);
    if (skim_to_for(p, depth)) {
      if (is_array) {
        error_at(p, at, "A comprehension can't fill an array.");
      }
      comprehension(p, e, elem_type, &elem, at);
      return;
    }
    lex_rewind(&p->ls, &elem);
  }
  // In a constant context, the literal is built as an image in p->image.
  LiteralEmit lit = {0};
  if (is_array) {
    emit_array_literal_begin(p, &lit, expected);
  }
  if (T(p) != TK_RSQUARE) {
    SrcLoc elem_at = p->ls.pos.t.loc;
    ExpDesc v;
    list_element(p, elem_type, &v, elem_at);
    if (elem_type_from_first) {
      elem_type = check_store_inferred(p, &v, elem_at);
    }
    if (!is_array) {
      emit_list_literal_begin(p, &lit, elem_type);
    }
    emit_element_store(p, &lit, elem_type, &v, 0);
    count = 1;
    while (optional(p, TK_COMMA)) {
      if (T(p) == TK_RSQUARE) {
        break;  // trailing comma
      }
      elem_at = p->ls.pos.t.loc;
      list_element(p, elem_type, &v, elem_at);
      emit_element_store(p, &lit, elem_type, &v, count);
      ++count;
    }
  }
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  if (is_array) {
    u32 want = type_info(p, expected)->Arr.count;
    if (count != want) {
      error_at(p, at, "Expected %u element%s, not %u.", want, want == 1 ? "" : "s", count);
    }
    e->type = expected;
  } else if (count == 0 && elem_type.u == TY_INVALID) {
    error_at(p, at, "Can't infer a type from an empty list.");
  } else {
    e->type = type_instance(p, p->list_generic, &elem_type, at);
  }
  if (is_array && p->const_context) {
    e->kind = EK_CONST_DATA;
  }
  if (is_array) {
    emit_literal_end(p, &lit, e, expected);
  } else {
    emit_list_literal_end(p, &lit, e, e->type, count);
  }
}

// expr ':' expr, checked against the key and value types in args if they're
// known.
static void dict_pair(Parser* p, const TypeId* args, DictPair* pair) {
  pair->key_at = p->ls.pos.t.loc;
  list_element(p, args[0], &pair->key, pair->key_at);
  check(p, TK_COLON);
  pair->value_at = p->ls.pos.t.loc;
  list_element(p, args[1], &pair->value, pair->value_at);
}

// '{' '}' | '{' expr ':' expr {',' expr ':' expr} [','] '}'
//
// The literal's type is Parser.literal_expected if it's a Dict, and otherwise
// the first pair's key and value types.
static void dict_literal(Parser* p, ExpDesc* e) {
  TypeId expected = p->literal_expected;
  p->literal_expected = ty_invalid;
  SrcLoc at = p->ls.pos.t.loc;
  next(p);
  if (p->const_context) {
    error_at(p, at, "A dict can't be a constant yet.");
  }
  e->shape = SH_VALUE;
  e->type = expected;
  TypeId args[2] = {ty_invalid, ty_invalid};  // K and V
  bool types_from_first = !type_is_instance_of(p, expected, p->dict_generic);
  if (!types_from_first) {
    u32 first_arg = type_info(p, expected)->Inst.first_arg;
    args[0] = p->instance_args.items[first_arg];
    args[1] = p->instance_args.items[first_arg + 1];
  }
  bool has_first = T(p) != TK_RBRACE;
  DictPair pair;
  if (has_first) {
    dict_pair(p, args, &pair);
    if (types_from_first) {
      args[0] = check_store_inferred(p, &pair.key, pair.key_at);
      args[1] = check_store_inferred(p, &pair.value, pair.value_at);
      e->type = type_instance(p, p->dict_generic, args, at);
    }
  } else if (types_from_first) {
    error_at(p, at, "Can't infer a type from an empty dict.");
  }
  Ref dict = emit_dict_literal_begin(p, e->type);
  if (has_first) {
    Method index = prelude_method(p, e->type, p->ls.ctx->name_Dindex, at);
    emit_dict_store(p, dict, &index, &pair);
    while (optional(p, TK_COMMA)) {
      if (T(p) == TK_RBRACE) {
        break;  // trailing comma
      }
      dict_pair(p, args, &pair);
      emit_dict_store(p, dict, &index, &pair);
    }
  }
  check_match(p, TK_RBRACE, TK_LBRACE, at);
  emit_dict_literal_end(e, dict);
}

// The operand of new is either a type or an expression. Builtin types and
// '[' always start a type, so new([2]int) is a type, and an expression needs
// extra parentheses, as in new(([1, 2])). A name or TypeName is parsed as a
// postfix chain, which is a type if it's TypeName or module.TypeName, and is
// otherwise continued as an expression. Leading '*'s are decided after their
// operand, so new(*int) is a type and new(*p) is an expression. Returns true
// for a type, which is then e->type, and otherwise e is the expression.
static bool typespec_or_expr(Parser* p, ExpDesc* e) {
  TokenKind k = T(p);
  if (is_builtin_type(k) || k == TK_LSQUARE) {
    e->type = typespec(p);
    return true;
  }
  SrcLoc start = p->ls.pos.t.loc;
  if (k == TK_STAR) {
    TypeId t;
    if (star_operand(p, e, &t)) {
      e->type = t;
      return true;
    }
    binop_rest(p, -1, e, start);
  } else if (k == TK_NAME || k == TK_TYPENAME || k == TK_TYPEPARAM) {
    primary(p, e, NU_EXPR);
    if (e->shape == SH_TYPE) {
      return true;
    }
    binop_rest(p, -1, e, start);
  } else {
    subexpr(p, -1, e);
  }
  return false;
}

static bool type_is_indexable(Parser* p, TypeId t) {
  return type_is_array(p, t) || type_is_list_or_slice(p, t) || t.u == TY_STR;
}

// Returns whether t is indexed by its $[], rather than by the compiler.
static bool index_method_materialize(Parser* p, TypeId t, SrcLoc at, Method* method) {
  return type_is_struct(p, t) && !type_is_indexable(p, t) &&
         method_materialize(p, t, p->ls.ctx->name_Dindex, at, method);
}

static NOINLINE NORETURN void field_error(Parser* p, TypeId st, NameId name, SrcLoc at) {
  error_at(p, at, "'%s' isn't a field of %s.", name_str(p, name), type_str(p, st));
}

// The type of a global, or of a module's member. A use of a global is emitted
// as it's parsed, so this is the same lookup as primary()'s, without the use.
static TypeId place_global_type(Parser* p, GlobalInfo info, NameId name, SrcLoc at) {
  u32 idx = info >> GLOBAL_KIND_BITS;
  switch ((GlobalKind)(info & GLOBAL_KIND_MASK)) {
    case GK_VAR:
      return p->global_vars.items[idx].type;
    case GK_CONST:
      return p->global_consts.items[idx].type;
    case GK_FUNC:
      check_not_in_own_signature(p, p->global_funcs.items[idx].type, name, at);
      return p->global_funcs.items[idx].type;
    default:
      // A builtin that's called, since check_name_defined() rejects the others.
      ASSERT((info & GLOBAL_KIND_MASK) == GK_BUILTIN);
      error_at(p, at, "'%s' can't be used in sizeof.", name_str(p, name));
  }
}

// The type of a name, or of module.name, when it's sizeof's operand.
// module.TypeName is a type, and sets *is_type.
static TypeId place_name_type(Parser* p, bool* is_type) {
  NameId name = p->ls.pos.t.v.name;
  SrcLoc at = p->ls.pos.t.loc;
  const Local* l = (const Local*)name_of(p, name)->binding;
  next(p);
  if (l) {
    check_local_use(p, l, name, at, NU_EXPR);
    return l->type;
  }
  GlobalInfo info = global_info(p, name);
  GlobalKind kind = (GlobalKind)(info & GLOBAL_KIND_MASK);
  const Module* m = kind == GK_MODULE ? imported_module(p, name) : NULL;
  if (!m) {
    check_name_defined(p, name, kind != GK_NONE, kind, at, NU_EXPR);
    return place_global_type(p, info, name, at);
  }
  GlobalInfo member_info = module_member(p, m, name);
  if (T(p) == TK_TYPENAME) {
    *is_type = true;
    return qualified_type_rest(p, name, at);
  }
  NameId member = p->ls.pos.t.v.name;
  SrcLoc member_at = p->ls.pos.t.loc;
  next(p);
  return place_global_type(p, member_info, member, member_at);
}

// The type of t's elements when the compiler indexes it.
static TypeId index_elem_type(Parser* p, TypeId t, SrcLoc at) {
  if (type_is_array(p, t)) {
    return type_info(p, t)->Arr.elem;
  }
  if (type_is_list_or_slice(p, t)) {
    return type_first_arg(p, t);
  }
  if (t.u != TY_STR) {
    error_at(p, at, "Can't index %s.", type_str(p, t));
  }
  // A str's elements are its bytes, as for its slices.
  return ty_u8;
}

// The type of t's elements, for a place's '[' step. Pointers are
// dereferenced first, as indexing does.
static TypeId place_elem_type(Parser* p, TypeId t, SrcLoc at) {
  TypeId base = type_strip_pointers(p, t);
  Method method;
  if (index_method_materialize(p, base, at, &method)) {
    TypeId ret = type_info(p, method.type)->Func.ret;
    return type_info(p, ret)->Ptr.pointee;
  }
  return index_elem_type(p, base, at);
}

static TypeId place_steps_type(Parser* p, TypeId t);

// The index of a place's '[' or '@[' step, which is an integer literal or a
// place. It's never evaluated, so its type isn't checked.
static void place_index(Parser* p, TokenKind open, SrcLoc at) {
  next(p);
  if (T(p) == TK_INTLIT) {
    next(p);
  } else if (T(p) == TK_NAME) {
    bool is_type = false;
    place_steps_type(p, place_name_type(p, &is_type));
  } else {
    error_expected(p, "integer or name");
  }
  check_match(p, TK_RSQUARE, open, at);
}

// The type of t after a place's steps, its fields and elements.
static TypeId place_steps_type(Parser* p, TypeId t) {
  for (;;) {
    SrcLoc at = p->ls.pos.t.loc;
    switch (T(p)) {
      case TK_DOT: {
        next(p);
        TypeId base = type_strip_pointers(p, t);
        NameId name = p->ls.pos.t.v.name;
        SrcLoc name_at = p->ls.pos.t.loc;
        check_name(p, "field name");
        const Field* f = type_is_struct(p, base) ? struct_field(p, base, name) : NULL;
        if (!f) {
          field_error(p, base, name, name_at);
        }
        t = f->type;
        break;
      }
      case TK_LSQUARE:
        place_index(p, TK_LSQUARE, at);
        t = place_elem_type(p, t, at);
        break;
      case TK_AT_LSQUARE:
        if (!type_is_pointer(p, t)) {
          error_at(p, at, "'@[' expects a pointer, not %s.", type_str(p, t));
        }
        place_index(p, TK_AT_LSQUARE, at);
        t = type_info(p, t)->Ptr.pointee;
        break;
      default:
        return t;
    }
  }
}

// sizeof_operand -> {'*'} (typespec | place)
// place -> (NAME | NAME '.' NAME) {'.' NAME | '[' index ']' | '@[' index ']'}
// index -> INTLIT | place
//
// Only the operand's type is used, so it's not evaluated, as in C. It's a
// type or a place, rather than any expression, so that its type is found
// without emitting anything. Leading '*'s are decided after their operand,
// so sizeof(*int) is a pointer's size and sizeof(*p) is the pointee's. A
// constant has the type that a declaration would give it.
static TypeId sizeof_operand(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  u32 stars = 0;
  while (optional(p, TK_STAR)) {
    ++stars;
  }
  SrcLoc operand_at = p->ls.pos.t.loc;
  bool is_type = T(p) != TK_NAME;
  if (is_type && !is_type_start(T(p))) {
    error_expected(p, "type or name");
  }
  TypeId t = is_type ? typespec(p) : place_name_type(p, &is_type);
  if (!is_type) {
    t = place_steps_type(p, t);
  }
  for (u32 i = 0; i < stars; ++i) {
    if (is_type) {
      t = type_pointer_to(p, t);
    } else if (type_is_pointer(p, t)) {
      t = type_info(p, t)->Ptr.pointee;
    } else {
      error_at(p, operand_at, "'*' expects a pointer, not %s.", type_str(p, t));
    }
  }
  check_complete(p, t, at);
  return type_concrete(t);
}

// Finds the methods for a loop over iterable. The type of loop variable i is
// the pointee of $next's out parameter i.
static void for_iter_find(Parser* p,
                          TypeId iterable,
                          u32 num_targets,
                          bool by_pointer,
                          ForIter* it,
                          SrcLoc at) {
  it->has_make = false;
  it->has_next = false;
  // A type can't have both methods, so the order they're looked up in doesn't
  // matter. Containers are more common than iterators, so $iter is first.
  Ctx* ctx = p->ls.ctx;
  TypeId iter = iterable;
  NameId make = by_pointer ? ctx->name_Diter_ptr : ctx->name_Diter;
  it->has_make = method_materialize(p, iterable, make, at, &it->make);
  if (by_pointer && !it->has_make) {
    error_at(p, at, "%s can't be iterated by pointer.", type_str(p, iterable));
  }
  if (it->has_make) {
    iter = type_info(p, it->make.type)->Func.ret;
    it->has_next = method_materialize(p, iter, ctx->name_Dnext, at, &it->next);
    if (!it->has_next) {
      error_at(p, at, "%s.%s returns %s, which isn't an iterator.", type_str(p, iterable),
               name_str(p, make), type_str(p, iter));
    }
  } else {
    it->has_next = method_materialize(p, iterable, ctx->name_Dnext, at, &it->next);
    if (!it->has_next) {
      error_at(p, at, "%s isn't iterable.", type_str(p, iterable));
    }
  }
  const TypeInfo* next_info = type_info(p, it->next.type);
  if (next_info->Func.num_params - 1 != num_targets) {
    error_at(p, at, "The loop has %u variable%s, but %s.$next has %u out parameter%s.", num_targets,
             num_targets == 1 ? "" : "s", type_str(p, iter), next_info->Func.num_params - 1,
             next_info->Func.num_params == 2 ? "" : "s");
  }
  for (u32 i = 0; i < num_targets; ++i) {
    it->types[i] =
        type_info(p, p->param_types.items[next_info->Func.first_param + 1 + i])->Ptr.pointee;
    if (by_pointer && !type_is_pointer(p, it->types[i])) {
      error_at(p, at, "%s.$iterptr returns %s, which doesn't give pointers.", type_str(p, iterable),
               type_str(p, iter));
    }
  }
}

// Returns the offset of a field of the prelude's str, which has to be 8 bytes.
static u32 str_field_offset(Parser* p, NameId name) {
  const Field* f = struct_field(p, ty_str, name);
  ASSERT(f && type_size(p, f->type) == 8);
  return f->offset;
}

static NOINLINE NORETURN void method_error(Parser* p, TypeId receiver, NameId name, SrcLoc at) {
  error_at(p, at, "'%s' isn't a method of %s.", name_str(p, name), type_str(p, receiver));
}

// Arguments are checked against callee if it's a function type, and the return
// value is how many there are. The first `skip` parameters are passed
// implicitly, as a method's self is, so they don't have arguments.
static u32 call_args(Parser* p, TypeId callee, u32 skip, CallEmit* call) {
  SrcLoc at = p->ls.pos.t.loc;
  bool is_function = type_is_function(p, callee);
  u32 num_params = is_function ? type_info(p, callee)->Func.num_params - skip : 0;
  u32 first_param = is_function ? type_info(p, callee)->Func.first_param + skip : 0;
  u32 num_args = 0;
  SrcLoc extra_at = {0};  // the first argument past num_params
  next(p);                // '('
  if (T(p) != TK_RPAREN) {
    for (;;) {
      if (num_args++ == num_params) {
        extra_at = p->ls.pos.t.loc;
      }
      if (T(p) == TK_RPAREN) {
        error_at(p, p->ls.pos.t.loc, "Trailing commas aren't allowed in calls.");
      }
      bool has_param = num_args <= num_params;
      TypeId t = has_param ? p->param_types.items[first_param + num_args - 1] : ty_invalid;
      SrcLoc arg_at = p->ls.pos.t.loc;
      ExpDesc e;
      expr_expect(p, t, &e);
      check_not_void(p, &e, arg_at);
      if (has_param) {
        check_arg(p, t, &e, num_args, arg_at);
        emit_arg(p, call, skip + num_args - 1, &e, t, arg_at);
      }
      if (!optional(p, TK_COMMA)) {
        break;
      }
    }
  }
  SrcLoc close_at = p->ls.pos.t.loc;
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  if (is_function && num_args != num_params) {
    error_at(p, num_args > num_params ? extra_at : close_at, "Expected %u argument%s, not %u.",
             num_params, num_params == 1 ? "" : "s", num_args);
  }
  return num_args;
}

// struct_args -> '(' [struct_arg {',' struct_arg}] ')'
// struct_arg  -> ['.' name '='] expr
//
// e is the struct type, and becomes the literal. The arguments are checked
// against the struct's fields.
// They're given in order, a designator moves to its field, and later
// arguments continue from there. Fields that aren't given get their defaults.
static void struct_args(Parser* p, ExpDesc* e, bool in_new) {
  SrcLoc at = p->ls.pos.t.loc;
  TypeId st = e->type;
  // Only struct names are followed by '(' in expressions.
  ASSERT(type_is_struct(p, st));
  check_complete(p, st, at);
  // In a constant context, the literal is built as an image in p->image.
  LiteralEmit lit = {0};
  emit_struct_literal_begin(p, &lit, st, in_new);
  u32 num_fields = type_info(p, st)->St.num_fields;
  u32 first_field = type_info(p, st)->St.first_field;
  u32 field = 0;  // the field that the next positional argument gives
  // Which fields have been given. Nested literals are recursive calls, so
  // each has its own.
  bool* given = (bool*)ALLOCA(num_fields * sizeof(bool));
  memset(given, 0, num_fields * sizeof(bool));
  u32 num_args = 0;
  next(p);  // '('
  if (T(p) != TK_RPAREN) {
    for (;;) {
      ++num_args;
      if (T(p) == TK_RPAREN) {
        error_at(p, p->ls.pos.t.loc, "Trailing commas aren't allowed in calls.");
      }
      SrcLoc field_at = p->ls.pos.t.loc;
      if (optional(p, TK_DOT)) {
        NameId name = p->ls.pos.t.v.name;
        SrcLoc name_at = p->ls.pos.t.loc;
        check_name(p, "field name");
        const Field* f = struct_field(p, st, name);
        if (!f) {
          field_error(p, st, name, name_at);
        }
        field = (u32)(f - &p->fields.items[first_field]);
        check(p, TK_EQ);
      }
      // f points into p->fields, and parsing the argument can add to fields,
      // by naming an instance for the first time, as in
      // Outer(.p=Pair{int, str}(1, "x")). So f is found again after it.
      if (field == num_fields) {
        error_at(p, field_at, "Too many arguments for %s, which has %u field%s.", type_str(p, st),
                 num_fields, num_fields == 1 ? "" : "s");
      }
      const Field* f = &p->fields.items[first_field + field];
      if (given[field]) {
        error_at(p, field_at, "Field '%s' is given twice.", name_str(p, f->name));
      }
      given[field] = true;
      ++field;
      SrcLoc arg_at = p->ls.pos.t.loc;
      ExpDesc arg;
      expr_expect(p, f->type, &arg);
      f = &p->fields.items[first_field + field - 1];
      check_not_void(p, &arg, arg_at);
      if (p->const_context && !exp_is_const(&arg)) {
        error_at(p, arg_at, "Expected a constant expression.");
      }
      if (!assignable(p, arg.type, f->type)) {
        error_at(p, arg_at, "Argument %u is %s, but field '%s' is %s.", num_args,
                 type_str(p, arg.type), name_str(p, f->name), type_str(p, f->type));
      }
      check_store(p, f->type, &arg, arg_at);
      emit_field_store(p, &lit, f, &arg);
      if (!optional(p, TK_COMMA)) {
        break;
      }
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_STRUCT_LITERAL;
  if (p->const_context) {
    e->kind = EK_CONST_DATA;
  }
  emit_literal_end(p, &lit, e, st);
}

// Makes e its field f. e's type is still the struct, or a pointer to it.
static void check_index_type(Parser* p, ExpDesc* idx, SrcLoc at) {
  if (!type_is_integer(idx->type)) {
    error_at(p, at, "Index must be an integer, not %s.", type_str(p, idx->type));
  }
  check_const_conversion(p, ty_i64, idx, at);
}

// Checks a constant slice bound, which can be from 0 to the length. Only a
// fixed array's length is known when compiling.
static void check_slice_bound(Parser* p, TypeId t, const ExpDesc* bound, SrcLoc at) {
  if (bound->kind != EK_CONST) {
    return;
  }
  bool past_end = type_is_array(p, t) && ci_cmp_i64(bound->cv.i, type_info(p, t)->Arr.count) > 0;
  if (ci_is_neg(bound->cv.i) || past_end) {
    error_at(p, at, "Slice bound %s is out of range for %s.", int_str(p, bound->cv.i),
             type_str(p, t));
  }
}

// Checks that the elements of e, the source of a '![' slice, can be written.
// e has already been checked to be something that can be sliced, so anything
// other than a Slice, str, or MutSlice is a List or array. The elements of a
// MutSlice can be written even if the MutSlice itself can't be assigned, such
// as a parameter.
static void check_mutslice_source(Parser* p, const ExpDesc* e, SrcLoc at) {
  TypeId t = e->type;
  if (type_is_instance_of(p, t, p->slice_generic) || t.u == TY_STR) {
    error_at(p, at, "Can't make a MutSlice from %s.", type_str(p, t));
  }
  if (type_is_instance_of(p, t, p->mutslice_generic)) {
    return;
  }
  if (exp_part_shape(e) != SH_LVALUE) {
    error_at(p, at, "'![' needs a List or array that can be assigned.");
  }
}

// '[' expr ']' (index), '[' [expr] ':' [expr] ']' (slice), or '![' [expr] ':'
// [expr] ']' (MutSlice). e is the expression being indexed, and is replaced by
// the result. A constant index into an array is checked against its size.
static void index_or_slice(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  TokenKind open = T(p);
  // Indexing auto-dereferences any number of pointers, as '.' does. Indexing
  // the pointer itself is '@['. A pointer to something that can't be indexed
  // is left as it is for the errors below.
  Method method;
  if (type_is_pointer(p, e->type)) {
    TypeId t = type_strip_pointers(p, e->type);
    if (type_is_indexable(p, t) || index_method_materialize(p, t, at, &method)) {
      while (type_is_pointer(p, e->type)) {
        deref(p, e, at);
      }
    }
  }
  // '![' only makes slices of the types that the compiler slices, so it never
  // calls $[].
  if (open == TK_LSQUARE && index_method_materialize(p, e->type, at, &method)) {
    index_call(p, e, &method, at);
    return;
  }
  bool is_array = type_is_array(p, e->type);
  // The address of what's indexed is found before the index is evaluated,
  // like the left operand of a binary operator.
  u32 offset;
  Ref base = emit_index_base(p, e, &offset);
  next(p);  // '[' or '!['
  // The index, or the slice's start, which can be left out.
  ExpDesc first = {0};
  SrcLoc first_at = p->ls.pos.t.loc;
  bool has_first = T(p) != TK_COLON;
  if (has_first) {
    subexpr(p, -1, &first);
  }
  bool is_slice = optional(p, TK_COLON);
  if (is_slice) {
    if (has_first) {
      check_index_type(p, &first, first_at);
      check_slice_bound(p, e->type, &first, first_at);
      emit_infix(p, &first);
    }
    // The end, which can also be left out.
    ExpDesc end = {0};
    SrcLoc end_at = p->ls.pos.t.loc;
    bool has_end = T(p) != TK_RSQUARE;
    if (has_end) {
      subexpr(p, -1, &end);
      check_index_type(p, &end, end_at);
      check_slice_bound(p, e->type, &end, end_at);
    }
    if (has_first && has_end && first.kind == EK_CONST && end.kind == EK_CONST &&
        ci_lt(end.cv.i, first.cv.i)) {
      error_at(p, first_at, "Slice start %s is greater than its end %s.", int_str(p, first.cv.i),
               int_str(p, end.cv.i));
    }
    check_match(p, TK_RSQUARE, open, at);
    TypeId sliced = e->type;
    TypeId result = slice_type(p, sliced, at);
    // A MutSlice has the same layout as a Slice, so only the type differs.
    if (open == TK_BANG_LSQUARE) {
      check_mutslice_source(p, e, at);
      TypeId elem = type_first_arg(p, result);
      result = type_instance(p, p->mutslice_generic, &elem, at);
    }
    e->shape = SH_VALUE;
    e->type = result;
    emit_slice(p, e, sliced, base, offset, has_first ? &first : NULL, has_end ? &end : NULL);
    return;
  }
  if (open == TK_BANG_LSQUARE) {
    error_at(p, at, "'![' is only for slices.");
  }
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  TypeId result = index_elem_type(p, e->type, at);
  check_index_type(p, &first, first_at);
  // The elements of a List or MutSlice are written through its _data, so
  // they can be assigned even if the List or MutSlice itself can't be, as
  // through a pointer.
  Shape shape = SH_READ_ONLY_ELEMENT;
  if (is_array) {
    u32 count = type_info(p, e->type)->Arr.count;
    if (first.kind == EK_CONST && (ci_is_neg(first.cv.i) || ci_cmp_i64(first.cv.i, count) >= 0)) {
      error_at(p, first_at, "Index %s is out of range for %s.", int_str(p, first.cv.i),
               type_str(p, e->type));
    }
    shape = exp_part_shape(e);
  } else if (type_is_list_or_slice(p, e->type) &&
             !type_is_instance_of(p, e->type, p->slice_generic)) {
    shape = SH_LVALUE;
  }
  emit_index_check(p, e->type, base, offset, &first);
  if (!is_array) {
    base = emit_load_data(p, e->type, base, offset);
    offset = 0;
  }
  e->shape = shape;
  e->type = result;
  emit_index(p, e, base, offset, &first);
}

// '@[' expr ']'
//
// The element at index i of the pointer e, with no bounds check, as e + i
// in C.
static void unchecked_index(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  if (!type_is_pointer(p, e->type)) {
    error_at(p, at, "'@[' expects a pointer, not %s.", type_str(p, e->type));
  }
  // Pointer constants can only be null.
  if (e->kind == EK_CONST) {
    error_at(p, at, "Can't index a null constant.");
  }
  u32 offset;
  Ref base = emit_index_base(p, e, &offset);
  next(p);  // '@['
  SrcLoc idx_at = p->ls.pos.t.loc;
  ExpDesc idx;
  subexpr(p, -1, &idx);
  check_match(p, TK_RSQUARE, TK_AT_LSQUARE, at);
  check_index_type(p, &idx, idx_at);
  e->shape = SH_LVALUE;
  e->type = type_info(p, e->type)->Ptr.pointee;
  emit_index(p, e, base, offset, &idx);
}

// A receiver that's modified in place, through *self or by $next, has to be
// somewhere that can be modified. Call results and struct literals are already
// in temporaries of their own. verb is what's being done to it, for the error.
static void check_modified_in_place(Parser* p, const ExpDesc* e, const char* verb, SrcLoc at) {
  if (exp_is_const(e)) {
    error_at(p, at, "Can't %s a constant.", verb);
  }
  if (exp_part_shape(e) != SH_LVALUE && e->shape != SH_CALL && e->shape != SH_STRUCT_LITERAL) {
    error_at(p, at, "Can't %s a non-lvalue.", verb);
  }
}

static bool method_has_star_self(Parser* p, const Method* method) {
  TypeId self_type = p->param_types.items[type_info(p, method->type)->Func.first_param];
  return type_is_pointer(p, self_type);
}

// '[' expr ']' on a type with $[], which makes e the value that $[]'s result
// points to.
static void index_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc at) {
  check_modified_in_place(p, e, "index", at);
  TypeId ret = type_info(p, method->type)->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  emit_self_arg(p, &call, e, method);
  next(p);  // '['
  SrcLoc key_at = p->ls.pos.t.loc;
  ExpDesc key;
  subexpr(p, -1, &key);
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  // The key can make new types, which can move the TypeInfos, so the method's
  // is looked up again.
  TypeId param = p->param_types.items[type_info(p, method->type)->Func.first_param + 1];
  check_arg(p, param, &key, 1, key_at);
  emit_arg(p, &call, 1, &key, param, key_at);
  e->type = ret;
  emit_call_end(p, &call, e, 2);
  deref(p, e, at);
}

// Makes e, the receiver, the result of calling method on it.
static void method_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc name_at) {
  if (!method->has_self) {
    error_at(p, name_at, "Static method '%s' can't be called on a value.",
             name_str(p, method->name));
  }
  if (method_has_star_self(p, method) && !type_is_pointer(p, e->type)) {
    check_modified_in_place(p, e, "call a method on", name_at);
  }
  TypeId ret = type_info(p, method->type)->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  emit_self_arg(p, &call, e, method);
  u32 num_args = call_args(p, method->type, /*skip=*/1, &call);
  e->shape = SH_CALL;
  e->type = ret;
  emit_call_end(p, &call, e, num_args + 1);
}

// Returns the type of the innermost elements of nested arrays, Lists, Slices,
// and MutSlices, or t if it isn't one of them.
static TypeId type_innermost_elem(Parser* p, TypeId t) {
  for (;;) {
    if (type_is_array(p, t)) {
      t = type_info(p, t)->Arr.elem;
    } else if (type_is_list_or_slice(p, t)) {
      t = type_first_arg(p, t);
    } else {
      return t;
    }
  }
}

// Appends the text of e. A struct's text is the result of its $str, and a
// fixed array's is its Slice's, since arrays can't have methods.
static void interp_value(Parser* p, const Interp* in, ExpDesc* e, bool quote_str, SrcLoc at) {
  if (type_is_array(p, e->type)) {
    slice_whole_array(p, e, at);
  }
  TypeId t = e->type;
  if (t.u != TY_STR && type_is_struct(p, t)) {
    // A container's elements are converted in the prelude, so an element
    // without $str is reported here rather than in the prelude's body.
    NameId name = p->ls.ctx->name_Dstr;
    TypeId shown = type_innermost_elem(p, t);
    Method method;
    if (shown.u != TY_STR && type_is_struct(p, shown) &&
        !method_materialize(p, shown, name, at, &method)) {
      error_at(p, at, "%s has no $str.", type_str(p, shown));
    }
    // The prelude's containers all have $str.
    bool found = method_materialize(p, t, name, at, &method);
    CHECK(found);
    protocol_call(p, e, &method);
  }
  // Only a str or a codepoint is quoted, and not the result of a $str.
  emit_interp_value(p, in, e, quote_str && (t.u == TY_STR || t.u == TY_CODEPOINT), at);
}

// Appends the pieces of an interpolated string, from its STRING_BEGIN to its
// STRING_END.
static void interp_pieces(Parser* p, const Interp* in, SrcLoc at) {
  emit_interp_str_piece(p, in, at);
  next(p);  // STRING_BEGIN
  for (;;) {
    SrcLoc piece_at = p->ls.pos.t.loc;
    ExpDesc piece;
    emit_interp_pause(p, in, piece_at);
    subexpr(p, -1, &piece);
    check_not_void(p, &piece, piece_at);
    emit_interp_resume(p, in, piece_at);
    interp_value(p, in, &piece, /*quote_str=*/false, piece_at);
    if (T(p) != TK_STRING_MID && T(p) != TK_STRING_END) {
      error_expected(p, "'}' to end the string interpolation");
    }
    emit_interp_str_piece(p, in, at);
    bool is_end = T(p) == TK_STRING_END;
    next(p);
    if (is_end) {
      break;
    }
  }
}

// "...$name...${e}..."
static void interpolated_string(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  Interp in;
  emit_interp_begin(p, &in, at);
  interp_pieces(p, &in, at);
  emit_interp_end(p, &in, e, at);
  e->type = ty_str;
  e->shape = SH_VALUE;
}

// str_call -> ('str' | '_debug_str') '(' expr ')'
//
// str(x) is the same as "${x}". _debug_str(x) is the same, except that a str is
// quoted. It's the text of an element of a container, until there's a debug
// view.
static void str_call(Parser* p, ExpDesc* e, bool quote_str) {
  SrcLoc at = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  SrcLoc arg_at = p->ls.pos.t.loc;
  ExpDesc arg;
  subexpr(p, -1, &arg);
  check_not_void(p, &arg, arg_at);
  Interp in;
  emit_interp_begin(p, &in, at);
  interp_value(p, &in, &arg, quote_str, arg_at);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  emit_interp_end(p, &in, e, at);
  e->type = ty_str;
  e->shape = SH_VALUE;
}

// print_stat -> 'print' expr
//
// print's text is built in the same way as an interpolated string's. The
// operand is evaluated first, so it's in the arena that's already current.
static void print_stat(Parser* p) {
  next(p);  // 'print'
  SrcLoc at = p->ls.pos.t.loc;
  ExpDesc e;
  subexpr(p, -1, &e);
  check_not_void(p, &e, at);
  Interp in;
  emit_interp_begin(p, &in, at);
  interp_value(p, &in, &e, /*quote_str=*/false, at);
  emit_print_end(p, &in, at);
}

// static_call -> TypeName '.' name '(' args ')'
//
// e is the type, and becomes the result of calling its static method.
static void static_call(Parser* p, ExpDesc* e) {
  next(p);  // '.'
  SrcLoc name_at;
  NameId name = expect_method_name(p, "method name", &name_at);
  Method method;
  if (!method_materialize(p, e->type, name, name_at, &method)) {
    method_error(p, e->type, name, name_at);
  }
  if (method.has_self) {
    error_at(p, name_at, "'%s' isn't a static method of %s.", name_str(p, name),
             type_str(p, e->type));
  }
  if (T(p) != TK_LPAREN) {
    error_expected(p, "'('");
  }
  TypeId ret = type_info(p, method.type)->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  emit_method_use(p, e, &method);
  u32 num_args = call_args(p, method.type, /*skip=*/0, &call);
  e->shape = SH_CALL;
  e->type = ret;
  emit_call_end(p, &call, e, num_args);
}

// postfix -> { '.' name | '.' TypeName | '[' index_or_slice ']' | '(' args ')'
//            | typeargs }
//
// A '{' can't otherwise follow a name or type, because a dict literal can only
// be at the start of an expression. So after a type it opens type arguments
// (Pair{int, str}). Only structs have type parameters, so after a name it's an
// error.
static void postfix(Parser* p, ExpDesc* e) {
  bool new_operand = p->new_operand;
  p->new_operand = false;
  for (;;) {
    switch (T(p)) {
      case TK_DOT: {
        if (e->shape == SH_TYPE) {
          static_call(p, e);
          break;
        }
        // '.' auto-dereferences any number of pointers. That's never ambiguous,
        // because there are no methods on pointers.
        TypeId base = type_strip_pointers(p, e->type);
        next(p);
        if (T(p) == TK_TYPENAME) {
          // module.TypeName is handled by primary().
          error_at(p, p->ls.pos.t.loc, "Unexpected type name after '.'.");
        } else if (T(p) != TK_NAME && T(p) != TK_PROTOCOL) {
          error_expected(p, "field name");
        }
        NameId name = p->ls.pos.t.v.name;
        SrcLoc name_at = p->ls.pos.t.loc;
        next(p);
        const Field* f = type_is_struct(p, base) ? struct_field(p, base, name) : NULL;
        if (!f) {
          if (T(p) != TK_LPAREN) {
            field_error(p, base, name, name_at);
          }
          Method method;
          if (method_materialize(p, base, name, name_at, &method)) {
            method_call(p, e, &method, name_at);
            break;
          }
          method_error(p, base, name, name_at);
        }
        // Emitting changes e's kind, so the shape is found first.
        Shape shape = type_is_pointer(p, e->type) ? SH_LVALUE : exp_part_shape(e);
        emit_field(p, e, f);
        e->shape = shape;
        e->type = f->type;
        break;
      }
      case TK_LSQUARE:
      case TK_BANG_LSQUARE:
        if (e->shape == SH_TYPE) {
          error_at(p, p->ls.pos.t.loc, "A type can't be indexed.");
        }
        index_or_slice(p, e);
        break;
      case TK_AT_LSQUARE:
        unchecked_index(p, e);
        break;
      case TK_LPAREN: {
        SrcLoc at = p->ls.pos.t.loc;
        if (e->shape == SH_TYPE) {
          struct_args(p, e, new_operand);
          break;
        }
        TypeId callee = e->type;
        if (!type_is_function(p, callee)) {
          error_at(p, at, "Can't call %s.", type_str(p, callee));
        }
        TypeId ret = type_info(p, callee)->Func.ret;
        CallEmit call;
        emit_call_begin(p, &call, ret);
        emit_callee(p, &call, e);
        u32 num_args = call_args(p, callee, /*skip=*/0, &call);
        e->shape = SH_CALL;
        e->type = ret;
        emit_call_end(p, &call, e, num_args);
        break;
      }
      case TK_LBRACE:
        if (e->shape == SH_NAME || e->shape == SH_LVALUE || e->shape == SH_PARAM) {
          error_at(p, p->ls.pos.t.loc, "Type arguments can only follow a type name.");
        }
        if (e->shape != SH_TYPE) {
          return;
        }
        e->type = typeargs(p, e->type);
        if (T(p) == TK_LBRACE) {
          error_at(p, p->ls.pos.t.loc, "Type arguments were given twice.");
        }
        break;
      default:
        return;
    }
  }
}

// Suffixed literals map directly to a FixedType, which is in the same order.
static_assert(TY_F64 - TY_I8 == SUF_F64 - SUF_I8, "NumSuffix and FixedType out of sync");
static_assert(TY_U8 - TY_I8 == SUF_U8 - SUF_I8, "NumSuffix and FixedType out of sync");

static TypeId literal_type(Parser* p) {
  NumSuffix suf = (NumSuffix)(p->ls.pos.t.flags & TF_SUFFIX_MASK);
  if (suf == SUF_NONE) {
    return T(p) == TK_INTLIT ? ty_untyped_int : ty_untyped_float;
  }
  return (TypeId){TY_I8 + (suf - SUF_I8)};
}

// len_call -> 'len' '(' expr ')'
//
// The length is an int. A fixed-size array's length is a constant, but its
// operand is still evaluated. len is a builtin rather than a call of $len
// because fixed-size arrays can't have methods, and their length has to be a
// constant so that it can be used as an array size. The length of a List,
// Slice, MutSlice, or str is loaded from its _len field, so that there's no
// call while there's no inliner. Other structs give their length with $len.
static void len_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc arg_at = p->ls.pos.t.loc;
  ExpDesc arg;
  subexpr(p, -1, &arg);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  // len auto-dereferences any number of pointers, as '.' does.
  TypeId t = type_strip_pointers(p, arg.type);
  Method method;
  if (type_is_array(p, t)) {
    e->kind = EK_CONST;
    e->cv.i = ci_from_u64(type_info(p, t)->Arr.count);
  } else if (type_is_list_or_slice(p, t) || t.u == TY_STR) {
    *e = arg;
    emit_field(p, e, struct_field(p, t, p->ls.ctx->name__len));
  } else if (method_materialize(p, t, p->ls.ctx->name_Dlen, arg_at, &method)) {
    *e = arg;
    protocol_call(p, e, &method);
  } else {
    error_at(p, arg_at, "Can't take the len of %s.", type_str(p, arg.type));
  }
  e->shape = SH_VALUE;
  e->type = ty_i64;
}

// Parses argument num of a builtin, whose parameter is an int.
static void builtin_int_arg(Parser* p, ExpDesc* arg, u32 num) {
  SrcLoc at = p->ls.pos.t.loc;
  expr_expect(p, ty_i64, arg);
  check_arg(p, ty_i64, arg, num, at);
}

// range_call -> 'range' '(' expr [',' expr [',' expr]] ')'
//
// range(stop) and range(start, stop) call the prelude's _range with a start
// of 0 and a step of 1 filled in.
static void range_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  const GlobalFunc* gf = &p->global_funcs.items[p->range_func];
  TypeId ret = type_info(p, gf->type)->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  next(p);  // '('
  if (T(p) == TK_RPAREN) {
    error_at(p, p->ls.pos.t.loc, "range expects 1 to 3 arguments.");
  }
  ExpDesc zero = {.type = ty_i64, .kind = EK_CONST};
  ExpDesc one = {.type = ty_i64, .kind = EK_CONST, .cv.i = ci_from_i64(1)};
  ExpDesc arg;
  builtin_int_arg(p, &arg, 1);
  // The first argument is start if there's a second, and otherwise it's stop.
  if (!optional(p, TK_COMMA)) {
    emit_arg(p, &call, 0, &zero, ty_i64, at);
    emit_arg(p, &call, 1, &arg, ty_i64, at);
    emit_arg(p, &call, 2, &one, ty_i64, at);
  } else {
    emit_arg(p, &call, 0, &arg, ty_i64, at);
    builtin_int_arg(p, &arg, 2);
    emit_arg(p, &call, 1, &arg, ty_i64, at);
    if (optional(p, TK_COMMA)) {
      builtin_int_arg(p, &arg, 3);
      emit_arg(p, &call, 2, &arg, ty_i64, at);
    } else {
      emit_arg(p, &call, 2, &one, ty_i64, at);
    }
  }
  if (T(p) == TK_COMMA) {
    error_at(p, p->ls.pos.t.loc, "range expects 1 to 3 arguments.");
  }
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  emit_func_use(e, gf);
  e->shape = SH_CALL;
  e->type = ret;
  emit_call_end(p, &call, e, 3);
}

// new_call -> 'new' '(' (typespec | expr) ')'
static void new_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  SrcLoc operand_at = p->ls.pos.t.loc;
  p->new_operand = true;
  bool is_type = typespec_or_expr(p, e);
  // Some types are parsed without postfix(), which would have cleared it.
  p->new_operand = false;
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  TypeId t;
  if (is_type) {
    t = e->type;
    check_complete(p, t, operand_at);
    emit_new_given_type(p, e, t);
  } else {
    t = check_store_inferred(p, e, operand_at);
    emit_new_given_value(p, e, t);
  }
  e->shape = SH_VALUE;
  e->type = type_pointer_to(p, t);
}

// move_call -> 'move' '(' expr ')'
//
// A moved-from value is all zeros, which for a container is empty, so it
// can't share storage with the result. Moving a type that isn't owning
// zeroes nothing, so generic code can move any T.
//
// Parameters can't be assigned, but they can be moved out of, because the
// callee has its own copy of each one.
static void move_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc arg_at = p->ls.pos.t.loc;
  const Local* root = lookup_operand_root(p);
  subexpr(p, -1, e);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  if (e->shape == SH_VALUE || e->shape == SH_CALL || e->shape == SH_STRUCT_LITERAL) {
    error_at(p, arg_at, "move() of a value that isn't stored anywhere does nothing.");
  }
  if (exp_is_const(e) || (exp_part_shape(e) != SH_LVALUE && !exp_is_own_param(e, root))) {
    error_at(p, arg_at, "move() needs an assignable value.");
  }
  if (type_is_owning(p, e->type)) {
    emit_move(p, e);
  }
  e->shape = SH_VALUE;
}

// copy_call -> 'copy' '(' expr ')'
//
// Copying a type that isn't owning is a plain copy, so generic code can copy
// any T. An owning type has to define how to copy its storage with $copy.
static void copy_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc arg_at = p->ls.pos.t.loc;
  subexpr(p, -1, e);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  if (type_is_owning(p, e->type)) {
    Method method;
    if (!method_materialize(p, e->type, p->ls.ctx->name_Dcopy, arg_at, &method)) {
      error_at(p, arg_at, "%s can't be copied, because it has no $copy.", type_str(p, e->type));
    }
    protocol_call(p, e, &method);
  }
  e->shape = SH_VALUE;
}

// hash_call -> 'hash' '(' expr ')'
//
// Every integer type is hashed by the prelude's _hash_int, so that each
// one doesn't need a method. Other types are hashed by their $hash.
static void hash_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc arg_at = p->ls.pos.t.loc;
  ExpDesc arg;
  subexpr(p, -1, &arg);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  TypeId t = codepoint_as_u32(check_store_inferred(p, &arg, arg_at));
  if (!type_is_integer(t)) {
    Method method;
    if (!method_materialize(p, t, p->ls.ctx->name_Dhash, arg_at, &method)) {
      error_at(p, arg_at, "%s has no $hash.", type_str(p, t));
    }
    *e = arg;
    protocol_call(p, e, &method);
    e->shape = SH_VALUE;
    return;
  }
  // An untyped constant has its default type, so that a negative one is
  // widened as that type would be.
  arg.type = t;
  emit_cast(p, &arg, ty_u64, /*is_bitcast=*/false);
  const GlobalFunc* gf = &p->global_funcs.items[p->hash_int_func];
  CallEmit call;
  emit_call_begin(p, &call, ty_u64);
  emit_arg(p, &call, 0, &arg, ty_u64, arg_at);
  emit_func_use(e, gf);
  e->shape = SH_VALUE;
  e->type = ty_u64;
  emit_call_end(p, &call, e, 1);
}

// The type of max or min of a and b, which are numbers of the same type,
// apart from untyped constants.
static TypeId minmax_type(Parser* p, bool is_max, TypeId a, TypeId b, SrcLoc at) {
  bool numbers =
      (type_is_integer(a) || type_is_float(a)) && (type_is_integer(b) || type_is_float(b));
  if (!numbers || (!assignable(p, a, b) && !assignable(p, b, a))) {
    error_at(p, at, "Can't take the %s of %s and %s.", is_max ? "max" : "min", type_str(p, a),
             type_str(p, b));
  }
  if (!type_is_untyped(a)) {
    return a;
  }
  // Two constants give a float constant if either is one.
  return type_is_untyped(b) && a.u == TY_UNTYPED_FLOAT ? a : b;
}

// minmax_call -> ('max' | 'min') '(' expr ',' expr {',' expr} ')'
//
// Each argument after the first is combined with the result so far, as a
// binary operator would be.
static void minmax_call(Parser* p, ExpDesc* e, bool is_max) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc e_at = p->ls.pos.t.loc;
  subexpr(p, -1, e);
  check(p, TK_COMMA);
  for (;;) {
    SrcLoc rhs_at = p->ls.pos.t.loc;
    ExpDesc rhs;
    subexpr(p, -1, &rhs);
    TypeId t = minmax_type(p, is_max, e->type, rhs.type, rhs_at);
    check_const_conversion(p, t, e, e_at);
    check_const_conversion(p, t, &rhs, rhs_at);
    if (e->kind == EK_CONST && rhs.kind == EK_CONST) {
      fold_minmax(is_max, e, &rhs, t);
    } else {
      emit_minmax(p, is_max, t, e, &rhs);
      e->type = t;
    }
    if (!optional(p, TK_COMMA)) {
      break;
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_VALUE;
}

// alloc_call -> ('_alloc_uninit' | '_alloc_zeroed') '(' typespec ',' expr ')'
static void alloc_call(Parser* p, ExpDesc* e, bool zeroed) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc type_at = p->ls.pos.t.loc;
  TypeId t = typespec(p);
  check_complete(p, t, type_at);
  check(p, TK_COMMA);
  ExpDesc count;
  builtin_int_arg(p, &count, 2);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_VALUE;
  e->type = type_pointer_to(p, t);
  emit_alloc(p, e, zeroed, t, &count);
}

// Parses the prelude as module 0, and fills in prelude_globals.
//
// NameIds are allocated in the order that names are first interned, and the
// prelude is the first source that's lexed. So every name that it defines is
// below prelude_name_end, and the prelude's globals can be found by indexing
// with the NameId instead of hashing. Names that the compiler interns before
// it, such as keywords, are also below prelude_name_end, but they're never
// globals, so their entries are GK_NONE.
// Returns the index (in global_funcs, or the TypeId) of a global defined in
// the prelude that the compiler uses directly.
static u32 prelude_global(Ctx* ctx, const Module* m, const char* name, GlobalKind kind) {
  GlobalInfo info = module_global_info(m, lex_intern_safe(ctx, name));
  ASSERT((GlobalKind)(info & GLOBAL_KIND_MASK) == kind);
  (void)kind;
  return info >> GLOBAL_KIND_BITS;
}

// The prelude's _ArenaState, which the runtime has the same layout for.
static TypeId arena_type(Parser* p) {
  const Module* m = p->ls.ctx->modules.items[MODULE_PRELUDE];
  return (TypeId){prelude_global(p->ls.ctx, m, "_ArenaState", GK_TYPE)};
}

// arena_call -> '_arena_set_current' '(' expr ')'
//             | '_arena_get_current' '(' ')'
static void arena_call(Parser* p, ExpDesc* e, NameId name) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  TypeId arena_ptr = type_pointer_to(p, arena_type(p));
  if (name.u == p->ls.ctx->name__arena_get_current.u) {
    check_match(p, TK_RPAREN, TK_LPAREN, at);
    e->shape = SH_VALUE;
    e->type = arena_ptr;
    emit_arena_get_current(p, e);
    return;
  }
  SrcLoc arg_at = p->ls.pos.t.loc;
  ExpDesc arg;
  expr_expect(p, arena_ptr, &arg);
  check_arg(p, arena_ptr, &arg, 1, arg_at);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_CALL;
  e->type = ty_void;
  emit_arena_set_current(p, e, &arg);
}

// primary -> literal | string | name | TypeName | '(' expr ')'
//          | list | dict | sizeof | alignof | offsetof | cast | len_call
//          followed by postfix
//
// use says whether a name that starts it can be declared.
static void primary(Parser* p, ExpDesc* e, NameUse use) {
  SrcLoc at = p->ls.pos.t.loc;
  e->shape = SH_VALUE;
  // Every case sets the type and value. The ref is 0, which isn't a valid Ref,
  // so emit_to_ref() ASSERTs if a case doesn't.
  e->type = ty_invalid;
  e->kind = EK_REF;
#if EMIT
  e->ref = 0;
#endif
  switch (T(p)) {
    case TK_INTLIT:
      e->type = literal_type(p);
      e->kind = EK_CONST;
      e->cv.i = ci_from_u64(p->ls.pos.t.v.i);
      if (!type_is_untyped(e->type)) {
        check_const_fits(p, e, e->type, at);
      }
      next(p);
      break;
    case TK_FLOATLIT:
      e->type = literal_type(p);
      e->kind = EK_CONST;
      e->cv.f = p->ls.pos.t.v.f;
      if (!type_is_untyped(e->type)) {
        check_const_fits(p, e, e->type, at);
      }
      next(p);
      break;
    case TK_CODEPOINTLIT:
      e->type = ty_codepoint;
      e->kind = EK_CONST;
      e->cv.i = ci_from_u64(p->ls.pos.t.v.i);
      next(p);
      break;
    case TK_STRING:
      e->type = ty_str;
      e->kind = EK_CONST_DATA;
      emit_str_literal(p, e);
      next(p);
      break;
    case TK_TRUE:
    case TK_FALSE:
      e->type = ty_bool;
      e->kind = EK_CONST;
      e->cv.b = T(p) == TK_TRUE;
      next(p);
      break;
    case TK_NULL:
      next(p);
      e->type = ty_null;
      e->kind = EK_CONST;
      e->cv.i = ci_from_i64(0);
      break;
    case TK_STRING_BEGIN:
      interpolated_string(p, e);
      break;
    case TK_NAME: {
      NameId name = p->ls.pos.t.v.name;
      const Name* n = name_of(p, name);
      GlobalInfo info = n->binding ? GK_NONE : global_info(p, name);
      GlobalKind kind = (GlobalKind)(info & GLOBAL_KIND_MASK);
      const Module* m = kind == GK_MODULE ? imported_module(p, name) : NULL;
      if (m) {
        next(p);
        GlobalInfo member = module_member(p, m, name);
        GlobalKind member_kind = (GlobalKind)(member & GLOBAL_KIND_MASK);
        SrcLoc member_at = p->ls.pos.t.loc;
        e->shape = T(p) == TK_TYPENAME ? SH_TYPE : SH_LVALUE;
        next(p);
        if (member_kind == GK_TYPE) {
          e->type = global_type(member);
          check_type_args_follow(p, e->type, member_at);
        } else if (member_kind == GK_CONST) {
          load_named_const(p, e, &p->global_consts.items[member >> GLOBAL_KIND_BITS]);
        } else if (member_kind == GK_FUNC) {
          const GlobalFunc* gf = &p->global_funcs.items[member >> GLOBAL_KIND_BITS];
          e->type = gf->type;
          emit_func_use(e, gf);
          // A module's function can't be shadowed by assigning to it, so
          // it's a value even when followed by '='.
          if (T(p) != TK_LPAREN) {
            e->shape = SH_FUNC;
            emit_func_value(p, e, gf->is_foreign);
          }
        } else if (member_kind == GK_VAR) {
          load_global_var(p, e, member);
        }
        break;
      }
      bool defined = n->binding || kind != GK_NONE;
      next(p);
      if (kind == GK_BUILTIN && T(p) == TK_LPAREN) {
        if (name.u == p->ls.ctx->name_len.u) {
          len_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_new.u) {
          new_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_range.u) {
          range_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_move.u) {
          move_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_copy.u) {
          copy_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_hash.u) {
          hash_call(p, e);
          break;
        }
        if (name.u == p->ls.ctx->name_max.u || name.u == p->ls.ctx->name_min.u) {
          minmax_call(p, e, /*is_max=*/name.u == p->ls.ctx->name_max.u);
          break;
        }
        if (name.u == p->ls.ctx->name__debug_str.u) {
          str_call(p, e, /*quote_str=*/true);
          break;
        }
        if (name.u == p->ls.ctx->name__alloc_uninit.u) {
          alloc_call(p, e, /*zeroed=*/false);
          break;
        }
        if (name.u == p->ls.ctx->name__alloc_zeroed.u) {
          alloc_call(p, e, /*zeroed=*/true);
          break;
        }
        if (name.u == p->ls.ctx->name__arena_get_current.u ||
            name.u == p->ls.ctx->name__arena_set_current.u) {
          arena_call(p, e, name);
          break;
        }
      }
      check_name_defined(p, name, defined, kind, at, use);
      const Local* l = (const Local*)n->binding;
      // A captured copy and a 'with' name are immutable, as a parameter is.
      bool is_param = l && local_is_immutable(l) && l >= &p->locals[p->func_base];
      e->shape = is_param ? SH_PARAM : SH_NAME;
      if (l) {
        check_local_use(p, l, name, at, use);
        check_assigned(p, l, name, at, use);
        e->type = l->type;
        if (l->kind == LK_CONST) {
          load_named_const(p, e, &p->local_consts[l - p->locals]);
        }
        emit_local_use(p, e, l, name);
        if (l->kind == LK_FUNC && func_name_is_value(p, use)) {
          if (l->has_captures) {
            error_at(p, at, "A function with captures can't be a value.");
          }
          e->shape = SH_FUNC;
          emit_func_value(p, e, /*is_foreign=*/false);
        }
      } else if (kind == GK_CONST) {
        load_named_const(p, e, &p->global_consts.items[info >> GLOBAL_KIND_BITS]);
      } else if (kind == GK_VAR) {
        load_global_var(p, e, info);
      } else if (kind == GK_FUNC) {
        const GlobalFunc* gf = &p->global_funcs.items[info >> GLOBAL_KIND_BITS];
        check_not_in_own_signature(p, gf->type, name, at);
        e->type = gf->type;
        emit_func_use(e, gf);
        if (func_name_is_value(p, use)) {
          e->shape = SH_FUNC;
          emit_func_value(p, e, gf->is_foreign);
        }
      }
      break;
    }
    case TK_TYPEPARAM:
      e->type = check_type_param(p);
      next(p);
      e->shape = SH_TYPE;
      break;
    case TK_TYPENAME:
      e->type = check_type_name(p);
      next(p);
      check_type_args_follow(p, e->type, at);
      e->shape = SH_TYPE;
      break;
    case TK_LPAREN:
      next(p);
      subexpr(p, -1, e);
      check_match(p, TK_RPAREN, TK_LPAREN, at);
      e->shape = SH_VALUE;
      break;
    case TK_LSQUARE:
      list_literal(p, e);
      break;
    case TK_LBRACE:
      dict_literal(p, e);
      break;
    case TK_SIZEOF:
    case TK_ALIGNOF: {
      bool is_size = T(p) == TK_SIZEOF;
      next(p);
      at = p->ls.pos.t.loc;
      check(p, TK_LPAREN);
      TypeId t = sizeof_operand(p);
      check_match(p, TK_RPAREN, TK_LPAREN, at);
      // A size is an untyped constant, so that it can be used as any integer
      // type, such as a u64 size for C.
      ASSERT(type_has_layout(p, t));
      e->type = ty_untyped_int;
      e->kind = EK_CONST;
      e->cv.i = ci_from_u64(is_size ? type_size(p, t) : type_align(p, t));
      break;
    }
    case TK_OFFSETOF: {
      next(p);
      at = p->ls.pos.t.loc;
      check(p, TK_LPAREN);
      SrcLoc type_at = p->ls.pos.t.loc;
      TypeId t = typespec(p);
      check_complete(p, t, type_at);
      check(p, TK_COMMA);
      NameId name = p->ls.pos.t.v.name;
      SrcLoc name_at = p->ls.pos.t.loc;
      check_name(p, "field name");
      e->type = ty_i64;
      if (type_is_struct(p, t)) {
        const Field* f = struct_field(p, t, name);
        if (!f) {
          field_error(p, t, name, name_at);
        }
        if (type_has_layout(p, t)) {
          e->type = ty_untyped_int;
          e->kind = EK_CONST;
          e->cv.i = ci_from_u64(f->offset);
        }
      } else {
        error_at(p, type_at, "offsetof expects a struct, not %s.", type_str(p, t));
      }
      check_match(p, TK_RPAREN, TK_LPAREN, at);
      break;
    }
    case TK_STR:
      next(p);
      str_call(p, e, /*quote_str=*/false);
      break;
    case TK_CAST: {  // cast T(expr)
      next(p);
      TypeId t = typespec(p);
      at = p->ls.pos.t.loc;
      check(p, TK_LPAREN);
      SrcLoc value_at = p->ls.pos.t.loc;
      subexpr(p, -1, e);
      check_match(p, TK_RPAREN, TK_LPAREN, at);
      if (!castable(p, e->type, t)) {
        error_at(p, value_at, "Can't cast %s to %s.", type_str(p, e->type), type_str(p, t));
      }
      e->shape = SH_VALUE;
      // Pointers and u64 are all i64s, so casting between them doesn't change
      // the value.
      bool is_bitcast = (type_is_pointer(p, e->type) || e->type.u == TY_U64) &&
                        (type_is_pointer(p, t) || t.u == TY_U64);
      bool to_num = type_is_integer(t) || type_is_float(t) || t.u == TY_CODEPOINT;
      bool from_num =
          type_is_integer(e->type) || type_is_float(e->type) || e->type.u == TY_CODEPOINT;
      if (e->kind == EK_CONST && to_num && from_num) {
        fold_cast(p, e, t, value_at);
      } else {
        emit_cast(p, e, t, is_bitcast);
      }
      e->type = t;
      break;
    }
    default:
      error_expected(p, "expression");
  }
  postfix(p, e);
}

// Statements

// Declares an ALL_CAPS name, whose initializer v has to be a constant, with
// type t. An untyped initializer keeps its untypedness.
static void declare_const(Parser* p,
                          NameId name,
                          SrcLoc at,
                          bool toplevel,
                          TypeId t,
                          const ExpDesc* v,
                          SrcLoc value_at) {
  if (!exp_is_const(v)) {
    error_at(p, value_at, "Expected a constant expression.");
  }
  NamedConst c = {.type = t};
  if (v->kind == EK_CONST_DATA) {
#if EMIT
    c.data = v->data;
#endif
  } else {
    c.cv = v->cv;
  }
  if (type_is_float(t) && type_is_integer(v->type)) {
    c.cv.f = ci_to_double(v->cv.i);
  } else if (t.u == TY_F32) {
    c.cv.f = (float)v->cv.f;
  }
  if (toplevel) {
    u32 idx = p->global_consts.num;
    *vec_push(p->ls.ctx, &p->global_consts) = c;
    declare_global(p, name, GK_CONST | (idx << GLOBAL_KIND_BITS));
  } else {
    Local* l = declare_local(p, name, at, LK_CONST);
    l->type = t;
    p->local_consts[l - p->locals] = c;
  }
}

// The rest of a declaration once its type is parsed: name ['=' expr].
static void decl_rest(Parser* p, bool toplevel, TypeId t) {
  SrcLoc at;
  NameId name = expect_name(p, "variable name", &at);
  if (toplevel) {
    check_not_global(p, name, T(p) == TK_EQ ? p->ls.pos.t.loc : at);
  } else if (lookup_in_func(p, name)) {
    error_at(p, at, "'%s' is already declared.", name_str(p, name));
  }
  bool is_const = name_of(p, name)->is_const;
  SrcLoc value_at = at;
  ExpDesc v;
  u32 data_mark = 0;
  bool has_value = optional(p, TK_EQ);
  if (has_value) {
    value_at = p->ls.pos.t.loc;
    p->const_context = toplevel || is_const;
    data_mark = p->ls.ctx->data.num;
    expr_expect(p, t, &v);
    p->const_context = false;
    check_assign(p, t, &v, value_at);
    if (is_const) {
      declare_const(p, name, at, toplevel, t, &v, value_at);
      return;
    }
    if (toplevel && !exp_is_const(&v)) {
      error_at(p, value_at, "Expected a constant expression.");
    }
  } else if (is_const) {
    error_at(p, p->ls.pos.t.loc, "A constant needs a value.");
  } else if (p->loop) {
    // Function scoping makes it unclear whether a declaration without a
    // value is reset on each iteration, or once for the whole function.
    error_at(p, p->ls.pos.t.loc, "A declaration in a loop needs a value.");
  }
  if (toplevel) {
    declare_global_var(p, name, t, has_value ? &v : NULL, data_mark);
  } else {
    Local* l = declare_if_new(p, name, at, t);
    emit_local_slot(p, l);
    emit_local_init(p, l, has_value ? &v : NULL);
  }
}

static bool is_augassign(TokenKind kind) {
  return kind >= TK_PLUSEQ && kind <= TK_SHREQ;
}

// Indexed by an augmented assignment token's offset from TK_PLUSEQ.
static const BinOpr augassign_opr[] = {
    OPR_ADD,   // +=
    OPR_SUB,   // -=
    OPR_MUL,   // *=
    OPR_DIV,   // /=
    OPR_MOD,   // %=
    OPR_BAND,  // &=
    OPR_BOR,   // |=
    OPR_BXOR,  // ^=
    OPR_SHL,   // <<=
    OPR_SHR,   // >>=
};
static_assert(COUNTOF(augassign_opr) == TK_SHREQ - TK_PLUSEQ + 1,
              "augassign_opr doesn't match tokens");

// assign -> name_or_lvalue ('=' | augop) expr
//
// exp is the target, which starts at at. name is its name if it's a bare
// name.
static void assign_rest(Parser* p, ExpDesc* exp, NameId name, SrcLoc at, bool toplevel) {
  if (exp->shape == SH_PARAM) {
    immutable_error(p, lookup(p, name), p->ls.pos.t.loc);
  }
  if (exp->shape == SH_READ_ONLY_ELEMENT) {
    error_at(p, at, "Can't assign to an element of a Slice or str.");
  }
  if (exp->shape == SH_FUNC) {
    error_at(p, at, "Can't assign to a function.");
  }
  if (exp->shape != SH_NAME && exp->shape != SH_LVALUE) {
    error_at(p, at, "Can't assign to this expression.");
  }
  if (toplevel && T(p) != TK_EQ) {
    error_at(p, p->ls.pos.t.loc, "Augmented assignment isn't allowed at top level.");
  }
  if (toplevel && exp->shape != SH_NAME) {
    error_at(p, at, "Only a name can be assigned to at top level.");
  }
  // The current function's local that's assigned to, if it already exists.
  Local* loc = NULL;
  if (exp->shape == SH_NAME) {
    if (toplevel) {
      check_not_global(p, name, p->ls.pos.t.loc);
    }
    loc = lookup(p, name);
    // An enclosing function's variables are hidden unless they're
    // captured, and its 'global' doesn't apply to this function, so the
    // assignment declares a new local. Its constants are still constants.
    if (loc && loc < &p->locals[p->func_base] && loc->kind != LK_CONST) {
      loc = NULL;
    }
    if (loc && (loc->kind == LK_CONST || (loc->kind == LK_GLOBAL && name_of(p, name)->is_const))) {
      error_at(p, p->ls.pos.t.loc, "Cannot assign a new value to a constant.");
    }
  }
  bool augmented = T(p) != TK_EQ;
  bool declares = exp->shape == SH_NAME && !augmented;
  ASSERT(!EMIT || toplevel || declares || exp->kind == EK_LOCAL || exp->kind == EK_ADDR);
  TokenKind op_kind = T(p);
  BinOpr op = augmented ? augassign_opr[op_kind - TK_PLUSEQ] : OPR_NONE;
  SrcLoc op_at = p->ls.pos.t.loc;
  // An augmented assignment loads the target before the value is
  // evaluated, like the left operand of a binary operator.
  ExpDesc cur = *exp;
  if (augmented) {
    emit_infix(p, &cur);
  }
  next(p);
  SrcLoc value_at = p->ls.pos.t.loc;
  // A new local takes the value's type, even if it shadows a global
  // function.
  bool to_existing = !augmented && (!declares || loc);
  ExpDesc v;
  p->const_context = toplevel || (declares && name_of(p, name)->is_const);
  u32 data_mark = p->ls.ctx->data.num;
  expr_expect(p, to_existing ? exp->type : ty_invalid, &v);
  p->const_context = false;
  if (to_existing) {
    check_assign(p, exp->type, &v, value_at);
  } else if (augmented) {
    // The result is always the target's type, so it doesn't need to be
    // checked again.
    type_for_arith(p, op, exp->type, v.type, op_at);
    if (v.kind == EK_CONST) {
      check_const_operands(p, op, exp->type, exp, at, &v, value_at, op_at);
    }
  }
  // After the expression, so that it can't see the new local.
  if (declares && name_of(p, name)->is_const) {
    // A constant keeps the type of its initializer, which can be untyped.
    declare_const(p, name, at, toplevel, v.type, &v, value_at);
  } else if (!to_existing && !augmented) {
    TypeId t = check_store_inferred(p, &v, value_at);
    if (toplevel && !exp_is_const(&v)) {
      error_at(p, value_at, "Expected a constant expression.");
    }
    if (toplevel) {
      declare_global_var(p, name, t, &v, data_mark);
    } else {
      loc = declare_local(p, name, at, LK_VAR);
      loc->type = t;
      emit_local_slot(p, loc);
      emit_local_init(p, loc, &v);
    }
  } else if (augmented) {
    emit_arith(p, op, exp->type, &cur, at, &v);
    emit_assign(p, exp, &cur);
  } else {
    if (exp->shape == SH_NAME && loc) {
      mark_assigned(p, loc);
    }
    emit_assign(p, exp, &v);
  }
}

// A declaration, assignment, or call. The postfix chain is parsed first, and
// then its shape and the next token decide which it is. A leading '*' is
// parsed by star_operand() instead, and is a pointer type, or a dereference to
// assign to.
//
//   decl   -> typespec name ['=' expr]
//   assign -> name_or_lvalue ('=' | augop) expr
//   call   -> postfix chain ending in a call
static void decl_or_expr_stat(Parser* p, bool toplevel) {
  TokenKind k = T(p);
  SrcLoc at = p->ls.pos.t.loc;
  if (k == TK_NAME || k == TK_TYPENAME || k == TK_TYPEPARAM || k == TK_STAR) {
    NameId name = p->ls.pos.t.v.name;
    ExpDesc exp;
    if (k == TK_STAR) {
      TypeId t;
      if (star_operand(p, &exp, &t)) {
        decl_rest(p, toplevel, t);
        return;
      }
    } else {
      primary(p, &exp, NU_STAT_START);
      if (exp.shape == SH_TYPE) {
        decl_rest(p, toplevel, exp.type);
        return;
      }
    }
    if (T(p) == TK_EQ || is_augassign(T(p))) {
      assign_rest(p, &exp, name, at, toplevel);
      return;
    }
    if (exp.shape == SH_CALL) {
      if (toplevel) {
        error_at(p, at, "Calls aren't allowed at top level.");
      }
      return;
    }
    error_at(p, at, "Expression can't be used as a statement.");
  }
  if (is_type_start(k)) {
    TypeId t = typespec(p);
    decl_rest(p, toplevel, t);
    return;
  }
  if (k == TK_INDENT) {
    error_at(p, at, "Unexpected indent.");
  }
  error_expected(p, "statement");
}

// simple_stat -> 'return' [expr] | 'break' | 'continue' | 'pass'
//              | 'print' expr | 'check' expr
//              | 'global' name {',' name}
//              | decl_or_expr_stat
static void simple_stat(Parser* p) {
  emit_source_pos(p, p->ls.pos.t.loc);
  switch (T(p)) {
    case TK_RETURN: {
      SrcLoc return_at = p->ls.pos.t.loc;
      next(p);
      if (T(p) == TK_NEWLINE || block_follow(T(p))) {
        if (p->ret_type.u != TY_VOID) {
          error_at(p, return_at, "Missing return value in a function returning %s.",
                   type_str(p, p->ret_type));
        }
        emit_return(p, NULL);
      } else {
        SrcLoc at = p->ls.pos.t.loc;
        const Local* root = lookup_operand_root(p);
        ExpDesc e;
        expr_expect(p, p->ret_type, &e);
        if (p->ret_type.u == TY_VOID) {
          error_at(p, at, "Can't return a value from a function with no return type.");
        }
        if (!assignable(p, e.type, p->ret_type)) {
          error_at(p, at, "Can't return %s from a function returning %s.", type_str(p, e.type),
                   type_str(p, p->ret_type));
        }
        // Nothing can use a local or an own parameter after it's returned, so
        // returning one is a move.
        bool is_local = e.shape == SH_NAME && root && root->kind == LK_VAR;
        if (is_local || exp_is_own_param(&e, root)) {
          e.shape = SH_VALUE;
        }
        check_store(p, p->ret_type, &e, at);
        emit_return(p, &e);
      }
      return;
    }
    case TK_BREAK:
    case TK_CONTINUE:
      if (!p->loop) {
        error_at(p, p->ls.pos.t.loc, "'%s' isn't in a loop.", tok_kind_name(T(p)));
      }
      if (T(p) == TK_BREAK) {
        p->loop->has_break = true;
      }
      emit_loop_jump(p, p->loop, T(p));
      next(p);
      return;
    case TK_PASS:
      next(p);
      return;
    case TK_PRINT:
      print_stat(p);
      return;
    case TK_CHECK: {
      next(p);
      SrcLoc at = p->ls.pos.t.loc;
      ExpDesc e;
      subexpr(p, -1, &e);
      expect_bool(p, &e, at, "'check'");
      emit_check_stat(p, &e);
      return;
    }
    case TK_GLOBAL:
      next(p);
      for (;;) {
        SrcLoc at;
        NameId name = expect_name(p, "variable name", &at);
        GlobalInfo info = visible_global_info(p, name);
        if ((GlobalKind)(info & GLOBAL_KIND_MASK) == GK_NONE) {
          error_at(p, at, "Undefined global '%s'.", name_str(p, name));
        }
        Local* l = declare_local(p, name, at, LK_GLOBAL);
        if ((GlobalKind)(info & GLOBAL_KIND_MASK) == GK_VAR) {
          l->type = p->global_vars.items[info >> GLOBAL_KIND_BITS].type;
        }
        if (!optional(p, TK_COMMA)) {
          break;
        }
      }
      return;
    case TK_IF:
    case TK_FOR:
    case TK_WITH:
    case TK_DEF:
      error_at(p, p->ls.pos.t.loc, "'%s' can't follow ':' on the same line.", tok_kind_name(T(p)));
    default:
      decl_or_expr_stat(p, /*toplevel=*/false);
      return;
  }
}

static Flow simple_stat_flow(TokenKind k) {
  bool ends = k == TK_RETURN || k == TK_BREAK || k == TK_CONTINUE;
  return ends ? FLOW_ENDS : FLOW_FALLS_THROUGH;
}

// block -> INDENT stat {stat} DEDENT
static Flow block(Parser* p) {
  next(p);  // INDENT
  nesting_enter(p, p->ls.pos.t.loc);
  Flow flow;
  for (;;) {
    flow = stat(p);
    if (block_follow(T(p))) {
      break;
    }
    // Anything after a statement that always ends would be unreachable.
    if (flow != FLOW_FALLS_THROUGH) {
      error_expected(p, "end of block");
    }
  }
  check(p, TK_DEDENT);
  nesting_exit(p);
  return flow;
}

// The body after a ':'. Either an indented block, or a single simple
// statement on the same line (`if x: return 1`).
static Flow suite(Parser* p) {
  if (T(p) == TK_INDENT) {
    return block(p);
  }
  if (T(p) == TK_NEWLINE || block_follow(T(p))) {
    error_expected(p, "an indented block");
  }
  Flow flow = simple_stat_flow(T(p));
  simple_stat(p);
  end_of_stat(p);
  return flow;
}

// Skips a suite without parsing it. Newlines and indentation inside brackets
// aren't tokens, so the end is found by counting INDENTs and DEDENTs.
static void skip_suite(Parser* p) {
  if (T(p) != TK_INDENT) {
    if (T(p) == TK_NEWLINE || block_follow(T(p))) {
      error_expected(p, "an indented block");
    }
    while (T(p) != TK_NEWLINE && !block_follow(T(p))) {
      next(p);
    }
    end_of_stat(p);
    return;
  }
  u32 depth = 0;
  for (;;) {
    if (T(p) == TK_INDENT) {
      ++depth;
    } else if (T(p) == TK_DEDENT && --depth == 0) {
      break;
    }
    next(p);
  }
  next(p);  // DEDENT
}

// One branch of an 'if', `cond ':' suite`. A false condition goes to the
// next branch. A suite that falls through jumps to the block after the whole
// 'if', which is declared in *end when it's first needed, because there isn't
// one if every branch returns.
static Flow if_branch(Parser* p, BlockId* end) {
  emit_source_pos(p, p->ls.pos.t.loc);
  Ref condition = cond(p);
  BlockId next_branch = emit_branch_if_false(p, condition);
  check(p, TK_COLON);
  Flow flow = suite(p);
  emit_if_branch_end(p, flow, end, next_branch);
  return flow;
}

// The compiler calls special methods itself, as 'for' calls $iter and $next, so
// their signatures are checked where they're defined rather than at each use.
static void check_for_special_methods(Parser* p,
                                      TypeId receiver,
                                      NameId name,
                                      SrcLoc at,
                                      TypeId ft,
                                      bool has_self) {
  Ctx* ctx = p->ls.ctx;
  const TypeInfo* info = type_info(p, ft);
  // A type is either something to iterate over, or the iterator.
  bool is_iter = name.u == ctx->name_Diter.u;
  bool is_next = name.u == ctx->name_Dnext.u;
  // $next always modifies its receiver, so it takes *self. $enter and $exit can
  // take either.
  bool star_self = has_self && type_is_pointer(p, p->param_types.items[info->Func.first_param]);
  bool value_self = has_self && !star_self;
  if ((is_iter && method_find(p, receiver, ctx->name_Dnext)) ||
      (is_next && method_find(p, receiver, ctx->name_Diter))) {
    error_at(p, at, "%s can't have both $iter and $next.", type_str(p, receiver));
  }
  if (is_iter && (!value_self || info->Func.num_params != 1)) {
    error_at(p, at, "$iter must take only self.");
  }
  // $iterptr can take *self, for a container whose elements are stored
  // inside it, rather than in storage it points to.
  if (name.u == ctx->name_Diter_ptr.u && (!has_self || info->Func.num_params != 1)) {
    error_at(p, at, "$iterptr must take only self or *self.");
  }
  if (is_next) {
    bool valid = star_self && info->Func.ret.u == TY_BOOL;
    for (u32 i = 1; i < info->Func.num_params; ++i) {
      valid &= type_is_pointer(p, p->param_types.items[info->Func.first_param + i]);
    }
    if (!valid) {
      error_at(p, at, "$next must take *self and pointers, and return bool.");
    }
  }
  if (name.u == ctx->name_Dlen.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_I64)) {
    error_at(p, at, "$len must take only self, and return int.");
  }
  if (name.u == ctx->name_Dhash.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_U64)) {
    error_at(p, at, "$hash must take only self, and return u64.");
  }
  if (name.u == ctx->name_Dcontains.u &&
      (!value_self || info->Func.num_params != 2 || info->Func.ret.u != TY_BOOL)) {
    error_at(p, at, "$contains must take self and one argument, and return bool.");
  }
  if ((name.u == ctx->name_Deq.u || name.u == ctx->name_Dlt.u) &&
      (!value_self || info->Func.num_params != 2 || info->Func.ret.u != TY_BOOL ||
       p->param_types.items[info->Func.first_param + 1].u != p->self_type.u)) {
    error_at(p, at, "%s must take self and another %s, and return bool.", name_str(p, name),
             type_str(p, receiver));
  }
  if (name.u == ctx->name_Dindex.u &&
      (!star_self || info->Func.num_params != 2 || !type_is_pointer(p, info->Func.ret))) {
    error_at(p, at, "$[] must take *self and one argument, and return a pointer.");
  }
  if (name.u == ctx->name_Dstr.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_STR)) {
    error_at(p, at, "$str must take only self, and return str.");
  }
  if (name.u == ctx->name_Dcopy.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != p->self_type.u)) {
    error_at(p, at, "$copy must take only self, and return %s.", type_str(p, receiver));
  }
  if (name.u == ctx->name_Denter.u && (!has_self || info->Func.num_params != 1)) {
    error_at(p, at, "$enter must take only self or *self.");
  }
  // The body of a 'with' can change the manager, and a copy of it wouldn't
  // see those changes.
  if (name.u == ctx->name_Denter.u && info->Func.ret.u == p->self_type.u) {
    const char* receiver_str = type_str(p, receiver);
    error_at(p, at, "$enter can't return %s by value. Return *%s.", receiver_str, receiver_str);
  }
  if (name.u == ctx->name_Dexit.u &&
      (!has_self || info->Func.num_params > 2 || info->Func.ret.u != TY_VOID)) {
    error_at(p, at,
             "$exit must take self or *self and at most one other parameter, and return nothing.");
  }
}

static void declare_method(Parser* p,
                           TypeId receiver,
                           NameId name,
                           SrcLoc at,
                           TypeId ft,
                           bool has_self) {
  u32 tag = method_tag(receiver, name);
  HashSlot* slot = method_slot(p, receiver, name, tag);
  if (slot->tag != 0) {
    error_at(p, at, "Duplicate method '%s' on %s.", name_str(p, name), type_str(p, receiver));
  }
  if (struct_field(p, receiver, name)) {
    error_at(p, at, "'%s' is already a field of %s.", name_str(p, name), type_str(p, receiver));
  }
  check_for_special_methods(p, receiver, name, at, ft, has_self);
  u32 idx = p->methods.num;
  Method* method = vec_push(p->ls.ctx, &p->methods);
  *method = (Method){.receiver = receiver,
                     .name = name,
                     .type = ft,
                     .has_self = has_self,
                     .is_foreign = p->in_foreign,
                     .def = p->method_defs.num};
  if (type_is_generic(p, receiver)) {
    *vec_push(p->ls.ctx, &p->method_defs) = (MethodDef){.mod = p->mod,
                                                        .mark = p->method_mark,
                                                        .num_global_vars = p->global_vars.num,
                                                        .num_global_consts = p->global_consts.num};
  }
  emit_method_sym(p, method);
  hashtable_insert(p->ls.ctx, &p->method_index, slot, tag, idx);
}

// captures -> 'uses' ['&'] name {',' ['&'] name}
//
// Each capture is declared as a local of the nested function, which shadows
// the enclosing function's variable, so later uses of the name find it.
static NOINLINE void captures(Parser* p) {
  if (p->func_depth == 1) {
    error_at(p, p->ls.pos.t.loc, "Only nested functions can capture.");
  }
  SrcLoc uses_at = p->ls.pos.t.loc;
  next(p);
  // The nested function's name is the local right before its parameters.
  p->locals[p->func_base - 1].has_captures = true;
  u32 first = p->num_locals;
  for (;;) {
    bool by_ref = optional(p, TK_AMP);
    SrcLoc at;
    NameId name = expect_name(p, "captured variable name", &at);
    const Local* outer = lookup(p, name);
    if (outer && outer >= &p->locals[p->func_base]) {
      error_at(p, at, "'%s' is already a parameter or capture.", name_str(p, name));
    }
    // An enclosing function's variable that the enclosing function didn't
    // capture itself is hidden here.
    if (outer && (outer->kind & LK_HIDDEN)) {
      error_at(p, at, "'%s' isn't captured by the enclosing function.", name_str(p, name));
    }
    if (!outer || outer->kind == LK_GLOBAL || outer->kind == LK_CONST) {
      error_at(p, at, "'%s' isn't a variable of an enclosing function.", name_str(p, name));
    }
    // A value capture is copied at the 'def', and a & capture can be read
    // through when the function is called, which can be right after the
    // 'def'.
    if (!outer->assigned) {
      not_assigned_error(p, outer, name, at);
    }
    // A & capture can be assigned to, so it has to refer to something that
    // the enclosing function could assign to.
    if (by_ref && local_is_immutable(outer)) {
      immutable_error(p, outer, at);
    }
    if (by_ref && outer->kind == LK_FUNC) {
      error_at(p, at, "Functions can't be captured with &.");
    }
    if (!by_ref) {
      check_stored_not_copied(p, outer->type, at);
    }
    LocalKind kind = by_ref ? LK_CAPTURE_REF : LK_CAPTURE_VALUE;
    // A function can't be assigned to, so a capture of one is the same as
    // the enclosing function's name for it.
    if (outer->kind == LK_FUNC) {
      kind = LK_FUNC;
    }
    Local* l = declare_local(p, name, at, kind);
    l->type = outer->type;
    l->has_captures = outer->has_captures;
    if (!optional(p, TK_COMMA)) {
      break;
    }
  }
  emit_capture_block(p, first, uses_at);
}

// The prelude's types that the compiler refers to are recorded as they're
// declared, so that the rest of the prelude can already use them.
static void prelude_type_declared(Parser* p, NameId name, TypeId t) {
  Ctx* ctx = p->ls.ctx;
  if (name.u == lex_intern_safe(ctx, "List").u) {
    p->list_generic = t;
  } else if (name.u == lex_intern_safe(ctx, "_UntypedList").u) {
    p->untyped_list = t;
  } else if (name.u == lex_intern_safe(ctx, "Slice").u) {
    p->slice_generic = t;
  } else if (name.u == lex_intern_safe(ctx, "MutSlice").u) {
    p->mutslice_generic = t;
  } else if (name.u == lex_intern_safe(ctx, "Dict").u) {
    p->dict_generic = t;
  } else if (name.u == lex_intern_safe(ctx, "StrBuilder").u) {
    p->str_builder = t;
  } else if (name.u == lex_intern_safe(ctx, "_ScratchScope").u) {
    p->scratch = t;
  }
}

// As for types, the prelude's functions that the compiler calls are recorded
// as they're declared.
static void prelude_func_declared(Parser* p, NameId name, u32 global_idx) {
  if (name.u == lex_intern_safe(p->ls.ctx, "_range").u) {
    p->range_func = global_idx;
  } else if (name.u == lex_intern_safe(p->ls.ctx, "_hash_int").u) {
    p->hash_int_func = global_idx;
  }
}

// func_head -> [typespec] name
//              | [typespec] protocol    (if allow_protocol)
//
// The return type is optional, so after `def` a NAME is either the function
// name or the start of a module.Type return type. A following '.' means it's
// a type. If is_stat, a '(' in place of the name makes it a function type at
// the start of a declaration, as in `def int(int) f`, and false is returned
// with only *ret set.
static bool func_head(Parser* p,
                      bool is_stat,
                      bool allow_protocol,
                      TypeId* ret,
                      NameId* name,
                      SrcLoc* at) {
  *name = p->ls.pos.t.v.name;
  *at = p->ls.pos.t.loc;
  *ret = ty_void;
  if (T(p) == TK_NAME) {
    next(p);
    if (!optional(p, TK_DOT)) {
      return true;
    }
    *ret = qualified_type_rest(p, *name, *at);
  } else if (is_type_start(T(p))) {
    *ret = typespec(p);
  }
  if (is_stat && T(p) == TK_LPAREN) {
    return false;
  }
  *name = allow_protocol ? expect_method_name(p, "function name", at)
                         : expect_name(p, "function name", at);
  return true;
}

// funcsig -> '(' [param {',' param}] ')' [captures]   (after func_head)
// param   -> typespec name | ['*'] name    (bare name: a method's first parameter)
//
// A method's `self` and a module.Type parameter are distinguished in the same
// way as func_head's NAME.
//
// A top-level function's name is a global, and a nested function's name is a
// local of the enclosing function. The new function's scope is opened after
// the name, and the return value is for func_close(). *has_self is whether
// it's a method whose first parameter is self.
static OuterFunc funcsig(Parser* p,
                         bool is_method,
                         TypeId ret,
                         NameId func_name,
                         SrcLoc name_at,
                         bool* has_self) {
  if (name_of(p, func_name)->is_const) {
    error_at(p, name_at, "A constant can't be a function name.");
  }
  // The name is declared before the parameters, because a nested function's
  // name is a local of the enclosing function, and the parameters are locals
  // of the new one. The function's type is only known after its parameters.
  bool is_global = !is_method && p->func_depth == 0;
  u32 global_idx = p->global_funcs.num;
  Local* nested = NULL;
  if (!is_method) {
    if (is_global) {
      GlobalFunc* gf = vec_push(p->ls.ctx, &p->global_funcs);
      *gf = (GlobalFunc){.type = ty_invalid, .is_foreign = p->in_foreign};
      emit_func_sym(p, gf, func_name);
      declare_definition(p, func_name, name_at, GK_FUNC | (global_idx << GLOBAL_KIND_BITS));
      if (p->mod->index == MODULE_PRELUDE) {
        prelude_func_declared(p, func_name, global_idx);
      }
    } else {
      if (lookup_in_func(p, func_name)) {
        error_at(p, name_at, "'%s' is already declared.", name_str(p, func_name));
      }
      nested = declare_local(p, func_name, name_at, LK_FUNC);
      emit_nested_func_sym(p, nested);
    }
  }
  if (T(p) == TK_LBRACE) {
    error_at(p, p->ls.pos.t.loc, "Functions can't have type parameters, only structs.");
  }
  OuterFunc outer = func_open(p);
  p->ret_type = ret;

  SrcLoc lparen = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  *has_self = false;
  u32 first_param = p->pending_params.num;
  if (T(p) != TK_RPAREN) {
    bool first = true;
    for (;;) {
      bool star = is_method && first && optional(p, TK_STAR);
      NameId name = p->ls.pos.t.v.name;
      SrcLoc at = p->ls.pos.t.loc;
      TypeId t = ty_invalid;
      if (T(p) == TK_NAME) {
        next(p);
        if (optional(p, TK_DOT)) {  // module.Type param
          t = qualified_type_rest(p, name, at);
          name = expect_name(p, "parameter name", &at);
        } else if (is_method && first) {
          t = p->self_type;
          *has_self = true;
        } else {
          error_at(p, p->ls.pos.t.loc, "Parameter needs a type.");
        }
      } else {
        t = typespec(p);
        name = expect_name(p, "parameter name", &at);
      }
      // The first * of a method's first parameter was consumed above, for
      // *self.
      if (star) {
        t = type_pointer_to(p, t);
      }
      if (lookup_in_func(p, name)) {
        error_at(p, at, "'%s' is already a parameter.", name_str(p, name));
      }
      Local* l = declare_local(p, name, at, LK_PARAM);
      l->type = t;
      l->is_value_self = *has_self && first && !star;
      *vec_push(p->ls.ctx, &p->pending_params) = t;
      first = false;
      if (!optional(p, TK_COMMA)) {
        break;
      }
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, lparen);
  TypeId ft = type_func(p, ret, first_param);
  if (is_global) {
    p->global_funcs.items[global_idx].type = ft;
  } else if (nested) {
    nested->type = ft;
  }
  if (T(p) == TK_USES) {
    captures(p);
  }
  if (p->func_depth > 1) {
    hide_enclosing(p, outer.func_base);
  }
  // A method is declared after its parameters, because whether it's static
  // depends on its first one. If we're instantiating, then we've come back to
  // this point to define a generic's method which was already declared when it
  // was first encountered, so don't declare it again.
  if (is_method && !p->instantiating_method) {
    declare_method(p, p->receiver, func_name, name_at, ft, *has_self);
  }
  return outer;
}

// foreign_decl -> func_head funcsig end   (after 'foreign')
static void foreign_decl(Parser* p, bool is_method) {
  p->in_foreign = true;
  TypeId ret;
  NameId name;
  SrcLoc name_at;
  // Foreign functions are called by their C names, which protocol methods
  // shouldn't be confused with.
  func_head(p, /*is_stat=*/false, /*allow_protocol=*/false, &ret, &name, &name_at);
  bool has_self;
  func_close(p, funcsig(p, is_method, ret, name, name_at, &has_self));
  p->in_foreign = false;
  end_of_stat(p);
}

// funcdef -> funcsig ':' suite   (after func_head)
static void funcdef(Parser* p, bool is_method, TypeId ret, NameId name, SrcLoc name_at) {
  TypeId outer_ret = p->ret_type;
  Loop* outer_loop = p->loop;
  p->loop = NULL;
  With* outer_with = p->with;
  p->with = NULL;
  bool has_self;
  OuterFunc outer = funcsig(p, is_method, ret, name, name_at, &has_self);
  // If it's a generic method, we skip over the body at the first definition
  // because we don't want to try to write code out for the "T" version. When we
  // rewind and know the real types to instantiate with (instantiating_method
  // is set), then we actually parse and instantiate the method with the real
  // concrete types that we know.
  bool is_generic_method = is_method && p->type_params;
  bool should_skip = is_generic_method && !p->instantiating_method;
  if (should_skip) {
    check(p, TK_COLON);
    skip_suite(p);
  } else {
    Ref outer_capture_block = emit_func_begin(p, name, is_method, has_self);
    check(p, TK_COLON);
    Flow flow = suite(p);
    if (flow == FLOW_FALLS_THROUGH && p->ret_type.u != TY_VOID) {
      error_at(p, name_at, "Missing return at the end of a function returning %s.",
               type_str(p, p->ret_type));
    }
    emit_func_end(p, flow, outer_capture_block);
  }
  func_close(p, outer);
  p->ret_type = outer_ret;
  p->loop = outer_loop;
  p->with = outer_with;
}

// def_stat -> 'def' func_head funcdef
//           | 'def' [typespec] functype_params decl_rest end
//
// A definition and a declaration with a function type are the same up to
// the optional return type. Then a name starts a definition, and '(' starts
// the function type's parameters, since a definition can't have '(' there.
static void def_stat(Parser* p, bool toplevel) {
  next(p);  // 'def'
  TypeId ret;
  NameId name;
  SrcLoc name_at;
  if (func_head(p, /*is_stat=*/true, /*allow_protocol=*/false, &ret, &name, &name_at)) {
    funcdef(p, /*is_method=*/false, ret, name, name_at);
    return;
  }
  decl_rest(p, toplevel, functype_params(p, ret));
  end_of_stat(p);
}

// Parses the expression after 'in', and finds how to iterate over it.
static void for_iterable(Parser* p,
                         ExpDesc* iterable,
                         ForIter* it,
                         u32 num_targets,
                         bool by_pointer) {
  SrcLoc iterable_at = p->ls.pos.t.loc;
  subexpr(p, -1, iterable);
  // A loop auto-dereferences any number of pointers, as '.' does. An iterator
  // reached through a pointer is advanced in place.
  while (type_is_pointer(p, iterable->type)) {
    deref(p, iterable, iterable_at);
  }
  if (type_is_array(p, iterable->type)) {
    // The elements can be changed through the loop variable.
    if (by_pointer) {
      check_modified_in_place(p, iterable, "iterate by pointer over", iterable_at);
    }
    slice_whole_array(p, iterable, iterable_at);
    if (by_pointer) {
      TypeId elem = type_first_arg(p, iterable->type);
      iterable->type = type_instance(p, p->mutslice_generic, &elem, iterable_at);
    }
  }
  for_iter_find(p, iterable->type, num_targets, by_pointer, it, iterable_at);
  if (it->has_next && !it->has_make) {
    check_modified_in_place(p, iterable, "iterate over", iterable_at);
  }
  if (by_pointer && it->has_make && method_has_star_self(p, &it->make)) {
    check_modified_in_place(p, iterable, "iterate by pointer over", iterable_at);
  }
  ASSERT(!EMIT || it->has_next);
}

// Parses the rest of a 'for' after its loop variables, and begins the loop.
static void for_in(Parser* p, Loop* loop, const Targets* t, bool by_pointer) {
  check(p, TK_IN);
  ExpDesc iterable;
  ForIter it;
  for_iterable(p, &iterable, &it, t->num_targets, by_pointer);
  Local* vars[MAX_TARGETS];
  for (u32 i = 0; i < t->num_targets; ++i) {
    u32 num_locals = p->num_locals;
    vars[i] = declare_if_new(p, t->name[i], t->at[i], it.types[i]);
    if (p->num_locals != num_locals) {
      emit_local_slot(p, vars[i]);
      emit_local_init(p, vars[i], NULL);
    } else if (local_is_immutable(vars[i])) {
      immutable_error(p, vars[i], t->at[i]);
    } else if (!assignable(p, it.types[i], vars[i]->type)) {
      assign_type_error(p, it.types[i], vars[i]->type, t->at[i]);
    }
  }
  for_iterate(p, loop, &iterable, &it, vars, t->num_targets);
}

// for_header -> '*' for_targets 'in' expr | for_targets 'in' expr | expr
//
// '*' makes the loop variable a pointer to each element. A condition can't
// start with a dereference, so that the two can't be confused.
//
// A bare name followed by 'in' or ',' is a loop variable. Any other name
// starts a condition, which continues from the name.
static void for_header(Parser* p, Loop* loop) {
  SrcLoc at = p->ls.pos.t.loc;
  Targets t;
  if (optional(p, TK_STAR)) {
    SrcLoc name_at;
    NameId name = expect_name(p, "loop variable name", &name_at);
    for_targets(p, &t, name, name_at);
    for_in(p, loop, &t, /*by_pointer=*/true);
    return;
  }
  ExpDesc e;
  if (T(p) == TK_NAME) {
    NameId name = p->ls.pos.t.v.name;
    primary(p, &e, NU_LOOP_VAR);
    if ((e.shape == SH_NAME || e.shape == SH_PARAM) && (T(p) == TK_IN || T(p) == TK_COMMA)) {
      for_targets(p, &t, name, at);
      for_in(p, loop, &t, /*by_pointer=*/false);
      return;
    }
    binop_rest(p, -1, &e, at);
  } else {
    subexpr(p, -1, &e);
  }
  emit_loop_cond(p, loop, cond_value(p, &e, at));
}

// with_header -> expr ['as' name]
//
// The name after 'as' is declared with $enter's result, and can't already be
// defined in the function. Calls $enter, and fills in with for the body's
// exits. with_at is the position of 'with'.
static void with_header(Parser* p, With* with, SrcLoc with_at) {
  SrcLoc at = p->ls.pos.t.loc;
  ExpDesc e;
  subexpr(p, -1, &e);
  // The syntax is checked before the manager's type, since an undefined name
  // followed by '=' would otherwise be reported as having no $enter.
  if (T(p) != TK_AS && T(p) != TK_COLON) {
    error_expected(p, "':'");
  }
  bool has_as = optional(p, TK_AS);
  NameId as_name = {0};
  SrcLoc as_at = {0};
  if (has_as) {
    as_name = expect_name(p, "name", &as_at);
    if (lookup_in_func(p, as_name)) {
      error_at(p, as_at, "'%s' is already defined in this function.", name_str(p, as_name));
    }
  }
  Ctx* ctx = p->ls.ctx;
  Method enter_method;
  Method exit_method;
  if (!method_materialize(p, e.type, ctx->name_Denter, at, &enter_method)) {
    error_at(p, at, "%s can't be used in 'with', because it has no $enter.", type_str(p, e.type));
  }
  if (!method_materialize(p, e.type, ctx->name_Dexit, at, &exit_method)) {
    error_at(p, at, "%s can't be used in 'with', because it has no $exit.", type_str(p, e.type));
  }
  if (method_has_star_self(p, &enter_method)) {
    check_modified_in_place(p, &e, "call $enter on", at);
  }
  if (method_has_star_self(p, &exit_method)) {
    check_modified_in_place(p, &e, "call $exit on", at);
  }
  TypeId result_type = type_info(p, enter_method.type)->Func.ret;
  if (has_as && result_type.u == TY_VOID) {
    error_at(p, as_at, "Can't use 'as' because $enter on %s has no return type.",
             type_str(p, e.type));
  }
  // The two methods can be defined in either order, so $exit's parameter is
  // checked against $enter's result here rather than at either definition.
  const TypeInfo* exit_info = type_info(p, exit_method.type);
  bool exit_takes_result = exit_info->Func.num_params == 2;
  if (exit_takes_result) {
    TypeId param = p->param_types.items[exit_info->Func.first_param + 1];
    if (result_type.u == TY_VOID) {
      error_at(p, at, "$exit on %s can't take a parameter, because $enter has no return type.",
               type_str(p, e.type));
    }
    if (param.u != result_type.u) {
      error_at(p, at, "$exit on %s takes %s, but $enter returns %s.", type_str(p, e.type),
               type_str(p, param), type_str(p, result_type));
    }
  }
  ExpDesc result;
  Ref manager = emit_with_enter(p, &e, &enter_method, &result, at);
  emit_with_begin(with, manager, &exit_method, with_at);
  Local* l = NULL;
  if (has_as) {
    l = declare_local(p, as_name, as_at, LK_WITH_AS);
    l->type = result_type;
  }
  if (has_as || exit_takes_result) {
    emit_with_result(p, with, l, &result);
  }
}

// stat -> 'if' expr ':' suite {'elif' expr ':' suite} ['else' ':' suite]
//       | 'for' [for_header] ':' suite
//       | 'with' with_header ':' suite
//       | def_stat
//       | simple_stat end
//
//
// An 'if' only ends if it has an 'else' and all of its branches end. A
// 'for' with a header might not run its body, so it only ends if it's 'for:'
// with no break.
static Flow stat(Parser* p) {
  switch (T(p)) {
    case TK_IF: {
      next(p);
      BlockId end = {IL_BLOCK_NONE};
      // The first branch's entries in the log start where the whole if's do.
      u32 if_log_start = p->assigned_log.num;
      ++p->open_ifs_or_loops;
      Flow flow = if_branch(p, &end);
      definite_assignment_branch_end(p, if_log_start, flow);
      // The number of branches that fall through to the join.
      u32 fallthroughs = flow == FLOW_FALLS_THROUGH;
      while (optional(p, TK_ELIF)) {
        u32 branch_log_start = p->assigned_log.num;
        flow = if_branch(p, &end);
        definite_assignment_branch_end(p, branch_log_start, flow);
        fallthroughs += flow == FLOW_FALLS_THROUGH;
      }
      if (optional(p, TK_ELSE)) {
        check(p, TK_COLON);
        u32 branch_log_start = p->assigned_log.num;
        flow = suite(p);
        definite_assignment_branch_end(p, branch_log_start, flow);
        fallthroughs += flow == FLOW_FALLS_THROUGH;
      } else {
        // A false last condition reaches the join without assigning anything.
        ++fallthroughs;
      }
      --p->open_ifs_or_loops;
      definite_assignment_join(p, if_log_start, fallthroughs);
      emit_if_end(p, end);
      return fallthroughs == 0 ? FLOW_ENDS : FLOW_FALLS_THROUGH;
    }
    case TK_FOR: {
      SrcLoc at = p->ls.pos.t.loc;
      next(p);
      bool forever = T(p) == TK_COLON;
      Loop loop = {.with = p->with};
      u32 loop_log_start = p->assigned_log.num;
      ++p->open_ifs_or_loops;
      emit_loop_begin(p, &loop);
      if (!forever) {
        emit_source_pos(p, at);
        for_header(p, &loop);
      }
      check(p, TK_COLON);
      Loop* outer = p->loop;
      p->loop = &loop;
      Flow flow = suite(p);
      p->loop = outer;
      bool ends = forever && !loop.has_break;
      emit_loop_end(p, &loop, flow, ends);
      --p->open_ifs_or_loops;
      definite_assignment_loop_end(p, loop_log_start);
      return ends ? FLOW_ENDS : FLOW_FALLS_THROUGH;
    }
    case TK_WITH: {
      SrcLoc at = p->ls.pos.t.loc;
      next(p);
      With with = {.outer = p->with};
      with_header(p, &with, at);
      check(p, TK_COLON);
      p->with = &with;
      Flow flow = suite(p);
      p->with = with.outer;
      if (flow == FLOW_FALLS_THROUGH) {
        emit_with_exit(p, &with);
      }
      return flow;
    }
    case TK_DEF:
      def_stat(p, /*toplevel=*/false);
      return FLOW_FALLS_THROUGH;
    default: {
      Flow flow = simple_stat_flow(T(p));
      simple_stat(p);
      end_of_stat(p);
      return flow;
    }
  }
}

// Top level

// struct_body -> INDENT field {field} DEDENT
// field       -> ['own'] typespec name ['=' expr] end
//
// Fields are laid out as in C. A field whose layout isn't known makes the
// whole struct's layout unknown. Defaults have to be constants, so that a
// struct's initial value can be a constant image.
static void struct_body(Parser* p, TypeId st) {
  if (T(p) != TK_INDENT) {
    error_expected(p, "an indented block of fields");
  }
  next(p);
  p->body_fields.num = 0;
  *vec_push(p->ls.ctx, &p->incomplete) = st;
  u32 size = 0;
  u32 align = 1;
  // Only instances of a generic struct are laid out, even if none of its
  // fields depend on its type parameters.
  bool known = !type_is_generic(p, st);
  bool has_image = false;
  bool is_owning = false;
  emit_struct_image_begin(p);
  for (;;) {
    bool is_own = optional(p, TK_OWN);
    SrcLoc type_at = p->ls.pos.t.loc;
    TypeId t = typespec(p);
    if (is_own && !type_is_pointer(p, t)) {
      error_at(p, type_at, "Only pointer fields can be own.");
    }
    is_owning |= is_own || type_is_owning(p, t);
    // A field contains the struct, directly or in an array, if its type is
    // either:
    // - the struct itself, as in `struct Node: [2]Node children`, or
    // - for a generic struct, a dependent instance of it, as in
    //   `struct Node{T}: Node{T} next` or `Node{*T} next`. A concrete one,
    //   like Node{int}, is already an error, because Node has no fields yet.
    // Containing it through another struct's field, or through a type
    // argument, is found when that instance's fields are filled in.
    TypeId inner = type_strip_arrays(p, t);
    if (inner.u == st.u ||
        (type_is_instance(p, inner) && type_info(p, inner)->Inst.generic.u == st.u)) {
      error_at(p, type_at, "'%s' can't contain itself.", name_str(p, type_info(p, st)->St.name));
    }
    NameId name = p->ls.pos.t.v.name;
    SrcLoc name_at = p->ls.pos.t.loc;
    check_name(p, "field name");
    for (u32 i = 0; i < p->body_fields.num; ++i) {
      if (p->body_fields.items[i].name.u == name.u) {
        error_at(p, name_at, "Duplicate struct field name '%s'.", name_str(p, name));
      }
    }
    known = known && type_has_layout(p, t);
    u32 offset = 0;
    if (known) {
      offset = struct_place_field(p, t, &size, &align, type_at);
      has_image |= emit_field_image(p, t, offset, size);
    }
    if (optional(p, TK_EQ)) {
      SrcLoc value_at = p->ls.pos.t.loc;
      if (type_is_generic(p, st)) {
        error_at(p, value_at, "Fields of generic structs can't have defaults.");
      }
      ExpDesc v;
      p->const_context = true;
      expr_expect(p, t, &v);
      p->const_context = false;
      check_assign(p, t, &v, value_at);
      if (!exp_is_const(&v)) {
        error_at(p, value_at, "Expected a constant expression.");
      }
      if (known) {
        emit_field_default(p, t, &v, offset);
        has_image = true;
      }
    }
    *vec_push(p->ls.ctx, &p->body_fields) = (Field){name, t, offset};
    end_of_stat(p);
    if (block_follow(T(p))) {
      break;
    }
  }
  check(p, TK_DEDENT);
  --p->incomplete.num;
  TypeInfo* info = type_info(p, st);
  info->is_owning = is_owning;
  info->St.first_field = p->fields.num;
  info->St.num_fields = p->body_fields.num;
  for (u32 i = 0; i < p->body_fields.num; ++i) {
    *vec_push(p->ls.ctx, &p->fields) = p->body_fields.items[i];
  }
  if (known) {
    size = align_up(size, align);
    struct_add_agg(p, st, size, align);
    if (has_image) {
      emit_struct_image(p, info, size, align);
    }
  }
}

// receiver -> TypeName [typeparams] | builtin
//           | '[' ']' TypeName | '{' TypeName '}' TypeName
//
// Methods can only be defined in the receiver type's own module, so the
// receiver is never module.Type. There's no specialization, so the type
// arguments of a generic receiver are always new type parameters. There are
// no methods on pointers, because '.' auto-dereferences, and so p.f() would be
// ambiguous.
static TypeId receiver_param(Parser* p, u32 position) {
  if (is_type_start(T(p)) && T(p) != TK_TYPEPARAM) {
    error_at(p, p->ls.pos.t.loc, "Methods can't be defined for specific type arguments.");
  }
  return typeparam(p, position);
}

// Returns the type that the method is recorded under. self_type is set to
// the type of self, which for a generic receiver is the instance with the
// receiver's own type parameters as its arguments.
static TypeId receiver(Parser* p, TypeId* self_type) {
  SrcLoc at = p->ls.pos.t.loc;
  switch (T(p)) {
    case TK_TYPENAME: {
      TypeId t = check_type_name(p);
      next(p);
      if (T(p) != TK_LBRACE) {
        check_type_args_follow(p, t, at);
        *self_type = t;
        return t;
      }
      SrcLoc brace = p->ls.pos.t.loc;
      next(p);
      TypeId args[MAX_TYPE_PARAMS];
      u32 num_params = 0;
      for (;;) {
        args[num_params] = receiver_param(p, num_params);
        ++num_params;
        if (!optional(p, TK_COMMA)) {
          break;
        }
      }
      check_match(p, TK_RBRACE, TK_LBRACE, brace);
      check_type_arg_count(p, t, num_params, brace);
      *self_type = type_instance(p, t, args, at);
      return t;
    }
    case TK_LSQUARE:
      error_at(p, at, "Methods can't be defined on arrays.");
    case TK_STAR:
      error_at(p, at, "Methods can't be defined on pointer types.");
    case TK_NAME:
      error_at(p, at, "Methods can only be defined in the type's own module.");
    case TK_STR:
      next(p);
      *self_type = ty_str;
      return ty_str;
    default:
      if (is_builtin_type(T(p))) {
        error_at(p, at, "Methods can't be defined on %s.", tok_kind_name(T(p)));
      }
      error_expected(p, "type to define methods on");
  }
}

// method_def -> 'on' receiver ('def' func_head funcdef | 'foreign' foreign_decl)
static void method_def(Parser* p) {
  lex_mark(&p->ls, &p->method_mark);
  next(p);  // 'on'
  p->receiver = receiver(p, &p->self_type);
  if (optional(p, TK_FOREIGN)) {
    foreign_decl(p, /*is_method=*/true);
  } else {
    check(p, TK_DEF);
    TypeId ret;
    NameId name;
    SrcLoc name_at;
    func_head(p, /*is_stat=*/false, /*allow_protocol=*/true, &ret, &name, &name_at);
    funcdef(p, /*is_method=*/true, ret, name, name_at);
  }
  p->type_params = 0;
}

// Parses the method of method_instances[idx] again, with its instance's type
// arguments bound to the receiver's type parameters, so that its body is
// checked with concrete types. It's done between top-level items, where
// nothing is in scope, so only the module and the lexer's position have to be
// saved. The method is parsed in its own module, so that its body sees that
// module's globals, as when it was defined.
static void instantiate_method(Parser* p, u32 idx) {
  ASSERT(p->num_locals == 0 && p->func_depth == 0 && p->type_params == 0 &&
         !p->instantiating_method);
  const MethodInstance* mi = &p->method_instances.items[idx];
  const MethodDef* def = &p->method_defs.items[p->methods.items[mi->method].def];
  type_copy_args(p, mi->inst, p->inst_args);
  Module* mod = p->mod;
  FileBuf src = p->ls.src;
  LexPos pos;
  lex_mark(&p->ls, &pos);
  p->inst_global_vars_end = def->num_global_vars;
  p->inst_global_consts_end = def->num_global_consts;
  p->mod = def->mod;
  p->ls.src = def->mod->src;
  lex_rewind(&p->ls, &def->mark);
  p->instantiating_method = true;
  method_def(p);
  p->instantiating_method = false;
  p->mod = mod;
  p->ls.src = src;
  lex_rewind(&p->ls, &pos);
}

// Instantiates the methods that have been called on new instances. Calls in
// the instantiated bodies add more, which are instantiated by the same loop.
static void instantiate_queued(Parser* p) {
  for (; p->num_instantiated < p->method_instances.num; ++p->num_instantiated) {
    u32 method = p->method_instances.items[p->num_instantiated].method;
    if (!p->methods.items[method].is_foreign) {
      instantiate_method(p, p->num_instantiated);
    }
  }
}

// toplevel_stat -> def_stat
//                | method_def
//                | 'struct' TypeName [typeparams] ':' struct_body
//                | 'foreign' funcsig end
//                | decl_or_expr_stat end    (declarations and assignments)
static void toplevel_stat(Parser* p) {
  switch (T(p)) {
    case TK_DEF:
      def_stat(p, /*toplevel=*/true);
      return;
    case TK_ON:
      method_def(p);
      return;
    case TK_STRUCT: {
      next(p);
      // str is a keyword, so the prelude's definition of it fills in TY_STR's
      // entry, and isn't declared, since keywords are never looked up.
      bool is_str = T(p) == TK_STR && p->mod == p->ls.ctx->modules.items[MODULE_PRELUDE];
      if (T(p) != TK_TYPENAME && !is_str) {
        error_expected(p, "struct name (a TypeName)");
      }
      NameId name = is_str ? lex_intern_safe(p->ls.ctx, "str") : p->ls.pos.t.v.name;
      SrcLoc at = p->ls.pos.t.loc;
      next(p);
      u32 num_type_params = 0;
      if (T(p) == TK_LBRACE) {
        num_type_params = typeparams(p);
      }
      // The layout isn't known until the body ends, so the struct can only
      // refer to itself through pointers.
      TypeInfo info = {.kind = TYPE_STRUCT,
                       .agg = {AGG_NONE},
                       .image = {DATA_NONE},
                       .St = {.name = name, .module = (u16)p->mod->index}};
      if (num_type_params) {
        info.kind = TYPE_GENERIC;
        info.Gen.num_type_params = (u16)num_type_params;
      }
      TypeId st;
      if (is_str) {
        st = ty_str;
        ASSERT(type_info(p, st)->kind == TYPE_NONE && !p->type_params);
        info.ptr = type_info(p, st)->ptr;
        *type_info(p, st) = info;
      } else {
        st = (TypeId){p->types.num};
        *vec_push(p->ls.ctx, &p->types) = info;
        declare_definition(p, name, at, GK_TYPE | (st.u << GLOBAL_KIND_BITS));
        if (p->mod->index == MODULE_PRELUDE) {
          prelude_type_declared(p, name, st);
        }
      }
      check(p, TK_COLON);
      struct_body(p, st);
      p->type_params = 0;
      if (is_str) {
        p->str_data_offset = str_field_offset(p, p->ls.ctx->name__data);
        p->str_len_offset = str_field_offset(p, p->ls.ctx->name__len);
      }
      return;
    }
    case TK_FOREIGN:
      next(p);
      foreign_decl(p, /*is_method=*/false);
      return;
    case TK_IMPORT:
      error_at(p, p->ls.pos.t.loc, "Imports must come before other declarations.");
    default:
      decl_or_expr_stat(p, /*toplevel=*/true);
      end_of_stat(p);
      return;
  }
}

// Modules

// Returns len zero bytes followed by LEX_PADDING more in Parser.module_name,
// because interning reads past the end. It's only valid until the next call.
static u8* module_name_buf(Ctx* ctx, Parser* p, u32 len) {
  p->module_name.num = 0;
  vec_reserve(ctx, &p->module_name, len + LEX_PADDING);
  memset(p->module_name.items, 0, len + LEX_PADDING);
  return p->module_name.items;
}

// Adds a module to ctx. Its source isn't set yet, and it can't be imported
// until it's added to Ctx.module_ids.
static Module* module_new(Ctx* ctx, NameId name) {
  Module* m = (Module*)ctx_calloc(ctx, 1, sizeof(Module));
  *vec_push(ctx, &ctx->modules) = m;
  m->name = name;
  m->index = ctx->modules.num - 1;
  m->loading = true;
  namemap_init(ctx, &m->imports, 16);
  return m;
}

// Returns len bytes for a filename, plus one for the terminating NUL.
static char* filename_new(Ctx* ctx, size_t len) {
  return (char*)ctx_realloc(ctx, NULL, len + 1);
}

// Reads m's source from filename, which m takes ownership of. Returns false if
// it can't be read.
static bool module_read(Ctx* ctx, Module* m, char* filename) {
  m->src.filename = filename;
  size_t size;
  u8* buf = ctx->load_file(ctx->user, filename, &size);
  if (!buf) {
    return false;
  }
  m->src.buf = buf;
  m->src.end = buf + size;
  // Most of the cost of growing a large table is page faults, so it starts
  // with room for a global every 64 bytes of source. A large calloc() gets
  // pages that the OS has already zeroed, so the pages that are never used
  // aren't touched.
  u32 cap = MIN_GLOBALS;
  while (cap < size / 32) {
    cap *= 2;
  }
  namemap_init(ctx, &m->globals, cap);
  return true;
}

// Parses m, and then returns p to where it was. Imports are before anything
// else in a file, so p has no other state that could be seen or changed by
// parsing m.
static void parse_import(Parser* p, Module* m) {
  ASSERT(p->num_locals == 0 && p->func_depth == 0 && p->type_params == 0 &&
         p->ls.pos.interp_sp == 0);
  Module* mod = p->mod;
  FileBuf src = p->ls.src;
  LexPos pos = p->ls.pos;
  p->mod = m;
  lex_init(&p->ls, p->ls.ctx, &m->src);
  parse_module(p);
  m->loading = false;
  p->mod = mod;
  p->ls.src = src;
  p->ls.pos = pos;
}

// Reports an import of ctx->modules.items[idx], which is still loading.
NORETURN static void error_import_cycle(Parser* p, u32 idx, SrcLoc at) {
  // The modules that are loading are the chain of imports that led here, and
  // they're in Ctx.modules in the same order.
  Ctx* ctx = p->ls.ctx;
  char chain[1000];
  size_t len = 0;
  for (u32 i = idx; i < ctx->modules.num && len < sizeof(chain); ++i) {
    const Module* m = ctx->modules.items[i];
    if (m->loading) {
      const Name* n = lex_name(ctx, m->name);
      len += (size_t)snprintf(chain + len, sizeof(chain) - len, "%.*s -> ", (int)n->len,
                              (const char*)n->str);
    }
  }
  error_at(p, at, "Import cycle: %s%s.", chain, name_str(p, ctx->modules.items[idx]->name));
}

// Returns the index in Ctx.modules of the module that path[0..len) names,
// relative to the current module's directory, and loads and parses it if it's
// new. at is the path's location, for errors.
static u32 import_module(Parser* p, const u8* path, u32 len, SrcLoc at) {
  Ctx* ctx = p->ls.ctx;
  const char* err = path_import_is_invalid(path, len);
  if (err) {
    error_at(p, at, "%s", err);
  }
  const Name* from = lex_name(ctx, p->mod->name);
  u32 dir = path_dir_len(from->str, from->len);
  u32 name_len = dir + len;
  u8* name_buf = module_name_buf(ctx, p, name_len);
  memcpy(name_buf, from->str, dir);
  memcpy(name_buf + dir, path, len);
  u32 joined_len = name_len;
  name_len = path_normalize(name_buf, name_len);
  memset(name_buf + name_len, 0, joined_len - name_len);
  // The prelude's symbols are prefixed with its name, as an imported
  // module's are.
  if (name_len == strlen("prelude") && memcmp(name_buf, "prelude", name_len) == 0) {
    error_at(p, at, "A module can't be named 'prelude'.");
  }
  NameId name = lex_intern_copy(ctx, name_buf, name_len);
  const u32* idx = namemap_find(&ctx->module_ids, name);
  // TypeInfo stores a struct's module in 16 bits.
  if (!idx && ctx->modules.num > UINT16_MAX) {
    error_at(p, at, "Too many modules.");
  }
  if (idx) {
    if (ctx->modules.items[*idx]->loading) {
      error_import_cycle(p, *idx, at);
    }
    return *idx;
  }
  Module* m = module_new(ctx, name);
  namemap_set(ctx, &ctx->module_ids, name, m->index);
  // Modules that m imports are added after it.
  u32 m_idx = ctx->modules.num - 1;
  // Files are found relative to the root module's directory.
  const char* root = ctx->modules.items[MODULE_ROOT]->src.filename;
  u32 root_dir = path_dir_len((const u8*)root, (u32)strlen(root));
  char* filename = filename_new(ctx, root_dir + name_len + strlen(".luv"));
  memcpy(filename, root, root_dir);
  memcpy(filename + root_dir, name_buf, name_len);
  memcpy(filename + root_dir + name_len, ".luv", sizeof(".luv"));
  if (!module_read(ctx, m, filename)) {
    error_at(p, at, "Couldn't open import, looking for '%s'.", filename);
  }
  parse_import(p, m);
  return m_idx;
}

// module -> {import} {toplevel_stat} EOS
// import -> 'import' STRING ['as' name] end
static void parse_module(Parser* p) {
  next(p);
  while (optional(p, TK_IMPORT)) {
    // Escaped strings are decoded into Ctx.strbytes, which isn't padded for
    // lex_intern_padded(), and a module name has no reason to contain
    // escapes. This also means that a path can't contain '\', so it always
    // uses '/'.
    if (T(p) != TK_STRING || (p->ls.pos.t.flags & TF_ESCAPED)) {
      error_expected(p, "quoted module name");
    }
    u32 len;
    const u8* s = lex_str(&p->ls, &p->ls.pos.t, &len);
    SrcLoc path_at = p->ls.pos.t.loc;
    u32 idx = import_module(p, s, len, path_at);
    // The module is bound to the last component of its path.
    u32 base = path_dir_len(s, len);
    NameId name = lex_intern_padded(p->ls.ctx, s + base, len - base);
    next(p);
    if (optional(p, TK_AS)) {
      SrcLoc at;
      name = expect_name(p, "module alias", &at);
    } else if (name_of(p, name)->kind != TK_NAME) {
      error_at(p, path_at, "Module name '%.*s' is a keyword.", (int)(len - base),
               (const char*)s + base);
    }
    declare_global(p, name, GK_MODULE);
    namemap_set(p->ls.ctx, &p->mod->imports, name, idx);
    end_of_stat(p);
  }
  while (T(p) != TK_EOS) {
    toplevel_stat(p);
    instantiate_queued(p);
  }
}

static void prelude_load(Ctx* ctx, Parser* p) {
  ASSERT(ctx->modules.num == MODULE_PRELUDE);
  static const char* const builtins[] = {
      "copy",
      "hash",
      "len",
      "max",
      "min",
      "move",
      "new",
      "range",
      "_alloc_uninit",
      "_alloc_zeroed",
      "_debug_str",
      "_arena_get_current",
      "_arena_set_current",
  };
  // It isn't in Ctx.module_ids, so it can't be imported.
  Module* m = module_new(ctx, lex_intern_safe(ctx, "prelude"));
  const char prelude_filename[] = "<prelude>";
  char* filename = filename_new(ctx, strlen(prelude_filename));
  memcpy(filename, prelude_filename, sizeof(prelude_filename));
  m->src = (FileBuf){filename, prelude_src, prelude_src + PRELUDE_LEN};
  namemap_init(ctx, &m->globals, MIN_GLOBALS);
  p->mod = m;
  // The builtins are globals of the prelude, so that its own functions can
  // call them.
  for (u32 i = 0; i < COUNTOF(builtins); ++i) {
    declare_global(p, lex_intern_safe(ctx, builtins[i]), GK_BUILTIN);
  }
  lex_init(&p->ls, ctx, &m->src);
  parse_module(p);
  m->loading = false;
  u32 end = ctx->names.num;
  p->prelude_globals = (GlobalInfo*)ctx_realloc(ctx, NULL, end * sizeof(GlobalInfo));
  for (u32 i = 0; i < end; ++i) {
    p->prelude_globals[i] = module_global_info(m, (NameId){i});
  }
  ASSERT(p->list_generic.u && p->untyped_list.u && p->slice_generic.u && p->mutslice_generic.u &&
         p->str_builder.u && p->scratch.u);
  p->prelude_name_end = end;
}

// Undoes the file's bindings and frees the Parser.
static void parse_end(Parser* p) {
  pop_locals(p, 0);
  emit_parser_free(p);
  free(p->module_name.items);
  free(p->prelude_globals);
  free(p->assigned_log.items);
  free(p->global_consts.items);
  free(p->global_vars.items);
  free(p->global_funcs.items);
  free(p->types.items);
  free(p->param_types.items);
  free(p->pending_params.items);
  free(p->fields.items);
  free(p->body_fields.items);
  free(p->instance_args.items);
  free(p->incomplete.items);
  free(p->methods.items);
  hashtable_free(&p->array_types);
  hashtable_free(&p->instances);
  hashtable_free(&p->func_types);
  hashtable_free(&p->method_index);
  free(p->method_instances.items);
  free(p->method_defs.items);
  hashtable_free(&p->method_instance_index);
  free(p);
}

void PARSE_FILE(Ctx* ctx, const char* path) {
  ASSERT(ctx->modules.num == 0);
  // The Parser isn't a local, so that it's still valid after a longjmp. All of
  // its fields start as zero, including those that are freed by parse_end().
  Parser* p = (Parser*)ctx_calloc(ctx, 1, sizeof(Parser));
  // Names are shared by all files parsed with ctx, so this file's bindings
  // are undone at the end, including after an error.
  jmp_buf* outer = ctx->on_error;
  jmp_buf jb;
  ctx->on_error = &jb;
  if (setjmp(jb)) {
    parse_end(p);
    ctx->on_error = outer;
    longjmp(*outer, 1);
  }
  vec_reserve(ctx, &p->types, INITIAL_TYPES);
  memset(p->types.items, 0, TY_NUM_FIXED * sizeof(TypeInfo));
  p->types.num = TY_NUM_FIXED;
  vec_reserve(ctx, &p->param_types, INITIAL_TYPES);
  vec_reserve(ctx, &p->pending_params, 64);
  hashtable_init(ctx, &p->array_types, 64);
  hashtable_init(ctx, &p->method_index, 64);
  hashtable_init(ctx, &p->instances, 64);
  hashtable_init(ctx, &p->method_instance_index, 64);
  hashtable_init(ctx, &p->func_types, 64);
  emit_parser_init(ctx, p);
  prelude_load(ctx, p);
  // The root module's canonical name is its file name, without the directory
  // or .luv.
  u32 len;
  const char* name = path_stem(path, &len);
  u8* name_buf = module_name_buf(ctx, p, len);
  memcpy(name_buf, name, len);
  p->mod = module_new(ctx, lex_intern_copy(ctx, name_buf, len));
  namemap_set(ctx, &ctx->module_ids, p->mod->name, p->mod->index);
  size_t path_len = strlen(path);
  char* filename = filename_new(ctx, path_len);
  memcpy(filename, path, path_len + 1);
  if (!module_read(ctx, p->mod, filename)) {
    ctx_error(ctx, filename, NULL, (SrcLoc){0}, "Couldn't open '%s'.", filename);
  }
  lex_init(&p->ls, ctx, &p->mod->src);
  parse_module(p);
  p->mod->loading = false;
  parse_end(p);
  ctx->on_error = outer;
}
