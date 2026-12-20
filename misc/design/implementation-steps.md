# 6. Implementation steps

## Toward the SSA pass (2026-12-13)

The steps from here to [D25](D25-backend.md)'s bring-up step 2, the SSA
pass. Lessons 1 to 7 in `misc/ssa/` are done, and this follows them. Each
numbered step is one crit piece unless it says otherwise. Design steps are
read in an editor, not crit.

### Where the pass sits

```
parser → raw IlFunc → emit_func_end → SSA pass (raw → final) → on_func(final)
                                                                 ├ luv il → interp.py (now)
                                                                 └ ABI lowering → backward codegen → object
                                                                     → .obj writer, loader (later)
```

- The pass runs in `emit_func_end`, before `Ctx.on_func`. A nested
  function swaps in its own `IlFunc` (`emit_swap_il`), and its pass finishes
  before the outer function resumes, so the pass's buffers can be shared
  and reused for every function.
- The final IL's block table is what the code generator reads:
  predecessors in the order of phi operands, the loop header flag and
  depth, and where each block's phis are. Phi handling in the backward pass
  isn't designed yet ([D26](D26-il.md) "What's likely to change" 7, lessons
  8 and 9), so this part of the format is expected to change and should be
  easy to change.

### What exists now

- The front end emits the raw stage only. Every local is a slot and there
  are no phis.
- [D26](D26-il.md) "Slots" and "Blocks and control flow" describe an
  `escaped` flag, a per-loop stored list, and a block table with
  predecessors, loop depth, and a header flag. None of these exist yet.
  `IlSlot` is a name, type, and agg, and blocks are only `block_starts`.
- `interp.py` doesn't know `PHI`. `misc/ssa/ssa.py --check` lowers phis to
  copies before running them.
- `fold.c` folds `ExpDesc` constants as `ConstInt`. Folding IL operations,
  which wrap at 32 or 64 bits, is new code.
- Nothing emitted is ever rewound, so the records below never need to be
  truncated. `sizeof` and `alignof` take a type or a place, not any
  expression ([D7](D07-keywords.md), revised 2026-12-14), and a place's
  type is found without emitting anything (step 3).

### Decisions before the code

R2 to R5 are written up in [D49](D49-ssa-pass.md) (step 7). R1 is deferred.

- **R1. Reading a skipped declaration** ([D48](D48-uninitialized-locals.md)
  "Open"). Deferred 2026-12-13, since nothing that costs every function is
  wanted for code that's usually a bug. Such a read is unspecified for
  now, and the lookup gives zero at the entry block, as
  [D26](D26-il.md) "Slots" already says. It's also what a loop header's
  phis get for a slot that nothing stored before the loop, such as a
  temporary only stored inside it.
- **R2. Where the front end's records are made** ([D26](D26-il.md)
  "Slots").
  - `escaped` is set in `emit.c`, where a slot's address is used for
    something other than a `LOAD` or `STORE` of the slot's type. That's
    the `il_slot_addr` calls that don't go straight into one, which could
    go through a helper that also sets the flag. Similarly, the slot is
    added to the innermost loop's stored list where `emit.c` stores to a
    local.
  - In release builds, `il_emit` does no extra work. A debug-only check
    at the end of each function scans the raw IL as `ssa.py`'s
    `find_promoted` does, and ASSERTs that the flags match exactly. A
    missing flag would be a miscompile, and an extra one a slot that isn't
    promoted for no reason, so both directions are checked. In debug
    builds, `il_emit` ASSERTs that it isn't given a `STORE` of a slot's
    type straight to the slot, which has to go through `il_slot_store` to
    be added to the stored lists. The whole suite runs both, since the
    tests use the debug build.
  - `il_loop_begin` and `il_loop_end` in `IlFunc` keep the loops. A store
    adds the slot to each open loop that doesn't have it yet, from the
    innermost out. Loop ids are in the order loops begin, so a slot is in
    an open loop exactly when its stamp (the last loop it was added to) is
    at least the loop's id. That's one compare for a slot that's already
    in the list, so the work is proportional to the entries, and no merge
    is needed when a loop ends.
  - `il_jump`, `il_branch`, and `il_block_start` (for fallthrough) record
    CFG edges, which are bucketed into predecessor lists at the end of the
    function. They're specific functions, so this adds nothing to other
    instructions.
