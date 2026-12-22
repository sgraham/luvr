#pragma once

#include "luvr.h"

// The front end's private declarations. They're shared by the files that
// parse, check, and emit, which are the only ones that include this.

// Types are compared by index. u is a FixedType, or for types that are
// created while parsing, an index >= TY_NUM_FIXED in Parser.types. Either
// one has TY_DEPENDENT set if it's a dependent type.
typedef struct TypeId {
  u32 u;
} TypeId;

// A type parameter is a single capital letter.
#define MAX_TYPE_PARAMS 26

// Filling in an instance's fields can make other instances, whose fields are
// filled in first. This many at once means that it doesn't end, as in
// `struct Node{T}: *Node{*T} next`, where Node{int} needs Node{*int}, which
// needs Node{**int}, and so on.
#define MAX_INSTANCE_DEPTH 64

// The parser is recursive, so nesting is limited to keep deeply nested source
// from overflowing the stack. A debug build uses the most stack for each
// level, and overflows at between 400 and 800 nested expressions with an 8 MB
// stack. Expressions, blocks, and types count together, since any of them can
// be inside the others.
#define MAX_NESTING 200

typedef enum FixedType {
  TY_INVALID,        // No type yet, such as before inference. Never checked.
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

static const TypeId ty_invalid = {TY_INVALID};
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
  LK_WITH_AS,  // the name after 'as' in a 'with', which holds $enter's result
  // The kinds that need special handling when a name is used are last, so
  // that one comparison finds them.
  LK_CONST,
  // Set in the kind of an enclosing function's variable while a nested
  // function's body is parsed, so that it's only visible through a capture.
  LK_HIDDEN = 8,
} LocalKind;
static_assert(LK_CONST < LK_HIDDEN, "LocalKind values must be below LK_HIDDEN");

// The value of a constant, which is chosen by its type.
typedef union ConstValue {
  ConstInt i;
  double f;
  bool b;
} ConstValue;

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
typedef struct TypeInfo {
  u8 kind;  // TypeKind
  // For TYPE_STRUCT and TYPE_INSTANCE, whether it has an own field or
  // contains an owning type. A generic's flag only covers its own fields and
  // the fields whose types don't depend on its type parameters. Its instances
  // start from it and add the rest.
  bool is_owning;
  TypeId ptr;  // *T for this T, or TY_INVALID if it hasn't been created yet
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
} TypeInfo;

// A struct's field. The offset is only set if the struct's layout is known.
typedef struct Field {
  NameId name;
  TypeId type;
  u32 offset;
} Field;

// A named constant's value, which is kept apart from Local and Module.globals
// to reduce unnecessarily large searches.
typedef struct NamedConst {
  TypeId type;
  union {
    ConstValue cv;  // a scalar
    DataId data;    // an aggregate's image
  };
} NamedConst;

// A top-level function.
typedef struct GlobalFunc {
  TypeId type;
  bool is_foreign;
  SymId sym;
} GlobalFunc;

#define FUNC_NO_SYM UINT32_MAX

// A method of a struct. receiver is the struct, not self's pointer type.
// Static methods don't have self. Its sym.u is FUNC_NO_SYM for foreign
// methods, which don't have symbols yet, and for methods of generic structs,
// whose instances each have their own.
typedef struct Method {
  TypeId receiver;
  NameId name;
  TypeId type;
  bool has_self;
  bool is_foreign;
  u32 def;  // in Parser.method_defs, for methods of generic structs
  SymId sym;
} Method;

// Where a method of a generic struct is defined, so that it can be parsed
// again for each instance: its 'on' in mod. num_global_vars and
// num_global_consts are how many of each existed then. Those defined later
// are hidden when it's instantiated. This is kept apart from Method only for
// speed: a Method is copied for each call, so it's kept small.
typedef struct MethodDef {
  Module* mod;
  LexPos mark;
  u32 num_global_vars;
  u32 num_global_consts;
} MethodDef;

// A method of a generic struct, for one instance of the struct. type is the
// method's type with the instance's type arguments substituted.
typedef struct MethodInstance {
  u32 method;  // in Parser.methods
  TypeId inst;
  TypeId type;
  // Where the instance was first used, for errors in its body. When that use
  // is in the body of another instance, this is the other instance's use
  // instead, so that it's never inside a generic body.
  const Module* used_mod;
  SrcLoc used_at;
  SymId sym;
} MethodInstance;

