#include "luvr.h"

#include "prelude.h"

// This file is compiled twice, by parser_check.c with EMIT 0 and by
// parser_emit.c with EMIT 1.
#if !defined(EMIT)
#  error "parser.c is only compiled through parser_check.c or parser_emit.c"
#endif
#if EMIT
#  define PARSE_FILE parse_file_emit
#else
#  define PARSE_FILE parse_file
#endif

#if !EMIT && COMPILER_CLANG
// Helpers that only emit have #if EMIT bodies, so their parameters are unused
// in the checking build.
#  pragma clang diagnostic ignored "-Wunused-parameter"
#endif

typedef union ConstValue ConstValue;
typedef struct DictPair DictPair;
typedef struct ExpDesc ExpDesc;
typedef struct Field Field;
typedef struct ForIter ForIter;
typedef struct GlobalFunc GlobalFunc;
typedef struct GlobalVar GlobalVar;
typedef struct Local Local;
typedef struct LogicalJoin LogicalJoin;
typedef struct Loop Loop;
typedef struct Method Method;
typedef struct MethodDef MethodDef;
typedef struct MethodInstance MethodInstance;
typedef struct NamedConst NamedConst;
typedef struct Parser Parser;
typedef struct Targets Targets;
typedef struct TypeId TypeId;
typedef struct TypeInfo TypeInfo;
typedef struct With With;

// Types are compared by index. u is a FixedType, or for types that are
// created while parsing, an index >= TY_NUM_FIXED in Parser.types. Either
// one has TY_DEPENDENT set if it's a dependent type.
struct TypeId {
  u32 u;
};

// A type parameter is a single capital letter.
#define MAX_TYPE_PARAMS 26

// Filling in an instance's fields can make other instances, whose fields are
// filled in first. This many at once means that it doesn't end, as in
// `struct Node{T}: *Node{*T} next`, where Node{int} needs Node{*int}, which
// needs Node{**int}, and so on.
#define MAX_INSTANCE_DEPTH 64

typedef enum FixedType {
  TY_UNKNOWN,        // Not inferred yet. Checks against it always pass.
  TY_UNTYPED_INT,    // An integer constant that hasn't been given a type yet.
  TY_UNTYPED_FLOAT,  // Similarly, a float constant.
  TY_VOID,           // The return type of a function without one.
  TY_BOOL,
  TY_STR,
  TY_NULL,  // The type of `null`, which can be assigned to any pointer.
  // Integer types are contiguous, from TY_FIRST_INT to TY_LAST_INT.
  TY_I8,
  TY_I16,
  TY_I32,
  TY_I64,
  TY_U8,
  TY_U16,
  TY_U32,
  TY_U64,
  TY_F32,
  TY_F64,
  TY_CODEPOINT,
  // The type parameters, by their position in their list, from
  // TY_FIRST_TYPE_PARAM to TY_LAST_TYPE_PARAM. Their TypeIds always have
  // TY_DEPENDENT set.
  TY_FIRST_TYPE_PARAM,
  TY_LAST_TYPE_PARAM = TY_FIRST_TYPE_PARAM + MAX_TYPE_PARAMS - 1,
  TY_NUM_FIXED,  // TypeIds from here on are created while parsing.
  TY_FIRST_INT = TY_I8,
  TY_LAST_INT = TY_U64,
} FixedType;

// Dependent types are type parameters, and types made from them. They're
// only in the definitions of generic structs and methods, and a generic is
// only checked when it's instantiated with concrete types. Until then
// nothing is known about what a type parameter will be, so every check of a
// dependent type passes: a value of one can be assigned or converted to and
// from any type, used with any operator or as a condition, cast, indexed,
// iterated, and can have any field or method. Checks that don't depend on
// the type still apply, such as undefined names, or assigning to a
// parameter. Dependent types have no layout, and generic definitions aren't
// emitted. The flag is in the TypeId so that checks don't need to load the
// TypeInfo.
#define TY_DEPENDENT 0x80000000u

static const TypeId ty_unknown = {TY_UNKNOWN};
static const TypeId ty_untyped_int = {TY_UNTYPED_INT};
static const TypeId ty_untyped_float = {TY_UNTYPED_FLOAT};
static const TypeId ty_void = {TY_VOID};
static const TypeId ty_bool = {TY_BOOL};
static const TypeId ty_str = {TY_STR};
static const TypeId ty_null = {TY_NULL};
static const TypeId ty_i8 = {TY_I8};
static const TypeId ty_i16 = {TY_I16};
static const TypeId ty_i32 = {TY_I32};
static const TypeId ty_i64 = {TY_I64};
static const TypeId ty_u8 = {TY_U8};
static const TypeId ty_u16 = {TY_U16};
static const TypeId ty_u32 = {TY_U32};
static const TypeId ty_u64 = {TY_U64};
static const TypeId ty_f32 = {TY_F32};
static const TypeId ty_f64 = {TY_F64};
static const TypeId ty_codepoint = {TY_CODEPOINT};

// Locals that can be in scope at once, including those of enclosing functions.
#define MAX_LOCALS 1024

// The emitting build keeps a call's argument refs on the C stack while they're
// parsed.
#define MAX_CALL_ARGS 64

typedef enum LocalKind {
  LK_VAR,
  LK_PARAM,
  // Named in a 'global' statement, so assignments in this function go to the
  // global rather than declaring a local.
  LK_GLOBAL,
  // A nested function's capture of an enclosing function's variable, as a
  // copy made at the definition, or as the variable itself.
  LK_CAPTURE_VALUE,
  LK_CAPTURE_REF,
  LK_FUNC,     // a nested function's name
  LK_WITH_AS,  // the name after 'as' in a 'with', which holds __enter__'s result
  // The kinds that need special handling when a name is used are last, so
  // that one comparison finds them.
  LK_CONST,
  // Set in the kind of an enclosing function's variable while a nested
  // function's body is parsed, so that it's only visible through a capture.
  LK_HIDDEN = 8,
} LocalKind;
static_assert(LK_CONST < LK_HIDDEN, "LocalKind values must be below LK_HIDDEN");

// Untyped integer constants need more than 64 bits so that every value of
// every integer type fits, as well as intermediates like (1 << 64) - 1.
#if defined(__SIZEOF_INT128__)
typedef __int128 ConstInt;
typedef unsigned __int128 ConstUInt;
#else
#  error "ConstInt needs an implementation without __int128"
#endif

// The value of a constant, which is chosen by its type.
union ConstValue {
  ConstInt i;
  double f;
  bool b;
};

// The FixedTypes' entries in Parser.types are TYPE_NONE, except for str, which
// the prelude defines as a struct.
typedef enum TypeKind {
  TYPE_NONE,
  TYPE_FUNC,
  TYPE_PTR,
  // An ordinary struct, or an instance of a generic one, like Pair{int, str}
  // or Pair{T, int}. Both are structs, so they're next to each other for
  // type_is_struct(). An instance with a dependent argument, like
  // Pair{T, int}, is dependent itself, and has no fields.
  TYPE_STRUCT,
  TYPE_INSTANCE,
  // A generic struct's definition, like `struct Pair{A, B}`. It isn't a type
  // that values can have, only the source of its instances, and its fields'
  // types can be dependent.
  TYPE_GENERIC,
  TYPE_ARRAY,
} TypeKind;

// A type that's created while parsing. Pointer types are interned through
// `ptr`, and fixed-size arrays and function types through Parser.array_types
// and Parser.func_types, so that they can be compared by index. Each struct
// definition creates one type.
struct TypeInfo {
  u8 kind;  // TypeKind
  // For TYPE_STRUCT and TYPE_INSTANCE, whether it has an own field or
  // contains an owning type. A generic's flag only covers its own fields and
  // the fields whose types don't depend on its type parameters. Its instances
  // start from it and add the rest.
  bool is_owning;
  TypeId ptr;  // *T for this T, or TY_UNKNOWN if it hasn't been created yet
  // For TYPE_STRUCT, TYPE_INSTANCE and TYPE_ARRAY. A struct's agg.u is
  // AGG_NONE if its layout isn't known (see type_has_layout()). An array's is
  // added by type_agg() when it's first needed. Function types all have the
  // same layout, so they share Parser.func_agg.
  AggId agg;
  // The initial value, or DATA_NONE if it's all zeros. Only set when EMIT. An
  // array only has one when its elements are structs with defaults, and it's
  // added along with its agg.
  DataId image;
  // The rest depends on the kind. St, Inst and Gen all start with
  // first_field and num_fields, so code that only needs a struct's fields
  // reads them from St, whichever of the three it is. St and Gen also share
  // name and module, the index of the module that defines them in
  // Ctx.modules. The members are capitalized so that a union member is easy to
  // tell from a field where it's used.
  union {
    struct {
      TypeId ret;
      u32 first_param;  // in Parser.param_types
      u32 num_params;
    } Func;
    struct {
      TypeId pointee;
    } Ptr;
    struct {
      u32 first_field;  // in Parser.fields
      // The fields' offsets are only set if the layout is known.
      u32 num_fields;
      NameId name;
      u16 module;
    } St;
    struct {
      u32 first_field;
      u32 num_fields;
      TypeId generic;  // an instance's name is its generic's
      u32 first_arg;   // in Parser.instance_args
    } Inst;
    struct {
      u32 first_field;
      u32 num_fields;
      NameId name;
      u16 module;
      u16 num_type_params;
    } Gen;
    struct {
      TypeId elem;
      u32 count;
    } Arr;
  };
};

// A struct's field. The offset is only set if the struct's layout is known.
struct Field {
  NameId name;
  TypeId type;
  u32 offset;
};

// A named constant's value, which is kept apart from Local and Module.globals
// to reduce unnecessarily large searches.
struct NamedConst {
  TypeId type;
  union {
    ConstValue cv;  // a scalar
#if EMIT
    DataId data;  // an aggregate's image
#endif
  };
};

// A top-level function.
struct GlobalFunc {
  TypeId type;
  bool is_foreign;
#if EMIT
  SymId sym;
#endif
};

#define FUNC_NO_SYM UINT32_MAX

// A method of a struct. receiver is the struct, not self's pointer type.
// Static methods don't have self. Its sym.u is FUNC_NO_SYM for foreign
// methods, which don't have symbols yet, and for methods of generic structs,
// whose instances each have their own.
struct Method {
  TypeId receiver;
  NameId name;
  TypeId type;
  bool has_self;
  bool is_foreign;
  u32 def;  // in Parser.method_defs, for methods of generic structs
#if EMIT
  SymId sym;
#endif
};

// Where a method of a generic struct is defined, so that it can be parsed
// again for each instance: its 'on' in mod. num_global_vars and
// num_global_consts are how many of each existed then. Those defined later
// are hidden when it's instantiated. This is kept apart from Method only for
// speed: a Method is copied for each call, so it's kept small.
struct MethodDef {
  Module* mod;
  LexPos mark;
  u32 num_global_vars;
  u32 num_global_consts;
};

// A method of a generic struct, for one instance of the struct. type is the
// method's type with the instance's type arguments substituted.
struct MethodInstance {
  u32 method;  // in Parser.methods
  TypeId inst;
  TypeId type;
  // Where the instance was first used, for errors in its body. When that use
  // is in the body of another instance, this is the other instance's use
  // instead, so that it's never inside a generic body.
  const Module* used_mod;
  SrcLoc used_at;
#if EMIT
  SymId sym;
#endif
};

// A module's global variable. data is its storage.
struct GlobalVar {
  TypeId type;
#if EMIT
  DataId data;
#endif
};

// A parameter or local variable of the function being parsed, or of one that
// encloses it.
struct Local {
  NameId name;
  TypeId type;
  u8 kind;  // LocalKind
  // For LK_FUNC, whether the function has a 'uses' list.
  bool has_captures;
  // For LK_PARAM, whether it's a method's self that isn't *self. It's a
  // pointer to the caller's receiver rather than a copy, so it can't be
  // moved out of.
  bool is_value_self;
#if EMIT
  // A parameter is a value, so it doesn't need a slot.
  union {
    SlotId slot;  // LK_VAR and LK_WITH_AS
    Ref ref;      // LK_PARAM
    u32 offset;   // LK_CAPTURE_VALUE and LK_CAPTURE_REF, in the capture block
    struct {      // LK_FUNC
      SymId sym;
      // An LK_FUNC local is either a nested function's definition, in the
      // function that defines it, or a capture of it by another nested
      // function. A call to it passes its capture block if it has one. For
      // example:
      //
      //     def int main():
      //         cutoff = 20
      //         def bool h(int x) uses cutoff:
      //             return x < cutoff
      //         def sub() uses h:
      //             print h(25)
      //
      // In main, h is the definition, and capture_block is h's block, which
      // is a slot of main holding cutoff.
      //
      // In sub, h is a capture. h's block is in main's frame, so its address
      // is stored in sub's own capture block at block_offset.
      //
      // Either one is CAPTURE_BLOCK_NONE if the function doesn't capture
      // anything.
      union {
        SlotId capture_block;  // is_definition
        u32 block_offset;      // !is_definition
      };
      bool is_definition;
    };
  };
#endif
  // The Name's binding before this was declared. It's restored when the
  // function ends.
  Local* shadowed;
};

#define CAPTURE_BLOCK_NONE UINT32_MAX

typedef enum GlobalKind {
  GK_NONE,
  GK_VAR,
  GK_FUNC,
  GK_TYPE,
  GK_MODULE,
  GK_CONST,
  // Only in Parser.prelude_globals, for functions that the compiler
  // implements, such as len.
  GK_BUILTIN,
} GlobalKind;

// GlobalInfo is a GlobalKind in the low bits. The higher bits are the index of
// the value in Parser.global_consts for GK_CONST, in Parser.global_funcs for
// GK_FUNC, and in Parser.global_vars for GK_VAR. For GK_TYPE, they're the
// TypeId.
#define GLOBAL_KIND_BITS 3
#define GLOBAL_KIND_MASK ((1u << GLOBAL_KIND_BITS) - 1)

// Initial capacity of Parser.types and Parser.param_types, so that they don't
// need to grow for small programs.
#define INITIAL_TYPES 1024

// Minimum size of Module.globals. It must be a power of 2.
#define MIN_GLOBALS 64

struct Parser {
  LexState ls;
  Module* mod;
  Local locals[MAX_LOCALS];
  NamedConst local_consts[MAX_LOCALS];  // for LK_CONST locals, by index in locals
  VEC(NamedConst) global_consts;
  VEC(GlobalFunc) global_funcs;
  VEC(GlobalVar) global_vars;
  VEC(TypeInfo) types;  // by TypeId, with unused entries for the FixedTypes
  // The parameter types of every function type in Parser.func_types, found
  // through TypeInfo.Func.first_param.
  VEC(TypeId) param_types;
  // The parameter types of the function types whose parameters are being
  // parsed, before they're interned by type_func(). Function types can nest,
  // so it's a stack.
  VEC(TypeId) pending_params;
  VEC(Field) fields;
  // The fields of the struct whose body is being parsed. They're added to
  // fields when the body ends, because instances made while parsing it add
  // their fields too.
  VEC(Field) body_fields;
  // The type arguments of every instance of a generic struct, which are
  // found through TypeInfo.first_arg.
  VEC(TypeId) instance_args;
  // The struct whose body is being parsed, and the instances whose fields are
  // being filled in. A field that holds one of them by value would contain
  // itself. A missing layout can't be used to find them instead, because
  // types that are still unknown don't have layouts either.
  VEC(TypeId) incomplete;
  VEC(Method) methods;
  // Each method, by a hash of its receiver and name. The slot's val is its
  // index in methods.
  HashTable method_index;
  // The methods of generic structs that have been called on each instance,
  // by a hash of the method's index and the instance. The slot's val is the
  // index in method_instances.
  VEC(MethodInstance) method_instances;
  VEC(MethodDef) method_defs;
  HashTable method_instance_index;
  // Where a module's canonical name is built before it's interned.
  VEC(u8) module_name;
#if EMIT
  // Where an instance's name is built for its methods' symbols.
  VEC(u8) sym_name;
  // The image of the struct whose body is being parsed, and its relocations.
  VEC(u8) image;
  VEC(IlReloc) image_relocs;
  // A top-level function's body is at depth 1, so nested functions' bodies
  // start at depth 2. While a nested function at depth d is parsed,
  // il_outer.items[d - 2] is the IlFunc of the function that encloses it.
  // Otherwise it's a spare, whose buffers are reused by the next nested
  // function at depth d.
  VEC(IlFunc) il_outer;
  // The address of the current function's capture block, its first
  // parameter, or 0 if it doesn't capture anything.
  Ref capture_block;
  // The agg of every function type, or AGG_NONE until func_agg() first needs
  // it.
  AggId func_agg;
#endif
  // Each [N]T, by a hash of N and T. The slot's val is the TypeId.
  HashTable array_types;
  // Each instance of a generic struct, by a hash of the generic and its type
  // arguments. The slot's val is the TypeId.
  HashTable instances;
  // Each function type, by a hash of its return and parameter types. The
  // slot's val is the TypeId.
  HashTable func_types;
  // The prelude's globals by NameId, for names below prelude_name_end. See
  // prelude_load().
  GlobalInfo* prelude_globals;
  u32 prelude_name_end;
  u32 num_locals;
  u32 func_base;   // first of the current function's entries in locals
  u32 func_depth;  // 0 at top level
  // Bit c - 'A' is set for each type parameter declared by the current
  // struct's list or method's receiver. The struct or method clears it at its
  // end, so that it's 0 between top-level items.
  u32 type_params;
  // By letter (c - 'A'), the type that each declared type parameter stands
  // for, which is the type parameter at the letter's position in its list, or
  // while instantiating, the type argument at that position. Positions are
  // used rather than letters so that `struct List{T}` and `on List{E}` agree.
  TypeId type_args[MAX_TYPE_PARAMS];
  // Set while a method of a generic struct is parsed again for an instance,
  // whose type arguments are in inst_args.
  bool instantiating_method;
  TypeId inst_args[MAX_TYPE_PARAMS];
  // While instantiating, global variables and constants at or past these
  // indices were defined after the method, and are hidden.
  u32 inst_global_vars_end;
  u32 inst_global_consts_end;
  // method_instances is also the queue of method bodies to instantiate. The
  // entries before num_instantiated have had their bodies instantiated, and
  // the rest are waiting for the end of the current top-level item.
  u32 num_instantiated;
  // The current method's receiver, and the type of a bare self. Both are
  // ty_unknown for builtin receivers other than str, which aren't recorded
  // yet. A bare self is a value, and *self is a pointer to it. method_mark is
  // where the method's definition starts.
  TypeId receiver;
  TypeId self_type;
  LexPos method_mark;
  TypeId ret_type;  // of the current function
  Loop* loop;       // the current function's innermost loop, or NULL
  With* with;       // the current function's innermost 'with', or NULL
  // The type that the next list or dict literal gets, set by expr_expect().
  // It's a field rather than a parameter so that primary() is the only caller
  // of postfix(), which keeps it inlined there.
  TypeId literal_expected;
  // Set while parsing an expression that has to be a constant, so that struct
  // literals are constant data instead of stores into a temporary.
  bool const_context;
  // Set by new() before its operand, and cleared by the first postfix(). A
  // struct literal's primary parses nothing before its postfix(), so only a
  // literal that starts the operand is built in new's allocation.
  bool new_operand;
  // Set while parsing an array size. Array sizes are the only expressions in
  // generic definitions, and they're evaluated there, so they can't use type
  // parameters.
  bool in_array_size;
  bool in_foreign;  // in a foreign function's signature
  // The offsets of the prelude str's _data and _len, which are both 8 bytes.
  // Set at the end of its definition.
  u32 str_data_offset;
  u32 str_len_offset;
  // The prelude's _range, which range() calls, in global_funcs.
  u32 range_func;
  // The prelude's _hash_int, which hash() calls for integers, in
  // global_funcs.
  u32 hash_int_func;
  // The prelude's List, and the layout that every List{T} has.
  TypeId list_generic;
  TypeId untyped_list;
  // The prelude's Slice and MutSlice.
  TypeId slice_generic;
  TypeId mutslice_generic;
  // The prelude's Dict.
  TypeId dict_generic;
  // The prelude's StrBuilder and _ScratchScope, which interpolation is built with.
  TypeId str_builder;
  TypeId scratch;
#if EMIT
  IlFunc il;  // of the current function
#endif
};

// The syntactical shape of parsing an expression. Used to decide whether
// an expression can be assigned to, used as a statement, or was a type.
typedef enum Shape {
  SH_VALUE,   // anything else: literals, operators, ...
  SH_NAME,    // a bare name: assignable
  SH_LVALUE,  // a field or index: assignable
  // A parameter of the current function, or a field or element of one that's
  // a struct or array. Parameters are immutable, so this isn't assignable,
  // and its address can't be taken.
  SH_PARAM,
  // A slice whose elements can be written, of a MutSlice or of an assignable
  // array or List. & of it is a MutSlice.
  SH_MUTABLE_SLICE,
  SH_READ_ONLY_SLICE,  // a slice of a Slice or a str
  // An element of a Slice or a str, or a part of one. Like SH_PARAM, it
  // isn't assignable, and its address can't be taken.
  SH_READ_ONLY_ELEMENT,
  SH_CALL,            // a function or method call: valid as a statement
  SH_TYPE,            // TypeName or module.TypeName
  SH_STRUCT_LITERAL,  // Stuff(...)
  SH_FUNC,            // a function's name as a value
} Shape;

// Where primary() is called from. A name at the start of a statement or a
// for header can be declared, which is only known from the token after it.
typedef enum NameUse {
  NU_EXPR,
  NU_STAT_START,  // the start of a statement, which declares before '='
  NU_LOOP_VAR,    // a for header, which declares before 'in' or ','
} NameUse;

// How control leaves a statement or block. A block's flow is its last
// statement's, since a return, break or continue has to be last.
typedef enum Flow {
  FLOW_FALLS_THROUGH,  // can reach whatever follows
  // Can't reach whatever follows. It always ends in a return, break or
  // continue, or it's a 'for:' without a break.
  FLOW_ENDS,
} Flow;

// Where an expression's value is.
typedef enum ExpKind {
  EK_REF,         // the result of an instruction or constant, in ExpDesc.ref
  EK_CONST,       // in ExpDesc.cv
  EK_LOCAL,       // in ExpDesc.slot, not loaded yet
  EK_ADDR,        // in memory at ExpDesc.base + ExpDesc.offset, not loaded yet
  EK_CONST_DATA,  // in Ctx.data at ExpDesc.data. Only string literals so far.
  EK_FUNC,        // a function, whose symbol is ExpDesc.sym
} ExpKind;