- **R3. Where phis are kept in the final IL** (lesson 5, "Details for the
  C pass"). Decided 2026-12-13. The block table, for both stages, is
  something like:

  ```c
  typedef struct IlBlock {
    u32 start;        // index in ins of its BLOCK
    u32 preds_first;  // into IlFunc.preds, a flat array for all blocks
    u32 num_preds;
    u32 loop_depth;
    bool is_loop_header;
    Ref first_phi;    // final stage only
  } IlBlock;
  ```

  A phi is an ordinary instruction, appended to the final buffer when it's
  made, with its `EXT` operand slots reserved (the predecessor count is
  known, since the edges are complete). References to phis are the same as
  any other, so the lookup doesn't treat them differently. A block's phis
  are chained from its `first_phi` through each phi's `a` operand
  (revised 2026-12-14 from a parallel `next_phi` array, see
  [D49](D49-ssa-pass.md)). A
  walk over a block's body goes from its `BLOCK` to the next and skips
  `PHI`, as it skips `EXT`. The dump prints each block's phis from its
  chain, at the start of the block. The code generator asks for the phis
  of a jump's target block anyway (lesson 8's copies are at the end of each
  predecessor), so it uses the chain too.

  The catch is that a phi isn't always in its own block's range of the
  buffer. One made by a load partway through `:3` is after some of `:3`'s
  body, and one made in an earlier block by a lookup from a later one is in
  the range of whichever block was being walked. To be watched in case it
  makes debugging harder. The alternative is a layout pass afterwards that
  puts each block's phis right after its `BLOCK`, at the cost of another
  copy of every function.

  A recursive lookup that makes a phi in an earlier block is fine. Every
  forward predecessor of that block has already been walked, so its
  operands can all be filled in at once. A lookup that reaches a loop
  header asks only its forward predecessors unless the slot is in the
  loop's stored list, and then the header already has the phi.