// A module's global variable. data is its storage.
typedef struct GlobalVar {
  TypeId type;
  DataId data;
} GlobalVar;

// A parameter or local variable of the function being parsed, or of one that
// encloses it.
typedef struct Local {
  NameId name;
  TypeId type;
  u8 kind;  // LocalKind
  // For LK_FUNC, whether the function has a 'uses' list.
  bool has_captures;
  // For LK_PARAM, whether it's a method's self that isn't *self. It's a
  // pointer to the caller's receiver rather than a copy, so it can't be
  // moved out of.
  bool is_value_self;
  // Whether the local is assigned on every path to the point being parsed. A
  // declaration assigns, so this is only false after a join where some path
  // skipped the declaration and every assignment.
  bool assigned;
  // Used while finding which locals every branch of an 'if' assigned. If
  // join_stamp is Parser.join_stamp, join_count is the number of branches
  // seen so far that assign it.
  u32 join_stamp;
  u32 join_count;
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
  // The Name's binding before this was declared. It's restored when the
  // function ends.
  struct Local* shadowed;
} Local;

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

// A 'with' whose body is being parsed. $exit is called on the manager at every
// way out of the body.
typedef struct With {
  Ref manager;  // the manager's address
  Method exit;
  SrcLoc at;
  // $enter's result. It's only kept if there's an 'as' name, or if $exit takes
  // it, either of which can be without the other.
  SlotId result;
  struct With* outer;  // the enclosing 'with' in the same function, or NULL
} With;

// A loop whose body is being parsed.
typedef struct Loop {
  BlockId head;      // where continue goes
  BlockId exit;      // where break goes
  const With* with;  // the innermost 'with' outside the loop
  bool has_break;
} Loop;

// Initial capacity of Parser.types and Parser.param_types, so that they don't
// need to grow for small programs.
#define INITIAL_TYPES 1024

// Minimum size of Module.globals. It must be a power of 2.
#define MIN_GLOBALS 64

typedef struct Parser {
  LexState ls;
  Module* mod;
  Local locals[MAX_LOCALS];
  // Indices in locals of the locals whose assigned became true inside an 'if'
  // or a loop, in order. An 'if' takes the entries added by each branch back
  // out, and puts back those that every branch added.
  VEC(u32) assigned_log;
  u32 join_stamp;
  // The number of 'if' statements and loops in the current function that are
  // being parsed. Assignments are only taken back out of assigned_log at the
  // end of an 'if' branch or a loop, so outside all of them, assignments
  // aren't logged.
  u32 open_ifs_or_loops;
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
  // dependent types don't have layouts either.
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
  // Where an instance's name is built for its methods' symbols.
  VEC(u8) sym_name;
  // The image of the struct whose body is being parsed, and its relocations.
  VEC(u8) image;
  VEC(IlReloc) image_relocs;
  // A top-level function's body is at depth 1, so nested functions' bodies
  // start at depth 2. While a function at depth d is parsed,
  // il_outer.items[d - 1] is the IlFunc of the code that encloses it, which is
  // the top-level IlFunc at depth 1. Otherwise it's a spare, whose buffers are
  // reused by the next function at depth d.
  VEC(IlFunc) il_outer;
  // The address of the current function's capture block, its first
  // parameter, or 0 if it doesn't capture anything.
  Ref capture_block;
  // The agg of every function type, or AGG_NONE until func_agg() first needs
  // it.
  AggId func_agg;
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
  u32 nesting;     // expressions, blocks, and types being parsed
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
  // The current method's receiver, and the type of a bare self. A bare self
  // is a value, and *self is a pointer to it. method_mark is where the
  // method's definition starts.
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
  IlFunc il;  // of the current function, or the top-level one
} Parser;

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

// What is known about an expression that has been parsed but not yet emitted.
typedef struct ExpDesc {
  TypeId type;
  u8 shape;  // Shape
  u8 kind;   // ExpKind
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
  ConstValue cv;
} ExpDesc;

// The value of an 'and' or 'or' is stored to a temporary slot on each path,
// and loaded after the paths join.
typedef struct LogicalJoin {
  SlotId slot;
  BlockId end;
} LogicalJoin;

#define MAX_TARGETS 8

// The methods that a loop calls, and the types of its loop variables.
typedef struct ForIter {
  Method make;  // $iter or $iterptr
  Method next;
  bool has_make;  // false if the iterable is the iterator
  bool has_next;  // false if the iterable isn't a struct
  TypeId types[MAX_TARGETS];
} ForIter;