// What is known about an expression that has been parsed but not yet emitted.
struct ExpDesc {
  TypeId type;
  u8 shape;  // Shape
  u8 kind;   // ExpKind
#if EMIT
  union {
    SlotId slot;  // EK_LOCAL
    Ref ref;      // EK_REF
    DataId data;  // EK_CONST_DATA
    struct {      // EK_FUNC
      SymId sym;
      // The address of the capture block of a nested function that
      // captures, or 0.
      Ref capture_block;
    };
    struct {  // EK_ADDR
      Ref base;
      u32 offset;
    };
  };
#endif
  ConstValue cv;
};

static_assert(sizeof(ExpDesc) == 32, "unexpected ExpDesc size");
static_assert(sizeof(TypeInfo) == 32, "unexpected TypeInfo size");
static_assert(offsetof(TypeInfo, St.name) == offsetof(TypeInfo, Gen.name) &&
                  sizeof(((TypeInfo*)0)->St.name) == sizeof(((TypeInfo*)0)->Gen.name) &&
                  offsetof(TypeInfo, St.module) == offsetof(TypeInfo, Gen.module) &&
                  sizeof(((TypeInfo*)0)->St.module) == sizeof(((TypeInfo*)0)->Gen.module),
              "St and Gen must share name and module");

static void subexpr(Parser* p, int limit, ExpDesc* e);
static void binop_rest(Parser* p, int limit, ExpDesc* e, SrcLoc start);
static void primary(Parser* p, ExpDesc* e, NameUse use);
static TypeId type(Parser* p);
static u32 array_size(Parser* p);
static IlType il_mem_type_of(Parser* p, TypeId t);
#if EMIT
static void emit_alloc(Parser* p,
                       ExpDesc* e,
                       bool zeroed,
                       TypeId t,
                       const ExpDesc* count,
                       SrcLoc at);
static Ref emit_alloc_one(Parser* p, bool zeroed, TypeId t, SrcLoc at);
static const Field* struct_field(Parser* p, TypeId st, NameId name);
static DataId emit_str_data(Parser* p, const u8* s, u32 len);
static void store_le(u8* dst, u64 bits, u32 size);
static DataId emit_global_data(Parser* p, TypeId t, const ExpDesc* v, u32 data_mark, SrcLoc at);
static AggId type_agg(Parser* p, TypeId t);
static AggId func_agg(Parser* p);
static void image_extend(Parser* p, u32 size);
static u32 image_begin(Parser* p, u32 size);
static DataId image_end(Parser* p, u32 base, u32 align, bool writable);
static bool type_has_image(Parser* p, TypeId t);
static void image_add_field(Parser* p, TypeId t, u32 offset);
static void image_add_const(Parser* p, TypeId t, const ExpDesc* defval, u32 offset, SrcLoc at);
static void emit_with_exits(Parser* p, const With* until);
static void emit_str_add(Parser* p, ExpDesc* e, const ExpDesc* rhs, SrcLoc at);
#endif
static u32 prelude_global(Ctx* ctx, const Module* m, const char* name, GlobalKind kind);
static void index_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc at);
static void eq_call(Parser* p, ExpDesc* e, SrcLoc e_at, const ExpDesc* rhs, SrcLoc rhs_at);
static void contains_call(Parser* p,
                          ExpDesc* e,
                          SrcLoc e_at,
                          ExpDesc* container,
                          SrcLoc container_at);
static void for_iterable(Parser* p,
                         ExpDesc* iterable,
                         ForIter* it,
                         u32 num_targets,
                         bool by_pointer);
static void list_element(Parser* p, TypeId elem, ExpDesc* v, SrcLoc at);
static void emit_list_append(Parser* p, Ref list, TypeId t, const ExpDesc* v, SrcLoc at);
static void emit_dict_store(Parser* p, Ref dict, TypeId t, const DictPair* pair);
static void for_iterate(Parser* p,
                        Loop* loop,
                        ExpDesc* iterable,
                        const ForIter* it,
                        Local* const* vars,
                        u32 num_vars,
                        SrcLoc at);
static Flow stat(Parser* p);
static Flow suite(Parser* p);
static void parse_module(Parser* p);

// Token helpers

#define T(p) ((p)->ls.pos.t.kind)

static void next(Parser* p) {
  lex_next(&p->ls);
}

static NORETURN void error_at(Parser* p, SrcLoc at, const char* fmt, ...);

// Type parameters are FixedTypes, even though they have TY_DEPENDENT set.
static bool type_is_created(TypeId t) {
  return (t.u & ~TY_DEPENDENT) >= TY_NUM_FIXED;
}

// Checks always pass for types that can't be checked yet. Dependent types are
// only in the signatures of generic methods and the fields of generic structs.
// Their bodies are only parsed when instantiated, so checks never see them.
static bool type_is_unchecked(TypeId t) {
  ASSERT(!(t.u & TY_DEPENDENT));
  return t.u == TY_UNKNOWN;
}

static TypeInfo* type_info(Parser* p, TypeId t) {
  return &p->types.items[t.u & ~TY_DEPENDENT];
}

static TypeId type_from_param_position(u32 position) {
  return (TypeId){(TY_FIRST_TYPE_PARAM + position) | TY_DEPENDENT};
}

static bool type_is_function(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_FUNC;
}

static bool type_is_pointer(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_PTR;
}

// str is the only FixedType that's a struct. Checking the kind alone would be
// enough, but testing for a created type first avoids loading the TypeInfo of
// the other builtin types, which was measurable.
static bool type_is_struct(Parser* p, TypeId t) {
  return (type_is_created(t) || t.u == TY_STR) &&
         (u32)(type_info(p, t)->kind - TYPE_STRUCT) <= TYPE_INSTANCE - TYPE_STRUCT;
}

static bool type_is_instance(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_INSTANCE;
}

// The first type argument of the instance t, which is the element type of a
// List, Slice, or MutSlice.
static TypeId type_first_arg(Parser* p, TypeId t) {
  return p->instance_args.items[type_info(p, t)->Inst.first_arg];
}

static bool type_is_instance_of(Parser* p, TypeId t, TypeId generic) {
  return type_is_instance(p, t) && type_info(p, t)->Inst.generic.u == generic.u;
}

// Whether t is an instance of List, Slice, or MutSlice, which are all a
// pointer to their elements and a length.
static bool type_is_list_or_slice(Parser* p, TypeId t) {
  return type_is_instance_of(p, t, p->list_generic) ||
         type_is_instance_of(p, t, p->slice_generic) ||
         type_is_instance_of(p, t, p->mutslice_generic);
}

static bool type_is_generic(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_GENERIC;
}

static bool type_is_array(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_ARRAY;
}

// The element type of t, through any number of arrays, or t if it isn't an
// array.
static TypeId type_strip_arrays(Parser* p, TypeId t) {
  while (type_is_array(p, t)) {
    t = type_info(p, t)->Arr.elem;
  }
  return t;
}

static TypeId type_strip_pointers(Parser* p, TypeId t) {
  while (type_is_pointer(p, t)) {
    t = type_info(p, t)->Ptr.pointee;
  }
  return t;
}

static bool type_is_owning(Parser* p, TypeId t) {
  t = type_strip_arrays(p, t);
  return type_is_created(t) && type_info(p, t)->is_owning;
}

// A function value is two words, the code's address and its environment.
static bool type_is_aggregate(Parser* p, TypeId t) {
  return type_is_struct(p, t) || type_is_array(p, t) || type_is_function(p, t);
}

// The text of a name, for error messages. The result is only for the
// arguments of error_at().
static const char* name_str(Parser* p, NameId name) {
  const Name* n = lex_name(p->ls.ctx, name);
  return ctx_err_str(p->ls.ctx, "%.*s", (int)n->len, (const char*)n->str);
}

// Describes a type for error messages, as it would follow "not". The result
// is only for the arguments of error_at().
static const char* type_str(Parser* p, TypeId t) {
  // Errors are never about dependent types, for the same reason as in
  // type_is_unchecked().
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
    case TY_UNKNOWN:
    case TY_STR:               // a struct, so it's described above
    case TY_FIRST_TYPE_PARAM:  // always dependent
    case TY_LAST_TYPE_PARAM:
    case TY_NUM_FIXED:
      break;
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
  return "an unknown type";
}