- **R4. Each block's values, and the lookup's depth.** The pass needs the
  value each promoted slot has at the end of each block it's walked
  (`ssa.py` keeps a dict per block). A block by slot array would be small
  for most functions, but has to be cleared for each function and grows
  with blocks times slots. It starts as one hash table keyed by (block,
  slot), reused for every function, which only holds the entries that
  stores and lookups make. A fast path for small functions can come later
  if it's measured to matter. Revised 2026-12-18 after measuring in step
  14: a dense array of (promoted slot, block) replaces the hash table,
  with "Function too large." past 64M entries (D49 "Speed of the
  walk").

  The lookup goes back through predecessors, so in a function that sets
  `x`, then has 100k `if`s, then reads `x`, a recursive lookup is 100k
  frames deep. Options, to be chosen at step 11: an explicit stack (each
  entry holds a join's partly answered state), a large stack size when
  linking, or a compile error for a function with too many blocks. Making
  the limit part of the language is fine if splitting a large function is
  the only cost to a program. Chosen in step 11: an explicit stack (D49
  "Depth").
- **R5. The dump and the tests.** `luv il` prints the final stage, and
  `luv il --raw` the raw stage. Phis are dumped as the prototype does
  (`%20 = PHI i64 [:2 %3] [:1 %4]`) unless something better comes up.
  `interp.py` runs `PHI` itself: when it enters a block, it reads every
  phi's operand for the block it came from, then assigns them all, which
  is the parallel copy from lesson 3. `check_test.py` runs both stages.
  `ssa.py` stays as the lessons' prototype. Diffing its output against
  the C pass's (step 13) was skipped in favor of debug checks in the
  pass. Its lowering of phis to copies is kept for lesson 8, but isn't
  needed to run anything.

### Steps

Many of these will be split into smaller pieces when they're reached.

**D48** ([D48](D48-uninitialized-locals.md))

1. The loop rule: one CERR test for `Type name` without a value in a loop
   body, and the error. `test/list_elements.luv:41` becomes
   `List{int} row = []` in the same piece.
2. `Type name` in an `if` nested in a loop body. Test only, if nothing
   needs to change.

**Front end records** (R2). Steps 4 to 6 each change the raw dump, and
`ssa.py` checks its own analysis against the dump over the suite. Measured
with the bench at each step.

3. `sizeof` and `alignof` take a type or a place ([D7](D07-keywords.md)).
   Done 2026-12-14, in pieces: names (3a), fields and elements (3b), the
   name lookup and element types shared with `primary` and
   `index_or_slice`, and `il_rewind` removed (3c).
4. `escaped` on `IlSlot`, set in `emit.c`, and the debug check of it.
   Done 2026-12-14. Aggregate slots are escaped when they're made, and
   `il_slot_addr_escaped` marks scalars at `&x`, `&` captures, and `$next`'s
   out parameters. `ssa.py` also checks the dumped flag.
5. CFG edges and predecessor lists. Checked against `ssa.py`'s
   `fill_edges`. Done 2026-12-14. A statement after one that always ends
   is now an error ([D48](D48-uninitialized-locals.md) "Unreachable
   blocks"), since it put code after a block's terminator.
6. Loops in `IlFunc`: header flag, depth, and stored list with the stamp
   and merge, and the debug check of the lists. Done 2026-12-14, without
   the merge (see R2). A header's block has its loop's index, and the loop
   has its stored list. Other blocks don't record a loop, since the pass
   finds back edges from block order. Depth isn't recorded until the code
   generator needs it. A loop whose body always ends has no back edge, but
   is still recorded as a loop. The check is an ASSERT in `il_emit` that
   every direct store to a slot goes through `il_slot_store`, which
   records it. Escaped slots are recorded too, since a slot can be marked
   escaped after it's stored, and the pass skips them.

**The pass** ([D25](D25-backend.md) bring-up step 2, [D26](D26-il.md) "The
SSA pass")

7. Design: R2 to R5, in [D49](D49-ssa-pass.md). Decided 2026-12-14.
   It adds a front end piece, 7b.
7b. `IlLoop.header`, and `il_func_end` clears the loop index of a header
   with only one predecessor, which has no back edge, so a loop whose body
   always ends isn't a loop. Raw dumps of such loops lose their `loop
   header` annotation. See D49 invariant 5. Done 2026-12-15. A flag set in
   `il_jump` and `il_branch` was tried first, and cost about 2% in cycles
   on dumbbench's `luv il`.
8. `ssa.c` copies the raw buffer to the final one, with references
   remapped, the block table built, and source positions carried across.
   Nothing is promoted. `luv il --raw`, and `check_test.py` runs both
   stages, which are the same here.
9. `interp.py` runs `PHI`, with a hand-written dump as its test.
10. ASSERTs for D49's invariants 2 and 3, in `il_check_cfg_debug`, called
    from `il_func_end`: only the entry block has no predecessors, and a loop
    header's `preds[0]` is its only predecessor before it in `ins`. Nothing
    is dropped, since unreachable statements are an error (D48). Done
    2026-12-16.
11. Promotion without loops: stores record a definition, loads are
    replaced, and joins get phis as in R3. Until step 12, a function with
    a loop promotes nothing, which is the one temporary condition. Done
    2026-12-18, with the lookup on an explicit stack.
12. Loop headers: a phi for each slot in the stored list, and back edge
    operands filled in after the last block with a back edge. Pieces 12a
    to 12c are in D49 "How the steps divide this up". Done 2026-12-18
    (`dbc8c82`), with `REF_UNDEF` for a header phi's operand when a slot
    is first stored inside the loop.
13. The exact diff against `ssa.py` over the suite (R5). Skipped
    2026-12-18 in favor of debug checks in the pass (step 15). See D49
    "Checks".
14. The long-function bench input from [D26](D26-il.md) "Could the SSA
    pass be removed?", generated, and the pass measured with it. This is
    where R4's table and lookup are checked, and where the walk's operand
    mapping and reloads are fixed (D49 "Speed of the walk"). The input
    and measurements were done 2026-12-18 (`bench/gen_longfunc.py`). The
    speed changes come after step 15, in pieces 14a to 14g, which are in
    D49 "How the steps divide this up". Done 2026-12-19, after 14e's
    first part: the dense array (14b) took the pass from +38% to +22% of
    `il` on betterbench, and the other pieces didn't change its time.
15. The fuzzer runs with the pass on, with ASSERTs on its invariants
    (operands defined before use except through phis, phi operand counts
    match predecessor counts).

Folding and CSE (lesson 7) aren't needed for code to run, so they come
after, but soon: folding of constant operands and identities with the
IL's wrapping arithmetic (branches aren't folded), then immediate
dominators found in the walk, and CSE with the dominance check.

Lessons 8 and 9 come before the code generator ([D25](D25-backend.md)
bring-up step 5), when R3's representation is revisited. The C runtime
(bring-up step 3) was done on 2026-12-19, in [D51](D51-c-runtime.md). The
`unittest.c` helper header (`misc/todo.txt`) is optional tidying. Pulling module loading
out of the parser was dropped (2026-12-19): it's about 300 lines, and the
new file would call back into `parse_module`, which is compiled twice (D46
"Questions").

The compiler's arenas ([D50](D50-compiler-arenas.md)) were tried and dropped
(2026-12-19), so the backend allocates as the rest of the compiler does.

## Toward a first complete front end (2026-12-02)

The order of the larger pieces before starting a backend. Each one is
planned in detail in its own decision file.

1. **Comprehensions that produce lists** ([D23](D23-arrays-lists.md) step
   6, [D10](D10-comprehensions.md)). This also brings back the `compr_*`
   tests and betterbench. Done 2026-12-03.
2. **Arenas** ([D23](D23-arrays-lists.md) step 8), with scoped cleanup
   ([D38](D38-defer.md)), which an arena per loop pass waits on. Cleanup
   lasts for an indented body of its own, as with `with`, rather than a
   block-scoped `defer`. The cleanup is emitted at each exit of its body,
   and traps abort, so it shouldn't need anything new in the IL. Done
   2026-12-03, with only scoped `with Arena():`. Revised 2026-12-04, in
   "Arenas and `with`, revised" below.
3. **Strings** ([D23](D23-arrays-lists.md) step 7): a builder, `str + str`,
   and interpolation outside `print`.
4. **The prelude's string conversions and printing**, for lists, structs,
   and arrays, right after strings (2026-12-04), since `print`'s scratch
   memory, `$str`, and interpolation are designed together
   ([D35](D35-interpolation-formatting.md)). Dicts are printed once they
   exist.
5. **Function pointers** ([D42](D42-function-pointers.md), mostly decided
   2026-12-05). Done 2026-12-06. They needed
   function types (`def int(int)`, [D18](D18-future-syntax.md)), taking
   a function's address, and calls through a value, which change the IL,
   so they come before a backend. They're before `Dict` (2026-12-04),
   since they're likely to affect the IL and backend more. Done
   2026-12-06 (D42 pieces 1–4). Methods as values (piece 5) wait for
   bound methods in item 9.
6. **Ownership** ([D23](D23-arrays-lists.md) phase 2, step 9). Done and
   merged to main 2026-12-07, except 6g. It was on the
   `own` branch (2026-12-06, see [D43](D43-ownership-spread.md)). It's a
   prototype: if it gets stuck, or the code it asks for is too ugly, the
   branch is dropped and main goes on to the backend (item 10), with `Dict`
   as a reference (D43 option C) if it's done before then. A generated
   `$copy` and read-only loop variables (D43 option B) are left out
   unless the pieces below show they're needed. In pieces:
   - 6a. `own` on pointer fields, and the owning flag on struct, array,
     and instance types, computed with the layout. `List._data` becomes
     `own *T`. `own` on a field that isn't a pointer is an error. Nothing
     else changes visibly.
   - 6b. `move(x)`, emitted as a copy and a `ZERO` of the source for
     owning types, and a plain copy for others. "move() needs an
     assignable value." Moving out of a parameter, which D23 allows except
     for a value `self`, came with the first piece of 6c, because
     `List.append` needed it.
   - 6c. The copy check, one kind of place per piece: assignment and
     declaration, arguments, returns, literal elements, and `new`.
     Rvalues, `return local`, and `return param` are allowed. The tests
     and the prelude change to `move()` in the same pieces. This is where
     to judge whether E1 is worth keeping.
   - 6d. `copy(x)` and `$copy`, with `List.$copy` in the prelude.
     "X can't be copied, because it has no $copy."
   - 6e. `for *x in xs`, a pointer to each element (D23 5f).
   - 6f. Captures of owning locals are an error, and `&` captures are
     fine. Then `for *x` in comprehensions. Loop variables over owning
     elements were going to be an error too, but every copy of a stored
     element happens in some `$next`, which 6c already checks, so
     `for row in grid` is already rejected, at the loop since 6h
     (2026-12-07). A rule on the loop variable's type would also reject
     an iterator that makes a new value on each step.
   - 6g. `swap` and `_relocate`, and `List.pop(i)` and `insert(i, x)`
     rewritten to use them. Deferred until `pop(i)`, `insert(i, x)` or
     sorting is needed (2026-12-07). Sorting owning elements is in
     [D47](D47-ordering.md)'s "Later". Three `move()`s swap two elements.
   - 6h. Errors inside a generic instance are reported at the instance's
     first use outside any generic body, with the line in the body as a
     note (2026-12-07). Done, after a prototype showed loop errors in the
     prelude's `SliceIter.$next` were hard to find.
7. **`Dict{K, V}`** ([D45](D45-dict.md), [D23](D23-arrays-lists.md) step 10), with `in` as
   `$contains`. Done 2026-12-08 (D45 pieces 1–9). It's done before a backend because it needs things that
   nothing else in the front end has needed yet: `==` and hashing of a type
   parameter in an instance's body, indexing a user type (and an lvalue
   from lookup-or-insert for `d[k] += 1`), what a missing key does, and
   two loop variables. After item 6, it's a value with its header inline,
   and the copy check covers it as it does `List`.
8. **Split `parser.c`** into separate translation units. Done 2026-12-09
   (D46 steps 1–7). It was over 300KB
   on 2026-12-07, which made it unwieldy while `Dict` was being written.
   Parts that are mostly separate from parsing, such as type management and
   emission, go in their own files. The goal is files that are separate
   logically, not one file split up and `#include`d back into a single TU,
   which is only a fallback if real TUs turn out not to work. Each part
   needs a small API to be worth separating. The split mustn't make the
   parser slower, so cross-TU inlining will likely need LTO. LTO wasn't
   worth it when it was measured on 2026-11-29, so it has to be measured
   again, with and without the split. The module boundaries and their APIs
   are proposed before any code moves. The eventual single-header bundle
   still works, since it concatenates the files. The design is in
   [D46](D46-parser-split.md).
9. **Closures**, nested functions with captures used as values. They need a
   design note first. A capture block ([D12](D12-nested-functions.md)) is
   in the frame of the function that defines it, so a closure that outlives
   that frame either has to be an error or has to have its block in an
   arena. If it's allocated, the syntax has to say so clearly where the
   closure is made, so that the allocation is never hidden and is easy to
   avoid. This may come after the backend.
10. **Backend** ([D25](D25-backend.md), [D26](D26-il.md)), and then
   `foreign` calls, which need native code.

## Arenas and `with`, revised (2026-12-04)

Moves from what's implemented (`with NAME = EXPR:`, `with Arena():`, an
`Arena` that holds its state, and `with tmp = Scratch():`) to the design
in [D38](D38-defer.md)'s proposed amendment and [D23](D23-arrays-lists.md)
step 8's "Proposed (2026-12-04, revised)": `with EXPR as NAME:`, an
`$exit` that takes `$enter`'s result, an `Arena` that's a handle,
`with a:` that only activates, and `Arena.new()`, `Arena.new_scoped()`,
and `Arena.scratch()`. [D35](D35-interpolation-formatting.md)'s
interpolation lowering changes with `Arena.scratch()`.

The uncommitted `Arena.use()` (D23 7g2, `test/arena_use.luv`, and
`test/arena_use_released.luv`) is dropped before starting. The loop in
`arena_use.luv` comes back in step 4 in the new form.

Every step leaves the tests passing, and each is one or more crit pieces.

1. **`new` as a builtin name.** `new` stops being a keyword, and is a
   builtin name of the prelude like `len` and `range`, so `Thing.new()`
   can be a static method. A prototype passed every test. Tests: a static
   `new` that calls the builtin `new()` in its own body, a module function
   named `new` that shadows the builtin, and a field and method both named
   `new` (the existing error).

2. **`with EXPR as NAME:`.** `$enter` may return a value, R, and `as
   NAME` binds it. `with NAME = EXPR:` still works, so nothing else has to
   change in this step.
   - `NAME` is a new local kind that's stored in a slot like a variable,
     and is immutable as a parameter is: assigning to it, to a field of
     it, or taking its address is an error ("'with' names are
     immutable."). Writing through a pointer that it holds is allowed. A
     nested function can capture it by value, and not by reference.
   - `as` without a result is an error, and so is `$enter` returning
     its own receiver type by value ("$enter can't return Mgr by value.
     Return *Mgr."). `$enter`'s check allows a result.
   - Tests: an R that's a plain value, a `*Mgr` from `return self` whose
     fields the body reads, `NAME` used in a nested function, and the
     errors above, one test each.
   - `NAME` can't already be defined in the function, so each `as` in a
     function needs its own name. It stays readable after the body, as in
     Python. This can be relaxed later, such as by allowing a name to be
     reused once the earlier `with`'s body has ended.
   - Done 2026-12-04, as `LK_WITH_AS`.

3. **`$exit` takes R.** `$exit` may take one parameter after `self`,
   which has to be R's type. `With` records `NAME`'s slot (a hidden one
   without `as`), and every exit passes it: falling off the end, `return`,
   `break`, and `continue`.
   - Errors: a parameter whose type isn't R's, and a parameter when
     `$enter` returns nothing.
   - Tests: a manager whose `$exit` prints R, left by each of the four
     ways, nested, and a `with` on one shared value entered twice, nested,
     each restoring its own R. That last one is the shape of `with a:`.
   - A `return` inside the body evaluates its value before the exits, as
     now. Returning something that `$exit` invalidates, such as the
     arena from `new_scoped()`, is the same mistake as any use after
     release. A test returns `NAME`, and a field of a `*Mgr` R that
     `$exit` changes, to pin down what's seen.
   - `$exit`'s parameter is checked at each `with`, since the two
     methods can be defined in either order. A returned aggregate is copied
     to a temporary before the exits, since it was otherwise still an
     address that `$exit` could change. Done 2026-12-04.

4. **Arena runtime: the state in the arena's range.** `luv_arena_acquire`
   and `luv_arena_release`, which fill in and clear an `_ArenaState` that
   the caller owns, become `*_ArenaState luv_arena_new()`, which puts the
   state in a header at the start of a new range and returns its address,
   and `luv_arena_release(*_ArenaState)`. Allocation starts after the
   header. `context_init` makes the current arena and both scratch arenas
   this way, and the context keeps pointers to them as it does now, so
   `_arena_get_current`/`_set_current` don't change.
   - The prelude's `Arena` becomes `*_ArenaState _state` plus its
     `_ArenaSwitch`, so `with Arena():` still works unchanged, by calling
     `luv_arena_new()` in `$enter`.
   - Release fills the header with 0xDD along with the rest of the range,
     so using a released arena traps until its range is reused by another
     `new()`. After that, a stale handle points at a live header. That's
     the same as any stale pointer, and is noted in the misuse list.
   - Tests: the existing arena tests, and `arena_builtin_arg`'s message if
     it changes.
   - 4a: the runtime and prelude change together. `Arena.$enter` checks
     that `_state` is null, and `$exit` sets it back to null, so that
     `with_arena_reenter.luv` still traps. Done 2026-12-04.
   - 4b: interp.py's `luv_arena_release` and allocations check that the
     header's `_base` is its own address, and trap if it isn't, since a
     bad address is otherwise an interpreter error and not a trap. Tests: a
     double release, and an allocation from a released arena. Done
     2026-12-04.

5. **`Arena.new()`, `release()`, `with a:`, and `Arena.new_scoped()`.**
   - `Arena` is `*_ArenaState _state` only, and is safe to copy.
     `Arena.new()` and `a.release()` call the runtime.
   - `with a:`: `$enter(self)` returns the arena that was current as
     R, and makes `a` current, and `$exit(self, saved)` makes `saved`
     current again. Nested `with a:` is allowed. R is `*_ArenaState`,
     since `$enter` can't return `Arena` by value. `with a as x:`
     binds the previous arena, which is odd, but isn't an error. So
     `with x as y:` inside it doesn't type-check. Making `as` an error for
     a `_` type was considered and not used, since that would give the
     prefix a meaning it shouldn't have. An error for `with a as x:` is
     still preferred if a reasonable way to say it turns up, since once
     `Arena` has more methods, `x` reads as if it were `a`, as it is for
     `with Arena.new_scoped() as x:`.
   - `release()` traps if the arena is current. There's no count of open
     `with`s, which would cost an update of the header on every `with`.
     Releasing an arena that a `with` made current, while another arena
     is current, isn't caught at the release. The released arena is made
     current again at that `with`'s end, and the next allocation from it
     traps at the commit check. A zeroed `Arena` (from `Arena()`, until
     there's an opaque type) traps in `$enter` and `release()`.
     `with a:` on a released arena doesn't check, since the first
     allocation in the body traps.
   - `Arena.new_scoped()` returns a zeroed `_ArenaScope`, which holds the
     arena and the arena to restore. `$enter(*self)` makes a new arena,
     saves the current arena, makes the new one current, and returns it.
     Making the arena in `$enter` means a manager that's never entered
     doesn't leak one.
     `$exit(*self)` restores the saved arena and releases the arena,
     reading its own fields rather than taking R. Saving and restoring
     the arena's top is only needed for scratch arenas, so it's added in
     step 6.
   - A separate owning type, so that only an owned arena has `release()`,
     was considered and not used. Without implicit conversions, code that
     passes an owned arena to something that takes an `Arena` has to name
     the field, so calls differ by which one is held. The traps catch the
     same mistakes.
   - 5a: `Arena` as a handle, `new()`, `release()`, and `with a:`.
     `with_arena.luv` and `with_scratch_unpaired.luv` move to `new()`,
     `with a:`, and `release()`, and `with_arena_reenter.luv` becomes a
     test of nested `with a:`. Tests: interleaved `a`, `b`, `a`,
     `release()` inside `with a:` (traps), `with Arena():` (traps),
     `Arena().release()` (traps), and an arena kept in a struct, used
     across calls, and released later. Done 2026-12-04.
   - 5b: `Arena.new_scoped()`. `with_arena.luv` moves to it. Tests: the
     loop from `arena_use.luv` with `with results:` in place of `use()`,
     `release()` of the scoped arena in its body (traps), and returning
     the scoped arena from its body, which traps when it's used. Done
     2026-12-04.
   - `doc/front_end_design.luv`'s `sum_in_arena` is run by
     `example_lists`, so it moves to `new()` and `release()` in 5a, and to
     `new_scoped()` in 5b. The text around it is left for the doc batch.

6. **`Arena.scratch()`.** Replaces `Scratch()`.
   - `Arena.scratch()` returns a zeroed `_ScratchScope`. Its
     `$enter(*self)` picks the scratch arena that isn't current, saves
     that arena's top and the current arena, makes it current, and
     returns it. `$exit(*self)` puts the top back and restores the
     saved arena. Picking in `$enter` rather than in `scratch()` means
     a manager that's kept and entered later still gets an arena that
     isn't current.
   - `_ArenaScope` and `_ScratchScope` are separate types rather than one
     type with a flag, so neither `$exit` branches. One releases its
     arena, and the other puts the top back.
   - The runtime has `luv_scratch_arena()`, which returns the scratch
     arena that isn't current, and `luv_arena_reset_top()`, which interp.py
     uses to fill what's freed. Natively the reset is two stores, which
     can be done in the prelude once luv has a debug conditional.
     `luv_scratch_begin` and `luv_scratch_end` are removed.
   - R is the scratch arena, as an `Arena`, so `with tmp:` works inside
     another `with` as for any arena. `luv_arena_release` traps if it's
     given one of the context's scratch arenas, so `release()` on one
     traps. The header has no flag for it.
   - `Arena.current()` returns the current arena, so that the arena to
     keep something in can be named before the `with`.
     `str.clone_to_previous(Scratch)` becomes `str.clone_to(Arena)`,
     which works for any arena.
   - Interpolation and `print` use `_ScratchScope`, which is only a change
     of the type the parser looks up. `StrBuilder._dup_out_of` takes
     a `*_ScratchScope` and copies into its saved arena.
   - 6a: `_ScratchScope`, `Arena.scratch()`, `Arena.current()`,
     `str.clone_to()`, and the runtime functions, next to `Scratch`.
     Tests: `with tmp:` from inside `with b:` in the body, a nested
     `Arena.scratch()` from inside that, which uses the other scratch
     arena, `release()` on a scratch arena (traps), and `clone_to(keep)`.
     Done 2026-12-04.
   - 6b: interpolation and `print` move to `_ScratchScope`, and
     `with_scratch.luv`, `str_clone.luv`, and `with_arena_scoped_loop.luv`
     move to the new form. `Scratch`, `previous()`, `_ArenaSwitch`,
     `clone_to_previous`, and `luv_scratch_begin`/`end` are removed.
     `with_scratch_unpaired.luv` is removed, along with the trap it tests.
     A `with` can only be left unpaired by calling `$exit` directly,
     and the check would cost a compare in every interpolation.
     `arena_alloc_released.luv`, `arena_release_twice.luv`, and the tests
     that check the current arena use `Arena` rather than the runtime and
     `_arena_get_current()` directly. Done 2026-12-04.

7. **Remove `with NAME = EXPR:`.** After it, a `with` name can only come
   from `as`. `const_with_variable.luv` is replaced by a test of the new
   error (`with x = f():` gives "Expected ':' ..."). The example in
   `doc/front_end_design.luv` has to change in this step, since
   `m d doc` runs it. The syntax after the expression is checked before
   the manager's type, so that `with x = f():` is a syntax error and not
   "has no $enter". Done 2026-12-04, with the test renamed
   `with_assign.luv`.

8. **Docs.** D38's amendment becomes decided, D23 7g2 and the misuse list
   are updated (copying an `Arena` is harmless, a stale handle after
   reuse), D35's scratch arena sections use `Arena.scratch()`, and the
   README rows are updated. The rest of `doc/` is left for a batch.
   Done 2026-12-04.

Later, and designed separately: an opaque `type` so that `Arena()` can't
be written, and maybe the check that a `*self` manager is a temporary
(D38, "Possibly later").

## The original plan

The plan from before any code, with each step's status. Later work is
planned in each decision's own file, such as [D30](D30-emission.md),
[D31](D31-aggregates.md), and [D32](D32-prelude.md).

1. **Lexer and token dump.** Done: `src/lex.c` per
   [section 5](lexer.md), and `lexdump`, which prints tokens, counts them,
   or checks rewinding (`-r`). Lexing `dumbbench.luv` alone is the floor
   for everything else. Speed comes from the char-class table, padding (no
   bounds checks), zero-copy names and strings, and libc's `memchr`, with
   no SIMD of our own.
2. **Parser skeleton.** Done 2026-11-07: `src/parser.c`. All of the luv60
   tests parse once converted to the decided syntax, and its syntax errors
   are reported at the same line and column as luv60. When written, parsing
   `dumbbench.luv` took 0.45 s against 0.43 s for lexing alone and 1.20 s
   for Lua 4 with its code generator stubbed.
3. **`ExpDesc` and name binding** ([D5](D05-decl-vs-expr.md),
   [D6](D06-assignment-declares.md), [D9](D09-calls.md),
   [D15](D15-interning.md)). Done, along with typing.
4. **Forward references** ([D11](D11-forward-refs.md), lazy skim). Not
   done. Calls are define-before-use until then. Its tests: functions
   called before their definition, mutual recursion, and a malformed later
   header referenced earlier (which must report the header's error, not
   "undefined"). For coverage of the skim, a debug flag that runs the skim
   up front on every file must give identical results on the whole suite,
   and a script that reverses each test's top-level definitions must too.
   dumbbench should be unchanged, since it never misses.
5. **Comprehensions** ([D10](D10-comprehensions.md)). List comprehensions
   are done. Dict comprehensions are later.
6. **Profile and tune.** Ongoing. What's been found:
   - Where the hot lexer state lands in a cache line changes the whole
     parse by 5–8% (2026-11-13). It seemed to matter whether all 40 bytes
     of `LexPos` are in one line. That depends on allocations made before
     `parse_file()`, so it's fragile, and not worth tuning yet.
   - `lex_next`'s address changes dumbbench by up to 4%, even with
     functions aligned to 64 bytes, so `lex.c` is linked first.
   - Inlining into the recursive `primary()`/`subexpr()` shows up. Moving
     rarely run code out of hot functions at function granularity helps,
     but moving whole `primary()` cases that are common in realistic code
     doesn't. Judge by interleaved cycles, and by betterbench when the two
     benchmarks disagree.
   - To check later: `Parser.locals` is a large array between `ls` and the
     rest of the parser's fields, which may spread warm data over more
     lines than it needs. Try moving it out of line.
   - To check later: there's only one active Parser
     ([D24](D24-modules.md)), so it could be a file static, `alignas(64)`,
     instead of a `Parser*` passed to every function. That frees a
     register and makes where `LexPos` lands independent of the allocator.
     The cost is that two Ctxs can't parse at once on different threads.
   - To check later: LTO and PGO.
7. **Code generator.** See [D25](D25-backend.md) and
   [D26](D26-il.md). The parser produces IL ([D30](D30-emission.md)), which
   `misc/interp.py` runs for now.