// Where a struct or array literal is built. In a constant context, it's an
// image at image in p->image, and otherwise it's the temporary at temp, which
// is 0 for a literal that isn't emitted.
typedef struct LiteralEmit {
  Ref temp;
  u32 image;
  u32 elem_size;  // an array's
} LiteralEmit;

// A key and value of a dict literal, which are parsed before they're added,
// since the first pair can decide the literal's type.
typedef struct DictPair {
  ExpDesc key;
  ExpDesc value;
  SrcLoc key_at;
  SrcLoc value_at;
} DictPair;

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

// The environment of a foreign function's value. It's never the address of a
// capture block or a receiver, so a value's environment is enough to tell
// whether its code is a C function.
#define FUNC_ENV_FOREIGN 1

// An interpolated string's text is built in a StrBuilder in a scratch arena,
// so that what the builder and any $str allocate is freed at the end. The
// pieces are evaluated in the arena that was current before it, because a piece
// can call a function that changes a list or dict that's used later.
typedef struct Interp {
  Ref scratch;
  Ref builder;
} Interp;

static_assert(sizeof(ExpDesc) == 32, "unexpected ExpDesc size");
static_assert(sizeof(TypeInfo) == 32, "unexpected TypeInfo size");
static_assert(offsetof(TypeInfo, St.name) == offsetof(TypeInfo, Gen.name) &&
                  sizeof(((TypeInfo*)0)->St.name) == sizeof(((TypeInfo*)0)->Gen.name) &&
                  offsetof(TypeInfo, St.module) == offsetof(TypeInfo, Gen.module) &&
                  sizeof(((TypeInfo*)0)->St.module) == sizeof(((TypeInfo*)0)->Gen.module),
              "St and Gen must share name and module");

static inline GlobalInfo module_global_info(const Module* m, NameId name) {
  const GlobalInfo* info = namemap_find(&m->globals, name);
  return info ? *info : GK_NONE;
}

// A value that's only known at run time. The checking build only
// distinguishes constants from everything else, so the kind is EK_REF even
// though there's no ref.
static inline void exp_mark_non_const(ExpDesc* e) {
  e->kind = EK_REF;
}

//
// types.c
//

// Type parameters are FixedTypes, even though they have TY_DEPENDENT set.
static inline bool type_is_created(TypeId t) {
  return (t.u & ~TY_DEPENDENT) >= TY_NUM_FIXED;
}

static inline TypeInfo* type_info(Parser* p, TypeId t) {
  return &p->types.items[t.u & ~TY_DEPENDENT];
}

static inline TypeId type_from_param_position(u32 position) {
  return (TypeId){(TY_FIRST_TYPE_PARAM + position) | TY_DEPENDENT};
}

static inline bool type_is_function(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_FUNC;
}

static inline bool type_is_pointer(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_PTR;
}

// str is the only FixedType that's a struct. Checking the kind alone would be
// enough, but testing for a created type first avoids loading the TypeInfo of
// the other builtin types, which was measurable.
static inline bool type_is_struct(Parser* p, TypeId t) {
  return (type_is_created(t) || t.u == TY_STR) &&
         (u32)(type_info(p, t)->kind - TYPE_STRUCT) <= TYPE_INSTANCE - TYPE_STRUCT;
}

static inline bool type_is_instance(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_INSTANCE;
}

// The first type argument of the instance t, which is the element type of a
// List, Slice, or MutSlice.
static inline TypeId type_first_arg(Parser* p, TypeId t) {
  return p->instance_args.items[type_info(p, t)->Inst.first_arg];
}

static inline bool type_is_instance_of(Parser* p, TypeId t, TypeId generic) {
  return type_is_instance(p, t) && type_info(p, t)->Inst.generic.u == generic.u;
}

// Whether t is an instance of List, Slice, or MutSlice, which are all a
// pointer to their elements and a length.
static inline bool type_is_list_or_slice(Parser* p, TypeId t) {
  return type_is_instance_of(p, t, p->list_generic) ||
         type_is_instance_of(p, t, p->slice_generic) ||
         type_is_instance_of(p, t, p->mutslice_generic);
}

static inline bool type_is_generic(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_GENERIC;
}

static inline bool type_is_array(Parser* p, TypeId t) {
  return type_is_created(t) && type_info(p, t)->kind == TYPE_ARRAY;
}