// Describes the current token for error messages. The result is only for the
// arguments of error_at().
static const char* token_str(Parser* p) {
  const Token* t = &p->ls.pos.t;
  switch (t->kind) {
    case TK_TYPEPARAM:
      return ctx_err_str(p->ls.ctx, "type parameter '%c'", lex_name(p->ls.ctx, t->v.name)->str[0]);
    case TK_NAME:
    case TK_TYPENAME: {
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

// Global table

static GlobalInfo module_global_info(const Module* m, NameId name) {
  const GlobalInfo* info = namemap_find(&m->globals, name);
  return info ? *info : GK_NONE;
}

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
static void declare_global_var(Parser* p,
                               NameId name,
                               TypeId t,
                               const ExpDesc* v,
                               u32 data_mark,
                               SrcLoc at) {
  GlobalVar g = {.type = t};
#if EMIT
  g.data = emit_global_data(p, t, v, data_mark, at);
#endif
  u32 idx = p->global_vars.num;
  *vec_push(p->ls.ctx, &p->global_vars) = g;
  declare_global(p, name, GK_VAR | (idx << GLOBAL_KIND_BITS));
}

#if EMIT
static void exp_set_addr(ExpDesc* e, Ref base, u32 offset) {
  e->kind = EK_ADDR;
  e->base = base;
  e->offset = offset;
}
#endif

// Makes e a use of the global variable that info refers to.
static void load_global_var(Parser* p, ExpDesc* e, GlobalInfo info) {
  const GlobalVar* g = &p->global_vars.items[info >> GLOBAL_KIND_BITS];
  e->type = g->type;
#if EMIT
  exp_set_addr(e, il_const_data(&p->il, g->data), 0);
#endif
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

// An error in the body of a method instance is reported where the instance was
// used, because that's where its type arguments come from. The line in the
// body is the note.
static NOINLINE NORETURN void error_at(Parser* p, SrcLoc at, const char* fmt, ...) {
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

static Local* lookup(Parser* p, NameId name) {
  return (Local*)name_of(p, name)->binding;
}

static Local* declare_local(Parser* p, NameId name, SrcLoc at, LocalKind kind) {
  if (p->num_locals == MAX_LOCALS) {
    error_at(p, at, "Too many local variables.");
  }
  Local* l = &p->locals[p->num_locals++];
  l->name = name;
  l->type = ty_unknown;
  Name* n = name_of(p, name);
  l->kind = kind;
  l->has_captures = false;
  l->shadowed = (Local*)n->binding;
  n->binding = l;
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
  return l;
}

static void pop_locals(Parser* p, u32 base) {
  for (u32 i = p->num_locals; i-- > base;) {
    const Local* l = &p->locals[i];
    name_of(p, l->name)->binding = l->shadowed;
  }
  p->num_locals = base;
}

// Returns the enclosing function's base, to pass to func_close().
static u32 func_open(Parser* p) {
  u32 outer = p->func_base;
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

static void func_close(Parser* p, u32 outer) {
  pop_locals(p, p->func_base);
  if (p->func_depth > 1) {
    unhide_enclosing(p, outer);
  }
  p->func_base = outer;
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
//   type -> '*' type
//         | '[' expr ']' type
//         | builtin
//         | TypeName [type_args] | name '.' TypeName [type_args]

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
  if (type_is_unchecked(t)) {
    return;
  }
  if (!type_is_generic(p, t)) {
    error_at(p, at, "'%s' doesn't take type arguments.", type_str(p, t));
  }
  u32 want = type_info(p, t)->Gen.num_type_params;
  if (num_args != want) {
    error_at(p, at, "'%s' takes %u type argument%s, not %u.", type_str(p, t), want,
             want == 1 ? "" : "s", num_args);
  }
}

// type_args -> '{' type {',' type} '}'
//
// Returns the instance of t, a generic struct, with these type arguments.
static TypeId type_args(Parser* p, TypeId t) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '{'
  TypeId args[MAX_TYPE_PARAMS];
  u32 num_args = 0;
  for (;;) {
    TypeId arg = type(p);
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
  if (type_is_unchecked(t)) {
    return ty_unknown;
  }
  return type_instance(p, t, args, at);
}

// Declares the type parameter at position in its list, and returns the type
// that it stands for. That's the dependent TYPE_PARAM for the position, or
// while instantiating, the instance's type argument at the position.
static TypeId type_param(Parser* p, u32 position) {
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

// type_params -> '{' TypeParam {',' TypeParam} '}'
//
// Returns the number of type parameters.
static u32 type_params(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '{'
  u32 num_params = 0;
  for (;;) {
    type_param(p, num_params++);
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
    return type_args(p, t);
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
      return ty_unknown;
  }
}

// A pointer to an unknown type is unknown too, so that it passes checks
// against any other pointer. A pointer to a dependent type is dependent.
static TypeId type_pointer_to(Parser* p, TypeId t) {
  if (t.u == TY_UNKNOWN) {
    return ty_unknown;
  }
  if (type_info(p, t)->ptr.u == TY_UNKNOWN) {
    TypeId pt = {p->types.num | (t.u & TY_DEPENDENT)};
    *vec_push(p->ls.ctx, &p->types) = (TypeInfo){.kind = TYPE_PTR, .Ptr.pointee = t};
    type_info(p, t)->ptr = pt;
  }
  return type_info(p, t)->ptr;
}

static bool type_has_layout(Parser* p, TypeId t);
static u32 type_size(Parser* p, TypeId t);
static u32 type_align(Parser* p, TypeId t);

static bool array_type_is(Parser* p, TypeId t, TypeId elem, u32 count) {
  const TypeInfo* info = type_info(p, t);
  return info->Arr.elem.u == elem.u && info->Arr.count == count;
}

// [count]elem, which is at `at` for errors. Like pointers, an array of an
// unknown type is unknown, and an array of a dependent type is dependent.
static TypeId type_array_of(Parser* p, TypeId elem, u32 count, SrcLoc at) {
  if (elem.u == TY_UNKNOWN) {
    return ty_unknown;
  }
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

// Appends the scalars of t, which is at offset, with structs and arrays
// flattened. t's size can be at most AGG_MAX_CLASSIFIED, so that leaves has
// room even if every scalar is a byte.
static void type_agg_leaves(Parser* p, TypeId t, u32 offset, AggLeaf* leaves, u32* num_leaves) {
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

// Adds the image of an instance, if any of its fields have images. An instance
// can be made while a struct body is building its own image, so it's built
// after the end of p->image.
static void emit_instance_image(Parser* p, TypeId inst, u32 size, u32 align) {
#if EMIT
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
#endif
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
static TypeId type_func(Parser* p, TypeId ret, u32 first_param) {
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

// A function's type is only known at the end of its signature, and is unknown
// until then.
static void check_not_in_own_signature(Parser* p, TypeId t, NameId name, SrcLoc at) {
  if (t.u == TY_UNKNOWN) {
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
    // layout, if it's a struct whose body hasn't ended yet, or unknown.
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

// func_type_params -> '(' [type {',' type}] ')'
//
// Returns the function type with these parameters, which returns ret.
static TypeId func_type_params(Parser* p, TypeId ret) {
  SrcLoc lparen = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  u32 first_param = p->pending_params.num;
  if (T(p) != TK_RPAREN) {
    for (;;) {
      TypeId t = type(p);
      *vec_push(p->ls.ctx, &p->pending_params) = t;
      if (!optional(p, TK_COMMA)) {
        break;
      }
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, lparen);
  return type_func(p, ret, first_param);
}

// func_type -> 'def' [type] func_type_params
//
// No type starts with '(', so after 'def' it means there's no return type.
static TypeId func_type(Parser* p) {
  next(p);  // 'def'
  TypeId ret = T(p) == TK_LPAREN ? ty_void : type(p);
  return func_type_params(p, ret);
}

static TypeId type(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  switch (T(p)) {
    case TK_STAR:
      next(p);
      return type_pointer_to(p, type(p));
    case TK_LSQUARE: {
      next(p);
      u32 count = array_size(p);
      check_match(p, TK_RSQUARE, TK_LSQUARE, at);
      return type_array_of(p, type(p), count, at);
    }
    case TK_TYPEPARAM: {
      TypeId t = check_type_param(p);
      next(p);
      return t;
    }
    case TK_TYPENAME: {
      TypeId t = check_type_name(p);
      next(p);
      if (T(p) == TK_LBRACE) {
        return type_args(p, t);
      }
      check_type_args_follow(p, t, at);
      return t;
    }
    case TK_NAME: {
      NameId mod = p->ls.pos.t.v.name;
      next(p);
      check(p, TK_DOT);
      return qualified_type_rest(p, mod, at);
    }
    case TK_DEF:
      // A C function pointer is one word, and C calling a luv function needs
      // an entry that loads the context, which only the backend can make.
      if (p->in_foreign) {
        error_at(p, at, "Function types in foreign declarations aren't supported yet.");
      }
      return func_type(p);
    default: {
      if (!is_builtin_type(T(p))) {
        error_expected(p, "type");
      }
      if (T(p) == TK_INT && p->in_foreign) {
        error_at(p, at, "Can't use int in a foreign declaration, use i32 or i64.");
      }
      TypeId t = builtin_type(T(p));
      next(p);
      return t;
    }
  }
}

// Expressions
//
// Precedence climbing. `not` has lower precedence than comparisons, and
// comparisons don't chain.

typedef enum BinOpr {
  OPR_OR,
  OPR_AND,
  OPR_EQ,
  OPR_NE,
  OPR_LT,
  OPR_LE,
  OPR_GT,
  OPR_GE,
  OPR_IN,
  OPR_NOTIN,
  OPR_BOR,
  OPR_BXOR,
  OPR_BAND,
  OPR_SHL,
  OPR_SHR,
  OPR_ADD,
  OPR_SUB,
  OPR_MUL,
  OPR_DIV,
  OPR_MOD,
  OPR_NONE,
} BinOpr;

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

// Returns t unchanged unless it's an untyped constant, in which case it returns
// a storage type for it.
static TypeId type_concrete(TypeId t) {
  switch ((FixedType)t.u) {
    case TY_UNTYPED_INT:
      return ty_i64;
    case TY_UNTYPED_FLOAT:
      return ty_f64;
    default:
      return t;
  }
}

static bool type_is_untyped(TypeId t) {
  return t.u == TY_UNTYPED_INT || t.u == TY_UNTYPED_FLOAT;
}

static bool type_is_integer(TypeId t) {
  return t.u == TY_UNTYPED_INT || (t.u >= TY_FIRST_INT && t.u <= TY_LAST_INT);
}

static bool type_is_float(TypeId t) {
  return t.u == TY_UNTYPED_FLOAT || t.u == TY_F32 || t.u == TY_F64;
}

static bool type_is_unsigned(TypeId t) {
  return t.u >= TY_U8 && t.u <= TY_U64;
}

// A codepoint has u32's representation, and converts as one.
static TypeId codepoint_as_u32(TypeId t) {
  return t.u == TY_CODEPOINT ? ty_u32 : t;
}

// The integer types are ordered by width, signed and then unsigned.
static int type_int_bits(TypeId t) {
  return 8 << ((t.u - TY_I8) & 3);
}

static bool const_fits_in_type(ConstInt v, TypeId t) {
  ConstInt limit = (ConstInt)1 << (type_int_bits(t) - !type_is_unsigned(t));
  return v < limit && v >= (type_is_unsigned(t) ? 0 : -limit);
}

// The result is only for the arguments of error_at(), as are those of
// float_str() and const_str().
static const char* int_str(Parser* p, ConstInt v) {
  // A sign, up to 39 digits, and the terminator.
  char buf[41];
  ConstUInt u = v < 0 ? -(ConstUInt)v : (ConstUInt)v;
  char* s = buf + sizeof(buf) - 1;
  *s = 0;
  for (;;) {
    *--s = (char)('0' + (int)(u % 10));
    u /= 10;
    if (!u) {
      break;
    }
  }
  if (v < 0) {
    *--s = '-';
  }
  return ctx_err_str(p->ls.ctx, "%s", s);
}

// The shortest form that reads back as the same double, so that the value
// shown in errors is the one that was written.
static const char* float_str(Parser* p, double v) {
  char buf[FLOAT_STR_MAX];
  float_as_str_precise_slow(buf, v, /*is_f32=*/false);
  return ctx_err_str(p->ls.ctx, "%s", buf);
}

static const char* const_str(Parser* p, const ExpDesc* e) {
  return type_is_float(e->type) ? float_str(p, e->cv.f) : int_str(p, e->cv.i);
}

// Whether a value of type `from` can be used, without a cast, where `to` is
// expected. An integer constant can become a float, but not the reverse, even
// when the float constant is integral.
static bool assignable(Parser* p, TypeId from, TypeId to) {
  return type_is_unchecked(to) || type_is_unchecked(from) ||
         (to.u == from.u && from.u != TY_VOID) ||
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
  return type_is_unchecked(to) || type_is_unchecked(from) || to.u == from.u ||
         (from_num && to_num) || codepoint_int || (from_ptr && (to_ptr || to.u == TY_U64)) ||
         (to_ptr && from.u == TY_U64);
}

// An untyped integer can hold any ConstInt.
static void check_int_fits(Parser* p, ConstInt v, TypeId t, SrcLoc at) {
  if (!type_is_untyped(t) && !const_fits_in_type(v, codepoint_as_u32(t))) {
    error_at(p, at, "%s doesn't fit in %s.", int_str(p, v), type_str(p, t));
  }
}

// Floats are rounded, and are only out of range if they round to infinity.
static void check_f32_fits(Parser* p, double v, SrcLoc at) {
  float f = (float)v;
  if (f > FLT_MAX || f < -FLT_MAX) {
    error_at(p, at, "%s doesn't fit in f32.", float_str(p, v));
  }
}

// Integer constants have to be exactly representable as a float, since
// unlike decimal fractions they can be, and rounding one is likely a mistake.
// The bound keeps the conversion back to ConstInt in range when v rounds up
// to 2^127.
static bool const_exact_in_float(ConstInt v, TypeId t) {
  double d = t.u == TY_F32 ? (double)(float)v : (double)v;
  return d < 0x1p127 && (ConstInt)d == v;
}

// Out of line, since check_const_conversion() handles nearly all constants
// without it.
static NOINLINE void check_const_fits(Parser* p, const ExpDesc* e, TypeId t, SrcLoc at) {
  if (!type_is_integer(e->type)) {
    if (t.u == TY_F32) {
      check_f32_fits(p, e->cv.f, at);
    }
  } else if (type_is_integer(t)) {
    check_int_fits(p, e->cv.i, t, at);
  } else if ((t.u == TY_F32 || t.u == TY_F64) && !const_exact_in_float(e->cv.i, t)) {
    error_at(p, at, "%s can't be represented exactly in %s.", int_str(p, e->cv.i), type_str(p, t));
  }
}

// Untyped constants are only range checked when they're given a type.
// Integers from 0 to 127 fit in every numeric type, and nearly all constants
// are in that range, so they skip the full check.
static void check_const_conversion(Parser* p, TypeId to, const ExpDesc* e, SrcLoc at) {
  if (e->kind != EK_CONST || !type_is_untyped(e->type)) {
    return;
  }
  if (e->type.u != TY_UNTYPED_INT || (ConstUInt)e->cv.i >= 128) {
    check_const_fits(p, e, to, at);
  }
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
  if (e.cv.i < 0) {
    error_at(p, at, "Array size can't be negative.");
  }
  if (e.cv.i == 0) {
    error_at(p, at, "Array size can't be zero.");
  }
  if (e.cv.i > UINT32_MAX) {
    error_at(p, at, "Array size %s is too large.", int_str(p, e.cv.i));
  }
  return (u32)e.cv.i;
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
  if (type_is_unchecked(a) || type_is_unchecked(b)) {
    return ty_unknown;
  }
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
  if (!type_is_unchecked(e->type) && e->type.u != TY_BOOL) {
    error_at(p, at, "%s expects bool, not %s.", what, type_str(p, e->type));
  }
}

// Messages for constant overflow, taking the operands in order, except for
// addition and subtraction, which read better with them swapped. Only
// division can overflow out of / and %, for MIN / -1, and only << out of the
// bitwise operators.
// clang-format off
static const char* const overflow_error[] = {
    [OPR_ADD] = "%s added to %s overflows.",
    [OPR_SUB] = "%s subtracted from %s overflows.",
    [OPR_MUL] = "%s multiplied by %s overflows.",
    [OPR_DIV] = "%s divided by %s overflows.",
    [OPR_SHL] = "%s shifted left by %s overflows.",
};
// clang-format on

static bool const_is_zero(const ExpDesc* e) {
  ASSERT(e->kind == EK_CONST);
  if (type_is_integer(e->type)) {
    return e->cv.i == 0;
  }
  return type_is_float(e->type) && e->cv.f == 0;
}

// A constant zero divisor is an error even when the dividend isn't constant.
static void check_divisor(Parser* p, BinOpr op, const ExpDesc* rhs, SrcLoc at) {
  if ((op == OPR_DIV || op == OPR_MOD) && rhs->kind == EK_CONST && const_is_zero(rhs)) {
    error_at(p, at, "Divide by zero.");
  }
}

// A constant shift count can't be negative, or at least the width of a typed
// value being shifted. `t` is the type of the value being shifted.
static void check_shift_count(Parser* p, BinOpr op, TypeId t, const ExpDesc* rhs, SrcLoc at) {
  if ((op != OPR_SHL && op != OPR_SHR) || rhs->kind != EK_CONST || !type_is_integer(rhs->type)) {
    return;
  }
  if (rhs->cv.i < 0) {
    error_at(p, at, "Shift count %s is negative.", int_str(p, rhs->cv.i));
  }
  if (type_is_integer(t) && !type_is_untyped(t) && rhs->cv.i >= type_int_bits(t)) {
    error_at(p, at, "Shift count %s is too large for %s.", int_str(p, rhs->cv.i), type_str(p, t));
  }
}

// Checks constant operands of an arithmetic, bitwise or comparison op, where
// t is the type that untyped constants are converted to. Out of line, since
// most operands aren't constants.
static NOINLINE void check_const_operands(Parser* p,
                                          BinOpr op,
                                          TypeId t,
                                          const ExpDesc* lhs,
                                          SrcLoc lhs_at,
                                          const ExpDesc* rhs,
                                          SrcLoc rhs_at,
                                          SrcLoc at) {
  if (!type_is_untyped(t)) {
    check_const_conversion(p, t, lhs, lhs_at);
    // A shift count keeps its own type.
    if (op != OPR_SHL && op != OPR_SHR) {
      check_const_conversion(p, t, rhs, rhs_at);
    }
  }
  check_divisor(p, op, rhs, at);
  check_shift_count(p, op, t, rhs, at);
}

// The value of a numeric constant as a double, for one that's used as a
// float. An integer can be an untyped constant, which converts to any float
// type.
static double const_as_f64(const ExpDesc* e) {
  return type_is_float(e->type) ? e->cv.f : (double)e->cv.i;
}

// Folds constants `e op rhs` into e for an arithmetic or bitwise op, giving a
// value of type t. Typed results overflow at their own width, and untyped ones
// past the range of ConstInt or double. Divisors and shift counts have already
// been checked.
static void fold_arith(Parser* p, BinOpr op, TypeId t, ExpDesc* e, const ExpDesc* rhs, SrcLoc at) {
  bool overflow = false;
  double fr = 0;
  ConstInt ir = 0;
  if (type_is_float(t)) {
    double a = const_as_f64(e);
    double b = const_as_f64(rhs);
    switch (op) {
      case OPR_ADD:
        fr = a + b;
        break;
      case OPR_SUB:
        fr = a - b;
        break;
      case OPR_MUL:
        fr = a * b;
        break;
      case OPR_DIV:
        fr = a / b;
        break;
      default:
        ASSERT(false && "not a folded float operator");
        break;
    }
    if (t.u == TY_F32) {
      fr = (float)fr;
    }
    overflow = isinf(fr);
  } else {
    ConstInt a = e->cv.i;
    ConstInt b = rhs->cv.i;
    switch (op) {
      case OPR_ADD:
        overflow = __builtin_add_overflow(a, b, &ir);
        break;
      case OPR_SUB:
        overflow = __builtin_sub_overflow(a, b, &ir);
        break;
      case OPR_MUL:
        overflow = __builtin_mul_overflow(a, b, &ir);
        break;
      // C's / and % truncate toward zero, but are undefined for the minimum
      // ConstInt and -1.
      case OPR_DIV:
        if (b == -1) {
          overflow = __builtin_sub_overflow((ConstInt)0, a, &ir);
        } else {
          ir = a / b;
        }
        break;
      case OPR_MOD:
        ir = b == -1 ? 0 : a % b;
        break;
      case OPR_BOR:
        ir = a | b;
        break;
      case OPR_BXOR:
        ir = a ^ b;
        break;
      case OPR_BAND:
        ir = a & b;
        break;
      // An untyped count can be as large as ConstInt's limit. Shifting in
      // ConstUInt is required to keep overflow defined. Overflow is tested by
      // checking for any 1s that are lost by shifting left and then right.
      case OPR_SHL:
        if (b >= 128) {
          overflow = a != 0;
        } else {
          ir = (ConstInt)((ConstUInt)a << b);
          overflow = ir >> b != a;
        }
        break;
      // Negative values shift in sign bits, so they stay negative.
      case OPR_SHR:
        if (b >= 128) {
          ir = a < 0 ? -1 : 0;
        } else {
          ir = a >> b;
        }
        break;
      default:
        ASSERT(false && "not a folded integer operator");
        break;
    }
    overflow = overflow || (!type_is_untyped(t) && !const_fits_in_type(ir, t));
  }
  if (overflow) {
    const char* as = const_str(p, e);
    const char* bs = const_str(p, rhs);
    bool swap = op == OPR_ADD || op == OPR_SUB;
    error_at(p, at, overflow_error[op], swap ? bs : as, swap ? as : bs);
  }
  if (type_is_float(t)) {
    e->cv.f = fr;
  } else {
    e->cv.i = ir;
  }
}

// Casts of numeric constants give a constant, which has to be in range of
// the target. Integers can be rounded when cast to a float type, but a float
// has to be integral to be cast to an integer type. Out of line, since casts
// of constants are rare.
static NOINLINE void fold_cast(Parser* p, ExpDesc* e, TypeId t, SrcLoc at) {
  if (type_is_float(t)) {
    double d;
    if (type_is_integer(e->type)) {
      // Every ConstInt is in range of f32.
      d = t.u == TY_F32 ? (double)(float)e->cv.i : (double)e->cv.i;
    } else if (t.u == TY_F32) {
      check_f32_fits(p, e->cv.f, at);
      d = (double)(float)e->cv.f;
    } else {
      d = e->cv.f;
    }
    e->cv.f = d;
    return;
  }
  if (type_is_float(e->type)) {
    // Doubles outside of ConstInt's range are all integral, so they only need
    // the range check.
    double d = e->cv.f;
    bool in_range = d >= -0x1p127 && d < 0x1p127;
    if (in_range && (double)(ConstInt)d != d) {
      error_at(p, at, "%s isn't an integer.", float_str(p, d));
    }
    if (!in_range || !const_fits_in_type((ConstInt)d, t)) {
      error_at(p, at, "%s doesn't fit in %s.", float_str(p, d), type_str(p, t));
    }
    e->cv.i = (ConstInt)d;
    return;
  }
  check_int_fits(p, e->cv.i, t, at);
}

// The value of a comparison of two numeric or bool constants. NaN can't be
// a constant, so the ordering is total.
static NOINLINE bool fold_compare(BinOpr op, const ExpDesc* a, const ExpDesc* b) {
  int c;
  if (a->type.u == TY_BOOL) {
    c = (int)a->cv.b - (int)b->cv.b;
  } else if (type_is_float(a->type) || type_is_float(b->type)) {
    double x = const_as_f64(a);
    double y = const_as_f64(b);
    c = (x > y) - (x < y);
  } else {
    c = (a->cv.i > b->cv.i) - (a->cv.i < b->cv.i);
  }
  switch (op) {
    case OPR_EQ:
      return c == 0;
    case OPR_NE:
      return c != 0;
    case OPR_LT:
      return c < 0;
    case OPR_LE:
      return c <= 0;
    case OPR_GT:
      return c > 0;
    case OPR_GE:
      return c >= 0;
    default:
      ASSERT(false && "not a folded comparison");
      return false;
  }
}

// Emission

#if EMIT
// bool and integers up to 32 bits are i32, and the other integers are i64.
static IlType il_type_of(Parser* p, TypeId t, SrcLoc at) {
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
      error_at(p, at, "%s isn't supported yet.", type_str(p, t));
  }
}

// The IL op for an arithmetic operator on integers.
static IlOp il_arith_op(BinOpr op, bool is_unsigned) {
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
static IlOp il_compare_op(BinOpr op, bool is_unsigned) {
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
#endif

#if EMIT
// A value that isn't emitted yet. Its ref is 0, which isn't a valid Ref, so
// that emit_to_ref() gives an error if it's used, rather than using whatever e
// was before.
static void exp_mark_unsupported(ExpDesc* e) {
  e->kind = EK_REF;
  e->ref = 0;
}
#else
// A value that's only known at run time. The checking build only
// distinguishes constants from everything else, so the kind is EK_REF even
// though there's no ref.
static void exp_mark_non_const(ExpDesc* e) {
  e->kind = EK_REF;
}
#endif

// A value whose emission isn't supported yet, which isn't a constant in either
// build.
static void emit_unsupported(ExpDesc* e) {
#if EMIT
  exp_mark_unsupported(e);
#else
  exp_mark_non_const(e);
#endif
}

#if EMIT
// Returns the address of a new unnamed slot of agg, for a temporary.
static Ref emit_agg_temp(Parser* p, AggId agg) {
  return il_slot_addr(&p->il, il_slot_add_agg(&p->il, agg, (NameId){IL_SLOT_UNNAMED}));
}

static Ref emit_offset_addr(Parser* p, Ref base, u32 offset) {
  if (offset == 0) {
    return base;
  }
  return il_emit(&p->il, OP_ADD, IT_I64, base, il_const_int(&p->il, IT_I64, offset));
}

static Ref emit_addr(Parser* p, const ExpDesc* e) {
  return emit_offset_addr(p, e->base, e->offset);
}
#endif

// Emits whatever is needed to make e one value of type t, and returns its Ref.
// t has already been checked against e's type. If e is an untyped constant
// it will take on t's type.
static Ref emit_to_ref(Parser* p, const ExpDesc* e, TypeId t, SrcLoc at) {
#if EMIT
  IlType ty = il_type_of(p, t, at);
  if (e->kind == EK_CONST && t.u == TY_BOOL) {
    return il_const_int(&p->il, ty, e->cv.b);
  }
  if (e->kind == EK_CONST && (type_is_integer(t) || t.u == TY_CODEPOINT || type_is_pointer(p, t))) {
    return il_const_int(&p->il, ty, (u64)e->cv.i);
  }
  if (e->kind == EK_CONST && type_is_float(t)) {
    return il_const_float(&p->il, ty, const_as_f64(e));
  }
  if (e->kind == EK_LOCAL) {
    Ref addr = il_slot_addr(&p->il, e->slot);
    return il_emit(&p->il, OP_LOAD, ty, addr, 0);
  }
  if (e->kind == EK_ADDR) {
    return il_emit(&p->il, OP_LOAD, il_mem_type_of(p, e->type), emit_addr(p, e), 0);
  }
  if (e->kind == EK_REF && e->ref != 0) {
    return e->ref;
  }
  error_at(p, at, "This expression isn't supported yet.");
#else
  return 0;
#endif
}

#if EMIT
// Returns the address of the aggregate that e is.
static Ref emit_agg_addr(Parser* p, const ExpDesc* e, SrcLoc at) {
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
  error_at(p, at, "This expression isn't supported yet.");
}
#endif

#if EMIT
static void emit_assign_to_addr(Parser* p, const ExpDesc* dst, const ExpDesc* e, SrcLoc at) {
  if (type_is_aggregate(p, dst->type)) {
    Ref src = emit_agg_addr(p, e, at);
    il_copy(&p->il, emit_addr(p, dst), src, type_agg(p, dst->type));
    return;
  }
  Ref v = emit_to_ref(p, e, dst->type, at);
  il_emit(&p->il, OP_STORE, il_mem_type_of(p, dst->type), v, emit_addr(p, dst));
}

#endif

static void emit_assign(Parser* p, const ExpDesc* dst, const ExpDesc* e, SrcLoc at) {
#if EMIT
  if (dst->kind != EK_LOCAL) {
    emit_assign_to_addr(p, dst, e, at);
    return;
  }
  Ref addr = il_slot_addr(&p->il, dst->slot);
  if (type_is_aggregate(p, dst->type)) {
    il_copy(&p->il, addr, emit_agg_addr(p, e, at), type_agg(p, dst->type));
    return;
  }
  Ref v = emit_to_ref(p, e, dst->type, at);
  il_emit(&p->il, OP_STORE, il_type_of(p, dst->type, at), v, addr);
#endif
}

#if EMIT
// Gives the struct or array of type t at addr its initial value.
static void emit_agg_init(Parser* p, Ref addr, TypeId t) {
  AggId agg = type_agg(p, t);
  DataId image = type_info(p, t)->image;
  if (image.u == DATA_NONE) {
    il_emit(&p->il, OP_ZERO, IT_VOID, addr, agg.u);
  } else {
    il_copy(&p->il, addr, il_const_data(&p->il, image), agg);
  }
}
#endif

// Gives the new local l its initial value, which is v, or if v is NULL, the
// zero or default value of l's type.
static void emit_local_init(Parser* p, const Local* l, const ExpDesc* v, SrcLoc at) {
#if EMIT
  if (!v && type_is_aggregate(p, l->type)) {
    emit_agg_init(p, il_slot_addr(&p->il, l->slot), l->type);
    return;
  }
  ExpDesc zero = {.type = l->type, .kind = EK_CONST};
  ExpDesc dst = {.type = l->type, .kind = EK_LOCAL, .slot = l->slot};
  emit_assign(p, &dst, v ? v : &zero, at);
#endif
}

#if EMIT
static SlotId emit_slot_add(Parser* p, TypeId t, NameId name, SrcLoc at) {
  if (type_is_aggregate(p, t) && type_has_layout(p, t)) {
    return il_slot_add_agg(&p->il, type_agg(p, t), name);
  }
  return il_slot_add(&p->il, il_type_of(p, t, at), name);
}
#endif

// l's type has to be set first.
static void emit_local_slot(Parser* p, Local* l, SrcLoc at) {
#if EMIT
  l->slot = emit_slot_add(p, l->type, l->name, at);
#endif
}

// Makes e a use of l, whose type is already in e. A constant is loaded
// separately, since it's the same in both builds.
static void emit_local_use(Parser* p, ExpDesc* e, const Local* l, NameId name) {
#if EMIT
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
      load_global_var(p, e, global);
    }
  }
#endif
}

static void emit_func_use(ExpDesc* e, const GlobalFunc* gf) {
#if EMIT
  e->kind = EK_FUNC;
  e->sym = gf->sym;
  e->capture_block = 0;
#endif
}

// The environment of a foreign function's value. It's never the address of a
// capture block or a receiver, so a value's environment is enough to tell
// whether its code is a C function.
#define FUNC_ENV_FOREIGN 1

// Makes e, a function without captures, its value {code, env} as constant
// data, as a string literal is. env is null for a luv function. Each use is
// separate data, since a global's initializer can become its storage.
static void emit_func_value(Parser* p, ExpDesc* e, bool is_foreign) {
#if EMIT
  u8 image[16] = {0};
  store_le(&image[8], is_foreign ? FUNC_ENV_FOREIGN : 0, 8);
  IlReloc reloc = {.off = 0, .is_sym = true, .sym = e->sym};
  e->data = il_data_add(p->ls.ctx, image, sizeof(image), 8, /*writable=*/false, &reloc, 1);
#endif
  e->kind = EK_CONST_DATA;
}

#if EMIT
// Integers narrower than 64 bits are i32s. Extends v to i64 if it's narrower.
static Ref emit_extend_if_necessary(Parser* p, Ref v, TypeId t) {
  if (type_int_bits(t) == 64) {
    return v;
  }
  return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT32 : OP_SEXT32, IT_I64, v, 0);
}
#endif

#if EMIT
// i8, u8, i16 and u16 are kept extended to i32. Extends the low bits of v
// again after arithmetic that might have carried into the high bits.
static Ref emit_extend_narrow(Parser* p, Ref v, TypeId t) {
  int bits = type_int_bits(t);
  if (bits == 8) {
    return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT8 : OP_SEXT8, IT_I32, v, 0);
  }
  if (bits == 16) {
    return il_emit(&p->il, type_is_unsigned(t) ? OP_ZEXT16 : OP_SEXT16, IT_I32, v, 0);
  }
  return v;
}
#endif

static void emit_source_pos(Parser* p, SrcLoc at) {
#if EMIT
  il_source_pos(&p->il, at);
#endif
}

// Returns from the current function with e, or with no value if e is NULL.
// The value is evaluated before the __exit__ of each enclosing 'with' is
// called.
static void emit_return(Parser* p, const ExpDesc* e, SrcLoc at) {
#if EMIT
  if (!e) {
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, IT_VOID, 0, 0);
  } else if (p->il.ret == IT_AGG) {
    // The caller's RESULTAGG isn't visible here until the ABI step makes it a
    // hidden pointer or the result registers, so the RET has the address of
    // the value.
    Ref addr = emit_agg_addr(p, e, at);
    // An __exit__ could change the value in place, so it's copied first.
    if (p->with) {
      AggId agg = type_agg(p, p->ret_type);
      Ref temp = emit_agg_temp(p, agg);
      il_copy(&p->il, temp, addr, agg);
      addr = temp;
    }
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, IT_AGG, addr, 0);
  } else {
    Ref v = emit_to_ref(p, e, p->ret_type, at);
    emit_with_exits(p, NULL);
    il_emit(&p->il, OP_RET, p->il.ret, v, 0);
  }
#endif
}

// Called after a binary operator and before its right operand, so that the
// left operand is evaluated first. Constants are kept so they can be folded.
static void emit_infix(Parser* p, ExpDesc* e, SrcLoc at) {
#if EMIT
  if (e->kind != EK_LOCAL && e->kind != EK_ADDR) {
    return;
  }
  if (!type_is_aggregate(p, e->type)) {
    e->ref = emit_to_ref(p, e, e->type, at);
    e->kind = EK_REF;
    return;
  }
  // The right operand could change an aggregate in place, so it's copied
  // before the right operand is evaluated.
  AggId agg = type_agg(p, e->type);
  Ref temp = emit_agg_temp(p, agg);
  il_copy(&p->il, temp, emit_agg_addr(p, e, at), agg);
  exp_set_addr(e, temp, 0);
#endif
}

// The value of an 'and' or 'or' is stored to a temporary slot on each path,
// and loaded after the paths join.
struct LogicalJoin {
  SlotId slot;
  BlockId end;
};

// Called after the left operand of 'and' or 'or'. The right operand is only
// evaluated when the left one hasn't determined the final result.
static void emit_logical_begin(Parser* p,
                               BinOpr op,
                               const ExpDesc* e,
                               SrcLoc at,
                               LogicalJoin* join) {
#if EMIT
  Ref left = emit_to_ref(p, e, ty_bool, at);
  join->slot = il_slot_add(&p->il, IT_I32, (NameId){IL_SLOT_UNNAMED});
  join->end = il_block_declare(&p->il);
  il_emit(&p->il, OP_STORE, IT_I32, left, il_slot_addr(&p->il, join->slot));
  if (op == OPR_AND) {
    il_branch(&p->il, left, join->end);
  } else {
    BlockId right = il_block_declare(&p->il);
    il_branch(&p->il, left, right);
    il_jump(&p->il, join->end);
    il_block_start(&p->il, right);
  }
#endif
}

static void emit_logical_end(Parser* p, const ExpDesc* rhs, SrcLoc at, const LogicalJoin* join) {
#if EMIT
  Ref right = emit_to_ref(p, rhs, ty_bool, at);
  il_emit(&p->il, OP_STORE, IT_I32, right, il_slot_addr(&p->il, join->slot));
  il_block_start(&p->il, join->end);
#endif
}

// Makes e the value of the 'and' or 'or' that join was used for.
static void emit_logical_result(ExpDesc* e, const LogicalJoin* join) {
#if EMIT
  e->kind = EK_LOCAL;
  e->slot = join->slot;
#else
  exp_mark_non_const(e);
#endif
}

// Makes e the 'not' of the bool e.
static void emit_not(Parser* p, ExpDesc* e, SrcLoc at) {
#if EMIT
  if (e->type.u != TY_BOOL) {
    exp_mark_unsupported(e);
    return;
  }
  // A bool is 0 or 1.
  Ref v = emit_to_ref(p, e, ty_bool, at);
  e->ref = il_emit(&p->il, OP_XOR, IT_I32, v, il_const_int(&p->il, IT_I32, 1));
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

#if EMIT
static Ref emit_load_word(Parser* p, Ref addr, u32 offset) {
  return il_emit(&p->il, OP_LOAD, IT_I64, emit_offset_addr(p, addr, offset), 0);
}

// Makes e whether the function values e and rhs are equal, which is when both
// their code and environment are. A value is null if its code is, so only that
// is compared against null.
static void emit_func_equal(Parser* p, ExpDesc* e, SrcLoc e_at, const ExpDesc* rhs, SrcLoc rhs_at) {
  IlOp eq = il_compare_op(OPR_EQ, /*is_unsigned=*/true);
  Ref zero = il_const_int(&p->il, IT_I64, 0);
  if (e->type.u == TY_NULL || rhs->type.u == TY_NULL) {
    bool left_null = e->type.u == TY_NULL;
    Ref addr = left_null ? emit_agg_addr(p, rhs, rhs_at) : emit_agg_addr(p, e, e_at);
    e->ref = il_emit(&p->il, eq, IT_I64, emit_load_word(p, addr, 0), zero);
  } else {
    Ref left = emit_agg_addr(p, e, e_at);
    Ref right = emit_agg_addr(p, rhs, rhs_at);
    Ref code_eq =
        il_emit(&p->il, eq, IT_I64, emit_load_word(p, left, 0), emit_load_word(p, right, 0));
    Ref env_eq =
        il_emit(&p->il, eq, IT_I64, emit_load_word(p, left, 8), emit_load_word(p, right, 8));
    e->ref = il_emit(&p->il, OP_AND, IT_I32, code_eq, env_eq);
  }
  e->kind = EK_REF;
  e->type = ty_bool;
}
#endif

// Makes e the comparison of e and rhs as t, unless they can't be compared yet.
static void emit_compare(Parser* p,
                         BinOpr op,
                         TypeId t,
                         ExpDesc* e,
                         SrcLoc e_at,
                         const ExpDesc* rhs,
                         SrcLoc rhs_at,
                         SrcLoc at) {
#if EMIT
  if (type_is_function(p, t)) {
    emit_func_equal(p, e, e_at, rhs, rhs_at);
    if (op == OPR_NE) {
      emit_not(p, e, e_at);
    }
    return;
  }
  bool is_pointer = type_is_pointer(p, t);
  bool is_codepoint = t.u == TY_CODEPOINT;
  if (t.u != TY_BOOL && !type_is_integer(t) && !type_is_float(t) && !is_pointer && !is_codepoint) {
    exp_mark_unsupported(e);
    return;
  }
  Ref left = emit_to_ref(p, e, t, e_at);
  Ref right = emit_to_ref(p, rhs, t, rhs_at);
  IlOp cmp = il_compare_op(op, type_is_unsigned(t) || is_pointer || is_codepoint);
  e->kind = EK_REF;
  e->ref = il_emit(&p->il, cmp, il_type_of(p, t, at), left, right);
#else
  exp_mark_non_const(e);
#endif
}

// Makes e the result of the arithmetic operator op on e and rhs as t, unless
// it can't be emitted yet. A shift count keeps its own type.
static void emit_arith(Parser* p,
                       BinOpr op,
                       TypeId t,
                       ExpDesc* e,
                       SrcLoc e_at,
                       const ExpDesc* rhs,
                       SrcLoc rhs_at,
                       SrcLoc at) {
#if EMIT
  if (t.u == TY_STR) {
    emit_str_add(p, e, rhs, e_at);
    return;
  }
  // t can also be unknown.
  if (!type_is_integer(t) && !type_is_float(t)) {
    exp_mark_unsupported(e);
    return;
  }
  bool is_shift = op == OPR_SHL || op == OPR_SHR;
  Ref left = emit_to_ref(p, e, t, e_at);
  Ref right = emit_to_ref(p, rhs, is_shift ? type_concrete(rhs->type) : t, rhs_at);
  IlOp il_op = il_arith_op(op, type_is_unsigned(t));
  Ref v = il_emit(&p->il, il_op, il_type_of(p, t, at), left, right);
  // The other ops can't take an in range value out of range.
  bool can_carry =
      il_op == OP_ADD || il_op == OP_SUB || il_op == OP_MUL || il_op == OP_DIV || il_op == OP_SHL;
  if (can_carry && type_is_integer(t)) {
    v = emit_extend_narrow(p, v, t);
  }
  e->kind = EK_REF;
  e->ref = v;
#else
  exp_mark_non_const(e);
#endif
}

// Makes e its own address.
static void emit_addr_of(Parser* p, ExpDesc* e) {
#if EMIT
  if (e->kind == EK_LOCAL) {
    e->ref = il_slot_addr(&p->il, e->slot);
    e->kind = EK_REF;
  } else if (e->kind == EK_ADDR) {
    e->ref = emit_addr(p, e);
    e->kind = EK_REF;
  } else {
    ASSERT(e->kind == EK_REF && e->ref == 0);
  }
#else
  exp_mark_non_const(e);
#endif
}

// Makes e the unary '-' of the signed integer or float e.
static void emit_neg(Parser* p, ExpDesc* e, SrcLoc at) {
#if EMIT
  TypeId t = e->type;
  IlType ty = il_type_of(p, t, at);
  Ref v = il_emit(&p->il, OP_NEG, ty, emit_to_ref(p, e, t, at), 0);
  if (type_is_integer(t)) {
    v = emit_extend_narrow(p, v, t);
  }
  e->kind = EK_REF;
  e->ref = v;
#else
  exp_mark_non_const(e);
#endif
}

// Makes e the '~' of the integer e.
static void emit_complement(Parser* p, ExpDesc* e, SrcLoc at) {
#if EMIT
  TypeId t = e->type;
  IlType ty = il_type_of(p, t, at);
  // Only the bits of t's width are flipped, so that a narrow unsigned value
  // stays zero-extended.
  int bits = type_int_bits(t);
  u64 mask = type_is_unsigned(t) && bits < 32 ? (1ull << bits) - 1 : ~0ull;
  Ref v = emit_to_ref(p, e, t, at);
  e->ref = il_emit(&p->il, OP_XOR, ty, v, il_const_int(&p->il, ty, mask));
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

static void emit_deref(Parser* p, ExpDesc* e, TypeId pointee, SrcLoc at) {
#if EMIT
  if (!type_has_layout(p, pointee)) {
    error_at(p, at, "This expression isn't supported yet.");
  }
  exp_set_addr(e, emit_to_ref(p, e, e->type, at), 0);
#else
  exp_mark_non_const(e);
#endif
}

// Makes e, a pointer, the value that it points to.
static void deref(Parser* p, ExpDesc* e, SrcLoc at) {
  e->shape = SH_LVALUE;
  if (type_is_unchecked(e->type)) {
    emit_unsupported(e);
    return;
  }
  if (!type_is_pointer(p, e->type)) {
    error_at(p, at, "'*' expects a pointer, not %s.", type_str(p, e->type));
  }
  // Pointer constants can only be null.
  if (e->kind == EK_CONST) {
    error_at(p, at, "Can't dereference a null constant.");
  }
  TypeId pointee = type_info(p, e->type)->Ptr.pointee;
  emit_deref(p, e, pointee, at);
  e->type = pointee;
}

// star_operand -> '*' {'*'} (type | primary)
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
    *t = type(p);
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
  if (type_is_unchecked(t)) {
    emit_unsupported(e);
    return;
  }
  bool is_signed_int = type_is_integer(t) && !type_is_unsigned(t);
  if (neg && !is_signed_int && !type_is_float(t)) {
    error_at(p, at, "'-' expects a signed integer or a float, not %s.", type_str(p, t));
  }
  if (!neg && !type_is_integer(t)) {
    error_at(p, at, "'~' expects an integer, not %s.", type_str(p, t));
  }
  if (e->kind != EK_CONST) {
    if (neg) {
      emit_neg(p, e, at);
    } else {
      emit_complement(p, e, at);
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
    r = type_is_unsigned(t) ? (((ConstInt)1 << type_int_bits(t)) - 1) ^ e->cv.i : ~e->cv.i;
  } else if (__builtin_sub_overflow((ConstInt)0, e->cv.i, &r)) {
    error_at(p, at, "Constant overflows.");
  }
  check_int_fits(p, r, t, at);
  e->cv.i = r;
}

// subexpr -> (primary | unop subexpr) { binop subexpr }
// where binop is any binary operator with a priority higher than `limit`.
static void subexpr(Parser* p, int limit, ExpDesc* e) {
  SrcLoc start = p->ls.pos.t.loc;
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
        emit_not(p, e, at);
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
      // & of a slice is write access to its elements, so it's a MutSlice of
      // them, not a pointer. The layouts are the same.
      if (e->shape == SH_MUTABLE_SLICE) {
        TypeId elem = type_first_arg(p, e->type);
        e->type = type_instance(p, p->mutslice_generic, &elem, at);
        e->shape = SH_VALUE;
        break;
      }
      if (e->shape == SH_READ_ONLY_SLICE) {
        error_at(p, at, "Can't make a MutSlice from %s.", type_str(p, e->type));
      }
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
}

// The { binop subexpr } loop of subexpr(). It's separate so that
// sizeof_operand() can continue an expression after already parsing a
// primary. `start` is the location of the left operand.
static void binop_rest(Parser* p, int limit, ExpDesc* e, SrcLoc start) {
  BinOpr op = tok_to_binopr(T(p));
  while (op != OPR_NONE && priority[op] > limit) {
    SrcLoc at = p->ls.pos.t.loc;
    next(p);
    emit_infix(p, e, start);
    if (op == OPR_NOTIN) {
      check(p, TK_IN);
    }
    const char* logical = op == OPR_AND ? "'and'" : op == OPR_OR ? "'or'" : NULL;
    LogicalJoin join = {0};
    if (logical) {
      expect_bool(p, e, at, logical);
      emit_logical_begin(p, op, e, start, &join);
    }
    SrcLoc rhs_at = p->ls.pos.t.loc;
    ExpDesc rhs;
    subexpr(p, priority[op], &rhs);
    if (logical) {
      expect_bool(p, &rhs, rhs_at, logical);
      emit_logical_end(p, &rhs, rhs_at, &join);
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
    if (op >= OPR_LT && op <= OPR_GE && is_agg) {
      error_at(p, at, "Can't order %s.", type_str(p, e->type));
    }
    e->shape = SH_VALUE;
    bool is_compare = op >= OPR_EQ && op <= OPR_GE;
    bool is_arith = op >= OPR_BOR && op <= OPR_MOD;
    if ((op == OPR_EQ || op == OPR_NE) && is_agg) {
      eq_call(p, e, start, &rhs, rhs_at);
      if (op == OPR_NE) {
        emit_not(p, e, at);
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
        emit_compare(p, op, t, e, start, &rhs, rhs_at, at);
      }
      e->type = ty_bool;
    } else if (op == OPR_IN || op == OPR_NOTIN) {
      contains_call(p, e, start, &rhs, rhs_at);
      if (op == OPR_NOTIN) {
        emit_not(p, e, at);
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
    } else if (is_arith) {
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
      if (both_const && !type_is_unchecked(t) && t.u != TY_STR) {
        fold_arith(p, op, t, e, &rhs, at);
      } else {
        emit_arith(p, op, t, e, start, &rhs, rhs_at, at);
      }
      e->type = t;
    } else {
      e->type = ty_unknown;
      emit_unsupported(e);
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
  return emit_to_ref(p, e, ty_bool, at);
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

#define MAX_TARGETS 8

// Loop variables, which are bound after the expression that's iterated.
struct Targets {
  u32 num_targets;
  NameId name[MAX_TARGETS];
  SrcLoc at[MAX_TARGETS];
};

// The methods that a loop calls, and the types of its loop variables.
struct ForIter {
  Method make;  // __iter__ or __iter_ptr__
  Method next;
  bool has_make;  // false if the iterable is the iterator
  bool has_next;  // false if the iterable isn't a struct
  TypeId types[MAX_TARGETS];
};

// A 'with' whose body is being parsed. __exit__ is called on the manager at
// every way out of the body.
struct With {
#if EMIT
  Ref manager;  // the manager's address
  Method exit;
  SrcLoc at;
  // __enter__'s result. It's only kept if there's an 'as' name, or if __exit__
  // takes it, either of which can be without the other.
  SlotId result;
#endif
  With* outer;  // the enclosing 'with' in the same function, or NULL
};

// A loop whose body is being parsed.
struct Loop {
#if EMIT
  BlockId head;  // where continue goes
  BlockId exit;  // where break goes
#endif
  const With* with;  // the innermost 'with' outside the loop
  bool has_break;
};

static void emit_loop_begin(Parser* p, Loop* loop) {
#if EMIT
  loop->head = il_block_declare(&p->il);
  loop->exit = il_block_declare(&p->il);
  il_block_start(&p->il, loop->head);
#endif
}

// A false condition leaves the loop.
static void emit_loop_cond(Parser* p, const Loop* loop, Ref condition) {
#if EMIT
  il_branch(&p->il, condition, loop->exit);
#endif
}

// ends is whether the loop never exits.
static void emit_loop_end(Parser* p, const Loop* loop, Flow flow, bool ends) {
#if EMIT
  // The end of the body goes back to the head, unless the body always ends in
  // a return (or a break or continue, which jump themselves).
  if (flow == FLOW_FALLS_THROUGH) {
    il_jump(&p->il, loop->head);
  }
  // Nothing jumps to the exit of a 'for:' without a break, so it's declared
  // but never started.
  if (!ends) {
    il_block_start(&p->il, loop->exit);
  }
#endif
}

// kind is TK_BREAK or TK_CONTINUE. Both leave the body of each 'with' inside
// the loop.
static void emit_loop_jump(Parser* p, const Loop* loop, TokenKind kind) {
#if EMIT
  emit_with_exits(p, loop->with);
  il_jump(&p->il, kind == TK_BREAK ? loop->exit : loop->head);
#endif
}

// Returns the block that a false condition goes to, which the caller starts.
static BlockId emit_branch_if_false(Parser* p, Ref condition) {
  BlockId target = {0};
#if EMIT
  target = il_block_declare(&p->il);
  il_branch(&p->il, condition, target);
#endif
  return target;
}

// After an if branch's suite. A suite that falls through jumps to *end, which
// is declared when it's first needed. Then next_branch starts.
static void emit_if_branch_end(Parser* p, Flow flow, BlockId* end, BlockId next_branch) {
#if EMIT
  if (flow == FLOW_FALLS_THROUGH) {
    if (end->u == IL_BLOCK_NONE) {
      *end = il_block_declare(&p->il);
    }
    il_jump(&p->il, *end);
  }
  il_block_start(&p->il, next_branch);
#endif
}

// The else suite, or the last condition being false, continues into the end
// block, if any branch needed one.
static void emit_if_end(Parser* p, BlockId end) {
#if EMIT
  if (end.u != IL_BLOCK_NONE) {
    il_block_start(&p->il, end);
  }
#endif
}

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

// Returns the address of a comprehension's list, which is zeroed before its
// loop. The element type isn't known yet, but every List{T} has the same layout.
static Ref emit_comprehension_begin(Parser* p) {
#if EMIT
  AggId agg = type_agg(p, p->untyped_list);
  Ref list = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, list, agg.u);
  return list;
#else
  return 0;
#endif
}

// A false condition skips the element, and goes on to the next.
static void emit_comprehension_filter(Parser* p, const Loop* loop, Ref condition) {
#if EMIT
  il_branch(&p->il, condition, loop->head);
#endif
}

// Makes e the comprehension's list, whose type is already in e.
static void emit_comprehension_end(ExpDesc* e, Ref list) {
#if EMIT
  exp_set_addr(e, list, 0);
#else
  exp_mark_non_const(e);
#endif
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
  SrcLoc iterable_at = p->ls.pos.t.loc;
  ExpDesc iterable;
  ForIter it;
  for_iterable(p, &iterable, &it, t.num_targets, by_pointer);
  // Loop variables are always new, so they shadow any outer name.
  Local* vars[MAX_TARGETS];
  for (u32 i = 0; i < t.num_targets; ++i) {
    vars[i] = declare_local(p, t.name[i], t.at[i], LK_VAR);
    vars[i]->type = it.types[i];
    emit_local_slot(p, vars[i], t.at[i]);
  }
  for_iterate(p, &loop, &iterable, &it, vars, t.num_targets, iterable_at);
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
  if (type_is_unchecked(elem_type)) {
    elem_type = check_store_inferred(p, &v, elem_at);
  }
  e->type = type_instance(p, p->list_generic, &elem_type, at);
  emit_list_append(p, list, e->type, &v, elem_at);
  emit_loop_end(p, &loop, FLOW_FALLS_THROUGH, /*ends=*/false);
  if (T(p) != TK_FOR) {
    check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  }
  // Both lexed the same text from elem, so a difference means some lexer state
  // isn't restored by lex_rewind().
  ASSERT(lex_same_pos_for_testing(&p->ls, &at_for, &p->ls.pos));
  lex_rewind(&p->ls, &end);
  pop_locals(p, base);
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  emit_comprehension_end(e, list);
}

#if EMIT
// Where a struct or array literal is built. In a constant context, it's an
// image at image in p->image, and otherwise it's the temporary at temp, which
// is 0 for a literal that isn't emitted.
typedef struct LiteralEmit {
  Ref temp;
  u32 image;
  u32 elem_size;  // an array's
} LiteralEmit;
#else
typedef int LiteralEmit;
#endif

// The literal is built in a temporary, because most uses of it, such as an
// argument or a field of another literal, have nowhere else to build it. The
// exception is new's operand, which is built in new's allocation.
static void emit_struct_literal_begin(Parser* p,
                                      LiteralEmit* lit,
                                      TypeId st,
                                      bool in_new,
                                      SrcLoc at) {
#if EMIT
  if (!type_is_struct(p, st) || !type_has_layout(p, st)) {
    error_at(p, at, "This struct literal isn't supported yet.");
  }
  if (p->const_context) {
    lit->image = image_begin(p, type_size(p, st));
    image_add_field(p, st, lit->image);
  } else if (in_new) {
    lit->temp = emit_alloc_one(p, /*zeroed=*/false, st, at);
    emit_agg_init(p, lit->temp, st);
  } else {
    lit->temp = emit_agg_temp(p, type_info(p, st)->agg);
    emit_agg_init(p, lit->temp, st);
  }
#endif
}

// Every element is stored, so the temporary doesn't need initializing. A
// constant's image starts empty and grows with each element, so that too many
// elements are an error after the literal rather than a write past its end.
static void emit_array_literal_begin(Parser* p, LiteralEmit* lit, TypeId t, SrcLoc at) {
#if EMIT
  if (!type_has_layout(p, t)) {
    error_at(p, at, "This array literal isn't supported yet.");
  }
  if (p->const_context) {
    lit->image = image_begin(p, 0);
  } else {
    lit->temp = emit_agg_temp(p, type_agg(p, t));
  }
  lit->elem_size = type_size(p, type_info(p, t)->Arr.elem);
#endif
}

#if EMIT
static void emit_literal_store(Parser* p,
                               const LiteralEmit* lit,
                               TypeId t,
                               const ExpDesc* v,
                               u32 offset,
                               SrcLoc at) {
  if (p->const_context) {
    image_add_const(p, t, v, lit->image + offset, at);
  } else if (lit->temp) {
    ExpDesc dst = {.type = t, .kind = EK_ADDR, .base = lit->temp, .offset = offset};
    emit_assign_to_addr(p, &dst, v, at);
  }
}
#endif

static void emit_field_store(Parser* p,
                             const LiteralEmit* lit,
                             const Field* f,
                             const ExpDesc* v,
                             SrcLoc at) {
#if EMIT
  emit_literal_store(p, lit, f->type, v, f->offset, at);
#endif
}

static void emit_element_store(Parser* p,
                               const LiteralEmit* lit,
                               TypeId elem,
                               const ExpDesc* v,
                               u32 index,
                               SrcLoc at) {
#if EMIT
  u32 offset = index * lit->elem_size;
  if (p->const_context) {
    image_extend(p, lit->image + offset + lit->elem_size);
  }
  emit_literal_store(p, lit, elem, v, offset, at);
#endif
}

// Makes e the finished literal of type t. A constant literal's kind has
// already been set.
static void emit_literal_end(Parser* p, const LiteralEmit* lit, ExpDesc* e, TypeId t) {
#if EMIT
  if (p->const_context) {
    e->data = image_end(p, lit->image, type_align(p, t), /*writable=*/false);
  } else {
    exp_set_addr(e, lit->temp, 0);
  }
#else
  if (!p->const_context) {
    exp_mark_non_const(e);
  }
#endif
}

// Returns T if t is List{T}, and otherwise ty_unknown.
static TypeId type_list_elem(Parser* p, TypeId t) {
  if (!type_is_instance(p, t) || type_info(p, t)->Inst.generic.u != p->list_generic.u) {
    return ty_unknown;
  }
  return type_first_arg(p, t);
}

// The storage is allocated once, with no spare capacity, and each element is
// stored directly into it. The count isn't known until the ']', so the
// allocation's count is set by emit_list_literal_end(). lit->temp is
// the storage rather than the literal, which is only built at the end.
static void emit_list_literal_begin(Parser* p, LiteralEmit* lit, TypeId elem, SrcLoc at) {
#if EMIT
  if (!type_has_layout(p, elem)) {
    return;
  }
  // A negative count is an error in the runtime, so a count that isn't set
  // fails at the allocation rather than allowing stores past it.
  ExpDesc num = {.type = ty_i64, .kind = EK_CONST, .cv.i = -1};
  ExpDesc data;
  emit_alloc(p, &data, /*zeroed=*/false, elem, &num, at);
  lit->temp = data.ref;
  lit->elem_size = type_size(p, elem);
#endif
}

#if EMIT
static void emit_named_field_store(Parser* p,
                                   Ref agg,
                                   TypeId t,
                                   NameId name,
                                   const ExpDesc* v,
                                   SrcLoc at) {
  const Field* f = struct_field(p, t, name);
  ASSERT(f);
  ExpDesc dst = {.type = f->type, .kind = EK_ADDR, .base = agg, .offset = f->offset};
  emit_assign_to_addr(p, &dst, v, at);
}
#endif

// Makes e a temporary of the List type t that holds the stored elements.
static void emit_list_literal_end(Parser* p,
                                  const LiteralEmit* lit,
                                  ExpDesc* e,
                                  TypeId t,
                                  u32 count,
                                  SrcLoc at) {
#if EMIT
  if (count != 0 && !lit->temp) {
    exp_mark_unsupported(e);
    return;
  }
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
  ExpDesc num = {.type = ty_i64, .kind = EK_CONST, .cv.i = count};
  emit_named_field_store(p, list, t, p->ls.ctx->name__data, &data, at);
  emit_named_field_store(p, list, t, p->ls.ctx->name__len, &num, at);
  emit_named_field_store(p, list, t, p->ls.ctx->name__cap, &num, at);
#else
  exp_mark_non_const(e);
#endif
}

// An element of a list or array literal, or a key or value of a dict literal,
// checked against `elem` if it's known.
static void list_element(Parser* p, TypeId elem, ExpDesc* v, SrcLoc at) {
  expr_expect(p, elem, v);
  if (!type_is_unchecked(elem)) {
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
  p->literal_expected = ty_unknown;
  SrcLoc at = p->ls.pos.t.loc;
  u32 depth = p->ls.pos.bracket_depth;
  e->shape = SH_VALUE;
  e->type = ty_unknown;
  next(p);
  bool is_array = type_is_array(p, expected);
  TypeId elem_type = is_array ? type_info(p, expected)->Arr.elem : type_list_elem(p, expected);
  bool elem_type_from_first = !is_array && type_is_unchecked(elem_type);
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
    emit_array_literal_begin(p, &lit, expected, at);
  }
  if (T(p) != TK_RSQUARE) {
    SrcLoc elem_at = p->ls.pos.t.loc;
    ExpDesc v;
    list_element(p, elem_type, &v, elem_at);
    if (elem_type_from_first) {
      elem_type = check_store_inferred(p, &v, elem_at);
    }
    if (!is_array) {
      emit_list_literal_begin(p, &lit, elem_type, at);
    }
    emit_element_store(p, &lit, elem_type, &v, 0, elem_at);
    count = 1;
    while (optional(p, TK_COMMA)) {
      if (T(p) == TK_RSQUARE) {
        break;  // trailing comma
      }
      elem_at = p->ls.pos.t.loc;
      list_element(p, elem_type, &v, elem_at);
      emit_element_store(p, &lit, elem_type, &v, count, elem_at);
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
  } else if (count == 0 && type_is_unchecked(elem_type)) {
    error_at(p, at, "Can't infer a type from an empty list.");
  } else if (!type_is_unchecked(elem_type)) {
    e->type = type_instance(p, p->list_generic, &elem_type, at);
  }
  if (is_array && p->const_context) {
    e->kind = EK_CONST_DATA;
  }
  if (is_array) {
    emit_literal_end(p, &lit, e, expected);
  } else {
    emit_list_literal_end(p, &lit, e, e->type, count, at);
  }
}

// Returns the address of a zeroed Dict t for a literal's pairs to be added
// to.
static Ref emit_dict_literal_begin(Parser* p, TypeId t) {
#if EMIT
  AggId agg = type_agg(p, t);
  Ref dict = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, dict, agg.u);
  return dict;
#else
  return 0;
#endif
}

static void emit_dict_literal_end(ExpDesc* e, Ref dict) {
#if EMIT
  exp_set_addr(e, dict, 0);
#else
  exp_mark_non_const(e);
#endif
}

// A key and value of a dict literal, which are parsed before they're added,
// since the first pair can decide the literal's type.
struct DictPair {
  ExpDesc key;
  ExpDesc value;
  SrcLoc key_at;
  SrcLoc value_at;
};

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
  p->literal_expected = ty_unknown;
  SrcLoc at = p->ls.pos.t.loc;
  next(p);
  if (p->const_context) {
    error_at(p, at, "A dict can't be a constant yet.");
  }
  e->shape = SH_VALUE;
  e->type = expected;
  TypeId args[2] = {ty_unknown, ty_unknown};  // K and V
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
    emit_dict_store(p, dict, e->type, &pair);
    while (optional(p, TK_COMMA)) {
      if (T(p) == TK_RBRACE) {
        break;  // trailing comma
      }
      dict_pair(p, args, &pair);
      emit_dict_store(p, dict, e->type, &pair);
    }
  }
  check_match(p, TK_RBRACE, TK_LBRACE, at);
  emit_dict_literal_end(e, dict);
}

// The operand of sizeof, alignof or new is either a type or an expression.
// Builtin types and '[' always start a type, so sizeof([2]int) is
// a type, and an expression needs extra parentheses, as in sizeof(([1, 2])).
// A name or TypeName is parsed as a postfix chain, which is a type if it's
// TypeName or module.TypeName, and is otherwise continued as an expression.
// Leading '*'s are decided after their operand, so sizeof(*int)
// is a pointer's size and sizeof(*p) is the pointee's. Returns true for a
// type, which is then e->type, and otherwise e is the expression.
static bool type_or_expr(Parser* p, ExpDesc* e) {
  TokenKind k = T(p);
  if (is_builtin_type(k) || k == TK_LSQUARE) {
    e->type = type(p);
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

static IlMark emit_mark(Parser* p) {
#if EMIT
  return il_mark(&p->il);
#else
  return (IlMark){0};
#endif
}

static void emit_rewind(Parser* p, IlMark m) {
#if EMIT
  il_rewind(&p->il, m);
#endif
}

// Only the operand's type is used, so it's not evaluated, as in C. A constant
// has the type that a declaration would give it.
static TypeId sizeof_operand(Parser* p) {
  SrcLoc at = p->ls.pos.t.loc;
  IlMark mark = emit_mark(p);
  ExpDesc e;
  type_or_expr(p, &e);
  emit_rewind(p, mark);
  check_complete(p, e.type, at);
  return type_concrete(e.type);
}

static const AggInfo* struct_agg(Parser* p, TypeId st) {
  return il_agg(p->ls.ctx, type_info(p, st)->agg);
}

// Whether a type's size and alignment are known. They're not for a struct
// until the end of its definition, or for a struct with a field whose layout
// isn't known, as with an instance whose type argument is unknown. An array
// has a layout if its element type does. Dependent
// types don't have layouts, not even pointers, because generic definitions
// are never laid out or emitted.
static bool type_has_layout(Parser* p, TypeId t) {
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

static u32 type_size(Parser* p, TypeId t) {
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
static u32 type_align(Parser* p, TypeId t) {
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

// The type that a scalar is loaded and stored as.
static IlType il_mem_type_of(Parser* p, TypeId t) {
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

static u32 method_tag(TypeId receiver, NameId name) {
  return hashtable_tag_of_key((u64)receiver.u << 32 | name.u);
}

// Returns the slot of receiver's method named name, or the empty slot where it
// would be inserted.
static HashSlot* method_slot(Parser* p, TypeId receiver, NameId name, u32 tag) {
  HashSlot* slot;
  hashtable_find(&p->method_index, tag, slot,
                 p->methods.items[slot->val].receiver.u == receiver.u &&
                     p->methods.items[slot->val].name.u == name.u);
  return slot;
}

static const Method* method_find(Parser* p, TypeId receiver, NameId name) {
  HashSlot* slot = method_slot(p, receiver, name, method_tag(receiver, name));
  return slot->tag != 0 ? &p->methods.items[slot->val] : NULL;
}

#if EMIT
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
static NameId instance_sym_name(Parser* p, TypeId inst) {
  const TypeInfo* generic = type_info(p, type_info(p, inst)->Inst.generic);
  p->sym_name.num = 0;
  sym_name_append_name(p, generic->Gen.name);
  sym_name_append_args(p, inst);
  u32 len = p->sym_name.num;
  vec_reserve(p->ls.ctx, &p->sym_name, LEX_PADDING);
  memset(&p->sym_name.items[len], 0, LEX_PADDING);
  return lex_intern_copy(p->ls.ctx, p->sym_name.items, len);
}
#endif

// Foreign methods don't have symbols yet.
static void emit_method_instance_sym(Parser* p, MethodInstance* mi) {
#if EMIT
  if (p->methods.items[mi->method].is_foreign) {
    mi->sym = (SymId){FUNC_NO_SYM};
    return;
  }
  Ctx* ctx = p->ls.ctx;
  u32 module = type_info(p, type_info(p, mi->inst)->Inst.generic)->Gen.module;
  mi->sym =
      ctx_method_sym_add(ctx, instance_sym_name(p, mi->inst), p->methods.items[mi->method].name,
                         module == MODULE_ROOT ? NULL : ctx->modules.items[module]);
#endif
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
static NOINLINE bool instance_method_lookup(Parser* p,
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
static bool method_lookup(Parser* p, TypeId t, NameId name, SrcLoc at, Method* method) {
  if (!type_is_struct(p, t)) {
    return false;
  }
  // Instances are handled out of line, so that this is small enough to inline
  // for other structs, such as for each 'for' over a range.
  if (type_is_instance(p, t)) {
    return instance_method_lookup(p, t, name, at, method);
  }
  const Method* found = method_find(p, t, name);
  if (!found) {
    return false;
  }
  *method = *found;
  return true;
}

// Finds the methods for a loop over iterable. The type of loop variable i is
// the pointee of __next__'s out parameter i.
static void for_iter_find(Parser* p,
                          TypeId iterable,
                          u32 num_targets,
                          bool by_pointer,
                          ForIter* it,
                          SrcLoc at) {
  it->has_make = false;
  it->has_next = false;
  if (type_is_unchecked(iterable)) {
    for (u32 i = 0; i < num_targets; ++i) {
      it->types[i] = ty_unknown;
    }
    return;
  }
  // A type can't have both methods, so the order they're looked up in doesn't
  // matter. Containers are more common than iterators, so __iter__ is first.
  Ctx* ctx = p->ls.ctx;
  TypeId iter = iterable;
  NameId make = by_pointer ? ctx->name___iter_ptr__ : ctx->name___iter__;
  it->has_make = method_lookup(p, iterable, make, at, &it->make);
  if (by_pointer && !it->has_make) {
    error_at(p, at, "%s can't be iterated by pointer.", type_str(p, iterable));
  }
  if (it->has_make) {
    iter = type_info(p, it->make.type)->Func.ret;
    it->has_next = method_lookup(p, iter, ctx->name___next__, at, &it->next);
    if (!it->has_next) {
      error_at(p, at, "%s.%s returns %s, which isn't an iterator.", type_str(p, iterable),
               name_str(p, make), type_str(p, iter));
    }
  } else {
    it->has_next = method_lookup(p, iterable, ctx->name___next__, at, &it->next);
    if (!it->has_next) {
      error_at(p, at, "%s isn't iterable.", type_str(p, iterable));
    }
  }
  const TypeInfo* next_info = type_info(p, it->next.type);
  if (next_info->Func.num_params - 1 != num_targets) {
    error_at(p, at, "The loop has %u variable%s, but %s.__next__ has %u out parameter%s.",
             num_targets, num_targets == 1 ? "" : "s", type_str(p, iter),
             next_info->Func.num_params - 1, next_info->Func.num_params == 2 ? "" : "s");
  }
  for (u32 i = 0; i < num_targets; ++i) {
    it->types[i] =
        type_info(p, p->param_types.items[next_info->Func.first_param + 1 + i])->Ptr.pointee;
    if (by_pointer && !type_is_pointer(p, it->types[i])) {
      error_at(p, at, "%s.__iter_ptr__ returns %s, which doesn't give pointers.",
               type_str(p, iterable), type_str(p, iter));
    }
  }
}

static const Field* struct_field(Parser* p, TypeId st, NameId name) {
  const TypeInfo* info = type_info(p, st);
  for (u32 i = 0; i < info->St.num_fields; ++i) {
    const Field* f = &p->fields.items[info->St.first_field + i];
    if (f->name.u == name.u) {
      return f;
    }
  }
  return NULL;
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

static NOINLINE NORETURN void field_error(Parser* p, TypeId st, NameId name, SrcLoc at) {
  error_at(p, at, "'%s' isn't a field of %s.", name_str(p, name), type_str(p, st));
}

#if EMIT
// A call's emitted arguments. A RESULTAGG for an aggregate result is at
// args[0]. It's followed by the address of the capture block, for a nested
// function that captures, and then the arguments start at args[first].
typedef struct CallEmit {
  // The arguments, after the RESULTAGG of an aggregate result and a nested
  // function's capture block, if there are either. A method's self is one of
  // the arguments.
  Ref args[MAX_CALL_ARGS + 2];
  u32 first;       // the index of the first argument in args
  Ref agg_result;  // the address of an aggregate result's temporary
  // A function value's code and environment, for a call through it.
  Ref code;
  Ref env;
} CallEmit;
#else
typedef int CallEmit;  // Unused.
#endif

// An aggregate result is written to a new temporary, and the call's value is
// the temporary, as for a struct literal. The RESULTAGG of its address goes
// before the arguments. It's emitted before them, which doesn't matter because
// the callee only writes to it when it returns.
static void emit_call_begin(Parser* p, CallEmit* call, TypeId ret) {
#if EMIT
  call->first = 0;
  call->agg_result = 0;
  if (type_is_aggregate(p, ret) && type_has_layout(p, ret)) {
    AggId agg = type_agg(p, ret);
    call->agg_result = emit_agg_temp(p, agg);
    call->args[0] = il_emit(&p->il, OP_RESULTAGG, IT_I64, call->agg_result, agg.u);
    call->first = 1;
  }
#endif
}

// Loads the code and environment of callee if it's a function value, or passes
// the address of the capture block if it's a nested function that captures.
// Either is before the arguments, so this is called before them.
static void emit_callee(Parser* p, CallEmit* call, const ExpDesc* callee, SrcLoc at) {
#if EMIT
  if (callee->kind != EK_FUNC) {
    Ref value = emit_agg_addr(p, callee, at);
    call->code = emit_load_word(p, value, 0);
    call->env = emit_load_word(p, value, 8);
  } else if (callee->capture_block) {
    call->args[call->first++] = callee->capture_block;
  }
#endif
}

// Emits argument e, which is the index'th, and has already been checked
// against its parameter's type t.
static void emit_arg(Parser* p, CallEmit* call, u32 index, const ExpDesc* e, TypeId t, SrcLoc at) {
#if EMIT
  if (index >= MAX_CALL_ARGS) {
    error_at(p, at, "Calls can't have more than %d arguments.", MAX_CALL_ARGS);
  }
  Ref* arg = &call->args[call->first + index];
  if (type_is_aggregate(p, t)) {
    Ref addr = emit_agg_addr(p, e, at);
    *arg = il_emit(&p->il, OP_ARGAGG, IT_I64, addr, type_agg(p, t).u);
  } else {
    *arg = emit_to_ref(p, e, t, at);
  }
#endif
}

// Makes e the result of calling the function e with num_args arguments. e's
// type has already been changed to the result's.
static void emit_call_end(Parser* p, const CallEmit* call, ExpDesc* e, u32 num_args, SrcLoc at) {
#if EMIT
  IlType ty = call->agg_result ? IT_VOID : il_type_of(p, e->type, at);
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
#else
  exp_mark_non_const(e);
#endif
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
      TypeId t = has_param ? p->param_types.items[first_param + num_args - 1] : ty_unknown;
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
// A literal of an unchecked type, such as T(...) in a generic, isn't checked.
static void struct_args(Parser* p, ExpDesc* e, bool in_new) {
  SrcLoc at = p->ls.pos.t.loc;
  TypeId st = e->type;
  // Only struct names are followed by '(' in expressions, apart from unchecked
  // types.
  bool has_fields = !type_is_unchecked(st);
  ASSERT(!has_fields || type_is_struct(p, st));
  check_complete(p, st, at);
  // In a constant context, the literal is built as an image in p->image.
  LiteralEmit lit = {0};
  emit_struct_literal_begin(p, &lit, st, in_new, at);
  u32 num_fields = has_fields ? type_info(p, st)->St.num_fields : 0;
  u32 first_field = has_fields ? type_info(p, st)->St.first_field : 0;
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
        if (has_fields) {
          const Field* f = struct_field(p, st, name);
          if (!f) {
            field_error(p, st, name, name_at);
          }
          field = (u32)(f - &p->fields.items[first_field]);
        }
        check(p, TK_EQ);
      }
      // f points into p->fields, and parsing the argument can add to fields,
      // by naming an instance for the first time, as in
      // Outer(.p=Pair{int, str}(1, "x")). So f is found again after it.
      const Field* f = NULL;
      if (has_fields) {
        if (field == num_fields) {
          error_at(p, field_at, "Too many arguments for %s, which has %u field%s.", type_str(p, st),
                   num_fields, num_fields == 1 ? "" : "s");
        }
        f = &p->fields.items[first_field + field];
        if (given[field]) {
          error_at(p, field_at, "Field '%s' is given twice.", name_str(p, f->name));
        }
        given[field] = true;
        ++field;
      }
      SrcLoc arg_at = p->ls.pos.t.loc;
      ExpDesc arg;
      expr_expect(p, f ? f->type : ty_unknown, &arg);
      if (f) {
        f = &p->fields.items[first_field + field - 1];
      }
      check_not_void(p, &arg, arg_at);
      if (p->const_context && !exp_is_const(&arg)) {
        error_at(p, arg_at, "Expected a constant expression.");
      }
      if (f) {
        if (!assignable(p, arg.type, f->type)) {
          error_at(p, arg_at, "Argument %u is %s, but field '%s' is %s.", num_args,
                   type_str(p, arg.type), name_str(p, f->name), type_str(p, f->type));
        }
        check_store(p, f->type, &arg, arg_at);
      }
      emit_field_store(p, &lit, f, &arg, arg_at);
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

#if EMIT
// Integers of 32 bits or less are extended in an i32 by their own signedness.
static Ref emit_int_cast(Parser* p, Ref v, TypeId from, TypeId t) {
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
#endif

// Makes e the cast of e to t. A cast between pointers and u64 doesn't change e.
static void emit_cast(Parser* p, ExpDesc* e, TypeId t, bool is_bitcast, SrcLoc at) {
#if EMIT
  TypeId from = codepoint_as_u32(e->type);
  t = codepoint_as_u32(t);
  if (is_bitcast || from.u == t.u) {
    return;
  }
  // castable() leaves only numbers, apart from unknown types.
  if (type_is_unchecked(from) || type_is_unchecked(t)) {
    exp_mark_unsupported(e);
    return;
  }
  IlType ty = il_type_of(p, t, at);
  Ref v = emit_to_ref(p, e, from, at);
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
#else
  exp_mark_non_const(e);
#endif
}

// Makes e its field f, or isn't emitted if f is NULL. e's type is still the
// struct, or a pointer to it.
#if EMIT
// Returns the address of the struct that e, a pointer, auto-dereferences to.
// Each pointer but the last is loaded through to get the next one, and the
// last one's value is the address.
static Ref emit_through_pointers(Parser* p, const ExpDesc* e, SrcLoc at) {
  Ref ptr = emit_to_ref(p, e, e->type, at);
  for (TypeId t = type_info(p, e->type)->Ptr.pointee; type_is_pointer(p, t);
       t = type_info(p, t)->Ptr.pointee) {
    ptr = il_emit(&p->il, OP_LOAD, IT_I64, ptr, 0);
  }
  return ptr;
}
#endif

static void emit_field(Parser* p, ExpDesc* e, const Field* f, SrcLoc at) {
#if EMIT
  if (!f) {
    exp_mark_unsupported(e);
    return;
  }
  if (type_is_pointer(p, e->type)) {
    exp_set_addr(e, emit_through_pointers(p, e, at), f->offset);
  } else if (type_is_struct(p, e->type) && e->kind == EK_LOCAL) {
    // A field of a struct local is in the local's slot, so the slot's address
    // is the base.
    exp_set_addr(e, il_slot_addr(&p->il, e->slot), f->offset);
  } else if (type_is_struct(p, e->type) && e->kind == EK_CONST_DATA) {
    // A field of constant data is read from its image.
    exp_set_addr(e, il_const_data(&p->il, e->data), f->offset);
  } else if (type_is_struct(p, e->type) && e->kind == EK_ADDR) {
    // A field of a nested struct is in the same memory as the outer struct, so
    // only the offset changes.
    e->offset += f->offset;
  } else {
    exp_mark_unsupported(e);
  }
#else
  exp_mark_non_const(e);
#endif
}

// Returns the address of the pointer, array, list, slice or str e that's
// indexed, with a constant offset from it in *offset. Returns 0 if it isn't
// emitted.
static Ref emit_index_base(Parser* p, ExpDesc* e, u32* offset, SrcLoc at) {
  *offset = 0;
#if EMIT
  if (type_is_pointer(p, e->type)) {
    return emit_to_ref(p, e, e->type, at);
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
#endif
  return 0;
}

// Makes elem the element at index idx of the pointer or array at base +
// offset, from emit_index_base(). Its type has already been changed to the
// element's. A constant index that fits is kept in the offset, so that a field
// of the element adds to it.
static void emit_index(Parser* p,
                       ExpDesc* elem,
                       Ref base,
                       u32 offset,
                       const ExpDesc* idx,
                       SrcLoc at) {
#if EMIT
  if (base == 0) {
    exp_mark_unsupported(elem);
    return;
  }
  if (!type_has_layout(p, elem->type)) {
    error_at(p, at, "This expression isn't supported yet.");
  }
  u32 size = type_size(p, elem->type);
  exp_set_addr(elem, base, offset);
  if (idx->kind == EK_CONST) {
    ConstInt total = offset + idx->cv.i * size;
    if (total >= 0 && total <= UINT32_MAX) {
      elem->offset = (u32)total;
    } else {
      Ref delta = il_const_int(&p->il, IT_I64, (u64)total);
      elem->base = il_emit(&p->il, OP_ADD, IT_I64, base, delta);
      elem->offset = 0;
    }
    return;
  }
  Ref delta = emit_extend_if_necessary(p, emit_to_ref(p, idx, idx->type, at), idx->type);
  if (size != 1) {
    delta = il_emit(&p->il, OP_MUL, IT_I64, delta, il_const_int(&p->il, IT_I64, size));
  }
  elem->base = il_emit(&p->il, OP_ADD, IT_I64, base, delta);
#else
  exp_mark_non_const(elem);
#endif
}

static void check_index_type(Parser* p, ExpDesc* idx, SrcLoc at) {
  if (!type_is_unchecked(idx->type) && !type_is_integer(idx->type)) {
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
  bool past_end = type_is_array(p, t) && bound->cv.i > type_info(p, t)->Arr.count;
  if (bound->cv.i < 0 || past_end) {
    error_at(p, at, "Slice bound %s is out of range for %s.", int_str(p, bound->cv.i),
             type_str(p, t));
  }
}

// Returns the type of a slice of a t. A str's slice is a str, and anything
// else that can be sliced gives a Slice of its elements.
static TypeId slice_type(Parser* p, TypeId t, SrcLoc at) {
  if (type_is_unchecked(t) || t.u == TY_STR) {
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

#if EMIT
static Ref emit_bound_to_i64(Parser* p, const ExpDesc* bound, SrcLoc at) {
  if (bound->kind == EK_CONST) {
    return il_const_int(&p->il, IT_I64, (u64)bound->cv.i);
  }
  return emit_extend_if_necessary(p, emit_to_ref(p, bound, bound->type, at), bound->type);
}
#endif

// Returns the _data of the List, Slice, MutSlice, or str of type t at base +
// offset, from emit_index_base(), which is the address of its elements.
// Returns 0 if base is 0.
static Ref emit_load_data(Parser* p, TypeId t, Ref base, u32 offset, SrcLoc at) {
#if EMIT
  if (base == 0) {
    return 0;
  }
  const Field* f = struct_field(p, t, p->ls.ctx->name__data);
  ExpDesc data = {.type = f->type, .kind = EK_ADDR, .base = base};
  data.offset = offset + f->offset;
  return emit_to_ref(p, &data, data.type, at);
#else
  return 0;
#endif
}

#if EMIT
// The number of elements of the array, List, Slice, MutSlice, or str of type
// t at base + offset. An array's is a constant, and the others' is their _len.
static ExpDesc exp_element_count(Parser* p, TypeId t, Ref base, u32 offset) {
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
static void emit_check(Parser* p, IlOp cmp, Ref a, Ref b) {
  if (il_ref_is_const(a) && il_ref_is_const(b)) {
    return;
  }
  il_check(&p->il, il_emit(&p->il, cmp, IT_I64, a, b));
}
#endif

// Traps unless idx is less than the number of elements of the array, List,
// Slice, MutSlice, or str of type t at base + offset. A non-constant idx is
// replaced by its i64 value, so that it isn't extended again when it's used.
static void emit_index_check(Parser* p, TypeId t, Ref base, u32 offset, ExpDesc* idx, SrcLoc at) {
#if EMIT
  if (base == 0) {
    return;
  }
  ExpDesc count = exp_element_count(p, t, base, offset);
  Ref i = emit_bound_to_i64(p, idx, at);
  emit_check(p, OP_ULT, i, emit_bound_to_i64(p, &count, at));
  if (idx->kind != EK_CONST) {
    idx->type = ty_i64;
    idx->kind = EK_REF;
    idx->ref = i;
  }
#endif
}

// Makes e a temporary of its type, which is a Slice of the array, list, or
// slice of type t at base + offset, from emit_index_base(), or a str if t is
// a str. A start or end that's left out is NULL.
static void emit_slice(Parser* p,
                       ExpDesc* e,
                       TypeId t,
                       Ref base,
                       u32 offset,
                       const ExpDesc* start,
                       const ExpDesc* end,
                       SrcLoc at) {
#if EMIT
  if (base == 0) {
    exp_mark_unsupported(e);
    return;
  }
  TypeId elem = t.u == TY_STR ? ty_u8 : type_first_arg(p, e->type);
  // The elements are at elems + elems_offset, and there are count of them.
  // The _len of a list, slice, or str is only loaded if it's needed.
  Ref elems = base;
  u32 elems_offset = offset;
  ExpDesc count = exp_element_count(p, t, base, offset);
  if (!type_is_array(p, t)) {
    elems = emit_load_data(p, t, base, offset, at);
    elems_offset = 0;
  }
  ExpDesc zero = {.type = ty_i64, .kind = EK_CONST, .cv.i = 0};
  const ExpDesc* lo = start ? start : &zero;
  const ExpDesc* hi = end ? end : &count;
  // The bounds have to be 0 <= start <= end <= count. A bound that's left
  // out is in range already.
  Ref from = emit_bound_to_i64(p, lo, at);
  Ref to = emit_bound_to_i64(p, hi, at);
  if (end) {
    emit_check(p, OP_ULE, to, emit_bound_to_i64(p, &count, at));
  }
  if (start) {
    emit_check(p, OP_ULE, from, to);
  }
  ExpDesc first = {.type = elem};
  emit_index(p, &first, elems, elems_offset, lo, at);
  ExpDesc data = {.type = type_pointer_to(p, elem), .kind = EK_REF};
  data.ref = emit_addr(p, &first);
  ExpDesc len = {.type = ty_i64, .kind = EK_CONST};
  if (lo->kind == EK_CONST && hi->kind == EK_CONST) {
    len.cv.i = hi->cv.i - lo->cv.i;
  } else {
    len.kind = EK_REF;
    len.ref = il_emit(&p->il, OP_SUB, IT_I64, to, from);
  }
  Ref slice = emit_agg_temp(p, type_agg(p, e->type));
  emit_named_field_store(p, slice, e->type, p->ls.ctx->name__data, &data, at);
  emit_named_field_store(p, slice, e->type, p->ls.ctx->name__len, &len, at);
  exp_set_addr(e, slice, 0);
#else
  exp_mark_non_const(e);
#endif
}

// Makes e, a fixed array, a Slice of all of its elements, as e[:] does.
// Arrays can't have methods, so they're iterated and searched through their
// Slice.
static void slice_whole_array(Parser* p, ExpDesc* e, SrcLoc at) {
  u32 offset;
  Ref base = emit_index_base(p, e, &offset, at);
  TypeId array = e->type;
  e->shape = SH_READ_ONLY_SLICE;
  e->type = slice_type(p, array, at);
  emit_slice(p, e, array, base, offset, NULL, NULL, at);
}

static bool type_is_indexable(Parser* p, TypeId t) {
  return type_is_array(p, t) || type_is_list_or_slice(p, t) || t.u == TY_STR;
}

// Returns whether t is indexed by its __index__, rather than by the compiler.
static bool index_method_lookup(Parser* p, TypeId t, SrcLoc at, Method* method) {
  return type_is_struct(p, t) && !type_is_indexable(p, t) &&
         method_lookup(p, t, p->ls.ctx->name___index__, at, method);
}

// '[' expr ']' (index) or '[' [expr] ':' [expr] ']' (slice). e is the
// expression being indexed, and is replaced by the result. A constant index
// into an array is checked against its size.
static void index_or_slice(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  // Indexing auto-dereferences any number of pointers, as '.' does. Indexing
  // the pointer itself is '@['. A pointer to something that can't be indexed
  // is left as it is for the errors below.
  Method method;
  if (type_is_pointer(p, e->type)) {
    TypeId t = type_strip_pointers(p, e->type);
    if (type_is_unchecked(t) || type_is_indexable(p, t) || index_method_lookup(p, t, at, &method)) {
      while (type_is_pointer(p, e->type)) {
        deref(p, e, at);
      }
    }
  }
  if (index_method_lookup(p, e->type, at, &method)) {
    index_call(p, e, &method, at);
    return;
  }
  bool is_array = type_is_array(p, e->type);
  // The address of what's indexed is found before the index is evaluated,
  // like the left operand of a binary operator.
  u32 offset;
  Ref base = emit_index_base(p, e, &offset, at);
  next(p);  // '['
  // The index, or the slice's start, which can be left out.
  ExpDesc first;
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
      emit_infix(p, &first, first_at);
    }
    // The end, which can also be left out.
    ExpDesc end;
    SrcLoc end_at = p->ls.pos.t.loc;
    bool has_end = T(p) != TK_RSQUARE;
    if (has_end) {
      subexpr(p, -1, &end);
      check_index_type(p, &end, end_at);
      check_slice_bound(p, e->type, &end, end_at);
    }
    if (has_first && has_end && first.kind == EK_CONST && end.kind == EK_CONST &&
        first.cv.i > end.cv.i) {
      error_at(p, first_at, "Slice start %s is greater than its end %s.", int_str(p, first.cv.i),
               int_str(p, end.cv.i));
    }
    check_match(p, TK_RSQUARE, TK_LSQUARE, at);
    TypeId sliced = e->type;
    // The elements of a MutSlice can be written even if the MutSlice itself
    // can't be assigned, such as a parameter.
    if (type_is_instance_of(p, sliced, p->mutslice_generic) ||
        ((is_array || type_is_instance_of(p, sliced, p->list_generic)) &&
         exp_part_shape(e) == SH_LVALUE)) {
      e->shape = SH_MUTABLE_SLICE;
    } else if (type_is_instance_of(p, sliced, p->slice_generic) || sliced.u == TY_STR) {
      e->shape = SH_READ_ONLY_SLICE;
    } else {
      e->shape = SH_VALUE;
    }
    e->type = slice_type(p, sliced, at);
    emit_slice(p, e, sliced, base, offset, has_first ? &first : NULL, has_end ? &end : NULL, at);
    return;
  }
  check_match(p, TK_RSQUARE, TK_LSQUARE, at);
  bool is_list_or_slice = type_is_list_or_slice(p, e->type);
  if (!type_is_indexable(p, e->type)) {
    error_at(p, at, "Can't index %s.", type_str(p, e->type));
  }
  check_index_type(p, &first, first_at);
  // The elements of a List or MutSlice are written through its _data, so
  // they can be assigned even if the List or MutSlice itself can't be, as
  // through a pointer.
  TypeId result;
  Shape shape = SH_READ_ONLY_ELEMENT;
  if (is_array) {
    const TypeInfo* info = type_info(p, e->type);
    if (first.kind == EK_CONST && (first.cv.i < 0 || first.cv.i >= info->Arr.count)) {
      error_at(p, first_at, "Index %s is out of range for %s.", int_str(p, first.cv.i),
               type_str(p, e->type));
    }
    result = info->Arr.elem;
    shape = exp_part_shape(e);
  } else if (is_list_or_slice) {
    result = type_first_arg(p, e->type);
    if (!type_is_instance_of(p, e->type, p->slice_generic)) {
      shape = SH_LVALUE;
    }
  } else {
    // A str's elements are its bytes, as for its slices.
    result = ty_u8;
  }
  emit_index_check(p, e->type, base, offset, &first, first_at);
  if (!is_array) {
    base = emit_load_data(p, e->type, base, offset, at);
    offset = 0;
  }
  e->shape = shape;
  e->type = result;
  emit_index(p, e, base, offset, &first, first_at);
}

// '@[' expr ']'
//
// The element at index i of the pointer e, with no bounds check, as e + i
// in C.
static void unchecked_index(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  bool is_unchecked = type_is_unchecked(e->type);
  if (!is_unchecked && !type_is_pointer(p, e->type)) {
    error_at(p, at, "'@[' expects a pointer, not %s.", type_str(p, e->type));
  }
  // Pointer constants can only be null.
  if (e->kind == EK_CONST) {
    error_at(p, at, "Can't index a null constant.");
  }
  u32 offset;
  Ref base = emit_index_base(p, e, &offset, at);
  next(p);  // '@['
  SrcLoc idx_at = p->ls.pos.t.loc;
  ExpDesc idx;
  subexpr(p, -1, &idx);
  check_match(p, TK_RSQUARE, TK_AT_LSQUARE, at);
  check_index_type(p, &idx, idx_at);
  e->shape = SH_LVALUE;
  if (is_unchecked) {
    emit_unsupported(e);
    return;
  }
  e->type = type_info(p, e->type)->Ptr.pointee;
  emit_index(p, e, base, offset, &idx, idx_at);
}

// Makes e the method to call. Foreign methods don't have symbols yet.
static void emit_method_use(Parser* p, ExpDesc* e, const Method* method, SrcLoc at) {
#if EMIT
  if (method->sym.u == FUNC_NO_SYM) {
    error_at(p, at, "This method call isn't supported yet.");
  }
  e->kind = EK_FUNC;
  e->sym = method->sym;
  e->capture_block = 0;
#endif
}

// Passes the address of e, the receiver, as self, and makes e the method to
// call. Every receiver is already in memory: one reached through pointers,
// locals and parameters, constant data, and the temporaries for call results
// and struct literals.
static void emit_self_arg(Parser* p, CallEmit* call, ExpDesc* e, const Method* method, SrcLoc at) {
#if EMIT
  bool through_pointer = type_is_pointer(p, e->type);
  Ref self = through_pointer ? emit_through_pointers(p, e, at) : emit_agg_addr(p, e, at);
  call->args[call->first] = self;
  emit_method_use(p, e, method, at);
#endif
}

// A receiver that's modified in place, through *self or by __next__, has to be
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

// Makes e, the left operand of == or !=, the result of calling its __eq__ with
// rhs.
static void eq_call(Parser* p, ExpDesc* e, SrcLoc e_at, const ExpDesc* rhs, SrcLoc rhs_at) {
  Method method;
  if (!method_lookup(p, e->type, p->ls.ctx->name___eq__, e_at, &method)) {
    error_at(p, e_at, "%s has no __eq__.", type_str(p, e->type));
  }
  TypeId param = p->param_types.items[type_info(p, method.type)->Func.first_param + 1];
  check_arg(p, param, rhs, 1, rhs_at);
  CallEmit call;
  emit_call_begin(p, &call, ty_bool);
  emit_self_arg(p, &call, e, &method, e_at);
  emit_arg(p, &call, 1, rhs, param, rhs_at);
  e->type = ty_bool;
  emit_call_end(p, &call, e, 2, e_at);
}

// Makes e, the left operand of 'in', the result of calling the right operand
// container's __contains__ with it. e has already been evaluated, so the
// operands are still evaluated from left to right.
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
  if (!method_lookup(p, container->type, p->ls.ctx->name___contains__, container_at, &method)) {
    error_at(p, container_at, "%s has no __contains__.", type_str(p, container->type));
  }
  const TypeInfo* info = type_info(p, method.type);
  TypeId param = p->param_types.items[info->Func.first_param + 1];
  check_arg(p, param, e, 1, e_at);
  CallEmit call;
  emit_call_begin(p, &call, ty_bool);
  emit_self_arg(p, &call, container, &method, container_at);
  emit_arg(p, &call, 1, e, param, container_at);
  container->type = ty_bool;
  emit_call_end(p, &call, container, 2, container_at);
  *e = *container;
}

// '[' expr ']' on a type with __index__, which makes e the value that
// __index__'s result points to.
static void index_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc at) {
  check_modified_in_place(p, e, "index", at);
  TypeId ret = type_info(p, method->type)->Func.ret;
  CallEmit call;
  emit_call_begin(p, &call, ret);
  emit_self_arg(p, &call, e, method, at);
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
  emit_call_end(p, &call, e, 2, at);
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
  emit_self_arg(p, &call, e, method, name_at);
  u32 num_args = call_args(p, method->type, /*skip=*/1, &call);
  e->shape = SH_CALL;
  e->type = ret;
  emit_call_end(p, &call, e, num_args + 1, name_at);
}

// Makes e, the receiver, the result of calling method on it, for a protocol
// method that the compiler calls and that has no parameters other than a value
// self, so the receiver can be anything.
static void protocol_call(Parser* p, ExpDesc* e, const Method* method, SrcLoc at) {
  const TypeInfo* info = type_info(p, method->type);
  CallEmit call;
  emit_call_begin(p, &call, info->Func.ret);
  emit_self_arg(p, &call, e, method, at);
  e->shape = SH_CALL;
  e->type = info->Func.ret;
  emit_call_end(p, &call, e, 1, at);
}

#if EMIT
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
  emit_method_use(p, e, method, at);
  emit_call_end(p, &call, e, num_args, at);
}

// Calls the prelude method of t named name, which always exists.
static void emit_prelude_method_call(Parser* p,
                                     ExpDesc* e,
                                     TypeId t,
                                     NameId name,
                                     Ref self,
                                     const ExpDesc* arg,
                                     SrcLoc at) {
  Method method;
  bool found = method_lookup(p, t, name, at, &method);
  ASSERT(found);
  (void)found;
  emit_method_call(p, e, &method, self, arg, at);
}
#endif

// Calls append on the List{T} t at list, with v.
static void emit_list_append(Parser* p, Ref list, TypeId t, const ExpDesc* v, SrcLoc at) {
#if EMIT
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, t, p->ls.ctx->name_append, list, v, at);
#endif
}

// Adds pair to the Dict t at dict with its __index__, as d[key] = value does.
static void emit_dict_store(Parser* p, Ref dict, TypeId t, const DictPair* pair) {
#if EMIT
  SrcLoc at = pair->value_at;
  ExpDesc dst;
  emit_prelude_method_call(p, &dst, t, p->ls.ctx->name___index__, dict, &pair->key, at);
  deref(p, &dst, at);
  emit_assign_to_addr(p, &dst, &pair->value, at);
#endif
}

#if EMIT
// Makes e the strs e and rhs joined, from the prelude's str.__add__.
static void emit_str_add(Parser* p, ExpDesc* e, const ExpDesc* rhs, SrcLoc at) {
  Ref self = emit_agg_addr(p, e, at);
  emit_prelude_method_call(p, e, ty_str, p->ls.ctx->name___add__, self, rhs, at);
}
#endif

#if EMIT
// An interpolated string's text is built in a StrBuilder in a scratch arena,
// so that anything the pieces allocate is freed at the end.
typedef struct Interp {
  Ref scratch;
  Ref builder;
} Interp;
#else
typedef int Interp;  // Unused.
#endif

static void emit_interp_begin(Parser* p, Interp* in, SrcLoc at) {
#if EMIT
  AggId agg = type_agg(p, p->scratch);
  in->scratch = emit_agg_temp(p, agg);
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name___enter__, in->scratch, NULL,
                           at);
  agg = type_agg(p, p->str_builder);
  in->builder = emit_agg_temp(p, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, in->builder, agg.u);
#endif
}

// Appends the literal part of the current STRING_BEGIN, STRING_MID or
// STRING_END token, if it isn't empty.
static void emit_interp_str_piece(Parser* p, const Interp* in, SrcLoc at) {
#if EMIT
  u32 len;
  const u8* s = lex_str(&p->ls, &p->ls.pos.t, &len);
  if (len == 0) {
    return;
  }
  ExpDesc piece = {.type = ty_str, .kind = EK_CONST_DATA, .data = emit_str_data(p, s, len)};
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, p->ls.ctx->name_append, in->builder, &piece,
                           at);
#endif
}

// Appends the text of e, which is quoted and escaped if quote_str is true.
static void emit_interp_value(Parser* p,
                              const Interp* in,
                              const ExpDesc* e,
                              bool quote_str,
                              SrcLoc at) {
#if EMIT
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
      if (!type_is_pointer(p, t) && !type_is_function(p, t) && t.u != TY_NULL) {
        error_at(p, at, "Converting %s to a str isn't supported yet.", type_str(p, t));
      }
      name = ctx->name__append_ptr;
      break;
  }
  ExpDesc arg = *e;
  if (type_is_pointer(p, t)) {
    arg = (ExpDesc){
        .type = type_pointer_to(p, ty_u8), .kind = EK_REF, .ref = emit_to_ref(p, e, t, at)};
  } else if (type_is_function(p, t)) {
    // A function value is shown as its code's address, as a pointer is.
    Ref code = emit_load_word(p, emit_agg_addr(p, e, at), 0);
    arg = (ExpDesc){.type = type_pointer_to(p, ty_u8), .kind = EK_REF, .ref = code};
  } else if (type_is_integer(t)) {
    Ref v = emit_extend_if_necessary(p, emit_to_ref(p, e, t, at), t);
    arg = (ExpDesc){.type = type_is_unsigned(t) ? ty_u64 : ty_i64, .kind = EK_REF, .ref = v};
  }
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, name, in->builder, &arg, at);
#endif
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

// Appends the text of e. A struct's text is the result of its __str__, and a
// fixed array's is its Slice's, since arrays can't have methods.
static void interp_value(Parser* p, const Interp* in, ExpDesc* e, bool quote_str, SrcLoc at) {
  if (type_is_array(p, e->type)) {
    slice_whole_array(p, e, at);
  }
  TypeId t = e->type;
  if (t.u != TY_STR && type_is_struct(p, t)) {
    // A container's elements are converted in the prelude, so an element
    // without __str__ is reported here rather than in the prelude's body.
    NameId name = p->ls.ctx->name___str__;
    TypeId shown = type_innermost_elem(p, t);
    Method method;
    if (shown.u != TY_STR && type_is_struct(p, shown) &&
        !method_lookup(p, shown, name, at, &method)) {
      error_at(p, at, "%s has no __str__.", type_str(p, shown));
    }
    // The prelude's containers all have __str__.
    bool found = method_lookup(p, t, name, at, &method);
    CHECK(found);
    protocol_call(p, e, &method, at);
  }
  // Only a str or a codepoint is quoted, and not the result of a __str__.
  emit_interp_value(p, in, e, quote_str && (t.u == TY_STR || t.u == TY_CODEPOINT), at);
}

// Makes e a copy of the text in the arena that was current before the
// scratch arena, and ends the scratch arena's `with`.
static void emit_interp_end(Parser* p, const Interp* in, ExpDesc* e, SrcLoc at) {
#if EMIT
  ExpDesc scratch = {.type = type_pointer_to(p, p->scratch), .kind = EK_REF, .ref = in->scratch};
  emit_prelude_method_call(p, e, p->str_builder, p->ls.ctx->name__dup_out_of, in->builder, &scratch,
                           at);
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name___exit__, in->scratch, NULL, at);
#endif
}

// Appends the pieces of an interpolated string, from its STRING_BEGIN to its
// STRING_END.
static void interp_pieces(Parser* p, const Interp* in, SrcLoc at) {
  emit_interp_str_piece(p, in, at);
  next(p);  // STRING_BEGIN
  for (;;) {
    SrcLoc piece_at = p->ls.pos.t.loc;
    ExpDesc piece;
    subexpr(p, -1, &piece);
    check_not_void(p, &piece, piece_at);
    interp_value(p, in, &piece, /*quote_str=*/false, piece_at);
    if (T(p) != TK_STRING_MID && T(p) != TK_STRING_END) {
      error_expected(p, "')' to end the string interpolation");
    }
    emit_interp_str_piece(p, in, at);
    bool is_end = T(p) == TK_STRING_END;
    next(p);
    if (is_end) {
      break;
    }
  }
}

// "...\(e)...\(e)..."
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
// str(x) is the same as "\(x)", so x is evaluated in the scratch arena too.
// _debug_str(x) is the same, except that a str is quoted. It's the text of an
// element of a container, until there's a debug view.
static void str_call(Parser* p, ExpDesc* e, bool quote_str) {
  SrcLoc at = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  Interp in;
  emit_interp_begin(p, &in, at);
  SrcLoc arg_at = p->ls.pos.t.loc;
  ExpDesc arg;
  subexpr(p, -1, &arg);
  check_not_void(p, &arg, arg_at);
  interp_value(p, &in, &arg, quote_str, arg_at);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  emit_interp_end(p, &in, e, at);
  e->type = ty_str;
  e->shape = SH_VALUE;
}

// Writes the text and a newline, and ends the scratch arena's `with`.
static void emit_print_end(Parser* p, const Interp* in, SrcLoc at) {
#if EMIT
  ExpDesc unused;
  emit_prelude_method_call(p, &unused, p->str_builder, p->ls.ctx->name__write_line, in->builder,
                           NULL, at);
  emit_prelude_method_call(p, &unused, p->scratch, p->ls.ctx->name___exit__, in->scratch, NULL, at);
#endif
}

// print_stat -> 'print' expr
//
// print's text is built in the same way as an interpolated string's.
static void print_stat(Parser* p) {
  next(p);  // 'print'
  SrcLoc at = p->ls.pos.t.loc;
  Interp in;
  emit_interp_begin(p, &in, at);
  ExpDesc e;
  subexpr(p, -1, &e);
  check_not_void(p, &e, at);
  interp_value(p, &in, &e, /*quote_str=*/false, at);
  emit_print_end(p, &in, at);
}

// static_call -> TypeName '.' name '(' args ')'
//
// e is the type, and becomes the result of calling its static method.
static void static_call(Parser* p, ExpDesc* e) {
  next(p);  // '.'
  SrcLoc name_at;
  NameId name = expect_name(p, "method name", &name_at);
  Method method;
  if (!method_lookup(p, e->type, name, name_at, &method)) {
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
  emit_method_use(p, e, &method, name_at);
  u32 num_args = call_args(p, method.type, /*skip=*/0, &call);
  e->shape = SH_CALL;
  e->type = ret;
  emit_call_end(p, &call, e, num_args, name_at);
}

// postfix -> { '.' name | '.' TypeName | '[' index_or_slice ']' | '(' args ')'
//            | type_args }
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
        } else if (T(p) != TK_NAME) {
          error_expected(p, "field name");
        }
        NameId name = p->ls.pos.t.v.name;
        SrcLoc name_at = p->ls.pos.t.loc;
        next(p);
        const Field* f = type_is_struct(p, base) ? struct_field(p, base, name) : NULL;
        if (!f && !type_is_unchecked(base)) {
          if (T(p) != TK_LPAREN) {
            field_error(p, base, name, name_at);
          }
          Method method;
          if (method_lookup(p, base, name, name_at, &method)) {
            method_call(p, e, &method, name_at);
            break;
          }
          method_error(p, base, name, name_at);
        }
        // Emitting changes e's kind, so the shape is found first.
        Shape shape = type_is_pointer(p, e->type) ? SH_LVALUE : exp_part_shape(e);
        emit_field(p, e, f, name_at);
        e->shape = shape;
        e->type = f ? f->type : ty_unknown;
        break;
      }
      case TK_LSQUARE:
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
        if (!type_is_function(p, callee) && !type_is_unchecked(callee)) {
          error_at(p, at, "Can't call %s.", type_str(p, callee));
        }
        TypeId ret = type_is_function(p, callee) ? type_info(p, callee)->Func.ret : ty_unknown;
        CallEmit call;
        emit_call_begin(p, &call, ret);
        emit_callee(p, &call, e, at);
        u32 num_args = call_args(p, callee, /*skip=*/0, &call);
        e->shape = SH_CALL;
        e->type = ret;
        emit_call_end(p, &call, e, num_args, at);
        break;
      }
      case TK_LBRACE:
        if (e->shape == SH_NAME || e->shape == SH_LVALUE || e->shape == SH_PARAM) {
          error_at(p, p->ls.pos.t.loc, "Type arguments can only follow a type name.");
        }
        if (e->shape != SH_TYPE) {
          return;
        }
        e->type = type_args(p, e->type);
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
// operand is still evaluated. len is a builtin rather than a call of
// __len__ because fixed-size arrays can't have methods, and their length
// has to be a constant so that it can be used as an array size. The length
// of a List, Slice, MutSlice, or str is loaded from its _len field, so that
// there's no call while there's no inliner. Other structs give their length
// with __len__.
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
    e->cv.i = type_info(p, t)->Arr.count;
  } else if (type_is_list_or_slice(p, t) || t.u == TY_STR) {
    *e = arg;
    emit_field(p, e, struct_field(p, t, p->ls.ctx->name__len), arg_at);
  } else if (method_lookup(p, t, p->ls.ctx->name___len__, arg_at, &method)) {
    *e = arg;
    protocol_call(p, e, &method, arg_at);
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
  ExpDesc one = {.type = ty_i64, .kind = EK_CONST, .cv.i = 1};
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
  emit_call_end(p, &call, e, 3, at);
}

// Allocates space for count values of type t from the current arena.
static void emit_alloc(Parser* p,
                       ExpDesc* e,
                       bool zeroed,
                       TypeId t,
                       const ExpDesc* count,
                       SrcLoc at) {
#if EMIT
  if (!type_has_layout(p, t)) {
    exp_mark_unsupported(e);
    return;
  }
  Ref n = emit_to_ref(p, count, ty_i64, at);
  e->ref = il_alloc(&p->il, zeroed, n, type_size(p, t), type_align(p, t));
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

#if EMIT
// Allocates space for one t, and returns its address.
static Ref emit_alloc_one(Parser* p, bool zeroed, TypeId t, SrcLoc at) {
  ExpDesc one = {.type = ty_i64, .kind = EK_CONST, .cv.i = 1};
  ExpDesc ptr;
  emit_alloc(p, &ptr, zeroed, t, &one, at);
  return ptr.ref;
}
#endif

// Makes e a pointer to a new copy of e, which is t. A struct literal that's
// the whole operand was built in its allocation, so it's already there.
static void emit_new_given_value(Parser* p, ExpDesc* e, TypeId t, SrcLoc at) {
#if EMIT
  if (e->shape == SH_STRUCT_LITERAL && e->kind == EK_ADDR) {
    e->ref = emit_addr(p, e);
    e->kind = EK_REF;
    return;
  }
  if (!type_has_layout(p, t)) {
    exp_mark_unsupported(e);
    return;
  }
  Ref ptr = emit_alloc_one(p, /*zeroed=*/false, t, at);
  ExpDesc dst = {.type = t, .kind = EK_ADDR, .base = ptr, .offset = 0};
  emit_assign_to_addr(p, &dst, e, at);
  e->ref = ptr;
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

// Makes e a pointer to a new t, which has the value that a variable of type t
// declared without a value has.
static void emit_new_given_type(Parser* p, ExpDesc* e, TypeId t, SrcLoc at) {
#if EMIT
  if (!type_has_layout(p, t)) {
    exp_mark_unsupported(e);
    return;
  }
  DataId image = type_is_aggregate(p, t) ? type_info(p, t)->image : (DataId){DATA_NONE};
  if (image.u == DATA_NONE) {
    e->ref = emit_alloc_one(p, /*zeroed=*/true, t, at);
  } else {
    e->ref = emit_alloc_one(p, /*zeroed=*/false, t, at);
    il_copy(&p->il, e->ref, il_const_data(&p->il, image), type_agg(p, t));
  }
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

// new_call -> 'new' '(' (type | expr) ')'
static void new_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  check(p, TK_LPAREN);
  SrcLoc operand_at = p->ls.pos.t.loc;
  p->new_operand = true;
  bool is_type = type_or_expr(p, e);
  // Some types are parsed without postfix(), which would have cleared it.
  p->new_operand = false;
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  TypeId t;
  if (is_type) {
    t = e->type;
    check_complete(p, t, operand_at);
    emit_new_given_type(p, e, t, operand_at);
  } else {
    t = check_store_inferred(p, e, operand_at);
    emit_new_given_value(p, e, t, operand_at);
  }
  e->shape = SH_VALUE;
  e->type = type_pointer_to(p, t);
}

// The value of e is copied to a temporary before e is zeroed, so the result
// isn't changed by anything that's evaluated after the move.
static void emit_move(Parser* p, ExpDesc* e, SrcLoc at) {
#if EMIT
  AggId agg = type_agg(p, e->type);
  Ref src = emit_agg_addr(p, e, at);
  Ref temp = emit_agg_temp(p, agg);
  il_copy(&p->il, temp, src, agg);
  il_emit(&p->il, OP_ZERO, IT_VOID, src, agg.u);
  exp_set_addr(e, temp, 0);
#endif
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
    emit_move(p, e, arg_at);
  }
  e->shape = SH_VALUE;
}

// copy_call -> 'copy' '(' expr ')'
//
// Copying a type that isn't owning is a plain copy, so generic code can copy
// any T. An owning type has to define how to copy its storage with __copy__.
static void copy_call(Parser* p, ExpDesc* e) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc arg_at = p->ls.pos.t.loc;
  subexpr(p, -1, e);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  if (type_is_owning(p, e->type)) {
    Method method;
    if (!method_lookup(p, e->type, p->ls.ctx->name___copy__, arg_at, &method)) {
      error_at(p, arg_at, "%s can't be copied, because it has no __copy__.", type_str(p, e->type));
    }
    protocol_call(p, e, &method, arg_at);
  }
  e->shape = SH_VALUE;
}

// hash_call -> 'hash' '(' expr ')'
//
// Every integer type is hashed by the prelude's _hash_int, so that each
// one doesn't need a method. Other types are hashed by their __hash__.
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
    if (!method_lookup(p, t, p->ls.ctx->name___hash__, arg_at, &method)) {
      error_at(p, arg_at, "%s has no __hash__.", type_str(p, t));
    }
    *e = arg;
    protocol_call(p, e, &method, arg_at);
    e->shape = SH_VALUE;
    return;
  }
  // An untyped constant has its default type, so that a negative one is
  // widened as that type would be.
  arg.type = t;
  emit_cast(p, &arg, ty_u64, /*is_bitcast=*/false, arg_at);
  const GlobalFunc* gf = &p->global_funcs.items[p->hash_int_func];
  CallEmit call;
  emit_call_begin(p, &call, ty_u64);
  emit_arg(p, &call, 0, &arg, ty_u64, arg_at);
  emit_func_use(e, gf);
  e->shape = SH_VALUE;
  e->type = ty_u64;
  emit_call_end(p, &call, e, 1, at);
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

// Folds max or min of two constants into e, with the same rules as OP_MAX and
// OP_MIN.
static void fold_minmax(bool is_max, ExpDesc* e, const ExpDesc* rhs, TypeId t) {
  if (type_is_float(t)) {
    double a = const_as_f64(e);
    double b = const_as_f64(rhs);
    double v;
    if (isnan(a) || isnan(b)) {
      v = NAN;
    } else if (a == b) {
      // Only 0.0 and -0.0 are equal and different, and 0.0 is greater.
      v = (signbit(a) != 0) == is_max ? b : a;
    } else {
      v = (a > b) == is_max ? a : b;
    }
    e->cv.f = v;
  } else if ((e->cv.i > rhs->cv.i) != is_max) {
    e->cv.i = rhs->cv.i;
  }
  e->type = t;
}

// Makes e max or min of e and rhs, which aren't both constants.
static void emit_minmax(Parser* p,
                        bool is_max,
                        TypeId t,
                        ExpDesc* e,
                        SrcLoc e_at,
                        const ExpDesc* rhs,
                        SrcLoc rhs_at,
                        SrcLoc at) {
#if EMIT
  Ref a = emit_to_ref(p, e, t, e_at);
  Ref b = emit_to_ref(p, rhs, t, rhs_at);
  IlOp op = is_max ? OP_MAX : OP_MIN;
  if (type_is_unsigned(t)) {
    op = is_max ? OP_UMAX : OP_UMIN;
  }
  e->ref = il_emit(&p->il, op, il_type_of(p, t, at), a, b);
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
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
      emit_minmax(p, is_max, t, e, e_at, &rhs, rhs_at, at);
      e->type = t;
    }
    if (!optional(p, TK_COMMA)) {
      break;
    }
  }
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_VALUE;
}

// alloc_call -> ('_alloc_uninit' | '_alloc_zeroed') '(' type ',' expr ')'
static void alloc_call(Parser* p, ExpDesc* e, bool zeroed) {
  SrcLoc at = p->ls.pos.t.loc;
  next(p);  // '('
  SrcLoc type_at = p->ls.pos.t.loc;
  TypeId t = type(p);
  check_complete(p, t, type_at);
  check(p, TK_COMMA);
  SrcLoc count_at = p->ls.pos.t.loc;
  ExpDesc count;
  builtin_int_arg(p, &count, 2);
  check_match(p, TK_RPAREN, TK_LPAREN, at);
  e->shape = SH_VALUE;
  e->type = type_pointer_to(p, t);
  emit_alloc(p, e, zeroed, t, &count, count_at);
}

// The prelude's _ArenaState, which the runtime has the same layout for.
static TypeId arena_type(Parser* p) {
  const Module* m = p->ls.ctx->modules.items[MODULE_PRELUDE];
  return (TypeId){prelude_global(p->ls.ctx, m, "_ArenaState", GK_TYPE)};
}

// The current arena is the context's first field.
static void emit_arena_get_current(Parser* p, ExpDesc* e) {
#if EMIT
  Ref context = il_emit(&p->il, OP_CTX, IT_I64, 0, 0);
  e->ref = il_emit(&p->il, OP_LOAD, IT_I64, context, 0);
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
}

static void emit_arena_set_current(Parser* p, ExpDesc* e, const ExpDesc* arg, SrcLoc at) {
#if EMIT
  Ref arena = emit_to_ref(p, arg, arg->type, at);
  Ref context = il_emit(&p->il, OP_CTX, IT_I64, 0, 0);
  il_emit(&p->il, OP_STORE, IT_I64, arena, context);
  e->ref = 0;
  e->kind = EK_REF;
#else
  exp_mark_non_const(e);
#endif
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
  emit_arena_set_current(p, e, &arg, arg_at);
}

#if EMIT
// Writes the low size bytes of bits to dst. Every target is little-endian.
static void store_le(u8* dst, u64 bits, u32 size) {
  for (u32 i = 0; i < size; ++i) {
    dst[i] = (u8)(bits >> (8 * i));
  }
}

// Adds the bytes of a string literal, and the image of a str that refers to
// them.
static DataId emit_str_data(Parser* p, const u8* s, u32 len) {
  DataId bytes = il_data_add(p->ls.ctx, s, len, 1, /*writable=*/false, NULL, 0);
  u8 image[16] = {0};
  ASSERT(type_size(p, ty_str) == sizeof(image));
  store_le(&image[p->str_len_offset], len, 8);
  IlReloc reloc = {.off = p->str_data_offset, .data = bytes};
  return il_data_add(p->ls.ctx, image, sizeof(image), type_align(p, ty_str), /*writable=*/false,
                     &reloc, 1);
}
#endif

// Makes e's data the image of the current STRING token's str.
static void emit_str_literal(Parser* p, ExpDesc* e) {
#if EMIT
  u32 len;
  const u8* s = lex_str(&p->ls, &p->ls.pos.t, &len);
  e->data = emit_str_data(p, s, len);
#endif
}

// primary -> literal | string | name | TypeName | '(' expr ')'
//          | list | dict | sizeof | alignof | offsetof | cast | len_call
//          followed by postfix
//
// use says whether a name that starts it can be declared.
static void primary(Parser* p, ExpDesc* e, NameUse use) {
  SrcLoc at = p->ls.pos.t.loc;
  e->shape = SH_VALUE;
  e->type = ty_unknown;
  emit_unsupported(e);
  switch (T(p)) {
    case TK_INTLIT:
      e->type = literal_type(p);
      e->kind = EK_CONST;
      e->cv.i = p->ls.pos.t.v.i;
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
      e->cv.i = (ConstInt)p->ls.pos.t.v.i;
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
      e->cv.i = 0;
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
        if (T(p) != TK_DOT) {
          error_at(p, p->ls.pos.t.loc, "Expecting '.' after module name.");
        }
        next(p);
        if (T(p) != TK_NAME && T(p) != TK_TYPENAME) {
          error_expected(p, "name after module name");
        }
        check_module_member(p, m, name);
        GlobalInfo member = module_global_info(m, p->ls.pos.t.v.name);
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
      if (!name_declares(p, use)) {
        if (!defined) {
          error_at(p, at, "Undefined reference to '%s'.", name_str(p, name));
        }
        if (kind == GK_BUILTIN && !n->binding && T(p) != TK_LPAREN) {
          error_at(p, at, "'%s' must be called.", name_str(p, name));
        }
      }
      const Local* l = (const Local*)n->binding;
      // A captured copy and a 'with' name are immutable, as a parameter is.
      bool is_param = l && local_is_immutable(l) && l >= &p->locals[p->func_base];
      e->shape = is_param ? SH_PARAM : SH_NAME;
      if (l) {
        // Only the parameters in a generic method's signature, such as self,
        // have dependent types. They're only visible in array sizes, where
        // they're an error for not being constant, so they're unchecked until
        // then.
        e->type = (l->type.u & TY_DEPENDENT) ? ty_unknown : l->type;
        if (l->kind >= LK_CONST) {
          if (l->kind == LK_CONST) {
            load_named_const(p, e, &p->local_consts[l - p->locals]);
          } else {
            check_captured(p, name, at, use);
          }
        }
        if (l->kind == LK_FUNC) {
          check_not_in_own_signature(p, l->type, name, at);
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
      // A known size is an untyped constant, so that it can be used as any
      // integer type, such as a u64 size for C.
      if (type_has_layout(p, t)) {
        e->type = ty_untyped_int;
        e->kind = EK_CONST;
        e->cv.i = is_size ? type_size(p, t) : type_align(p, t);
      } else {
        e->type = ty_i64;
        emit_unsupported(e);
      }
      break;
    }
    case TK_OFFSETOF: {
      next(p);
      at = p->ls.pos.t.loc;
      check(p, TK_LPAREN);
      SrcLoc type_at = p->ls.pos.t.loc;
      TypeId t = type(p);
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
          e->cv.i = f->offset;
        }
      } else if (!type_is_unchecked(t)) {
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
      TypeId t = type(p);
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
        emit_cast(p, e, t, is_bitcast, value_at);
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
    c.cv.f = (double)v->cv.i;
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
  }
  if (toplevel) {
    declare_global_var(p, name, t, has_value ? &v : NULL, data_mark, value_at);
  } else {
    Local* l = declare_if_new(p, name, at, t);
    emit_local_slot(p, l, at);
    emit_local_init(p, l, has_value ? &v : NULL, value_at);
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
  bool stores = exp->kind == EK_LOCAL || exp->kind == EK_ADDR;
  if (EMIT && !toplevel && !declares && !stores) {
    error_at(p, at, "This statement isn't supported yet.");
  }
  TokenKind op_kind = T(p);
  BinOpr op = augmented ? augassign_opr[op_kind - TK_PLUSEQ] : OPR_NONE;
  SrcLoc op_at = p->ls.pos.t.loc;
  // An augmented assignment loads the target before the value is
  // evaluated, like the left operand of a binary operator.
  ExpDesc cur = *exp;
  if (augmented) {
    emit_infix(p, &cur, at);
  }
  next(p);
  SrcLoc value_at = p->ls.pos.t.loc;
  // A new local takes the value's type, even if it shadows a global
  // function.
  bool to_existing = !augmented && (!declares || loc);
  ExpDesc v;
  p->const_context = toplevel || (declares && name_of(p, name)->is_const);
  u32 data_mark = p->ls.ctx->data.num;
  expr_expect(p, to_existing ? exp->type : ty_unknown, &v);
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
      declare_global_var(p, name, t, &v, data_mark, value_at);
    } else {
      loc = declare_local(p, name, at, LK_VAR);
      loc->type = t;
      emit_local_slot(p, loc, at);
      emit_local_init(p, loc, &v, value_at);
    }
  } else if (augmented) {
    emit_arith(p, op, exp->type, &cur, at, &v, value_at, op_at);
    emit_assign(p, exp, &cur, value_at);
  } else {
    emit_assign(p, exp, &v, value_at);
  }
}

// A declaration, assignment, or call. The postfix chain is parsed first, and
// then its shape and the next token decide which it is. A leading '*' is
// parsed by star_operand() instead, and is a pointer type, or a dereference to
// assign to.
//
//   decl   -> type name ['=' expr]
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
    TypeId t = type(p);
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
        if (p->ret_type.u != TY_VOID && !type_is_unchecked(p->ret_type)) {
          error_at(p, return_at, "Missing return value in a function returning %s.",
                   type_str(p, p->ret_type));
        }
        emit_return(p, NULL, return_at);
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
        emit_return(p, &e, at);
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
      // A failed check traps, as a failed bounds check does. A message waits
      // for a broader debugging design. A constant false check still traps
      // when it's reached.
#if EMIT
      if (e.kind != EK_CONST || !e.cv.b) {
        il_check(&p->il, emit_to_ref(p, &e, ty_bool, at));
      }
#endif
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
  Flow flow;
  for (;;) {
    TokenKind k = T(p);
    flow = stat(p);
    if (block_follow(T(p))) {
      break;
    }
    if (simple_stat_flow(k) != FLOW_FALLS_THROUGH) {
      error_expected(p, "end of block");
    }
  }
  check(p, TK_DEDENT);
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

// Foreign functions are defined in C, so their symbols are their names, without
// a module.
static void emit_func_sym(Parser* p, GlobalFunc* gf, NameId name) {
#if EMIT
  Ctx* ctx = p->ls.ctx;
  bool has_module = !p->in_foreign && p->mod != ctx->modules.items[MODULE_ROOT];
  gf->sym = ctx_sym_add(ctx, name, has_module ? p->mod : NULL);
#endif
}

static void emit_nested_func_sym(Parser* p, Local* l) {
#if EMIT
  l->sym = ctx_nested_sym_add(p->ls.ctx, p->il.sym, l->name);
  l->capture_block = (SlotId){CAPTURE_BLOCK_NONE};
  l->is_definition = true;
#endif
}

static void emit_method_sym(Parser* p, Method* method) {
#if EMIT
  Ctx* ctx = p->ls.ctx;
  const Module* module = p->mod == ctx->modules.items[MODULE_ROOT] ? NULL : p->mod;
  NameId receiver = type_info(p, method->receiver)->St.name;
  // A generic method's body is only emitted for each instance of its
  // struct, so the symbols are the instances', not the method's.
  bool has_sym = !p->in_foreign && !type_is_generic(p, method->receiver);
  method->sym =
      has_sym ? ctx_method_sym_add(ctx, receiver, method->name, module) : (SymId){FUNC_NO_SYM};
#endif
}

// The compiler calls special methods itself, as 'for' calls __iter__ and
// __next__, so their signatures are checked where they're defined rather than
// at each use.
static void check_for_special_methods(Parser* p,
                                      TypeId receiver,
                                      NameId name,
                                      SrcLoc at,
                                      TypeId ft,
                                      bool has_self) {
  Ctx* ctx = p->ls.ctx;
  const TypeInfo* info = type_info(p, ft);
  // A type is either something to iterate over, or the iterator.
  bool is_iter = name.u == ctx->name___iter__.u;
  bool is_next = name.u == ctx->name___next__.u;
  // __next__ always modifies its receiver, so it takes *self. __enter__ and
  // __exit__ can take either.
  bool star_self = has_self && type_is_pointer(p, p->param_types.items[info->Func.first_param]);
  bool value_self = has_self && !star_self;
  if ((is_iter && method_find(p, receiver, ctx->name___next__)) ||
      (is_next && method_find(p, receiver, ctx->name___iter__))) {
    error_at(p, at, "%s can't have both __iter__ and __next__.", type_str(p, receiver));
  }
  if (is_iter && (!value_self || info->Func.num_params != 1)) {
    error_at(p, at, "__iter__ must take only self.");
  }
  // __iter_ptr__ can take *self, for a container whose elements are stored
  // inside it, rather than in storage it points to.
  if (name.u == ctx->name___iter_ptr__.u && (!has_self || info->Func.num_params != 1)) {
    error_at(p, at, "__iter_ptr__ must take only self or *self.");
  }
  if (is_next) {
    bool valid = star_self && info->Func.ret.u == TY_BOOL;
    for (u32 i = 1; i < info->Func.num_params; ++i) {
      valid &= type_is_pointer(p, p->param_types.items[info->Func.first_param + i]);
    }
    if (!valid) {
      error_at(p, at, "__next__ must take *self and pointers, and return bool.");
    }
  }
  if (name.u == ctx->name___len__.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_I64)) {
    error_at(p, at, "__len__ must take only self, and return int.");
  }
  if (name.u == ctx->name___hash__.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_U64)) {
    error_at(p, at, "__hash__ must take only self, and return u64.");
  }
  if (name.u == ctx->name___contains__.u &&
      (!value_self || info->Func.num_params != 2 || info->Func.ret.u != TY_BOOL)) {
    error_at(p, at, "__contains__ must take self and one argument, and return bool.");
  }
  if (name.u == ctx->name___eq__.u &&
      (!value_self || info->Func.num_params != 2 || info->Func.ret.u != TY_BOOL ||
       p->param_types.items[info->Func.first_param + 1].u != p->self_type.u)) {
    error_at(p, at, "__eq__ must take self and another %s, and return bool.",
             type_str(p, receiver));
  }
  if (name.u == ctx->name___index__.u &&
      (!star_self || info->Func.num_params != 2 || !type_is_pointer(p, info->Func.ret))) {
    error_at(p, at, "__index__ must take *self and one argument, and return a pointer.");
  }
  if (name.u == ctx->name___str__.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != TY_STR)) {
    error_at(p, at, "__str__ must take only self, and return str.");
  }
  if (name.u == ctx->name___copy__.u &&
      (!value_self || info->Func.num_params != 1 || info->Func.ret.u != p->self_type.u)) {
    error_at(p, at, "__copy__ must take only self, and return %s.", type_str(p, receiver));
  }
  if (name.u == ctx->name___enter__.u && (!has_self || info->Func.num_params != 1)) {
    error_at(p, at, "__enter__ must take only self or *self.");
  }
  // The body of a 'with' can change the manager, and a copy of it wouldn't
  // see those changes.
  if (name.u == ctx->name___enter__.u && info->Func.ret.u == p->self_type.u) {
    const char* receiver_str = type_str(p, receiver);
    error_at(p, at, "__enter__ can't return %s by value. Return *%s.", receiver_str, receiver_str);
  }
  if (name.u == ctx->name___exit__.u &&
      (!has_self || info->Func.num_params > 2 || info->Func.ret.u != TY_VOID)) {
    error_at(
        p, at,
        "__exit__ must take self or *self and at most one other parameter, and return nothing.");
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

// Lays out the capture block for the captures from locals[first] on, adds it
// to the enclosing function as a slot, and stores the captures in it. Copies
// are stored by value, and & captures by address. The enclosing function's
// code is still being emitted, so this is where the definition is in it.
static void emit_capture_block(Parser* p, u32 first, SrcLoc at) {
#if EMIT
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
      if (!type_has_layout(p, l->type)) {
        error_at(p, at, "This capture isn't supported yet.");
      }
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
      if (value.kind != EK_LOCAL && value.kind != EK_ADDR) {
        error_at(p, at, "This capture isn't supported yet.");
      }
      Ref addr = value.kind == EK_LOCAL ? il_slot_addr(&p->il, value.slot) : emit_addr(p, &value);
      il_emit(&p->il, OP_STORE, IT_I64, addr, emit_offset_addr(p, block, l->offset));
      continue;
    }
    ExpDesc dst = {.type = l->type, .kind = EK_ADDR, .base = block, .offset = l->offset};
    emit_assign_to_addr(p, &dst, &value, at);
  }
#endif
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

// func_head -> [type] name
//
// The return type is optional, so after `def` a NAME is either the function
// name or the start of a module.Type return type. A following '.' means it's
// a type. If is_stat, a '(' in place of the name makes it a function type at
// the start of a declaration, as in `def int(int) f`, and false is returned
// with only *ret set.
static bool func_head(Parser* p, bool is_stat, TypeId* ret, NameId* name, SrcLoc* at) {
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
    *ret = type(p);
  }
  if (is_stat && T(p) == TK_LPAREN) {
    return false;
  }
  *name = expect_name(p, "function name", at);
  return true;
}

// funcsig -> '(' [param {',' param}] ')' [captures]   (after func_head)
// param   -> type name | ['*'] name    (bare name: a method's first parameter)
//
// A method's `self` and a module.Type parameter are distinguished in the same
// way as func_head's NAME.
//
// A top-level function's name is a global, and a nested function's name is a
// local of the enclosing function. The new function's scope is opened after
// the name, and the return value is for func_close(). *has_self is whether
// it's a method whose first parameter is self.
static u32 funcsig(Parser* p,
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
      *gf = (GlobalFunc){.type = ty_unknown, .is_foreign = p->in_foreign};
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
  u32 outer = func_open(p);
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
      TypeId t = ty_unknown;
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
        t = type(p);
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
    hide_enclosing(p, outer);
  }
  // A method is declared after its parameters, because whether it's static
  // depends on its first one. If we're instantiating, then we've come back to
  // this point to define a generic's method which was already declared when it
  // was first encountered, so don't declare it again.
  if (is_method && p->receiver.u != TY_UNKNOWN && !p->instantiating_method) {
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
  func_head(p, /*is_stat=*/false, &ret, &name, &name_at);
  bool has_self;
  func_close(p, funcsig(p, is_method, ret, name, name_at, &has_self));
  p->in_foreign = false;
  end_of_stat(p);
}

#if EMIT
static void emit_swap_il(Parser* p) {
  u32 index = p->func_depth - 2;
  if (index == p->il_outer.num) {
    il_init(vec_push(p->ls.ctx, &p->il_outer), p->ls.ctx);
  }
  IlFunc tmp = p->il_outer.items[index];
  p->il_outer.items[index] = p->il;
  p->il = tmp;
}
#endif

// Starts the function, after its signature, with its parameters and captures
// as its only locals. Returns the enclosing function's capture block, to pass
// to emit_func_end().
static Ref emit_func_begin(Parser* p, NameId name, bool is_method, bool has_self, SrcLoc name_at) {
#if EMIT
  SymId sym;
  TypeId ft;
  bool has_captures = false;
  if (p->func_depth > 1) {
    // The nested function's name is declared right before its scope is
    // opened.
    const Local* l = &p->locals[p->func_base - 1];
    ASSERT(l->name.u == name.u && (l->kind & ~LK_HIDDEN) == LK_FUNC);
    sym = l->sym;
    ft = l->type;
    has_captures = l->capture_block.u != CAPTURE_BLOCK_NONE;
    emit_swap_il(p);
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
    il_reset(&p->il, sym, il_type_of(p, p->ret_type, name_at));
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
      l->ref = il_emit(&p->il, OP_PARAM, il_type_of(p, l->type, name_at), index, 0);
    }
  }
  return outer_capture_block;
#else
  return 0;
#endif
}

// Ends the function after its body, and passes it to Ctx.on_func.
static void emit_func_end(Parser* p, Flow flow, Ref outer_capture_block) {
#if EMIT
  if (flow == FLOW_FALLS_THROUGH) {
    il_emit(&p->il, OP_RET, IT_VOID, 0, 0);
  }
  il_end_checks(&p->il);
  Ctx* ctx = p->ls.ctx;
  if (ctx->on_func) {
    ctx->on_func(ctx, &p->il, p->mod->src.buf);
  }
  if (p->func_depth > 1) {
    emit_swap_il(p);
  }
  p->capture_block = outer_capture_block;
#endif
}

// funcdef -> funcsig ':' suite   (after func_head)
static void funcdef(Parser* p, bool is_method, TypeId ret, NameId name, SrcLoc name_at) {
  TypeId outer_ret = p->ret_type;
  Loop* outer_loop = p->loop;
  p->loop = NULL;
  With* outer_with = p->with;
  p->with = NULL;
  bool has_self;
  u32 outer = funcsig(p, is_method, ret, name, name_at, &has_self);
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
    Ref outer_capture_block = emit_func_begin(p, name, is_method, has_self, name_at);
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
//           | 'def' [type] func_type_params decl_rest end
//
// A definition and a declaration with a function type are the same up to
// the optional return type. Then a name starts a definition, and '(' starts
// the function type's parameters, since a definition can't have '(' there.
static void def_stat(Parser* p, bool toplevel) {
  next(p);  // 'def'
  TypeId ret;
  NameId name;
  SrcLoc name_at;
  if (func_head(p, /*is_stat=*/true, &ret, &name, &name_at)) {
    funcdef(p, /*is_method=*/false, ret, name, name_at);
    return;
  }
  decl_rest(p, toplevel, func_type_params(p, ret));
  end_of_stat(p);
}

// iterable is the iterator, which is __iter__'s result temporary, or the
// iterable itself if it has __next__, so that it's advanced in place. Each
// pass calls __next__ with the addresses of hidden out slots, and then loads
// them into the loop variables, so that the loop variables aren't
// address-taken. The head block is moved to the call of __next__, so that the
// setup before it only runs once.
static void emit_iterate(Parser* p,
                         Loop* loop,
                         ExpDesc* iterable,
                         const ForIter* it,
                         Local* const* vars,
                         u32 num_vars,
                         SrcLoc at) {
#if EMIT
  Ref iter = emit_agg_addr(p, iterable, at);
  SlotId outs[MAX_TARGETS];
  for (u32 i = 0; i < num_vars; ++i) {
    outs[i] = emit_slot_add(p, it->types[i], (NameId){IL_SLOT_UNNAMED}, at);
  }
  loop->head = il_block_declare(&p->il);
  il_block_start(&p->il, loop->head);
  CallEmit next;
  emit_call_begin(p, &next, ty_bool);
  next.args[0] = iter;
  for (u32 i = 0; i < num_vars; ++i) {
    next.args[1 + i] = il_slot_addr(&p->il, outs[i]);
  }
  ExpDesc more = {.type = ty_bool};
  emit_method_use(p, &more, &it->next, at);
  emit_call_end(p, &next, &more, num_vars + 1, at);
  il_branch(&p->il, more.ref, loop->exit);
  for (u32 i = 0; i < num_vars; ++i) {
    ExpDesc out = {.type = it->types[i], .kind = EK_LOCAL, .slot = outs[i]};
    ExpDesc dst = {.type = vars[i]->type};
    emit_local_use(p, &dst, vars[i], vars[i]->name);
    emit_assign(p, &dst, &out, at);
  }
#endif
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
  if (EMIT && !it->has_next) {
    error_at(p, iterable_at, "Iterating isn't supported yet.");
  }
}

// Begins the loop over iterable, after the loop variables are declared.
static void for_iterate(Parser* p,
                        Loop* loop,
                        ExpDesc* iterable,
                        const ForIter* it,
                        Local* const* vars,
                        u32 num_vars,
                        SrcLoc at) {
  if (it->has_make) {
    protocol_call(p, iterable, &it->make, at);
  }
  emit_iterate(p, loop, iterable, it, vars, num_vars, at);
}

// Parses the rest of a 'for' after its loop variables, and begins the loop.
static void for_in(Parser* p, Loop* loop, const Targets* t, bool by_pointer) {
  check(p, TK_IN);
  SrcLoc iterable_at = p->ls.pos.t.loc;
  ExpDesc iterable;
  ForIter it;
  for_iterable(p, &iterable, &it, t->num_targets, by_pointer);
  Local* vars[MAX_TARGETS];
  for (u32 i = 0; i < t->num_targets; ++i) {
    u32 num_locals = p->num_locals;
    vars[i] = declare_if_new(p, t->name[i], t->at[i], it.types[i]);
    if (p->num_locals != num_locals) {
      emit_local_slot(p, vars[i], t->at[i]);
      emit_local_init(p, vars[i], NULL, t->at[i]);
    } else if (local_is_immutable(vars[i])) {
      immutable_error(p, vars[i], t->at[i]);
    } else if (!assignable(p, it.types[i], vars[i]->type)) {
      assign_type_error(p, it.types[i], vars[i]->type, t->at[i]);
    }
  }
  for_iterate(p, loop, &iterable, &it, vars, t->num_targets, iterable_at);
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

// Calls __exit__ on with's manager, passing __enter__'s result if __exit__
// takes it.
static void emit_with_exit(Parser* p, const With* with) {
#if EMIT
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
#endif
}

#if EMIT
// Calls __exit__ on each enclosing 'with', innermost first, up to but not
// including until.
static void emit_with_exits(Parser* p, const With* until) {
  for (const With* w = p->with; w != until; w = w->outer) {
    emit_with_exit(p, w);
  }
}
#endif

// Calls __enter__ on the manager e, makes result its result, and returns the
// manager's address. The address is only found once, so __exit__ runs on the
// same manager even if the body changes what e refers to.
static Ref emit_with_enter(Parser* p,
                           ExpDesc* e,
                           const Method* enter_method,
                           ExpDesc* result,
                           SrcLoc at) {
#if EMIT
  Ref manager = emit_agg_addr(p, e, at);
  emit_method_call(p, result, enter_method, manager, NULL, at);
  return manager;
#else
  return 0;
#endif
}

static void emit_with_begin(With* with, Ref manager, const Method* exit_method, SrcLoc at) {
#if EMIT
  with->manager = manager;
  with->exit = *exit_method;
  with->at = at;
#endif
}

// Stores __enter__'s result in a new slot. The slot is l's if l isn't NULL.
static void emit_with_result(Parser* p, With* with, Local* l, const ExpDesc* result, SrcLoc at) {
#if EMIT
  NameId name = l ? l->name : (NameId){IL_SLOT_UNNAMED};
  with->result = emit_slot_add(p, result->type, name, at);
  if (l) {
    l->slot = with->result;
  }
  ExpDesc dst = {.type = result->type, .kind = EK_LOCAL, .slot = with->result};
  emit_assign(p, &dst, result, at);
#endif
}

// with_header -> expr ['as' name]
//
// The name after 'as' is declared with __enter__'s result, and can't already
// be defined in the function. Calls __enter__, and fills in with for the body's
// exits. with_at is the position of 'with'.
static void with_header(Parser* p, With* with, SrcLoc with_at) {
  SrcLoc at = p->ls.pos.t.loc;
  ExpDesc e;
  subexpr(p, -1, &e);
  // The syntax is checked before the manager's type, since an undefined name
  // followed by '=' would otherwise be reported as having no __enter__.
  if (T(p) != TK_AS && T(p) != TK_COLON) {
    error_expected(p, "':'");
  }
  bool has_as = optional(p, TK_AS);
  NameId as_name;
  SrcLoc as_at;
  if (has_as) {
    as_name = expect_name(p, "name", &as_at);
    if (lookup_in_func(p, as_name)) {
      error_at(p, as_at, "'%s' is already defined in this function.", name_str(p, as_name));
    }
  }
  Ctx* ctx = p->ls.ctx;
  Method enter_method;
  Method exit_method;
  if (!method_lookup(p, e.type, ctx->name___enter__, at, &enter_method)) {
    error_at(p, at, "%s can't be used in 'with', because it has no __enter__.",
             type_str(p, e.type));
  }
  if (!method_lookup(p, e.type, ctx->name___exit__, at, &exit_method)) {
    error_at(p, at, "%s can't be used in 'with', because it has no __exit__.", type_str(p, e.type));
  }
  if (method_has_star_self(p, &enter_method)) {
    check_modified_in_place(p, &e, "call __enter__ on", at);
  }
  if (method_has_star_self(p, &exit_method)) {
    check_modified_in_place(p, &e, "call __exit__ on", at);
  }
  TypeId result_type = type_info(p, enter_method.type)->Func.ret;
  if (has_as && result_type.u == TY_VOID) {
    error_at(p, as_at, "Can't use 'as' because __enter__ on %s has no return type.",
             type_str(p, e.type));
  }
  // The two methods can be defined in either order, so __exit__'s parameter
  // is checked against __enter__'s result here rather than at either
  // definition.
  const TypeInfo* exit_info = type_info(p, exit_method.type);
  bool exit_takes_result = exit_info->Func.num_params == 2;
  if (exit_takes_result) {
    TypeId param = p->param_types.items[exit_info->Func.first_param + 1];
    if (result_type.u == TY_VOID) {
      error_at(p, at,
               "__exit__ on %s can't take a parameter, because __enter__ has no return type.",
               type_str(p, e.type));
    }
    if (param.u != result_type.u) {
      error_at(p, at, "__exit__ on %s takes %s, but __enter__ returns %s.", type_str(p, e.type),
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
    emit_with_result(p, with, l, &result, at);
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
      // &= rather than &&, so that every branch is still parsed.
      bool ends = if_branch(p, &end) == FLOW_ENDS;
      while (optional(p, TK_ELIF)) {
        ends &= if_branch(p, &end) == FLOW_ENDS;
      }
      if (optional(p, TK_ELSE)) {
        check(p, TK_COLON);
        ends &= suite(p) == FLOW_ENDS;
      } else {
        ends = false;
      }
      emit_if_end(p, end);
      return ends ? FLOW_ENDS : FLOW_FALLS_THROUGH;
    }
    case TK_FOR: {
      SrcLoc at = p->ls.pos.t.loc;
      next(p);
      bool forever = T(p) == TK_COLON;
      Loop loop = {.with = p->with};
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

// Images, and the aggs and data that they're used for, are only built when
// emitting.
#if EMIT

#  define MAX_CONST_DATA (16u << 20)

// Grows p->image to size bytes with zeros.
static void image_extend(Parser* p, u32 size) {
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
static u32 image_begin(Parser* p, u32 size) {
  u32 base = p->image.num;
  image_extend(p, base + size);
  return base;
}

// Adds the image that starts at base and runs to the end of p->image as data,
// and removes it from p->image. Its relocations are the ones at or after base,
// which are all at the end of p->image_relocs.
static DataId image_end(Parser* p, u32 base, u32 align, bool writable) {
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
static void image_add_const(Parser* p, TypeId t, const ExpDesc* defval, u32 offset, SrcLoc at) {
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
  } else if (!type_is_pointer(p, t)) {
    error_at(p, at, "This constant isn't supported yet.");
  }
}

// Whether t's initial value isn't all zeros, because it contains a struct
// with an image. Images are only built for these, so that large zeroed types
// don't need large buffers.
static bool type_has_image(Parser* p, TypeId t) {
  t = type_strip_arrays(p, t);
  return type_is_struct(p, t) && type_info(p, t)->image.u != DATA_NONE;
}

// Copies the images of any structs in a field of type t to offset in
// p->image.
static void image_add_field(Parser* p, TypeId t, u32 offset) {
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

// Adds the storage of a global of type t, which starts as v, or if v is NULL,
// as t's default. Otherwise it's all zeros which is handled separately and not
// stored.
static DataId emit_global_data(Parser* p, TypeId t, const ExpDesc* v, u32 data_mark, SrcLoc at) {
  if (!type_has_layout(p, t)) {
    error_at(p, at, "This global isn't supported yet.");
  }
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
    image_add_const(p, t, v, base, at);
  } else {
    image_add_field(p, t, base);
  }
  return image_end(p, base, align, /*writable=*/true);
}

static AggId func_agg(Parser* p) {
  if (p->func_agg.u == AGG_NONE) {
    AggLeaf leaves[] = {{0, IT_I64}, {8, IT_I64}};
    p->func_agg = il_agg_add(p->ls.ctx, 16, 8, leaves, 2);
  }
  return p->func_agg;
}

// Returns the AggId of an aggregate type t. A struct's was added at the end of
// its definition. An array's, or the one shared by function types, is added
// the first time it's needed.
static AggId type_agg(Parser* p, TypeId t) {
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
#endif

static void emit_struct_image_begin(Parser* p) {
#if EMIT
  p->image.num = 0;
  p->image_relocs.num = 0;
#endif
}

// Adds the field of type t at offset to the image of the struct being
// defined, whose size is now size. Returns whether it has a nonzero image.
static bool emit_field_image(Parser* p, TypeId t, u32 offset, u32 size) {
#if EMIT
  if (!type_has_image(p, t)) {
    return false;
  }
  image_extend(p, size);
  image_add_field(p, t, offset);
  return true;
#else
  return false;
#endif
}

// Writes a field's default value v into the image of the struct being defined.
static void emit_field_default(Parser* p, TypeId t, const ExpDesc* v, u32 offset, SrcLoc at) {
#if EMIT
  image_extend(p, offset + type_size(p, t));
  image_add_const(p, t, v, offset, at);
#endif
}

// Adds the finished image of the struct being defined as its initial value.
static void emit_struct_image(Parser* p, TypeInfo* info, u32 size, u32 align) {
#if EMIT
  image_extend(p, size);
  info->image = il_data_add(p->ls.ctx, p->image.items, size, align, /*writable=*/false,
                            p->image_relocs.items, p->image_relocs.num);
  p->image.num = 0;
  p->image_relocs.num = 0;
#endif
}

// struct_body -> INDENT field {field} DEDENT
// field       -> ['own'] type name ['=' expr] end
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
    TypeId t = type(p);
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
        emit_field_default(p, t, &v, offset, value_at);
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

// receiver -> TypeName [type_params] | builtin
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
  return type_param(p, position);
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
    func_head(p, /*is_stat=*/false, &ret, &name, &name_at);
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
//                | 'struct' TypeName [type_params] ':' struct_body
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
        num_type_params = type_params(p);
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
  u8* buf = ctx->load_file(filename, &size);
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
  m->src = (FileBuf){"<prelude>", prelude_src, prelude_src + PRELUDE_LEN, /*is_static=*/true};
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
#if EMIT
  il_free(&p->il);
  for (u32 i = 0; i < p->il_outer.num; ++i) {
    il_free(&p->il_outer.items[i]);
  }
  free(p->il_outer.items);
  free(p->sym_name.items);
  free(p->image.items);
  free(p->image_relocs.items);
#endif
  free(p->module_name.items);
  free(p->prelude_globals);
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
#if EMIT
  il_init(&p->il, ctx);
  p->func_agg = (AggId){AGG_NONE};
#endif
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
