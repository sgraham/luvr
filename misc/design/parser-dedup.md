# Duplication in parser.c

A survey of code in `src/parser.c` that's repeated, or written separately in
places that have to agree, as of 2026-12-07. Each item is a candidate for its
own small change. Sites are named by function, since line numbers drift.
Helpers on hot paths (8, 13, and 15) should have their instruction counts
compared before and after.

Status: 1, 2, 7, 10, 11, and 17 are done. 3, 4, and 12 aren't worth it.
18 is in progress. 8, 13, and 15 wait for instruction counts. The rest are not
started.

## Checks that have to agree

1. **Immutable locals.** Whether a local is a parameter, a captured copy, or
   a `with` name is tested separately in `primary()` (`is_param`),
   `captures()` (a `&` capture), and `for_in()`. `for_in()` leaves out
   `LK_WITH_AS`, so a loop variable can reassign a `with` name:

   ```
   with m as x:
       for x in range(3):
           pass
       print x   # 2
   ```

   Fix: `local_is_immutable(l)`, used by all three.

2. **Argument checks.** "Argument %u is %s, but the parameter is %s." is in
   `call_args()`, `range_arg()`, `alloc_count_arg()`, and `arena_call()`.
   `range_arg()` and `alloc_count_arg()` are the same function.
   `arena_call()` doesn't call `check_store()`. `struct_args()` has a variant
   that names the field. Fix: one `check_arg()`.

3. **Declaring a variable.** `decl_rest()` and `assign_rest()` both set
   `const_context` and `data_mark` around the value, report "Expected a
   constant expression." at top level, and then either
   `declare_global_var()`, or `declare_local()` followed by
   `emit_local_slot()` and `emit_local_init()`. Not worth it: a shared
   function needed 8 parameters to save about 10 lines, and the two copies
   are short enough to check by eye.

4. **Constant expressions.** "Expected a constant expression." is reported
   in six places: `list_element()`, `struct_args()`, `decl_rest()`,
   `assign_rest()`, `declare_const()`, and `struct_body()`. Not worth it:
   four of the sites only check in a constant context or at top level, so a
   helper would still need an `if` around it, and wouldn't shorten them.

5. **Constant ranges.** "%s doesn't fit in %s." for an integer is in
   `check_const_fits()`, `fold_cast()`, and `unary_arith()`. The f32 range
   check is in both `check_const_fits()` and `fold_cast()`.

6. **Names already declared.** `lookup_in_func()` followed by an error is in
   `decl_rest()` and `funcsig()` ("is already declared"), `funcsig()`'s
   parameters ("is already a parameter"), and `with_header()` ("is already
   defined in this function"). The wording could be made consistent.

## Emission

7. **Unnamed aggregate temporaries.**
   `il_slot_addr(&p->il, il_slot_add_agg(&p->il, agg, (NameId){IL_SLOT_UNNAMED}))`
   is at 11 sites. Fix: `emit_agg_temp(p, agg)`.

8. **Address ExpDescs.** `e->kind = EK_ADDR; e->base = x; e->offset = 0;` is
   at about 12 sites. Fix: `exp_set_addr(e, base)`.

9. **The address of an ExpDesc.** `emit_agg_addr()`, `emit_index_base()`,
   `emit_addr_of()`, `emit_field()`, and the `&` capture in
   `emit_capture_block()` each handle `EK_LOCAL`, `EK_ADDR`, and
   `EK_CONST_DATA` separately. A shared function could return the base and
   offset of e. The callers differ in which kinds they accept, so this needs
   more care than the others.

10. **Constants as doubles.** `type_is_float(x->type) ? x->cv.f : (double)x->cv.i`
    is in `emit_to_ref()`, `image_add_const()`, `fold_arith()` (twice), and
    `fold_compare()` (twice). Fix: `const_as_f64()`.

11. **Slots for values of a type.** `emit_iterate()` adds its out slots with
    its own copy of `emit_slot_add()`.

12. **Uses of globals.** In `primary()`, the `module.member` branch and the
    branch for the module's own globals both handle `GK_CONST`, `GK_VAR`,
    and `GK_FUNC`. They differ in one way that has to be kept: a module's
    function is a value even when it's followed by '='. Not worth it: a
    shared function cost 0.3 to 0.9% more instructions and up to 2% more
    cycles, because it changed how `primary()` was compiled.

## Types

13. **An instance's first type argument.**
    `p->instance_args.items[type_info(p, t)->Inst.first_arg]` is at 7 sites,
    and `type_list_elem()` is a variant of it.

14. **Copies of an instance's type arguments.** The `memcpy()` of an
    instance's arguments into `args[MAX_TYPE_PARAMS]` is in
    `fill_instance_fields()`, `method_instance()`, and
    `instantiate_method()`.

15. **Stripping pointers.** The loop to the innermost pointee is in
    `postfix()` ('.'), `len_call()`, and `index_or_slice()`. Fix:
    `type_strip_pointers()`, like `type_strip_arrays()`. `type_has_image()`
    has its own copy of `type_strip_arrays()`.

16. **Struct layout.** `struct_body()` and `fill_instance_fields()` both
    place fields while their layouts are known, track `is_owning`, push and
    pop `incomplete`, and add the agg and image. It's a larger change, and
    might not be worth it.

## Errors and setup

17. **Names in errors.** `"%.*s", (int)n->len, (const char*)n->str` is at 22
    sites. Fix: `name_str(p, name)`, which returns an error string as
    `type_str()` does. It's mechanical, and shortens many error calls.

18. **Out of memory.** The "Out of memory." `ctx_error()` is at 9 sites, and
    `prelude_load()` repeats most of `module_new()`.

Not worth changing: the comma-separated loops in `type_args()`,
`type_params()`, `receiver()`, and `func_type_params()`, and the
`TK_INTLIT` and `TK_FLOATLIT` cases of `primary()`. They're short, and
sharing them wouldn't make them clearer.