// The element type of t, through any number of arrays, or t if it isn't an
// array.
static inline TypeId type_strip_arrays(Parser* p, TypeId t) {
  while (type_is_array(p, t)) {
    t = type_info(p, t)->Arr.elem;
  }
  return t;
}

static inline TypeId type_strip_pointers(Parser* p, TypeId t) {
  while (type_is_pointer(p, t)) {
    t = type_info(p, t)->Ptr.pointee;
  }
  return t;
}

static inline bool type_is_owning(Parser* p, TypeId t) {
  t = type_strip_arrays(p, t);
  return type_is_created(t) && type_info(p, t)->is_owning;
}

// A function value is two words, the code's address and its environment.
static inline bool type_is_aggregate(Parser* p, TypeId t) {
  return type_is_struct(p, t) || type_is_array(p, t) || type_is_function(p, t);
}

static inline bool type_is_untyped(TypeId t) {
  return t.u == TY_UNTYPED_INT || t.u == TY_UNTYPED_FLOAT;
}

static inline bool type_is_integer(TypeId t) {
  return t.u == TY_UNTYPED_INT || (t.u >= TY_FIRST_INT && t.u <= TY_LAST_INT);
}

static inline bool type_is_float(TypeId t) {
  return t.u == TY_UNTYPED_FLOAT || t.u == TY_F32 || t.u == TY_F64;
}

static inline bool type_is_unsigned(TypeId t) {
  return t.u >= TY_U8 && t.u <= TY_U64;
}

// A codepoint has u32's representation, and converts as one.
static inline TypeId codepoint_as_u32(TypeId t) {
  return t.u == TY_CODEPOINT ? ty_u32 : t;
}

// The integer types are ordered by width, signed and then unsigned.
static inline int type_int_bits(TypeId t) {
  return 8 << ((t.u - TY_I8) & 3);
}

// Returns t unchanged unless it's an untyped constant, in which case it returns
// a storage type for it.
static inline TypeId type_concrete(TypeId t) {
  switch ((FixedType)t.u) {
    case TY_UNTYPED_INT:
      return ty_i64;
    case TY_UNTYPED_FLOAT:
      return ty_f64;
    default:
      return t;
  }
}

// Returns T if t is List{T}, and otherwise ty_invalid.
static inline TypeId type_list_elem(Parser* p, TypeId t) {
  if (!type_is_instance(p, t) || type_info(p, t)->Inst.generic.u != p->list_generic.u) {
    return ty_invalid;
  }
  return type_first_arg(p, t);
}

static inline u32 method_tag(TypeId receiver, NameId name) {
  return hashtable_tag_of_key((u64)receiver.u << 32 | name.u);
}

// Returns the slot of receiver's method named name, or the empty slot where it
// would be inserted.
static inline HashSlot* method_slot(Parser* p, TypeId receiver, NameId name, u32 tag) {
  HashSlot* slot;
  hashtable_find(&p->method_index, tag, slot,
                 p->methods.items[slot->val].receiver.u == receiver.u &&
                     p->methods.items[slot->val].name.u == name.u);
  return slot;
}

static inline const Method* method_find(Parser* p, TypeId receiver, NameId name) {
  HashSlot* slot = method_slot(p, receiver, name, method_tag(receiver, name));
  return slot->tag != 0 ? &p->methods.items[slot->val] : NULL;
}

TypeId type_pointer_to(Parser* p, TypeId t);
TypeId type_array_of(Parser* p, TypeId elem, u32 count, SrcLoc at);
TypeId type_func(Parser* p, TypeId ret, u32 first_param);
bool type_has_layout(Parser* p, TypeId t);
u32 type_size(Parser* p, TypeId t);
u32 type_align(Parser* p, TypeId t);
const Field* struct_field(Parser* p, TypeId st, NameId name);

//
// error.c
//

NORETURN void error_at(Parser* p, SrcLoc at, const char* fmt, ...);
// These describe things for error messages. Their results are only for the
// arguments of error_at().
const char* name_str(Parser* p, NameId name);
const char* type_str(Parser* p, TypeId t);
const char* token_str(Parser* p);
const char* int_str(Parser* p, ConstInt v);
const char* float_str(Parser* p, double v);
const char* const_str(Parser* p, const ExpDesc* e);

//
// fold.c
//

void check_int_fits(Parser* p, ConstInt v, TypeId t, SrcLoc at);
void check_const_fits(Parser* p, const ExpDesc* e, TypeId t, SrcLoc at);
void check_const_operands(Parser* p,
                          BinOpr op,
                          TypeId t,
                          const ExpDesc* lhs,
                          SrcLoc lhs_at,
                          const ExpDesc* rhs,
                          SrcLoc rhs_at,
                          SrcLoc at);
void fold_arith(Parser* p, BinOpr op, TypeId t, ExpDesc* e, const ExpDesc* rhs, SrcLoc at);
void fold_cast(Parser* p, ExpDesc* e, TypeId t, SrcLoc at);
bool fold_compare(BinOpr op, const ExpDesc* a, const ExpDesc* b);
void fold_minmax(bool is_max, ExpDesc* e, const ExpDesc* rhs, TypeId t);

// Untyped constants are only range checked when they're given a type.
// Integers from 0 to 127 fit in every numeric type, and nearly all constants
// are in that range, so they skip the full check.
static inline void check_const_conversion(Parser* p, TypeId to, const ExpDesc* e, SrcLoc at) {
  if (e->kind != EK_CONST || !type_is_untyped(e->type)) {
    return;
  }
  if (e->type.u != TY_UNTYPED_INT || !ci_fits_bits(e->cv.i, 7, /*is_unsigned=*/true)) {
    check_const_fits(p, e, to, at);
  }
}

// The value of a numeric constant as a double, for one that's used as a
// float. An integer can be an untyped constant, which converts to any float
// type.
static inline double const_as_f64(const ExpDesc* e) {
  return type_is_float(e->type) ? e->cv.f : ci_to_double(e->cv.i);
}

//
// emit.c
//

void exp_set_addr(ExpDesc* e, Ref base, u32 offset);
IlType il_type_of(Parser* p, TypeId t);
IlOp il_arith_op(BinOpr op, bool is_unsigned);
IlOp il_compare_op(BinOpr op, bool is_unsigned);
Ref emit_agg_temp(Parser* p, AggId agg);
Ref emit_offset_addr(Parser* p, Ref base, u32 offset);
Ref emit_addr(Parser* p, const ExpDesc* e);
Ref emit_agg_addr(Parser* p, const ExpDesc* e);
void emit_agg_init(Parser* p, Ref addr, TypeId t);
SlotId emit_slot_add(Parser* p, TypeId t, NameId name);
Ref emit_extend_if_necessary(Parser* p, Ref v, TypeId t);
Ref emit_extend_narrow(Parser* p, Ref v, TypeId t);
Ref emit_load_word(Parser* p, Ref addr, u32 offset);
void emit_func_equal(Parser* p, ExpDesc* e, const ExpDesc* rhs);
Ref emit_int_cast(Parser* p, Ref v, TypeId from, TypeId t);
ExpDesc exp_element_count(Parser* p, TypeId t, Ref base, u32 offset);
void emit_check(Parser* p, IlOp cmp, Ref a, Ref b);
void type_agg_leaves(Parser* p, TypeId t, u32 offset, AggLeaf* leaves, u32* num_leaves);
IlType il_mem_type_of(Parser* p, TypeId t);
NameId instance_sym_name(Parser* p, TypeId inst);
void store_le(u8* dst, u64 bits, u32 size);
DataId emit_str_data(Parser* p, const u8* s, u32 len);
void image_extend(Parser* p, u32 size);
u32 image_begin(Parser* p, u32 size);
DataId image_end(Parser* p, u32 base, u32 align, bool writable);
void image_add_const(Parser* p, TypeId t, const ExpDesc* defval, u32 offset);
bool type_has_image(Parser* p, TypeId t);
void image_add_field(Parser* p, TypeId t, u32 offset);
AggId func_agg(Parser* p);
AggId type_agg(Parser* p, TypeId t);

#if defined(EMIT) && !EMIT
#define EMITTER(ret, name, params, check_body) \
  static inline ret name params {              \
    check_body                                 \
  }
#else
#define EMITTER(ret, name, params, check_body) ret name params;
#endif
// The checking build's emitters don't use most of their parameters.
#if COMPILER_CLANG
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#elif COMPILER_MSVC
#pragma warning(push)
#pragma warning(disable : 4100)  // unreferenced parameter
#endif
#include "emitters.h"
#if COMPILER_CLANG
#pragma clang diagnostic pop
#elif COMPILER_MSVC
#pragma warning(pop)
#endif
#undef EMITTER
