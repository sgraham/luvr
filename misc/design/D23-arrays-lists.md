# D23 Arrays, lists and slices (open)

Paused on 2026-11-12 to think through, because how this memory is managed,
and what the user has to do with it, will change later decisions and syntax.

The questions:

- What `a = [1, 2, 3]` is. In luv60 it's a fixed array `[3]i32`, so
  `a.append(4)` is an error ("Undefined member function append on type
  [3]i32.", `array_no_append.luv`). An owning list needs a declared type
  (`[]int nums = [1, 2, 3]`). The user wrestled with this in luv60 without a
  satisfying answer.
- What a slice `a[i:j]` ([D8](D08-expressions.md)) is: a copy, or a view into `a`. In luv60 it
  was a view of some kind. `list_slice_append.luv` expects `nums[2:]` of a
  `[]int` to fail a runtime check on `append`.
- What a comprehension produces, and from what. `[x*2 for x in xs]` over an
  array, a list, a slice or `range`. The existing errors
  (`compr_array_from_non_array`, `compr_filter_array`,
  `compr_array_from_diff_sized_array`) show where luv60 drew the boundary
  between arrays and lists.
- Who owns each of them and how they're freed. There's no decision on
  memory management at all yet. Go can hide the difference between an
  owning list and a view partly because it's garbage collected.
- The spelling. `[]T` was chosen to look like Python, so it owns its storage
  like `std::vector`. In Go, Zig and Odin `[]T` is a view (a slice), which
  may confuse readers, and a view type is needed regardless.

What's agreed so far:

- The compiler is closely tied to the implementations of `_List` and `Dict`,
  because of literals and comprehensions. It knows `_List{T}`'s layout and
  builds literals and comprehensions directly, and preallocates when the
  length is known. The methods (`append`, growth, protocol methods) are luv code in
  the prelude ([D22a](D22-methods.md)). `Dict` literals probably call a prelude insert
  function rather than the compiler knowing the hash table.
- `[]T` and `{K}V` are transparent synonyms for `*_List{T}` and
  `*Dict{K, V}`, where `_List` and `Dict` are ordinary prelude structs (see
  "Values and references" below). The compiler knows about them only to
  make code less noisy. Diagnostics print the short form. This replaces the
  inclination in [D21](D21-generics.md) to replace them with verbose synonyms.
  Revised (2026-12-01): the synonyms are dropped, and lists and dicts are
  values written `List{T}` and `Dict{K, V}`. See "Decided (2026-12-01), for
  now: E1".
- Fixed arrays `[N]T` stay primitive value types.

## Option A (explored 2026-11-12): regions, a current pool and scratch space

This is one coherent option, written down so that the details can be worked
through. Nothing in it is decided. It started from Goose
(aardappel.github.io/goose), which keeps each growable array alone at the top
of its own bump-allocated stack, so it grows in place and never moves, and
frees by resetting the stack when a scope exits. Goose assigns stacks and
checks lifetimes with whole-program analysis. That doesn't fit a single-pass,
per-file compiler ([D1](D01-single-pass.md)), so this option replaces both analyses with things that
can be done at runtime or checked inside one function.

**Regions.** A region is a large reservation of address space (Goose uses
2 GB) with a guard area at the end and a bump pointer. Each thread keeps a
free list of regions. Taking or returning one is a pointer pop or push and a
reset of the bump pointer, and a reused region already has committed pages.
Regions are always released in reverse order of acquisition, so the free
list plays the part of Goose's compiler-assigned stacks without any analysis.

**Lists in locals own a region.** A list whose lifetime is a local variable
(`[]int xs = []`, `ys = [x*2 for x in xs]`) takes a region when it's created
and gives it back when the function returns.

- It's the only thing in its region, so `append` is a store and a bump, with
  no capacity check and no reallocation. A list never moves, so growing it
  never invalidates a slice or reference into it.
- It doesn't use the current pool (below), because that may live much longer
  than the function. A function that's called a million times would
  otherwise leak a list per call until the pool ends.
- Returning a list hands its region to the caller, which takes no copy, no
  hidden destination argument and no return-value optimization. This matters
  for a single-pass compiler, which can't know at `[]str out = []` that `out`
  is the value that will be returned.
- Each region has one owner, so `ys = xs` is a move (`xs` can't be used
  afterwards, checked locally), with an explicit `copy(xs)` for two lists.
  Copy-on-assignment is the alternative.

**Annotations, when the user knows more.** Regions remove the usual reason to
annotate (reserving capacity to avoid reallocation), so annotations only
change where storage lives:

| what the user knows | syntax | where it lives |
|---|---|---|
| nothing (the default) | `[]int` | its own region, grows in place |
| never more than N | `[:64]int` | the frame, or inline in a struct, aborts past N |
| the size when it's made | `[n]int` (runtime `n`) | the frame, or a region if large |
| a compile-time size | `[4]int` | a value, as now |

`[:N]T` reuses slice syntax, where `a[:N]` means "up to N", and is LL(1)
because `:` can't start an array size expression. `[n]T` needs no grammar
change, only relaxing the rule that the size is a constant. All of these
should convert implicitly to the view type, so that functions that only read
take a view and don't care which kind they were given. That makes the
spelling of the view type more pressing, because it's the type that would
appear most often in function signatures. Revised (2026-12-01): `[:N]T` and
runtime `[n]T` are dropped. See "Views and fixed arrays" below.

**The current pool.** Allocations whose lifetime isn't a local's go into the
current pool. That includes objects behind pointers, strings and lists
stored inside structs or other lists, and anything a callee builds that the
caller keeps inside another structure. The current pool is a per-thread,
dynamically scoped variable, like a Common Lisp special variable, and callees
see the binding of their caller. It could be a thread-local pointer that's
saved and restored around a block, or a hidden argument. At program start it's
a pool that lives until exit, so simple programs work without thinking about
memory, and long-running code opts into narrower scopes.

```
with Pool() as p:          # makes a pool, makes it current, frees it at the end
    tree = parse(text)     # parse()'s allocations go into p

into p:                    # makes an existing pool current, doesn't free it
    names.append(make_name(i))
```

`with Pool()` owns its pool and `into p` borrows one. A plain `with p:` can't
tell its `$exit` whether to free, so borrowing needs its own statement.
`in` is already membership and part of `for`, hence `into`. [D3a](D03-layout-tokens.md)'s one-line
suites cover single statements (`into p: xs = load(f)`), and function-level
scope ([D6](D06-assignment-declares.md)) keeps `xs` visible after the block. Explicit placement methods
(`p.new(...)`, `p.list{T}()`) were considered and aren't wanted.

**Checking lifetimes inside one function.** Every view and pointer
expression has a root, tracked in the expression descriptor. A root is a local
owner, a parameter, static data, or a pool. Inside a function, "the current
pool" is either the innermost enclosing `with`/`into` in that function, which
is visible in the source, or otherwise the caller's current pool, which acts
like an implicit parameter.

- Values allocated into the current pool, including results of calls made in
  that block, get its root.
- A function may return values rooted in its parameters or in the caller's
  current pool. It may not return values rooted in a local or in a `with
  Pool()` inside itself.
- A value can be stored into a structure only if its root lives at least as
  long as the structure's. Two different unknown roots are conservatively an
  error. That's why `make_name(i)` above is made inside `into p:`, so its
  result is rooted in `p`.
- A call that returns a view is treated as returning something rooted in all
  of its view arguments, like Rust's lifetime elision but with no syntax for
  exceptions. No function body needs to be seen, only signatures, which the
  [D11](D11-forward-refs.md) skim provides for forward references.
- Slices keep their own length, and lists never move, so a slice of a list
  that later shrinks reads stale values of the right type, not freed memory.

**Scratch space.** Two cases use the same mechanism, a pool that's reset when
something ends, with only the result surviving.

1. *Statement temporaries.* A call whose result isn't assigned to a variable,
   returned or stored is a temporary, for example `print "x is \(x)"`, or
   `n = count(split(s))` where `split`'s result is only read by `count`.
   Such calls run with the current pool set to a per-statement scratch
   region, which is reset at the end of the statement. So all of the callee's
   allocations, including its internal garbage and its result, are discarded
   without bookkeeping. Calls whose result is kept run with the normal
   current pool.
2. *Declared scratch blocks.* The user marks a region of code whose
   allocations are temporary. Only the results are kept.

   ```
   []str top = []
   with Pool():
       words = split(text)
       counts = count_words(words)
       top = most_common(counts, 10)
   # words and counts are gone. top was copied out.
   ```

   The rule is that nothing allocated in a `with Pool()` block survives it,
   except by being copied out through a variable declared before the block.
   An assignment to such a variable inside the block copies the value's owned
   data (lists, strings, pointed-to objects) into the outer current pool.
   Variables first assigned inside the block die with it, and a later use is
   an error ("'words' was in scratch space released at line N."). This is
   checkable in one pass: at the end of the block, its locals are marked dead,
   as a scope is popped. A function can wrap its own work this way and return
   only its result, so the caller's pool gets the result and none of the
   garbage. Whether a separate spelling (`scratch:`, `with Scratch():`) is
   worth having is open.

**What's still open in this option:**

- Nested ownership: `[][]int`, structs that contain lists, lists of owned
  strings. Inner parts either go in the current pool or each own a region,
  and the latter doesn't scale to millions of small lists. `[:N]T` helps for
  bounded inner data.
- Whether a list declared inside `into p:` comes from `p` or still owns a
  region.
- How a single object is allocated without placement methods: `new(Node(...))`,
  or `&Node(...)` allocating in the current pool (it's an error today).
- What exactly copying out a value copies, especially views inside it whose
  roots are outside the scratch block.
- How strings are represented (owned bytes, views, or both), since built
  strings are the most common allocation.
- Address space: 2 GB regions allow about 64K live regions in a 47-bit
  address space, so deep recursion that keeps a list in every frame could run
  out. Smaller reservations, or Goose's rule against keeping growable data
  across a recursive call, would help.
- The program-lifetime default pool grows without limit in long loops that
  don't use `with Pool()`. Allocation statistics in debug builds would make
  that easy to spot.
- One thread-local read per allocation, which a function can load once.
- The current pool could grow into a context (temporary pool, logger), or
  user-defined special variables. Starting with only the pool keeps that
  open.

Option A became complicated, both to implement and as a model for the
programmer. In particular, copying a result out of a scratch block isn't
well defined once the result contains pointers. That led to option B.

## Option B (preferred, 2026-11-12): one current arena

Every allocation goes into the current arena. There are no per-local regions,
no moves and no copying out. This is close to where luv60's thinking had got
to, stated more clearly, and it suits how early the language is.

The model for the programmer is one rule: everything allocated lives until
the arena that was current when it was allocated is reset, and arenas are
blocks.

```
with Arena():          # a new arena from the free list, current for this block and its callees
    ...                # everything allocated in here dies at the end of the block
into a:                # makes an existing arena current
    ...
```

- The current arena is a per-thread, dynamically scoped variable, as in
  option A, and starts as an arena that lives until exit. `with Arena()`
  takes an arena from the free list and releases it at the end of the block.
  `into a:` borrows one. [D3a](D03-layout-tokens.md)'s one-line suites give a per-statement form
  (`into a: xs = load(f)`).
- Returning a value needs nothing. A callee allocates into its caller's
  arena unless it opens its own, so what it returns already lives there.
- Pointers between allocations are unrestricted within an arena, and from a
  shorter-lived arena to a longer-lived one. Nothing is ever copied out, so
  the question of what copying a pointer means doesn't come up.
- Lifetime checking is one local rule: a value allocated inside a `with
  Arena()` block can't be stored in, or returned through, anything that
  outlives the block. Roots are "the caller's arena" or a block's arena, and
  both are visible in the function. Leaving it unchecked, with debug builds
  poisoning a reset arena, is the fallback.
- The compiler uses the same machinery for its own allocations (the arena
  task for the compiler itself). Odin and Jai have essentially this model,
  with an allocator in an implicit context.

The caller's arena is named with `Arena.current()`, a prelude function that
reads the special variable. That's enough for the usual pattern of a scratch
arena plus an output arena:

```
def []str top_words(str text, int n):
    out = Arena.current()
    with Arena():                  # scratch
        counts = count_words(split(text))
        into out:
            return most_common(counts, n)
```

`with Arena()` always takes a fresh arena from the free list, so the scratch
arena can never be the same arena as `out`. That's a known pitfall when this
pattern is written by hand.

Costs, which are the next thing to work on:

1. Garbage accumulates until a reset. A function called in a loop leaves its
   temporaries in the caller's arena unless it wraps its work in `with
   Arena()`.
2. A list in a shared arena grows in place only while it's the most recent
   allocation. Otherwise it doubles and copies to the top, like
   `std::vector`. That's amortized O(1), but the old copies are garbage until
   the reset (typically about the final size again). A list can also move, so
   a pointer to an element taken before an `append` refers to the old copy.
   That memory is still mapped, so reads are stale rather than crashing, but
   writes through it are silently lost.
3. Peak memory depends on the programmer scoping temporary work. A long loop
   without a `with Arena()` just grows.

What it doesn't cost: allocation is still a bump, locality is often better,
and freeing is still free.

Storage annotations go on top of option B as opt-ins, rather than being the
default as in option A. `[:N]T` (bounded, inline) and `[n]T` (sized once at
runtime) carry over unchanged. A declaration could also opt a list into
option A's own region, so that a big, growing list never moves and leaves no
copies behind. The spelling is open. The statement-temporaries rule from
option A (calls whose result isn't kept run in a per-statement scratch arena)
also carries over unchanged, because it's mechanical and needs no copying
out. Whether to keep it is a separate choice.

Follow-ups agreed for option B (2026-11-12):

- Garbage until a reset is accepted. Automatically wrapping small pieces of
  list and comprehension work in a `with Arena()` was considered, but it
  needs escape analysis, and realistic code calls helper functions, which
  would have to be assumed to let everything escape.
- A list grows in place when it's still at the top of its arena. The check
  is only on the growth path (`len == cap`): whether the end of the list's
  storage equals the arena's bump pointer, which is a load and a compare.
- A local rule against appending to a list while a pointer or slice into it
  is still used was rejected, because a callee that does the append isn't
  covered. Stale pointers after a move are left to debug tooling instead:
  filling the old copy with a pattern, guard pages, or integrating with
  AddressSanitizer by poisoning the old copy and reset arenas with its
  manual poisoning interface.
- Per-arena high-water marks with the allocation sites that used the most,
  and an optional arena limit (`with Arena(.limit=...)`) that aborts past
  it, belong with the developer tools. That's around the same time as the
  formatter, alongside profiling tools for memory and performance, whose
  main job would be noticing a bad peak.
- Storage annotations: the user's real interest is assigning large blocks of
  memory to a subsystem. That isn't clear enough yet and is too early to
  design. `[:N]T` and `[n]T` remain as recorded above. Revised
  (2026-12-01): both are dropped. See "Views and fixed arrays" below.

**Decided under option B (2026-11-12): everything is a list, and slices
copy.**

- `a = [1, 2, 3]` is a list (`[]int`), not a fixed array. A list costs a
  bump allocation and a header, so there's no longer a reason for literals to
  default to fixed arrays, and `a.append(4)` works. A fixed array is chosen
  by declaring one: `[3]int a = [1, 2, 3]`. `array_no_append.luv` no longer
  describes an error and changes when type checking arrives.
- `a[i:j]` makes a new list in the current arena, as in Python. Slicing
  never creates a view into a list's storage, so growing a list can't
  invalidate a slice. Proposed (2026-12-01): slicing gives a `Slice{T}`. See
  "Views and fixed arrays" below.
- A comprehension produces a new list in the current arena. Into a declared
  array type (`[4]int all = [...]`) it fills the array and checks the size,
  which is what the `compr_array_*` error tests describe. Revised
  (2026-12-01): a comprehension always produces a list, and there are no
  comprehensions into fixed arrays.
- Revised (2026-12-01): passing a `List{T}` by value passes the value, and
  a function that changes the caller's list takes `*List{T}` (E1 below).
  The original decision was:
- Passing a list to a function passes the list itself, as in Python, so a
  callee's `append` is visible to the caller, because `[]T` is a pointer
  (see "Values and references" below).
- The remaining hazard is an element pointer (`&xs[i]`) taken before the
  list grows. That's the same rule as `std::vector`, and it's left to the
  debug tooling, or to a list with its own region.
- Views are deferred. If they're wanted later, they'll be a separate type
  (`View{T}` or `Slice{T}`). Proposed (2026-12-01) as `Slice{T}` and
  `MutSlice{T}`, see "Views and fixed arrays" below. Whether that needs syntax, and how views
  interact with arrays, lists and strings, is open. Views are safe for
  storage that can't move (fixed and bounded arrays, and strings if they're
  immutable once built), which is a likely place to start.

**Decided under option B (2026-11-12): strings.**

- `str` is immutable bytes, normally UTF-8, `{ptr, len}`, with the length
  in bytes. As in Go, nothing requires the bytes to be valid UTF-8
  (2026-12-08): `"\xff"` is a raw byte, and iterating gives U+FFFD for each
  byte that doesn't start a valid sequence ([D33](D33-iteration.md)).
  The bytes are in static data, the source buffer or an arena, and never
  change or move. So a `str` is always safe to copy, and slicing a string
  can give a view, because a view of immutable bytes can't be told apart
  from a copy. Literals without escapes stay zero-copy slices of the source
  ([D13](D13-literals.md)).
- A string builder (`StrBuilder`, or `[]u8`) is the growable form, and
  finishing it gives a `str` without copying, because its bytes are already
  in the arena.
- For the programmer, the whole model is that strings are immutable values,
  and making a new one allocates in the current arena. A function that builds
  a string and returns it needs nothing special, because a callee allocates
  into its caller's arena. Returning a string built inside the function's own
  `with Arena()` is caught by the usual lifetime rule.
- These are optimizations that can't be observed:
  - Interpolation evaluates its embedded expressions left to right first,
    then formats all the pieces straight onto the top of the current arena,
    so the result grows in place and is never copied. User types take part
    through a formatting method that appends to a builder (something like
    `on T def $format(self, *StrBuilder b)`) rather than returning a
    `str`, so nested formatting also appends in place.
  - `print` of an interpolated string writes the pieces directly and builds
    no string.
  - `s = s + x` extends `s` in place when its bytes are still at the top of
    the arena. Existing strings keep their own length and can't see the
    extra bytes. This is the same top-of-arena check as list growth, and it
    makes the usual string-building loop amortized linear.
- At run time `str` is an ordinary struct, as if it were declared
  `struct RuntimeStr: *u8 data; int len`, and the IL has nothing specific
  to strings. A literal's bytes go in the output's read-only data, copied
  from the source slice or from its decoded copy in `Ctx.strs`. The data
  isn't guaranteed to be NUL terminated.
- Eventually, the runtime's `print` will only print a `str`, and other
  values are converted by luv code, such as `on int def str $str(self)`,
  which interpolation uses too.

**For the vertical slice (2026-11-16):**

- There are no struct values in the slice, so a `str` is emitted as its two
  words (data and len). This goes away when structs are implemented.
- `str + str` and interpolation outside `print` need an arena. They're
  typed by the front end but are rejected by emission as not supported yet.
- `print` remains a single expression and adds a newline. Multiple values
  are printed using interpolation. The runtime has one printer per kind,
  none of which write the newline: `luv_print_i64` (narrower signed ints are
  sign extended), `luv_print_u64` (zero extended), `luv_print_f64` (`f32`
  is widened, printed with `%f`), `luv_print_bool` (`true`/`false`),
  `luv_print_str(const str*)` and `luv_print_end` for the newline. An
  interpolated string in `print` emits one call per piece then
  `luv_print_end`, so no string is built.
- Output is buffered by the runtime and flushed at exit. The interpreter
  calls the same C functions that native code links against.

**Decided under option B (2026-11-12): values and references.**

| kind | semantics | representation |
|---|---|---|
| numbers, `bool`, structs, `[N]T` | values, copied on assignment | inline |
| `str` | a value (immutable, so sharing is invisible) | `{ptr, len}` |
| `[]T`, `{K}V` | references, like Python's list and dict | `*_List{T}`, `*Dict{K, V}` |
| `*T` | an explicit pointer | a pointer |

Revised (2026-12-01): `List{T}` and `Dict{K, V}` are values, with the
storage they own copied only by `copy()` (E1 below), and the `[]T` and
`{K}V` rows go away.

- `s = Stuff(...)` is a value in the frame, or inline in whatever contains
  it, like C's `Stuff s = {...}`. This follows from compound literals ([D7](D07-keywords.md),
  [D9](D09-calls.md)) and from luv having `*T` and `&`.
- `_List{T}` is an ordinary value struct in the prelude
  (`{_data, _len, _cap}`), written the way a user would write `MyList{T}`.
  The reference behavior comes from the synonym, so `*MyList{int}` behaves
  exactly like `[]int`, and a plain `_List{int}` value behaves exactly like
  a plain `MyList{int}`. Copying a plain `_List{int}` value aliases its
  storage, as Go slices do. Unlike Go, appending to either copy isn't safe,
  because growing moves the storage and the old block is garbage.
- The name starts with `_` (2026-11-30) because the value form is part of
  the representation, and users are expected to write `[]T`. It also
  means a module's own `List` doesn't hide it. `[]T` is bound to the
  prelude's `_List` directly rather than by name, so a module's own `_List`
  doesn't change it either.
- `.` auto-dereferences ([D22](D22-methods.md)), so `xs.append(4)` works on a `[]int`, and
  methods are defined `on _List{T}`.
- A single object is allocated with `new(...)`: the value goes into the
  current arena, and the result is a pointer to it. A list literal
  `[1, 2, 3]` is the same thing for `new(_List{int}(...))`, with its
  elements in the current arena, so the literal isn't special.

**Decided (2026-11-30): `new`.** `new` is a keyword, and its operand is a
type or a value, as `sizeof`'s is. `new(X)` is a pointer to a new variable
in the current arena, initialized as declaring it with `X` would:

| declaration | new |
|---|---|
| `Stuff s` (defaults) | `new(Stuff)` |
| `s = Stuff(.a=1)` | `new(Stuff(.a=1))` |
| `t = s` | `new(s)` |
| `[5]int a` (zeros) | `new([5]int)` |

- A struct literal operand is built directly in the allocation, and any
  other value is copied into it. `new(T)` copies T's image, or uses
  zeroed memory when the image is all zeros.
- `&` only takes the address of an lvalue. `&Stuff(...)` was accepted
  before this, but without a garbage collector or escape analysis it looks
  like the address of a temporary in the frame, while the result lives in
  the arena. `new` makes the allocation, and its different lifetime,
  visible.
- An operand that starts with `[` is a type, so `new([1, 2, 3])` isn't a
  list or an array. An explicit array literal that starts with its type,
  like a struct literal (`[3]int(1, 2, 3)`), would make `new` of an array
  value work, and would mean `[1, 2, 3]` is always a list. Open.
- Static constructors that were called `new` (`List{int}.new(4)`) are
  called `make`, because a keyword can't be a method name, and
  `List{int}.new()` doing something unrelated to `new(List{int})` would be
  confusing.
- Other languages: Go has `&Stuff{...}` and `new(T)` with escape analysis,
  Hare has `alloc(value)`, Odin has `new(T)` and `new_clone(value)` with a
  context allocator, Zig has `allocator.create(T)`, and C++ and Java have a
  `new` keyword before a constructor call.
- `new` and the `_alloc_*` builtins overlap only in how they're emitted.
  `new` is one object, always initialized, for users. `_alloc_*` take a
  count at run time and are for containers in the prelude.
- Open: zero values in general, and in particular what `[]int xs` with no
  initializer holds. See "Open: the zero value of `[]T`" below.

**Open (2026-11-30): the zero value of `[]T`.** Resolved (2026-12-01) by
E1 at the end of this section: lists are values, and the zero value is an
empty list. The options considered follow. This is worth more care, and
more special treatment in the compiler, than any other type would get.
Lists are everywhere in Python-style code, and they're built into the
language through `[]T`, literals, comprehensions and much of the standard
library.

Null has to be a valid `[]T` whatever a declaration does. A `[]T` can be
in memory that no code runs for: a field of a zeroed struct (`Holder h`,
`new(Holder)`, `new([100]Holder)`), an image in constant data, or the
elements of a `_List{[]int}` after `_alloc_zeroed`. Allocating there would
mean zero-init isn't all zeros any more. So the question is what a null
`[]T` means, not whether there is one.

A method can't replace a null `self`. On a `[]int`, `self` is the
`*_List{int}` itself, so `append` on a null list would have to store into
the caller's variable, which needs a `**_List{int}` receiver, and
[D22](D22-methods.md) doesn't allow methods on pointers. Anything that makes
`xs.append(x)` work on null is in the compiler.

The example that has to be considered for each option:

```
struct Stuff:
    []int xs

def collect(Node n, []int out):
    out.append(n.value)
    for c in n.children:
        collect(c, out)

def main():
    []int xs
    xs.append(3)
    Stuff s
    s.xs.append(3)
    collect(root, s.xs)
```

*Option 1: null is a read-only empty list.* `len`, indexing and `for`
treat null as empty, which is one compare in code the compiler emits
anyway. A declaration without an initializer allocates, so `xs.append(3)`
works. `s.xs.append(3)` fails a check, like a write to Go's nil map, so a
field has to be assigned before it's appended to. It's simple, and nothing
is written behind the user's back, but a local and a field of the same type
behave differently, which is wrong for something this common.

*Option 2: allocate on the first mutation.* A mutating call on a null `[]T`
lvalue allocates a list, stores it back, then runs. Both appends in `main`
work. The list's identity starts at its first append, so any copy made
while it's null refers to nothing rather than to the list:

```
[]int xs
ys = xs            # both null
xs.append(1)       # xs gets a list, ys is still null
print len(ys)      # 0, where Python prints 1
```

The same happens with an argument, a return value, a store into another
container (`rows.append(s.xs)`) or a capture (captures are by value,
[D12](D12-nested-functions.md)). In `collect(root, s.xs)`, `out` is a copy
of a null pointer, the allocation goes into the callee's parameter, and
everything collected is lost without an error. Collecting into a parameter
is ordinary Python, so this option isn't acceptable as it is.

*Option 2': allocate on the first use of the list's identity.* A null `[]T`
is an empty list that belongs to the location holding it. The compiler
treats a `[]T` read from an lvalue in one of two ways:

- `len`, indexing and `for` don't need its identity, and treat null as
  empty. Indexing gets this for free, since the bounds check against a
  length of 0 fails.
- Every other use needs it: assignment, passing, returning, storing,
  capturing, and calling a method (which passes the pointer). Before these
  the compiler emits `if null: lvalue = new(_List{T})`.

Every `[]T` value comes from an allocation or from reading a location, so
null can't escape the location that holds it. `ys = xs` and
`collect(root, s.xs)` both allocate first and then share the list. A
program can't tell this from every `[]T` having been allocated when its
memory was zeroed, and a list that's only declared or only read is never
allocated. The compiler doesn't have to know which methods mutate. The
cost is one predictable branch per copy or method call on a `[]T` lvalue.
What's left:

1. Copying a struct that contains a list. `t = s` is a `COPY`, so a null
   field stays null in both and they get different lists when they're
   first used, while an allocated field is shared. Whether `t.xs` is
   `s.xs` depends on whether `s.xs` had been used before the copy. Either
   copies of a type that contains a `[]T` (a flag on the type, so other
   copies stay a plain `COPY`) first allocate every list in the source,
   including in nested structs and arrays, so `[100]Stuff` becomes a loop.
   Or it's accepted that a copy of a null field is an independent list.
   Structs are values, so users may expect that anyway, though Python
   would share.
2. Reads write. Copying a list out of a struct stores into the struct. An
   image with a `[]T` field can't be in read-only data, two threads reading
   a shared struct race on the allocation, and read-only views (if luv gets
   them) can't contain lists. Nothing relies on these yet, but this is
   hard to take back once code depends on it.
3. The arena. The list is allocated in whichever arena is current at its
   first use, not at its declaration. A struct declared outside
   `with Arena():` whose list is first used inside it gets a list in the
   inner arena. Growth already does this (an `append` inside the block
   grows into the inner arena), so it's not a new kind of problem, but it's
   one more way to get it.
4. Identity comparison. If `==` on `[]T` compares pointers, two unused
   lists are equal. This probably doesn't matter if `[]T` can't be
   compared with `null` or by address, so that null is invisible.

*Option 3: a value header and a builtin `append`, as in Hare and Go.* `[]T`
is the `{data, len, cap}` header itself, stored inline, and its zero value
is an empty list with no allocation and no null. Since a method on a value
gets a copy, growth has to be done by a builtin that writes the header back.
In Hare, `append(xs, x)` takes an lvalue of slice type and updates it in
place, `insert(xs[i], x)` and `delete(xs[a..b])` are the same kind of
builtin, and `free(xs)` returns the storage. Allocation can fail, so in
recent versions these return `(void | nomem)` and are written
`append(xs, x)!`. Go writes the store explicitly, `xs = append(xs, x)`.
Both appends in `main` work, and nothing is allocated until there's an
element. But this is the aliasing that `_List{T}` was renamed to hide:
`ys = xs` copies the header, a store through one is seen by the other, an
append to one isn't, and growth leaves the other with a freed (Hare) or
stale (luvr) block. Go's GC keeps the old block valid, so for Go it's only
surprising. `collect` would have to take `*[]int` and append through
`*out`, which is how Hare and Go write it, but not Python. Reference
semantics would have to come from writing `*[]T` everywhere, which
`[]T` was meant to avoid.

*Attaching the arena to the list.* Problem 3 suggests storing the arena in
the list. Odin's `[dynamic]T` and Jai's `[..]T` are a header with an
allocator field. The zero value has no allocator, and the first append
fills it from the context's allocator, after which growth always uses the
stored one. Zig's `ArrayList` once stored its allocator, and now has it
passed to each call instead. Odin and Jai still pick the arena at the
first use, so storing it fixes where later growth goes, but not which
arena the list starts in. Two variations for luvr:

- `_List` gets an arena field, set when the header is allocated, and
  growth uses it rather than the current arena. In option 2' the header
  allocation is the materialization, so the arena is still chosen at the
  first use.
- No field. Growth allocates in the arena that holds the header, found from
  the header's address (arena chunks aligned so that a mask finds the
  chunk's header). Option 2' could do the same at materialization, and use
  the arena holding the location that has the null, or the current arena
  for a location in a frame.

Either way the list's storage stays with the header, which makes "a list
lives where it was made" true for growth inside `with Arena():`.

The second variation doesn't need aligned chunks. The runtime knows the
extent of every arena, so it can find the arena that holds any pointer with
a range check (a search over the arenas' chunks, or a small sorted table).
Collections stick to the arena they first allocated in (2026-11-30):
growth finds the arena from the storage's address and allocates there,
rather than in the current arena. The same lookup is an API for runtime
and prelude code (`Arena.of(ptr)`, or similar), and it answers "is this in
an arena that's still alive" for debug checks. It applies to every option
here, not only 2'. Under option 3 there's no header allocation, so the
arena is chosen by the first growth, and growth after that uses the arena
that holds `_data`.

*Value lists and dicts (explored 2026-12-01).* The hidden read-only
reference parameters in this part were rejected in favor of E1 below, and
its "Order" is replaced by "Steps" in the implementation section. This
replaces the version
of option 3 with compiler support that was written on 2026-11-30. These
were raised together, and the leaning is towards values:

- `[]T` and `{K}V` exist because earlier prototypes had no generics, so
  lists needed compiler support to be type safe. With generics they're
  only shorthand. Python's own annotations are `list[int]` and
  `dict[str, list[int]]`, so `List{int}` and `Dict{str, List{int}}` read
  the same way. Dropping them also removes the synonym that has to be
  bound by TypeId, the shadowing problem, and `[]int` looking like `[4]int`
  while behaving differently. The compiler still knows `List`'s layout for
  literals, comprehensions, indexing, `len()` and `for`. The shorthand
  matters more if lists are references, because every use would otherwise
  be `*List{int}`, so this goes with the choice of values.
- Full C mode: `List{T}` is a plain struct (`_List` renamed back), and a
  copy aliases its storage. That's what `list_append.luv` and
  `list_elements.luv` already test. The language only adds `xs[i]` for
  `xs._data@[i]`, and debug checks (below) that make aliasing errors as
  visible as possible.
- Full Java mode: `[]T` is `*List{T}`, null everywhere until it's set,
  with no special handling. Python's sharing works once a list exists, but
  every list needs an explicit `xs = []`, a field default of `[]` can't be
  an image, so it runs code on every construction (Python's own
  `field(default_factory=list)` problem), and there are two allocations
  per list and two loads before every element access.
- Move-only lists: copies of a list are moves, checked at compile time
  where possible, as in `std::unique_ptr`, but where a move is a memcpy and
  zeroing the source, since there are no destructors.

The rest of this explores the last one, built on C mode.

Methods already mutate in place, so no builtins are needed. Hare uses
builtins because it has no methods. In luvr `self` is `*T` for structs
([D22](D22-methods.md)), so `xs.append(x)` is `List.append(&xs, x)` and
updates the header where it's stored. Any lvalue works: `xs.append(x)`,
`s.xs.append(x)`, `grid[i].append(x)` and `p.xs.append(x)`. The zero value
is an empty list with no allocation and no null, and zero-init stays all
zeros.

The problem is every other copy of a header. Debug checks catch some of
it after the fact:

- On growth, the old block is poisoned (ASan's manual poisoning, or
  interp.py's 0xDD fill), so a copy that's stale after growth faults when
  it's used.
- A generation number in the block and the header, bumped on growth, and
  checked by `append` and indexing in debug builds, catches the same case
  without ASan.
- Neither catches two copies both appending within the shared capacity and
  writing the same slot. Detecting that needs to know about the copy, and a
  memcpy is invisible. Debug refcounts have the same problem.

Memory stays valid in all of these while the arena is alive, because an
arena doesn't reuse a block before it's reset. A stale copy reads old
values, not freed memory. That isn't safe in any useful sense, though,
because the values are wrong without any error. The one way to get freed
memory is shrinking in place at the top of the arena, which lowers the
top, so lists would never shrink in place.

**Parameters are hidden read-only references.** A parameter whose type
contains a `List` or `Dict` is passed as a pointer to the caller's value,
like C++'s `const T&`, rather than as a copy of the header.

- The caller passes the address of its lvalue. For an rvalue (a literal, a
  call's result) it passes the address of a temporary in its frame that
  lives until the call returns.
- Every read in the callee goes through the pointer, so there's no
  snapshot. If the callee changes the caller's list through another path
  (a `*Stuff` that contains it, or a global), it sees the new length and
  storage, as in Python. A copied header would read the old ones.
- Parameters can't be assigned, and `*self` methods can't be called on
  them ([D22](D22-methods.md)), so the callee can't change the list through
  the parameter. Taking `&param` to store it elsewhere is an error.
- Methods that only read (`xs.contains(v)`) take a bare `self`, so they can
  be called on a parameter (D22, "Which methods can modify self",
  2026-12-02).
- The cost is about the same as a copy. A 24-byte header is passed in
  memory on SysV (more than 16 bytes), and by a pointer to a caller-made
  copy on Win64 (more than 8 bytes) and AAPCS64 (more than 16 bytes). The
  hidden reference drops the caller's copy and adds a load for each field
  read in the callee.
- Foreign functions are unchanged and get what C expects.
- Open: whether all aggregate parameters should be passed this way, which
  would make the rule by type unnecessary, but would mean a struct
  parameter can change during the call when it's changed through another
  path.

This is the only kind of borrow. A function that changes the caller's list
takes `*List{T}` and is called with `&xs`, which already exist. `.`
auto-dereferences, and `len()`, `for` and indexing on a `*List{T}` would
too, because `out[i]` would otherwise index the pointer. `*out`
([D37](D37-dereference.md)) is the header. Multiple return values would
make out-parameters less common, though they'd still be needed in other
places.

**Loop variables can't be assigned.** `for row in rows: row.append(0)`
would append to a copy. As with a parameter, it's an error to call a
method on a loop variable. The workarounds are
`for i, row in enumerate(rows): rows[i].append(0)`, or explicit syntax for
a pointer to each element, `for *prow in rows: prow.append(0)`. The `*`
shows that `prow` points into `rows`, so its going stale when `rows` grows
is the visible pointer rule (the same as `&xs[i]`) rather than a hidden
alias. Whether the loop variable over a list is itself a hidden reference
to the element, rather than a copy, is the same question as for
parameters.

**Moves.** A type that contains a `List` or `Dict`, directly or through a
struct, array or instance field, is marked as owning (a flag on the type).
Values of an owning type are moved, not copied. In two steps:

- 3a. A value of an owning type can't be copied from an lvalue. It can be
  initialized from an rvalue (a literal, a comprehension, a struct literal,
  a call's result), and `return local` is allowed, because nothing can use
  the local after it. Every other transfer is written out:
  `move(x)` copies `x` and then zeroes it, leaving an empty list, and
  `x.copy()` copies the elements. There's no flow analysis, only a check
  at each place a value is copied, so it fits single pass. It's the
  minimum that makes copies impossible to get wrong, including the shared
  capacity case that C mode's debug checks can't see.
- 3b. A move out of a local is implicit, and marks the local as moved.
  Using it again before it's assigned is an error ("'row' was moved on line
  N"). This is single pass if it's conservative: a move on either branch of
  an `if` counts after it, and a local declared outside a loop that's moved
  in the body and not reassigned before the end of the body is an error, as
  Rust's "moved in previous iteration of loop". Moves out of fields and
  elements (`row = grid[i]`, `t.xs = s.xs`, `return self.xs`) stay
  errors unless written `move(...)`, because they can't be tracked and
  would leave a hole. `take` parameters (below) also belong here.

Until 3b, the cost of 3a is writing `move()` wherever Python would just
pass the variable: `grid.append(move(row))`, `make(move(xs))`.

**Owned parameters.** A parameter is a hidden reference, so storing it
anywhere is a move out of something the callee doesn't own, and it's an
error. Container code has to store its arguments (`append` stores `x`), so
it needs a parameter that takes ownership: `def append(self, take T x)`.
Passing an argument to a `take` parameter moves it, explicitly under 3a and
implicitly from a local under 3b. Generic methods are re-parsed for each
instance, so this is checked per element type, and for `List{int}` a
`take` is a plain copy.

**Examples.** With 3b, hidden reference parameters, and loop variables that
can't be assigned.

Building and returning, which reads like Python:

```
def List{int} squares(int n):
    return [i * i for i in range(n)]        # an rvalue, nothing to check

def List{str} nonempty(List{str} words):    # words is a hidden reference
    List{str} out                           # empty, nothing allocated
    for w in words:
        if len(w) > 0:
            out.append(w)                   # str is a value, so this copies
    return out                              # return local is a move
```

Consuming:

```
total = sum(squares(10))                    # the temporary is passed by reference
for x in xs:                                # borrows xs
    ...
evens = [x for x in xs if x % 2 == 0]       # a new list, xs is unchanged
```

Nested lists:

```
List{List{int}} grid
for y in range(h):
    row = [0 for x in range(w)]
    grid.append(row)          # moves row, so a later use is an error until it's assigned
grid[2].append(5)             # in place
row = grid[2]                 # error: can't move out of an element
row = grid[2].copy()          # independent
for *r in grid:
    r.append(0)
```

A dict of lists. If indexing a missing key inserts the zero value (a
separate decision), the zero value makes `groups[k].append(v)` behave like
Python's `defaultdict(list)` with nothing extra:

```
Dict{str, List{str}} groups
for w in words:
    groups[w[0:1]].append(w)
```

Collecting through a parameter:

```
def collect(Node n, *List{int} out):
    out.append(n.value)
    for c in n.children:
        collect(c, out)

List{int} vals
collect(root, &vals)
```

Taking a buffer out of a struct, leaving it empty:

```
batch = move(self.pending)
process(batch)
```

Where it's furthest from Python:

1. Storing a parameter. `def __init__(self, items): self.items = items`
   becomes either `Stuff(.items=items.copy())` or
   `def Stuff make(take List{int} items)`, and then the caller's
   `make(xs)` moves `xs`. This is where `take` reaches users, and it's
   probably the biggest source of friction.
2. Getters. `return self.names` is a move out of a field, so it's
   `return self.names.copy()` or `return &self.names`.
3. Copying a struct that contains lists. `t = s` moves `s`. A deep copy
   needs a `copy()` that the compiler generates for every owning type.
4. `ys = xs` and then using `xs` is an error. That's rare in Python, and
   usually a bug there too.

The common patterns (comprehensions, building and returning, loops,
`grid[i].append`, `groups[k].append`) read naturally. The friction is in
storing parameters, getters, and copying structs.

**Dicts.** For an open-addressing table with a `{slots, count, tombstones,
mask}` header, after `d2 = d` the two headers share `slots`:

- An insert through `d2` writes a shared slot and only increments
  `d2.count`. `d` now finds a key that was never inserted through it, and
  its count is low.
- `d`'s resize check uses its stale count, so it doesn't grow when it
  should. If both copies keep inserting, the table can fill completely,
  and a lookup of a missing key with linear probing never finds an empty
  slot, so it never ends.
- A delete through `d2` leaves tombstones `d` doesn't count. If either copy
  removes tombstones by rehashing in place, keys disappear from the other's
  probe sequences.
- With a compact layout (an index table and an entries array, as Python's
  dict has), each copy appends entries at its own stale `n`, so they
  overwrite each other's entries while the index still points at them, and
  lookups compare against the wrong keys.

A list's invariants are all in its header (`len <= cap`, and `data` is
valid), so a copied header gives wrong values but each copy is still a
consistent list. A dict's invariants span the header and the shared slots
(the count matches the occupied slots, tombstones are counted, every probe
ends), so changing one copy breaks the other's invariants. The result is
loops that don't end and missing keys, not just stale values.

So a value `Dict{K, V}` needs every way of getting two usable copies to be
closed, and that's 3a with hidden reference parameters. 3a is enough for
dicts, and it's what lists need to avoid the shared capacity case too. So
lists and dicts can be values together from 3a on. Before 3a, dicts would
have to be `*Dict{K, V}`.

**Lobster** ([memory management](https://aardappel.github.io/lobster/memory_management.html))
was looked at for a model like this. Its vectors and classes are mutable
reference types, shared as in Python, and structs are immutable inline
values. Memory is reference counted, and its ownership analysis exists to
remove refcount operations, not to restrict copies. The analysis picks a
single owner for each allocation (usually the first variable, field or
element it's stored in), and every other use borrows. An owning use of a
borrowed value (`let a = b`) falls back to a runtime increment, and the
author reports about 95% of refcount operations removed. It's inferred per
AST node with no annotations, while type checking, and functions are
specialized for each call site on ownership as well as types, which needs
the whole program. The main error is "cannot modify x while y borrows it",
but when the borrow is a call argument the caller keeps the value alive,
so it mostly fires on cases like `f(v[0], v.pop())`. Cycles leak, and are
reported at exit.

So Lobster is Java mode made memory safe by reference counting, rather than
move-only values. Arenas don't free per object, so its refcounts would have
little to do in luvr, and its analysis depends on specializing functions per
call site, which doesn't fit single pass. What carries over is inferring
"an lvalue read borrows, a new value is owned" without annotations, and its
experience that borrow errors are rare once a call keeps its arguments
alive, which is what hidden reference parameters do.

**Order, if this is chosen.**

1. Drop `[]T` and `{K}V`, rename `_List` back to `List`, and change the
   prelude's `join(self, []str parts)`.
2. Literals, `len()`, indexing and `for`, with loop variables that can't be
   assigned.
3. Hidden reference parameters and 3a (the owning flag, `move()`,
   `.copy()`), then dicts as values.
4. 3b and `take`.
5. Debug generation checks or ASan poisoning, with the arenas and debug
   tooling.

What this revises: "Passing a list to a function passes the list itself"
(under "everything is a list") becomes passing a hidden read-only
reference, with `*List{T}` for functions that change it. The values and
references table moves lists and dicts to the values row. The synonyms in
"What's agreed so far" are dropped.

**Decided (2026-12-01), for now: E1, value lists with `own` fields.** The
hidden read-only reference parameters above are dropped. A reference that
only exists for `List` and `Dict` is a special case, and a general one
(every parameter is a reference, as in Mojo and Hylo) leads to the mixture
of pointers and references that C++ has. In E1, passing something that
looks like a C struct by value passes a C struct by value.

Values stay bytes in memory. There are no constructors, destructors, or
copy or move constructors. `own` is a small amount of compiler help to avoid
duplicating a container's storage pointer by accident, and it's added in a
second phase on top of plain value lists (see "Steps").

**What ownership protects against.** Arenas make sharing a single object
harmless. Two structs that point to the same `Node` from `new(...)` both see
the same node, and nothing is freed one object at a time, so nothing is
freed twice. What goes wrong when a value is duplicated is bookkeeping that
describes storage which can be replaced: `_len` and `_cap` next to `_data`,
or a dict's count and tombstones next to its slots. Growing or rehashing
through one copy leaves the other copy's bookkeeping wrong. Only types that
resize or replace their own storage have that, which means containers.

**`own` fields.** Ownership is a qualifier on a container's storage
pointer, and it only appears on struct fields:

```
struct List{T}:
    own *T _data
    int _len
    int _cap
```

- It isn't a new kind of pointer. Inside the container's methods the field
  is a plain `*T`, so `self._data = _alloc_resize(self._data, ...)` needs no
  special rules, and `new` still returns `*T`. The container's author is
  trusted with its internals, as Rust's `Vec` uses `unsafe` inside.
- It's rare (the prelude's containers and an occasional user `MyList`), so
  it's a word rather than a sigil. An old luv had `^T` for the same idea,
  which would also suggest owning locals and parameters, and those aren't
  needed.
- A type is owning if it has an `own` field, or contains an owning type
  through a struct field, array element or instance argument. That's a flag
  computed with the layout. `List{int}`, `Dict{str, int}`, a struct with a
  `List` field, and `[100]Stuff` of such a struct are all owning.
  `MyList{T}` written with `own` gets the same rules as `List`.
- Types that aren't owning are unaffected, and copy as they do now.
- `str` isn't owning. Its bytes never change once it's built, so copies
  that share them can't go stale, and a struct with a `str` field copies
  freely. The string builder (step 7) does grow its storage, so its
  storage pointer is `own`, like `List`'s. Finishing it gives a `str` that
  uses the builder's bytes, so finishing has to consume the builder
  (`move(b).finish()`, or `finish` zeroes it). Otherwise more appends after
  `clear()` would overwrite bytes the `str` still uses.

**What counts as a copy.** A value of an owning type can't be copied from
an lvalue (a local, parameter, global, field, element or `*p`). The places
a value is copied:

| copy | example |
|---|---|
| assignment or declaration | `ys = xs`, `t.xs = s.xs`, `row = grid[i]` |
| passing by value | `f(xs)`, `xs.append(row)` |
| returning anything but a local or parameter | `return self.xs`, `return g` |
| struct, array and list literal elements | `Stuff(.xs=xs)`, `[row, row]` |
| `new` of a value | `new(xs)` |
| loop variables | `for row in grid` copies each element |
| nested function captures ([D12](D12-nested-functions.md)) | `uses xs` |

What's allowed:

- rvalues, which nothing else can see: call results, literals,
  comprehensions and struct literals.
- `return local` and `return param`, because nothing can use them after
  the return. (Revisit with `defer` ([D38](D38-defer.md)), which can run
  code after the return value is computed.)
- `move(x)`, which copies `x` and then zeroes it. A moved-from `List` is an
  empty list, which is valid.
- `copy(x)`, below.
- Reading without copying: `len(xs)`, `xs[i]` for a non-owning element,
  `print`, interpolation, `==`, `for` over non-owning elements, and passing
  `&xs`.
- Overwriting an owning lvalue (`xs = [1, 2]`). The old storage becomes
  garbage in its arena. Assignment drops the old value as Rust's does, but
  dropping has no work to do.

`for row in grid` over owning elements is an error. The alternatives are
`for *row in grid` (a pointer to each element, see above), indexing, or
consuming the list with `for row in move(grid)`, if that's wanted.

**Moves are relocation.** C++ needs move constructors because some types
can't be moved by copying their bytes, such as a string whose data pointer
points into its own small buffer. luvr has none, so every type is
trivially relocatable, and moving any value is a memcpy. The only question
the rules ask is whether bytes are being moved or duplicated.

- `move(x)` needs an assignable lvalue or a parameter. Moving out of a
  parameter is allowed, although parameters can't be assigned
  ([D22](D22-methods.md)), because every ABI gives the callee its own copy of
  a by-value aggregate. A value `self` is the exception: it's a pointer to
  the caller's receiver (D22), so moving out of it has to be an error. The
  order is read, zero, then use, so
  `xs = move(xs)` leaves `xs` unchanged, and in `f(move(xs), &xs)` the
  second argument points at an empty list. For a type that isn't owning,
  `move` is a plain copy with nothing zeroed, so generic code can use it
  for any `T`.
- Zeroing the source is what makes a missed move safe: the source is an
  empty list, never a second owner. The whole value is zeroed, not only its
  owning pointers, because a `List` with a length and a null `_data` isn't
  valid. This is the one cost E1 adds to code that doesn't ask for copies,
  and it could be reduced to zeroing the owning parts if it shows up.
- `return local`, rvalues and `_alloc_resize`'s copy of the elements don't
  zero anything, because nothing can see the source afterwards.
- `move(x)` copies `x` to a temporary before zeroing it, which is what
  keeps `xs = move(xs)` unchanged. When the move is the whole right side of
  a declaration, a struct literal's field, or a `return`, the destination is
  new and the temporary isn't needed. When it's assigned to an existing
  lvalue, it isn't needed either if the copy and zero are skipped when the
  two addresses are equal, since two lvalues of the same type are either the
  same object or don't overlap. That's an optimization for when there's a
  backend to measure it with. An argument still needs the temporary, because
  the zero has to happen before the later arguments and the call.
- Shifting elements (`memcpy(&ps[n], &ps[n + 1], ...)` to remove `ps[n]`)
  is a move of each element. The removed element's storage becomes garbage,
  which is all removing it needs. The vacated last slot still has the bytes
  of the element that moved out of it, so it duplicates that element's
  owner. In C-style code with a count, that slot is dead and harmless. It's
  only a bug if the slot is used again without being reinitialized, which is
  the same bug as a C struct that holds a `malloc` pointer.
- Builtins for checked code: `swap(*T, *T)` (two moves without zeroing a
  temporary, for sorting) and `_relocate(*T dst, *T src, int n)` (a memmove
  that then zeroes the slots that were vacated, so nothing is duplicated).
  `List`'s `pop(i)` and `insert(i, x)` use them, so list users don't write
  the memmove.
- Raw memory operations stay unchecked: `memcpy`, foreign functions, and
  `cast`. Code that works with raw memory gets C's semantics.

**Owned parameters.** A by-value parameter of an owning type is owned by
the callee, as with Hylo's `sink` and Mojo's `var`. There's no keyword for
it. The caller moves its argument in, and the callee can keep it:

```
def Stuff make(List{int} items):
    return Stuff(.items=move(items))     # Implicit with implicit moves.

s = make(move(xs))                       # xs is now empty
```

If `make` does nothing with `items`, nothing happens. The caller's `xs` was
emptied by the move, and `items` stops existing when `make` returns. Its
storage is garbage in its arena until the arena is reset, as for anything
that's no longer used. There's no error and no destructor. An unused
parameter warning isn't needed, because accepting a value and dropping it
is a legitimate thing for a function to do.

A function that only reads, or that changes the caller's list, takes a
`*List{T}` and is called with `&xs`:

```
def int total(*List{int} xs): ...
total(&xs)
total(&squares(10))      # needs & of an rvalue (below)
```

`&` only takes the address of an lvalue (the `new` decision). For this to
read well, `&` of an rvalue is allowed as a call argument, and the
temporary lives until the end of the statement. That's C's compound
literal rule (`&(struct S){...}`) for one case. `.`, `len()`, `for` and
indexing auto-dereference a `*List{T}`, because `out[i]` would otherwise
index the pointer. `*out` ([D37](D37-dereference.md)) is the list.

**Copies.** `copy(x)` is a builtin, because generic code has to copy any
`T`. For a type that isn't owning it's a plain copy. For an owning type it
calls `$copy`, and it's an error if the type doesn't define one:

```
on List{T} def List{T} $copy(self):
    List{T} out
    out._data = _alloc_uninit(T, self._len)
    out._cap = self._len
    for i in range(self._len):
        out._data@[i] = copy(self._data@[i])
    out._len = self._len
    return out

struct Stuff:
    str name
    List{int} xs

on Stuff def Stuff $copy(self):
    return Stuff(.name=self.name, .xs=copy(self.xs))
```

- A type is copyable if it isn't owning, or it defines `$copy`. That's
  the only requirement on user types.
- The compiler doesn't generate `$copy`. A struct with a list field
  can't be copied until its author writes one, which is Hylo's default.
  Generating it field by field, when every field is copyable, is a possible
  later convenience.
- Generic methods are instantiated on use, so `List{Node}` is usable even
  if `Node` has no `$copy`. Only `copy()` of a `List{Node}` is an
  error, and only where it's called.
- Open: whether `copy()` of a `[N]T` with an owning `T` copies each
  element, or is an error.
- `xs.copy()` can be a prelude method that calls `copy(self)`, for Python's
  spelling.

**Errors.** In the terse style of [D16](D16-errors.md). The wording is
only a sketch.

| case | error |
|---|---|
| `ys = xs`, `f(xs)`, `Stuff(.xs=xs)` | "Can't implicitly copy List{int}, because it contains an owned pointer." |
| `return self.xs` | the same, for the field |
| `for row in grid` | the same, reported in the prelude's `SliceIter.$next` (2026-12-07) |
| capture of an owning local | the same as `ys = xs` (2026-12-07) |
| `move(f())`, `move(1)` | "move() needs an assignable value." |
| `copy(x)` with no `$copy` | "Stuff can't be copied, because it has no $copy." |
| `own` on a field that isn't a pointer | "Only a pointer field can be own." |
| `$copy` with the wrong signature | as for other protocol methods |

There's no error for an owning value that's dropped, overwritten, or never
used, and none for an owning parameter that's ignored.

Not checked, as with other pointers: a `*List` that outlives the list, an
element pointer (`&xs[i]`, `for *r in xs`) used after the list grows, raw
memory operations, and assignments to an `own` field inside a container's
methods.

**Not an object model.** Next to C++'s special members:

| C++ | E1 |
|---|---|
| default constructor | zero bytes, which are a valid empty value |
| copy constructor | `copy()` and `$copy`, only when it's called |
| move constructor | a memcpy, plus zeroing the source if it's still reachable |
| destructor | none. The arena is reset in bulk |
| assignment operator | overwrite the bytes. The old value is garbage |

Everything the compiler and the runtime do in bulk stays a memcpy or a
memset, because each of those is a move or a zero-init:

- `_alloc_resize` growing a `List{List{int}}` copies elements to the new
  block, and the old block is dead.
- `[1000]Particle` global, where `Particle` has a `List` field, is zero in
  .bss, and every element is an empty list. Nothing runs at startup.
- `ZERO` of a local, `new(T)` and `_alloc_zeroed` give empty lists.
- Field defaults are constant images ([D34](D34-constant-data.md)), and a
  list literal isn't a constant expression, so an owning field's default is
  always its zero value, which is empty.

**Effects on code that doesn't use containers.** Types with no `own` field
inside them are unchanged. The edges:

1. Owning spreads. Adding a `List` field to `Particle` makes `Particle`,
   `[1000]Particle` and anything that contains them owning, and every
   existing `t = s` of those types becomes a compile error. It's loud
   rather than silent, but a one-line change to a struct can break code far
   from it. This is the one that most matters.
2. Generic code instantiated with an owning `T` has to use `move()` and
   `copy()` correctly. In practice that's the prelude's containers, which
   are written once. An error inside `List{Particle}.insert` needs a note
   saying where the instance came from.
3. Raw memory operations on owning types are where a duplicated header can
   still happen. It's the bug C has, but in C nobody expects the compiler to
   catch it.

**Examples, with explicit moves.** The noise is `move()`, which implicit
moves remove for locals and parameters.

```
List{List{int}} grid
for y in range(h):
    row = [0 for x in range(w)]
    grid.append(move(row))            # implicit: grid.append(row)
grid[2].append(5)                     # in place, no copy
r = copy(grid[2])                     # independent
for *r in grid:
    r.append(0)

def List{str} nonempty(*List{str} words):
    List{str} out
    for w in words:                   # str isn't owning
        if len(w) > 0:
            out.append(w)
    return out

Dict{str, List{str}} groups
for w in words:
    groups[w[0:1]].append(w)          # if indexing inserts the zero value

def collect(*Node n, *List{int} out):  # Node owns its children
    out.append(n.value)
    for *c in n.children:
        collect(c, out)

batch = move(self.pending)            # leaves self.pending empty
```

**Implicit moves, later.** Moves out of locals and parameters become
implicit, and the local is marked as moved. Using it before it's assigned
again is an error ("'row' was moved on line N"). This is single pass if
it's conservative: a move on either branch of an `if` counts after it, and
a local declared outside a loop that's moved in the body and not reassigned
before the end of the body is an error, as Rust's "moved in previous
iteration of loop". Moves out of fields, elements and globals stay
explicit, because they can't be tracked and would leave a hole.

*Other places that could have special treatment.* `append` (and `extend`,
`insert`) as builtins rather than methods, as in Hare, would let the
compiler handle null and growth in one place without option 2's general
rule. A different spelling for "make a list here" (`xs = []` required
before use) is option 1 with the work moved to the user.

**To decide during codegen:** whether calls whose result isn't kept run in a
per-statement scratch arena (statement temporaries, from option A). Keep it
if the compiler can elide temporaries cheaply.

## Views and fixed arrays (2026-12-01)

Dropping `[]T` and `{K}V` (E1) removed very little code, because neither was
typed yet. What it changed is the rules: braces in a type only mean type
arguments, `[]T` no longer hides a pointer, and there are no builtin compound
receivers. This section is what else follows from lists being ordinary
prelude structs.

**Decided (2026-12-01):**

- Fixed-size arrays stay. They're the most complete of the three already
  (layout, constant images, literals, constant bounds checks, `for`, `in`,
  print), and they're the case E1 doesn't need to touch. They never
  allocate, they own nothing so they copy freely, they match C struct layout
  (`char name[16]`), and they cover matrices, constant tables and
  `[1000]Particle`. Without them every small buffer would be a `List`, with
  an arena and ownership.
- Bounded arrays (`[:N]T`) and runtime-sized arrays (`[n]T`) are dropped.
  They came from option A's table, where a list owned a region. E1 lists
  and arenas cover what they were for, and `[:N]T` would really want
  integer generic parameters.
- A comprehension always produces a `List`. Filling a fixed array is a
  loop. The `compr_array_*` error tests (`compr_array_from_non_array`,
  `compr_filter_array`, `compr_array_from_diff_sized_array`) and
  `compr_simple_array` are rewritten or deleted when comprehensions are
  typed (step 6).

**Decided (2026-12-02): `Slice{T}` and `MutSlice{T}`, prelude structs.**
Adopted to see how they work in practice. They're explicit to start with,
and shorthands can be added once there's code using them.

```
struct Slice{T}:        # elements can't be written through it
    *T _data
    int _len

struct MutSlice{T}:     # elements can be written through it
    *T _data
    int _len
```

A slice is a pointer and a length into storage it doesn't own. Neither type
needs new syntax, and whether `[]T` (or anything else) becomes a shorthand
is left until they've been used, like the generic syntax question in
[D21](D21-generics.md).

| | `List{T}` | `MutSlice{T}` | `Slice{T}` |
|---|---|---|---|
| owns its storage | yes (`own` in phase 2) | no | no |
| can grow (`append`, `insert`) | yes | no | no |
| elements can be written | yes | yes | no |
| copying | E1's rules | always free | always free |

Which one a function uses:

- Only reads elements: takes `Slice{T}`. `sum`, `index`, `contains`,
  `join`, printing.
- Changes elements in place: takes `MutSlice{T}`. `sort`, `reverse`,
  `fill`.
- Appends or removes: takes `*List{T}`.
- Keeps the data, for example in a struct: takes `List{T}` by value, which
  is a move under E1.
- Returns new data: returns `List{T}`. Returns part of an argument: returns
  a slice.

Other languages with the same split:

| | read-only | writable | called |
|---|---|---|---|
| Rust | `&[T]` | `&mut [T]` | slices |
| Zig | `[]const T` | `[]T` | slices |
| D | `const(T)[]` | `T[]` | slices (`string` is `immutable(char)[]`) |
| C++20 | `std::span<const T>` | `std::span<T>` | spans (and `std::string_view`) |
| C# | `ReadOnlySpan<T>` | `Span<T>` | spans |
| Swift 6.2 | `Span<T>` | `MutableSpan<T>` | spans |
| Nim | `openArray[T]` | `var openArray[T]` | open arrays, parameters only |

Go, Odin and Hare have only a writable `[]T`. "Slice" almost always means a
contiguous pointer and length, and "span" means the same. "View" is less
consistent: C++'s range views are lazy adaptors that needn't be contiguous,
numpy's views can be strided, and a database view is a virtual table. So
the types are named for slices. The shorter name is the read-only one, as
in Rust and Swift (C# is the other way around), so that the safe choice is
the default in signatures.

**Making slices.** Without `&`, a slice is read-only. With `&`, it's
writable.

Revised (2026-12-10): `a![i:j]` replaces `&a[i:j]`, so `&` always gives a
pointer. See "Decided (2026-12-10)" below. The rules for which slices can
be made writable are unchanged, and the reasoning below is kept as it was.

- `a[i:j]` (and `a[:]`) on a `List{T}`, a fixed array, a `Slice{T}` or a
  `MutSlice{T}` gives a `Slice{T}` of the same storage, as Go's slices do.
  `index_or_slice` already parses it.
- `&a[i:j]` (and `&a[:]`) gives a `MutSlice{T}`. It's an error on a
  `Slice{T}` and on storage that can't be assigned, the same as `&a[i]`.
  Whatever 5b decides for `&xs[i]` on a by-value `List` parameter decides
  it for `&xs[i:j]` too. For a `MutSlice{T}` parameter, the elements can be
  written even though the parameter can't be, so `&ms[i]` and `&ms[i:j]`
  are allowed.
- Slicing a `str` stays a `str`, which is already a view of immutable
  bytes.

`&` of a slicing expression is the one place `&` doesn't give a pointer.
Everywhere else, `&` of an rvalue gives a pointer to a temporary, which
would make it a `*Slice{T}`. It's chosen anyway, because it's the range
version of `&xs[i]`: `&xs[i]` is write access to one element (`*T`), and
`&xs[i:j]` is write access to a range (`MutSlice{T}`). `&` is already
decided by the syntactic shape of its operand (`&(x)` and `&mk().x` are
errors), and a slicing expression is one more shape. It also needs no
method, so fixed arrays get writable slices (`&a[:]`) without a builtin or
methods on arrays ([D22](D22-methods.md)). A pointer to a temporary slice
isn't useful, and a pointer to a slice variable is still `&s`.

Alternatives considered (2026-12-01):

- `xs.mut()[i:j]`, a method that returns a `MutSlice` of the whole list,
  with slicing keeping mutability so that one method is enough (there are
  no default parameters). Too wordy, and fixed arrays can't have methods.
- `mut xs[i:j]`. Clear and LL(1) as a prefix operator, but it's a new
  keyword (`new` broke betterbench's generator), and luv has no `mut` or
  `const` qualifiers anywhere else.
- `xs![i:j]`. LL(1), since a lone `!` is an error and `![` can't lex as
  `!=`. But `!` means "not" to C and Python readers, and "force" or
  "macro" in Swift and Rust.
- `~xs[i:j]` already means bitwise not.
- `xs[i:j]&` and `xs&[i:j]` are ambiguous with bitwise and
  (`xs[i:j] & mask`, `xs & [1, 2]`).
- A marker inside the brackets (`xs[&i:j]`, `xs[mut i:j]`) is parseable,
  but it's on the index rather than the slice.

**Pointers to slices.** A function that consumes from the front of its
input takes a pointer to the caller's slice and moves it forward:

```
# Returns the decimal number at the front of input, and moves input past it.
def int parse_int(*Slice{u8} input):
    s = *input              # copying a slice is free
    n = 0
    for len(s) > 0 and s[0] >= 48 and s[0] <= 57:
        n = n * 10 + cast int(s[0] - 48)
        s = s[1:]
    *input = s
    return n


def skip_spaces(*Slice{u8} input):
    for len(*input) > 0 and input[0] == 32:
        *input = (*input)[1:]


def int main():
    str text = "12 34 567"
    Slice{u8} rest = text.bytes()
    total = 0
    for len(rest) > 0:
        total += parse_int(&rest)
        skip_spaces(&rest)
    print total
    return 0
```

This shows the costs of `&xs[i:j]`:

- `&rest` and `&rest[:]` look alike and mean different things. `&rest` is
  a `*Slice{u8}`: the callee can change which bytes the caller's slice
  covers. `&rest[1:]` asks for a `MutSlice{u8}`, and is an error, because
  `rest` is a `Slice`. Someone changing `parse_int(&rest)` to skip the
  first byte would naturally write `parse_int(&rest[1:])`, and get an error
  about mutability rather than what they meant, which is to slice first
  and then pass a pointer (`rest = rest[1:]` before the call). With lists
  it's the same pair: `&xs` is a `*List{T}`, which can append, and
  `&xs[:]` is a `MutSlice{T}`, which can write elements but not grow.
  Passing the wrong one is always a type error, because the parameter
  types differ, so it's subtle to read rather than a silent bug. Rust has
  the same pair (`&mut v` and `&mut v[..]`). Whether it's too subtle, or
  uncommon enough to accept, is open.
- Indexing through a pointer to a slice. Pointers can be indexed (the
  prelude's `$next` writes `out[0]`), so `input[0]` on a `*Slice{u8}`
  would index the pointer and give the whole slice. 5d's rule that `p[i]`
  and `len(p)` look through a `*List{T}` has to cover pointers to slices
  too. Then `input[0]` is the first byte, and whole-slice operations need
  `*input`, as in `skip_spaces`. Copying into a local first, as
  `parse_int` does, reads better. This is 5d's question, but slices make
  pointers to containers common where lists mostly didn't.
- Multiple return values would remove the pointer:
  `def int, Slice{u8} parse_int(Slice{u8} input)` and
  `n, rest = parse_int(rest)`, as Go and Rust's nom write it, with the
  caller visibly reassigning `rest`.

**Shorthand candidates (2026-12-01).** Explicit names come first. These
are for later, once `Slice{T}` and `MutSlice{T}` have been used, if
slices are adopted at all. `[]T` would be a shorthand for `Slice{T}`,
resolved to the prelude type by TypeId as `[]T` once was for `*List{T}`.
That re-adds the `[]` branch to `type()` that step 3b removed. For
`MutSlice{T}`:

- `[*]T`. The pointer analogy: an expression says `&` where a type says
  `*`, so `&x` is a `*T` and `&xs[i:j]` is a `[*]T`. The catch is that `*`
  is already busy in signatures (`def int parse_int(*[]u8 input)`), and
  Zig's `[*]T` means a pointer to an unknown number of items, with no
  length.
- `[!]T`. Less analogy, but `!` says that something changes. Ruby
  (`sort!`), Scheme (`set!`) and Julia (`sort!`) mark mutation with it.
  It's less busy next to `*` in signatures. It needs `!` as a token, since
  a lone `!` is a lexer error now.
- `[&]T`. Matches the expression spelling, but it would be the only `&` in
  a type, and `&` in a type is C++'s reference syntax.

All three are LL(1). After `[` in a type, an array size is expected, which
must be a constant integer. `*expr`, `&expr` and `!` can never be one, so
`[*`, `[&` and `[!` can be defined to be followed by `]`. `[*p]int` and
`[&x]int` are errors already ("not a constant"), and would become
"Expected ']'". `[` always starts a type at the start of a statement and
in `sizeof` and `new`, so declarations need no new rule.

Rejected: `&[]T` (`&` would start a type, and `sizeof(&[]int)` and
`sizeof(&[1])` agree for two tokens, so it isn't LL(1)), `[]&T` (`[]*T`
is a slice of pointers, so this reads as a slice of `&T`) and `*[]T`
(already a pointer to a slice).

How they read:

```
def int sum([]int xs)
def sort([*]int xs)                 # or [!]int
def int parse_int(*[]u8 input)
def str join(self, []str parts)

[][]int rows
[4][*]f32 columns                   # or [4][!]f32
```

**Conversions.** Explicit to start with. A `List{T}` passed to a
`Slice{T}` parameter is written `sum(xs[:])`, and to a `MutSlice{T}`
parameter `sort(&xs[:])`.

- `MutSlice{T}` to `Slice{T}` is the safe direction. Explicitly, it's
  `ms[:]`. It's the one candidate for being implicit early, because
  otherwise every read method on `Slice` needs a forwarder on `MutSlice`
  too, or callers write `ms[:].index(x)`.
- If conversions become implicit later, it should be for call arguments
  only, as Nim's `openArray` is. A slice passed as an argument only lives
  for the call, so it can only go stale if the callee keeps it or grows the
  same list through another path. A slice assigned to a local, stored in a
  field or returned can outlive its storage, so those stay explicit, and
  `return local_array[:]` can be an error, since it's visible in the
  syntax.
- Conversion could be a protocol method (`$slice`, like `$iter`), with `List`
  defining it in the prelude rather than the compiler knowing `List`'s
  layout, and user types getting it by defining it. Fixed arrays would be
  the only builtin case.
- `Dict.keys()` can't return a slice, because keys aren't contiguous in an
  open-addressing table, or in a dense entries array of (hash, key, value).
  It returns an iterator, or a copied `List`.

What it fixes:

- Read-only parameters. Under E1 a function that only reads a list takes
  `*List{T}` or is passed `move()`. A slice is never owning, so it's passed
  freely, and the callee can't change the caller's elements. The prelude's
  `join` becomes `join(self, Slice{str} parts)`, and `str_join.luv`'s
  `&names` becomes `names[:]`.
- One implementation of the sequence operations. `len`, indexing with
  bounds checks, `for`, `in`, print and comprehension sources are built for
  slices. Lists and fixed arrays get them by converting, or through
  forwarding methods. `List{T}` starts with the same `_data, _len` fields.
- Methods without builtin receivers. `index` and `contains` are ordinary
  `on Slice{T}` methods, and `sort` and `reverse` are on `MutSlice{T}`.
  Each `List{T}` method forwards to exactly one of them
  (`on List{T} def sort(self): (&self[:]).sort()`), so two types don't
  double the forwarders on `List`. Without conversion in method lookup,
  fixed arrays get none of these, and are sliced first: `a[:].index(x)`,
  `(&a[:]).sort()`.

**`str`.** `str` is close to `Slice{u8}`, but it promises more. Read-only
means nothing writes through this slice, though something else might.
`str` means nothing ever writes the bytes, and that they're text, normally
UTF-8. That's what lets it have its own `==`, hashing, interpolation and
UTF-8 methods, and be shared freely. Validity isn't promised, as in Go, so
that bytes from outside, like file names, can be held without a check. So
`str` stays a separate type, with no conversion to `MutSlice{u8}`. An
explicit `s.bytes()` giving a `Slice{u8}` is safe. The other direction goes
through the string builder's `finish`. D gets the same distinction with its
`immutable` qualifier.

**Drawbacks.**

- A slice into a list that then grows points at the old block. That's the
  same as `&xs[i]` before the list grows, and is left to debug tooling
  (step 12: poisoning, or generation counters in debug builds). Slices of
  fixed arrays and strings can't go stale that way, because their storage
  doesn't move. A slice kept past the life of the array it points into is
  the same hazard as a pointer to it.
- Indexing a fixed array through a slice loses the compile-time bounds
  check on constant indexes.
- Error messages mention `Slice{...}` where the user wrote a list.
- `==` on slices (contents or identity) needs deciding, as it does for
  arrays.
- A slice of owning elements (`Slice{List{int}}`) follows E1 unchanged:
  `s[i]` is an lvalue, so copying an element out is checked, and `for *x`
  is needed, as for `List`. The zero value `{null, 0}` is a valid empty
  slice.

**Open (2026-12-09): replacing `&a[i:j]`.** Writing `sort` on
`MutSlice{T}` showed that `&` binds the wrong way for a method call.
`&xs[1:].sort()` is `&(xs[1:].sort())`, because postfix binds tighter than
unary operators, the same as `&a.b` taking the address of `a.b`. That can't
change without changing `&` everywhere. The spelling that works,
`(&xs[1:]).sort()`, doesn't parse, because a statement can't start with
`(`. Allowing that was tried and rejected: code that looks like it should
parse shouldn't need parentheses at the start of a statement to do so. For
now, `List{T}` has a `sort(*self)` that forwards to `MutSlice{T}`'s through
a local. `&` giving something other than a pointer for this one shape
looks like a mistake in hindsight.

Other spellings considered:

- `xs&[i:j]` or `xs![i:j]`. Both could be single tokens like `@[`, so
  they're LL(1). `&[` changes meaning with spacing (`a&[b]` and
  `a & [b]`) and reads as a bitwise and. `!` means "not" or "force".
- `xs[!i:j]`. Odd to have the marker inside the brackets.
- `mut(xs[i:j])`, replacing `&` rather than being an alternative. No
  precedence problem, since it's a primary followed by postfix:
  `mut(xs[1:]).sort()`. The operand is checked as `&` checks it now, so it
  can't be a prelude function, which would make any `Slice` writable. But
  luv has no "mut" anywhere else except the type name, and adding a
  keyword for this one case is a lot. Writing it occasionally is fine.
  Writing it on every call to `sort` or `reverse` would be tiresome.
- Rust's model: method calls pick the receiver's mutability. Rust needs
  `&mut v[..]` for an argument, but `v[1..3].sort()` works, because method
  calls add the reference that the receiver needs. Here, a receiver with
  the `SH_MUTABLE_SLICE` shape would look up `MutSlice{T}`'s methods
  before `Slice{T}`'s. Arguments still need a marker (`mut()` above). More
  to explain and implement, and it's unclear how it combines with a
  List to MutSlice to Slice fallthrough in method lookup.
- Zig's, D's, and C++ `std::span`'s model: the source picks. Slicing
  storage that can be written gives a writable slice, and that converts
  implicitly to a read-only one. No syntax at all, but the type of
  `xs[i:j]` depends on whether `xs` can be written, and `MutSlice{T}` to
  `Slice{T}` becomes implicit everywhere, against "Conversions" above.
- Nim's model: the parameter picks (`var openArray[T]`), and the call site
  shows nothing. Ranges are `toOpenArray(xs, i, j)`.

**Go's model: one `Slice{T}`, always writable.** Not adopted
(2026-12-10), because it gives up lending a list without write access (the
first point under "Against"). There's no `MutSlice{T}`, and the elements of
any slice can be written.

For:

- `xs[1:].sort()` works with no marker, no fallthrough in method lookup,
  and no autoref. `sort(self)` on `Slice{T}` writes through `_data`, as
  `sort(self)` on `MutSlice{T}` does now, so value and `*self` receivers
  are unchanged.
- E1 is unchanged. Writing an element through a slice is the same as
  `xs[i] = v` on the list it came from, and owning elements follow the
  same rules.
- `&` of a slice goes away, so `&` always gives a pointer.
- Removes `MutSlice{T}` and its copies of `$iter`, `$iterptr`, and
  `$contains`, `SH_MUTABLE_SLICE`, the forwarders on `List{T}`, and the
  open question of an implicit `MutSlice{T}` to `Slice{T}` conversion.
- Go, Odin, and C without `const` work this way.

Against:

- A list can't be lent without write access. A by-value `List{T}` is
  moved into the callee (`f(move(xs))`), so the caller has given it up,
  and a `*List{T}` gives full access, including growing it. `Slice{T}` is
  the only way to let a function see the caller's elements without being
  able to change them, and that's what's given up. Every `f(xs[:])` could
  write `xs`, and a signature can't say that a function only reads. If
  that's wanted later, it could be a marker on the parameter, which
  doesn't change slice types or call sites.
- `s.bytes()` (see `str` above) can't give a `Slice{u8}` view any more,
  since it would make a `str`'s bytes writable, including literals in
  read-only data. It has to copy, as Go's `[]byte(s)` does.
- Constant arrays (`[3]int PRIMES = [2, 3, 5]`) can't be sliced as they
  are now. `&PRIMES[i]` is already an error, so `PRIMES[:]` would be one
  too, or would copy.

Slicing a `str` stays a read-only `str` either way.

**Decided (2026-12-10): `xs![i:j]` replaces `&xs[i:j]`.** The marker is
part of the slicing, after the source, rather than wrapped around the
result. `&xs[i:j]` and `mut(xs[i:j])` both read as converting a read-only
slice into a writable one. But a slice value doesn't carry where it came
from, so `s = xs[1:]` followed by `mut(s)` would fail for a reason that
isn't visible in the code. With `xs![i:j]`, whether it's allowed depends on
`xs`, by the same rule as assigning an element: `xs![i:j]` is allowed where
`xs[i] = v` is. `s![1:]` on a `Slice{T}` local fails because of the type of
`s`, as `s[0] = v` does. It's beside `p@[i]`: a different bracket for a
different kind of access. It's postfix, so it has no precedence problem:
`xs![:].sort()` and `fill(xs![1:], 9)`.

*Step 1 (decided): `xs![i:j]`.*

- `![` is one token, like `@[`. The lexer checks for it after `!=`, so
  `a != [1]` is unchanged, and a lone `!` keeps its error.
- It's parsed in the postfix loop beside `@[`, and has to be a slice:
  `xs![i]` is an error, and the whole list is `xs![:]`. It auto-dereferences
  pointers, as `p[i:j]` does (5d).
- It's allowed on a `MutSlice{T}`, and on a `List{T}` or fixed array that
  can be assigned, which is the rule `&` uses now. On a `Slice{T}` or a
  `str` it's "Can't make a MutSlice from ...", as now. A parameter's array
  or a constant array is an error. The result is a `MutSlice{T}`. Only the
  type differs from `xs[i:j]`, since the layouts are the same.
- `&` of a slice is removed, so `&xs[1:]` is "Can't take the address of
  non-lvalue." and `&` always gives a pointer. `SH_MUTABLE_SLICE` and
  `SH_READ_ONLY_SLICE` only exist for `&`'s checks. With the check in `![`,
  which looks at the source directly, they may not be needed.
- Pieces: (a) the `![` token and slicing, with the tests that write
  `&x[i:j]` switched to `x![i:j]`, while `&` still works. (b) `&` of a slice
  removed, with an error test for `&xs[1:]`. (c) the slice shapes removed,
  if nothing else needs them. `doc/` is updated only if `m d doc` breaks.
- The `List{T}` forwarder for `sort` stays as shorthand for `xs![:].sort()`.
- "Making slices" and the step list have a revision line pointing here.
  The other examples in this note that write `&a[i:j]` are left as they
  were written.

Alternatives considered (2026-12-10), after the ones in "Open" above:

- `mut(xs[i:j])`, a builtin like `move`. It was implemented and reverted.
  It reads as upgrading a read-only slice, but it only works on a slicing
  expression, so `m = mut(s)` fails where `s` is a slice local. That's the
  same split between shape and type as step 2 below.
- `xs[mut i:j]`. It says what it means, and is postfix. But `mut` would be a
  reserved keyword, the whole list `xs[mut :]` looks wrong with or without
  the space, and `xs[mut]` for the whole list would make a slice with no
  visible `:`.
- `\xs[i:j]` is a prefix, with the same precedence problem as `&`.
  `xs\[i:j]` looks like Python's line continuation. A backtick would make
  writing about the code in markdown and doc comments miserable.
  `xs~[i:j]` is free, since `~` is only unary, but reads as bitwise not.
  `xs/[i:j]` and `xs|[i:j]` change meaning with spacing, as `xs&[i:j]`
  does. `xs?[i:j]` is a null-conditional index in C#, Swift, Kotlin, and
  JavaScript.
- `!` reads as "not" or "force" to C, Swift, and Rust readers. That's
  accepted, because the other options are worse, and because it's the same
  kind of choice as `@[`.

*Step 2 (possible later): a receiver with the `SH_MUTABLE_SLICE` shape
sees `MutSlice{T}`'s methods.*

`xs[1:].sort()` works with no marker, as `v[1..3].sort()` does in Rust.
The type of `xs[1:]` is still `Slice{T}`. Only method lookup changes. With
`![` this saves one character, so it's much less needed than it was with
`&`, and it would need the slice shapes that step 1 may remove.

- In the `.` postfix case, if the receiver's shape is `SH_MUTABLE_SLICE`,
  the method is looked up on `MutSlice{T}` first. If it's found there, the
  receiver's type becomes `MutSlice{T}`, as `![` makes it, and the call
  goes ahead. Otherwise lookup is on `Slice{T}` as now. The same applies
  to `for *x in xs[1:]`, which looks up `$iterptr`, which only
  `MutSlice{T}` has.
- Changing the type emits nothing, so the implementation is small if the
  shape is still computed.

*Step 3 (possible later): a `MutSlice{T}` receiver finds `Slice{T}`'s
methods.* This is the other direction, as a `&mut [T]` can call any `&[T]`
method in Rust. It's the safe direction, for receivers only, and removes
`MutSlice{T}`'s copies of `$iter` and `$contains` (see "Conversions"). It
doesn't depend on step 2, and lookup still only depends on the type.

Benefits of step 2:

- The common case (sorting, reversing, or filling part of a list) has no
  marker. `![` is only needed for arguments and for a `MutSlice` kept in a
  local, which is where seeing it at the call site helps most.
- It's an extension of something luv already does. A `*self` method on an
  lvalue takes its address without a marker (`xs.append(1)` changes `xs`),
  and this does the same for a writable slice of an lvalue.
- Writability still comes from the source, through the same rule as
  `![`. A slice of a `Slice` parameter can't call `sort`, so lending
  with `xs[:]` stays read-only.

Drawbacks and costs of step 2:

- Shape would select a method for the first time. Shape already decides
  whether an operation is allowed: `*self` calls need an lvalue receiver,
  `s[i] = v` is rejected for `SH_READ_ONLY_ELEMENT` though the element's
  type is `T`, parameters are immutable through `SH_PARAM`, and `&`
  depends only on shape. In all of those, it allows or rejects, and never
  changes what's found. Rust's place mutability is the same kind of rule,
  but Rust has `let mut` and borrowing to explain it, and luv has nothing
  like them. Putting mutating methods on `Slice{T}` with a receiver
  marker would keep shape as only allowing or rejecting, but brings back a
  "mut" marker on receivers, and `MutSlice{T}` would still need to find
  them.
- The type that's written isn't the whole story. `xs[1:].sort()` works,
  but `s = xs[1:]` then `s.sort()` doesn't, because `s` is a `Slice{T}`
  local. Rust has the same split between `v[1..].sort()` and
  `let s = &v[1..]; s.sort()`. The error for a `MutSlice` method on a
  `Slice` should say that the slice is read-only, not that `Slice` has no
  such method, which needs a lookup on `MutSlice{T}` when lookup on
  `Slice{T}` fails.
- Mutation isn't visible at the call site of a method on a slice. It isn't
  for `*self` methods on lists either.
- Method lookup depends on the receiver's shape as well as its type. If
  `Slice{T}` and `MutSlice{T}` both have a method of the same name, a
  writable slice gets `MutSlice{T}`'s. That's harmless while the prelude
  keeps them consistent, and goes away for read methods with step 3.
- More to explain in the manual: one paragraph on which methods a slice
  expression can call, beside the paragraph on `*self`.

## Implementation (proposed 2026-11-30)

The language side (lists, literals, comprehensions, allocating strings) can
be built before arenas exist. Everything that allocates goes through the
runtime's allocator, which never frees for now. That behaves the same as
option B's root arena, which is never reset. Until `with Arena()` exists
there's no other arena, so no program can tell the difference, and the
lifetimes and garbage are the same as they will be. Real arenas then change
what the compiler emits for an allocation, and the runtime behind it, and
nothing that allocates.

**Allocation is a builtin, not a prelude function (2026-11-30).** An arena
allocation has three parts, and none of them is naturally luv code:

- The fast path (align the top, compare with the end, bump) is a few
  instructions and has to be inline to be fast. There's no inliner, so the
  compiler emits it as IL from the context's arena field.
- The slow path (new chunks, committing pages, the free list of arenas,
  each thread's context) is OS specific, and is C in the runtime. The
  compiler's own arenas ([D16](D16-errors.md)) could be the same code,
  which matters when they share a process (step 9).
- `with Arena()` and `into a:` are compiler constructs that store and
  restore the context's arena field around calls into the runtime.

So `_alloc_uninit`, `_alloc_zeroed` and `_alloc_resize` are `GK_BUILTIN`s,
like `len` and `range`, which the prelude's `_List` code can call:

```
*T data = _alloc_uninit(T, n)                    # n * sizeof(T), aligned for T
*T data = _alloc_zeroed(T, n)
self.data = _alloc_resize(self.data, old_n, new_n) # T comes from the pointer
```

They're internal, which is what the `_` means (as in `_range` and
`str._data`), and it also keeps them from colliding with user names. Users
allocate with `new(...)`, list literals and the containers' methods, so
calling these directly is for the prelude and tests (2026-11-30). That's
also why `_alloc_resize` taking the old count is acceptable. A bump allocator
doesn't record block sizes, so something has to pass it (as with Zig's
`realloc` and Odin's `resize`), and `_List` and a string builder already
have it as their capacity. There's no plain `_alloc`, so each use chooses
between uninitialized and zeroed memory.

Names that mark builtins which take a type, a namespace (`Mem.alloc`) or a
sigil (`@alloc`), were considered. A sigil would suggest moving `sizeof`,
`alignof` and `offsetof` too, which would diverge further from C.

The details of these builtins are expected to change once real arenas
exist. Container code will probably want to work with the arena more
directly, for example moving its top, or one allocation with explicit
alignments that holds all of a dict's parts. They only need to be good
enough for `_List` and the builder until then.

A builtin can take a type argument, which a prelude function can't, since
there are no free generic functions ([D21](D21-generics.md)), so none of
these need casts. Each one emits a call to a runtime function
(`luv_alloc_uninit` and so on) through one helper in the compiler, as `print` calls
`luv_print_*`, and interp.py implements them in its `RUNTIME` table. The
runtime is passed the count, size and alignment separately, so that it
checks the multiplication for overflow in one place. In step 8 the helper
emits the inline bump and calls the runtime only on the slow path.

### Steps

1. The allocation builtins, with interp.py providing the memory, and
   `new(...)` under EMIT.
   - 1a. A heap region in interp.py separate from frames, which are freed
     on return. Runtime `luv_alloc_uninit(count, size, align)`, which fills
     new blocks with a pattern. The `_alloc_uninit(T, n)` builtin.
   - 1b. `_alloc_zeroed` and `_alloc_resize`, with runtime `luv_alloc_zeroed`
     and `luv_alloc_resize`. Growing fills the old block with a second
     pattern, and shrinking fills the dropped tail with it.
   - 1c. `&Stuff(...)` through the allocation helper and a `COPY` from the
     literal's temporary. Replaced by `new` in 1d.
   - 1d. `new` (see "Decided: `new`" above), in pieces:
     1. The `new` keyword, and the existing uses of `new` as a name
        (static constructors, locals) renamed to `make`.
     2. `new(expr)`. A struct literal operand is built directly in the
        allocation, other values are copied. `&` of a struct literal is an
        error again.
     3. `new(T)`, with T's image or zeroed memory.
2. `_List{T}` in the prelude (`{_data, _len, _cap}`) as an ordinary
   generic struct, with `append` and growth written in luv. Tested as
   `_List{int}` and `*_List{int}`, with no new syntax. Growth doubles,
   starting at 16. This is [D21](D21-generics.md)
   step 8's first half. Done 2026-11-30.

Revised (2026-12-01) for E1. Steps 3 to 6 are phase 1: plain value lists,
which alias their storage when copied, as a C struct would. Phase 2 adds
`own` on top. Nothing in phase 1 depends on `own`, and phase 2 changes no
syntax from phase 1 apart from requiring `move()` and `copy()` where a copy
would duplicate storage. So phase 2 can wait, and the arena and string
steps can come before it or between its pieces.

Phase 1, value lists:

3. `List{T}` without shorthand.
   Done 2026-12-01.
   - 3a. Rename `_List` back to `List`. `list_shadowed.luv` goes back to a
     root `struct List`, which is now an ordinary prelude name being
     shadowed.
   - 3b. Remove `[]T` and `{K}V` from `type()`. `[` in a type is always
     followed by a size. `{` after a type name is only for type arguments.
     The prelude's `join(self, []str parts)` becomes
     `join(self, *List{str} parts)`. Tests that use the shorthand are
     rewritten or deleted: the disabled `list_*.luv` tests, the syntax
     tests for `{K}V`, and `generics.luv`'s `{K}List{V}`. The grammar
     sketch, [D7](D07-keywords.md) and [D21](D21-generics.md) are updated.
4. List literals. Done 2026-12-02.
   - 4a. `[1, 2, 3]` is a `List{int}`. The length is known, so the storage
     is allocated once and the elements stored directly through the
     allocation helper. A literal assigned to a declared `[N]T` still fills
     the array, as now. The way an array literal gets its type from what
     it's assigned to (`Parser.literal_expected`) is generalized for 4b,
     rather than added again for lists. In pieces (2026-12-01):
     1. Checking only. A literal that isn't an array is `List{T}`. T is the
        expected type's argument if a `List` instance is expected, so
        `List{u8} b = [1, 2]` works, and otherwise the first element's
        storage type (`[1u8, 2]` for an explicit one). The other elements
        are checked against T. `[]` with nothing expected stays untyped
        until 4b.
     2. Emission. The skim for a comprehension also counts the elements.
        After the first element gives T, the storage for all of them is
        allocated, and the elements are stored into it. The value is a
        temporary `List{T}` with `_len` and `_cap` both the count.
     3. bench/gen_betterbench.py writes the syntax that 3b left (no `[]T`
        or `{K}V`), so that betterbench parses again. Then the parse
        profile before and after 2's skim, which lexes every list and array
        literal twice. Measured (2026-12-02): +199M instructions (+2.47%)
        on betterbench, where about 5% of the bytes are in list literals,
        and flat on dumbbench. So the skim stops at the first ',' again,
        as before 2, and the allocation's count argument is set at the
        ']' instead (`il_call_set_arg`). That's back to the instructions
        from before 2.
   - 4b. `[]`, and a literal whose elements don't give a type, takes its
     type from what it's assigned to (a declared local, a field, a
     parameter, `Stuff(.xs=[])`). Without one, it's an error.
5. Reading and writing lists. Indexing is either a protocol method or built in,
   because the compiler knows `List`'s layout. That's decided first, along
   with what bounds checks look like ([D26](D26-il.md), "What's likely to
   change" 4).
   Decided (2026-12-02): `len`, indexing and the bounds checks of
   `List`, `Slice`, `MutSlice` and `str` are built in, because the compiler
   already knows their layouts, and a built-in load avoids a call per
   `len` while there's no inliner. A failed bounds check gives no
   information for now: it stops the program with a trap (`ud2` or the
   target's equivalent) so that memory isn't corrupted. Messages and
   source locations wait for a broader debugging design, which `check`
   needs too.
   - 5a. `len(xs)`, which reads `_len`. In pieces: 5a1 for `List`, `Slice`,
     `MutSlice` and `str`; 5a2 a struct's `int $len(self)`, and an error
     for anything else, so that `len` has no unchecked path left. `len`
     auto-dereferences pointers, as `.` does.
   - 5b. `xs[i]` and `xs[i] = v`, with a bounds check against `_len`.
     Decided (2026-12-02):
     - `s[i]` on a `str` is its `i`th byte, a `u8`, as in Go and Odin.
       Rust and Swift don't allow integer indexing of strings, so that a
       character can't be cut or treated as ASCII by accident. That could
       be reconsidered later.
     - A parameter's own bytes are immutable, but memory it points to
       isn't, the same as for a `*T` parameter. So the elements of a
       by-value `List{T}` or `MutSlice{T}` parameter can be assigned,
       because they're behind `_data`, but `append` on a by-value
       `List{T}` parameter is an error, because it changes the header.
       `Slice{T}` is read-only because of its type. A function that
       appends to the caller's list takes a `*List{T}`.
     - Fixed arrays indexed by a non-constant get the same runtime check,
       so the only unchecked indexing is through a pointer, such as
       `xs._data@[i]` in the prelude (5d). A build flag or a local way to skip
       the checks may come with a fast backend.
   - 5c. `for x in xs` ([D33](D33-iteration.md) step 8). The loop variable
     is a copy of each element, as `for` over an array is.
     Decided (2026-12-02): through D33's protocol, with `SliceIter{T}` in
     the prelude, `$iter(self)` on `Slice`, `MutSlice`, and `List`, and
     `$next(*self, *T out)`. This waited for D22's "Which methods can
     modify self". While every `self` was a pointer, a prelude `$iter`
     couldn't be called on a by-value parameter, which is how slices are
     mostly used. A loop built into the compiler for these types is a later
     speed question, for when there's a backend to measure it on.
   - 5d. The same through pointers: `p[i]`, `p[i] = v`, `p[i:j]`, and
     `for x in p` auto-dereference any number of pointers, as `.` and
     `len(p)` do, so `out[i]` doesn't index the pointer.
     Decided (2026-12-02):
     - Indexing a pointer always dereferences it, and indexing a pointer
       to something that can't be indexed is an error. An unchecked index,
       which steps the pointer itself, is `p@[i]`
       ([D18](D18-future-syntax.md)). The two can't share `[`, because a
       generic method's body is parsed again for each instance, with `T`
       replaced. In `List{str}` or `List{List{int}}`, `_data` is a `*str`
       or a `*List{int}`, so `append`'s `self._data[self._len] = x` would
       index the element instead of the storage.
     - A single value is read and written with `*p`, not `p[0]`.
     - A pointer to a fixed array indexes the array, as in Go, so `xs[4]`
       on a `*[5]int` rather than `xs[0][4]`. This settles
       [D37](D37-dereference.md)'s open question.
     - `@[` can be used outside the prelude. It's easy to search for, and
       tests that allocate several elements at once use it.
     - Other languages either have no pointer indexing at all (Go's
       `unsafe.Add`, Rust's `*p.add(i)` and `get_unchecked(i)`), or have a
       separate type for a pointer to many items (Zig's `[*]T`, Odin's
       `[^]T`, Nim's `ptr UncheckedArray[T]`). A separate type would be a
       new kind of type, with its own conversions and rules for
       substitution and mangling, for something that's mostly used in the
       prelude. If `@[` ends up only in a few places in the prelude, it can
       be replaced by a prelude-only builtin such as `_at(p, i)`.

     In pieces: 5d1 `for x in p`. 5d2 the `@[` token, an unchecked index
     alongside `[` on pointers. 5d3 the prelude and tests use `@[` or `*p`,
     and `[` on a pointer to something that can't be indexed is an error.
     5d4 `p[i]` and `p[i:j]` auto-dereference.
   - 5e. `&` of an rvalue as a call argument, with the temporary living
     until the end of the statement, so `total(&squares(10))` works.
     Deferred (2026-12-02) until it's needed.
   - 5f. `for *x in xs`, a pointer to each element. Deferred (2026-12-02)
     until it's needed, which is 9e at the latest.
6. Comprehensions that produce lists ([D21](D21-generics.md) step 9), and
   the `compr_*` tests. In pieces (2026-12-03):
   - 6a. The parts of `for_header` that parse the iterable and begin the
     iteration become helpers, shared with comprehensions. Declaring the
     loop variables stays in each caller. A `for` statement reuses an
     existing local, and a comprehension always declares new ones, which
     shadow outer names, as in Python 3. No change in behaviour.
   - 6b. Checking, with one `for` clause. The loop variables have the
     iterator's types, `if` conditions are checked as conditions, and the
     element is checked against T if a `List{T}` is expected, or else
     gives T by its storage type, as for literals. The result is a
     `List{T}`. Emission is still unsupported.
   - 6c. A comprehension where a fixed array is expected is an error, "A
     comprehension can't fill an array." The `compr_array_*` error tests
     are replaced by one, `compr_simple_array` is deleted, and
     `compr_array_with_capture` produces a `List{int}`.
   - 6d. Emission, with one `for` and no `if`. The element type isn't
     known until the element is parsed after the loops, so the temporary
     is zeroed before the loop as a prelude `_UntypedList` (`*u8 _data`,
     `int _len`, `int _cap`). Every `List{T}` has the same layout, so once
     T is known the same temporary is used as a `List{T}`. Each element is
     appended with `List{T}.append`.
   - 6e. `if` clauses. A false condition goes to the loop's head.
   - 6f. More than one `for` clause is an error (2026-12-03, see
     [D10](D10-comprehensions.md)).
   - 6g. bench/gen_betterbench.py writes some comprehensions without a
     declared type again.

   Tests that print a whole list print each element in a loop instead, with
   a comment to go back to printing the list when printing lists is
   supported. Elements are always added with `append`, since a user
   iterator's length isn't known up front. Reserving the source's length
   before the loop when it has a `len()`, with the allocation's size
   backpatched as a literal's count is, is left until it's measured. It
   still helps with an `if`, which can only shrink the list. The prelude's
   `List` methods that Python programs expect (`pop`, `insert`, `extend`,
   `clear`, `copy`), and `to_list()` on a slice, come after arenas and
   strings, with the other prelude methods. In phase 1 `copy` copies the
   elements' bytes.

Arenas and strings, which don't depend on phase 2:

7. Allocating strings: a builder, `str + str`, and interpolation outside
   `print`. This is the first place a real arena matters. The check for
   growing in place at the top of the arena is what makes a string-building
   loop linear, and a leaking allocator can't do it. So step 8 may come
   first, or alongside.
   Planned (2026-12-03), after step 8. Copying and comparing a runtime
   number of bytes are calls to C's `memcpy` and `memcmp`, declared as
   `foreign` in the prelude, rather than builtins that are only thunks to
   a runtime function, or IL instructions. An instruction would only help
   a backend when the length is a constant, and most lengths here aren't.
   A builtin is for something that needs the type checker (a size or
   alignment from a type) or the context. The runtime is assumed to have a
   way to get the context itself, such as an extern function that reads
   the pinned register, so a runtime function doesn't need the context
   passed to it either.
   - Decided pieces:
     - 7.0. Calls to top-level `foreign` functions are emitted. The symbol
       is the declared name, not mangled. interp.py has a table of the C
       functions it emulates (`memcmp`, and `realloc` and `free` for older
       tests). Aggregate parameters and results are emitted as they are for
       luv functions, and passing them by the C ABI is left to a backend.
       Tests with C code (`WITH_C`) aren't run by interp.py. Foreign methods
       aren't emitted.
     - 7.0b. `_arena_acquire` and `_arena_release` become `foreign`
       declarations in the prelude of the runtime's functions. A foreign
       function's luv name is its C name for now, so user code can call
       `luv_arena_acquire`. A mapping between the two, such as spelling the
       runtime's functions `luv$arena_acquire`, is to be worked out later.
     - 7a. `str ==` and `!=` call the prelude's `str.$==`, which compares
       the lengths, then the bytes with `memcmp`. Other comparisons of `str`s
       aren't emitted.
     - 7a2. `Arena` gets `_exact_next`, the exact end of the last block that
       the runtime allocated or resized, and `_next` is renamed
       `_aligned_next`. `_aligned_next` stays 8-aligned, so the inline fast
       path for `ALLOC` is unchanged and never writes `_exact_next`. A block
       is at the top of its arena when it ends at `_exact_next` and
       `_exact_next` rounded up to 8 is `_aligned_next`. Any allocation
       after the block moves `_aligned_next` past that, so the second half
       of the test fails without `ALLOC` knowing about `_exact_next`.
       `luv_alloc_resize` uses this test for every size, in place of
       rounding the block's end, and sets `_exact_next` whenever it
       allocates or grows. A single unrounded `_next` was
       considered first (2026-12-03), but it would have made `ALLOC`'s fast
       path need an align step for every alignment above 1, rather than only
       above 8. A second, unaligned bump region for strings was also
       considered, but the pieces appended to a string are strings
       themselves, so they'd interrupt growth in either region. Tests mix
       allocations of different sizes and alignments (`u8`, `i32`, `int`,
       and structs) in one arena, check the addresses' alignment with
       `cast u64`, and check that a block grows in place only when it's at the
       top, including the prefix case below.
     - 7a3. The `_alloc_resize` builtin is removed. It was a builtin
       because its size and alignment come from a type, and luv has no
       generic functions. But `sizeof(T)` and `alignof(T)` work in the body
       of a generic method, and so do casts between `*T` and `*u8`, so
       `List._ensure_capacity` calls the runtime's `luv_alloc_resize`
       itself, declared as `foreign` in the prelude:
       ```
       foreign *u8 luv_alloc_resize(*u8 old, i64 old_count, i64 new_count, i64 size,
                                    i64 align, bool fill_if_debug)

       on List{T} def _ensure_capacity(*self, int need):
           ...
           old = cast *u8(self._data)
           data = luv_alloc_resize(old, self._cap, cap, sizeof(T), alignof(T), true)
           self._data = cast *T(data)
       ```
       A `str` uses the same function, with a size and an alignment of 1,
       and `fill_if_debug` false. A `List` owns its storage, so filling its
       old block on a move is a check that catches a copied header
       (`ys = xs`, then `xs.append` moves the storage). A `str` can't be
       filled, by the invariants below. A release runtime ignores the flag.
       This is one of several places that seemed to want generic functions,
       but generic methods turned out to be enough.
     - 7b. A prelude `StrBuilder` (`_data`, `_len`, `_cap`), in three
       pieces (2026-12-03):
       - 7b1. Shrinking with `luv_alloc_resize` lowers the top when the
         block is at the top of the current arena. `_exact_next` becomes
         the block's new end, and `_aligned_next` that rounded up to 8.
         Otherwise the top stays where it is, and the dropped bytes are
         only filled if `fill_if_debug` is set.
       - 7b2. `memcpy` is declared `foreign` in the prelude, next to
         `memcmp`, and `str.$==` returns true when both lengths are 0,
         since `str s` starts as a null pointer with a length of 0. Calling
         C's `memcmp` and `memcpy` with a null pointer and a length of 0 is
         undefined, so the prelude checks for a length of 0 before calling
         them. In practice that only matters for a caller compiled by a C
         compiler, which can assume the pointers aren't null afterwards,
         but the checks are fast paths anyway. A runtime pair that defines
         a length of 0 would only be needed for a backend that emits C.
       - 7b3. `append(*self, str s)` and `finish(*self) str`. `append`
         returns early for an empty `str`. `finish` gives back the
         capacity past the length by shrinking, which lowers the top, so a
         `+=` on the `str` it returns grows in place. It resets the
         builder, so that it can't append over a `str` it has given out.
         Growing and shrinking pass `fill_if_debug` true. Until `finish`,
         the builder is the only thing that refers to its bytes, and the
         bytes that `finish` gives back were never given out, so filling
         them is safe, and catches a builder that was copied, as it does
         for a `List`. `finish` makes its `str` by assigning `_data` and
         `_len`. `str(p, n)` isn't used, so that `str(x)` can be only a
         conversion, as in Python, once there's `$str`. The builder
         grows in the current arena, as a `str` does.
         `StrBuilder` was preferred over `List{u8}` with a `to_str()`,
         since a separate type is the one way to make a `str` from bytes.
       - Later: luv shouldn't rely on the C runtime library, only on its
         own runtime's C code and direct system calls. Until then, calling
         the C runtime's `memcmp` and `memcpy` (or interp.py's emulation of
         them) is fine. They'd become the runtime's own functions, which
         can then define a length of 0 themselves.
     - 7c. Appending numbers and `bool` to a `StrBuilder` (2026-12-03).
       The text for each is written by the runtime, by functions that write
       into a buffer and return the length:
       ```
       foreign i64 luv_format_i64(*u8 dst, i64 v)
       foreign i64 luv_format_u64(*u8 dst, u64 v)
       foreign i64 luv_format_f64(*u8 dst, f64 v)
       foreign i64 luv_format_f32(*u8 dst, f32 v)
       foreign i64 luv_format_bool(*u8 dst, bool v)

       on StrBuilder def _append_f64(*self, f64 v):
           self._ensure_capacity(self._len + 64)
           self._len += luv_format_f64(&self._data@[self._len], v)
       ```
       The longest is 24 bytes (`-2.2250738585072014e-308`), but every type
       reserves 64 so that they're all the same. `finish` gives back what
       isn't used. These are leaf routines, so they're in the runtime (see
       [D32](D32-prelude.md) "The compiler, the prelude, or the runtime"),
       and the C runtime can use zmij for floats
       ([D35](D35-interpolation-formatting.md) "Float formatting"). Floats
       are formatted as `repr()` does, as D35 decided. interp.py emulates
       them with `str()`, `repr()`, and its `f32_str`.
       - Only the 64-bit integers have functions. A narrower signed integer
         is sign-extended to `i64`, and a narrower unsigned one
         zero-extended to `u64`, which gives the same digits. In 7d's
         lowering of interpolation the compiler does that, choosing the
         method from the type. A direct call needs a `cast`, since luv
         doesn't widen implicitly ([D27](D27-numeric-types.md)). `f32`
         has its own function because its shortest digits aren't the
         `f64`'s (`0.1`, not `0.10000000149011612`).
       - The methods start with `_`. Their main caller is 7d, and D35's
         `Writer` or `$str` may replace them as the public way to format
         a value.
       - `print` keeps its own `luv_print_*` functions until 7d3, which
         lowers it as interpolation is lowered (D35 "`print` and a scratch
         arena").
       - 7c1. `_ensure_capacity(need)`, which replaces `_grow` in `List`
         and `StrBuilder`, and checks the capacity itself. `luv_format_i64`
         and `luv_format_u64` in interp.py, with `_append_i64` and
         `_append_u64`. Tests cover 0, negative numbers, the minimum and
         maximum `i64`, the maximum `u64`, a narrower integer cast to 64
         bits, and a number that makes the builder grow.
       - 7c2. The same for `bool`, `f64`, and `f32`. Tests use D35's values
         (`0.1`, `300.0`, `0.0001`, `1e-05`, `1e+16`, `5e-324`, `inf`,
         `-inf`, `nan`, `-0.0`), and for `f32`, `0.1`, `123456789`
         (`1.2345679e+08`), and `16777216` (`1.6777216e+07`). Foreign
         calls with float arguments haven't been run in interp.py yet, so
         that's checked first.
   - The invariants for a `str`'s bytes (2026-12-03):
     - A `str` is a pointer and a length. Its bytes are never written after
       it's made, so copies and slices of a `str` share bytes. Growing a
       `str` in place, for `+=` or a `StrBuilder`, has to keep that true,
       and these rules are what make it safe.
     - No `str` has bytes at or above the top of its arena, which is
       `_exact_next` when the last block is at the top, and `_aligned_next`
       otherwise. The bytes there belong to nothing, and growing in place
       only writes from the top up, so it can't change a byte that any `str`
       can see. Each alias has its own length, so it doesn't see the new
       bytes either.
     - A block grows in place only when it ends exactly at the top, by 7a2's
       test. Comparing the block's end rounded up to 8 with `_aligned_next`
       isn't exact enough. With `s` as `"abc"` at the top, `t = s[0:2]` ends
       at the same rounded address, and `t += "z"` would write over the `c`
       of `s`.
     - Growing by moving leaves the old bytes as they were. Aliases may
       still read them, so they're neither filled nor reused.
     - The top only moves down over bytes that no `str` was given. A shorter
       `str` is a slice, and gives nothing back. `StrBuilder.finish` is the
       one place that lowers the top, from the end of its capacity to the
       end of the `str` it returns. It does that by shrinking its block with
       `luv_alloc_resize`, which lowers `_exact_next` and `_aligned_next`
       when the block is at the top, and otherwise does nothing. The runtime
       can check that the block is at the top, but not that no `str` has the
       bytes being given back. That's the caller's part of shrinking, and
       `StrBuilder` knows it because it never gives out bytes past its
       length. That `str` then ends at the top, so a `+=` on it right after
       grows in place.
     - A `str` always grows in the current arena, so only its top is
       checked. A `str` from another arena, or a literal, is copied into the
       current one. Sticking to the arena that holds the bytes, as lists are
       planned to, was considered (2026-12-03). It would keep `result +=
       piece` in a loop of scratch arenas in the outer arena, but `tmp =
       name + ".txt"` would then put a scratch temporary in the outer arena,
       and making `+` and `+=` differ was too messy. Lists don't stick to
       their arena yet either. So in a loop of scratch arenas, `result +=
       piece` moves `result` into the scratch arena, which is 7g's problem.
     - Worked example, with `s` at the top of the current arena:
       ```
       s = <"abc" at X>    # _exact_next == X+3, _aligned_next == X+8
       t = s               # t is X, 3
       t += "d"            # t ends at the top: writes X+3,
                           # _exact_next = X+4. s is "abc".
       s += "e"            # s ends at X+3, not the top: copies "abc"
                           # to X+8, then "e". _exact_next = X+12,
                           # _aligned_next = X+16. t is "abcd".
       ```
     - 7d. Interpolation and `print`, both built in a `Scratch`, as
       [D35](D35-interpolation-formatting.md) "`print` and a scratch arena"
       decided (2026-12-04). Pieces of other types are "isn't supported
       yet" until `$str` (roadmap item 4 in
       [implementation steps](implementation-steps.md)), which needs only
       the call, not a new lowering.
       - 7d1. The context gets two scratch arenas, which the runtime
         acquires at startup. The arena's state is split out of `Arena`
         into `_ArenaState`, and every switch of the current arena goes
         through an `_ArenaSwitch` guard (the arena to make current, and
         the one to restore), as in D35's "Two scratch arenas". `Arena`
         is an `_ArenaState` and an `_ArenaSwitch`. A prelude `Scratch` (an
         `_ArenaSwitch`, and the scratch arena's `_aligned_next` and
         `_exact_next`), with `$enter` and `$exit` over foreign
         `luv_scratch_begin(*Scratch)` and `luv_scratch_end(*Scratch)`
         around the switch, and `previous()`, which returns an
         `_ArenaSwitch`. `luv_scratch_end` traps if the
         scratch arena isn't current. Tests: allocating in a `Scratch`,
         its reset (the next allocation after the body is at the same
         address), nesting, which alternates between the two arenas, a
         result made in `previous()` that's kept, and a value kept from the
         body, which shows the debug fill.
       - 7d2. `_str_dup(*u8 data, int len) str` in the prelude, and
         interpolation outside `print` lowered to a `Scratch`, a
         `StrBuilder`, `append` and `_append_*` for each piece, and
         `StrBuilder._dup_to_previous(*Scratch)`, a prelude method that
         returns `_str_dup` in `previous()`. A narrower integer is extended to 64
         bits (7c). Tests: each builtin type, an empty interpolation
         result, nesting in an argument of another interpolation, and that
         the result ends at the top of the outer arena, so that a `+=`
         grows in place.
       - 7d3. `print` lowered the same way, adding `"\n"` and ending with
         one `luv_write_stdout(*u8, i64)`. The `luv_print_*` functions are
         removed. The output of the existing tests shouldn't change.
     - 7e. `str + str` and `+=` (2026-12-04). The prelude's `str.$+`
       returns `self` if `other` is empty, and otherwise resizes `self`
       with `luv_alloc_resize` (no fill, since aliases may still read the
       old bytes) and copies `other` after it, so `self` grows in place
       when it ends at the top, by the invariants above. `emit_arith`
       calls it for `str`, and `+=` goes through the same path. Neither
       is folded for constants yet. Tests: empty operands, a loop that
       grows in place, the worked example's aliases, a slice that ends at
       the rounded top, and `h += h`.
       - Anything allocated between two `+=` stops the next one growing
         in place. That includes an interpolation on the right:
         `s += "\(i)"` copies `s` every time, because the interpolation's
         result is at the top, so a loop of them uses quadratic memory. A
         `StrBuilder` is the fix in user code, since its doubling keeps
         the copies linear even when it moves. Lowering `s += "..."` to
         build in a `Scratch` and add to `s` in `previous()` would keep
         `s` at the top, but that's left until it shows up in a
         measurement (2026-12-04).
     - 7f. `join` in prelude luv over `StrBuilder`, replacing the foreign
       method (2026-12-04). It adds up the length first and reserves it,
       so the text is one allocation, and `finish` gives back the rest of
       the capacity, which leaves the result at the top. No parts give
       `""`. Tests: no parts, one part, an empty separator, empty parts,
       and that `+=` on the result grows in place, with the next
       allocation right after it.
     - 7g. Long-lived arenas, with step 8's proposed `use()` (decided
       2026-12-04), since strings are enough to write the loop of scratch
       arenas that keeps some of what it builds:
       ```
       List{str} kept
       with results = Arena():
           for i in range(100):
               with tmp = Scratch():
                   line = "item \(i)"
                   if i % 10 == 0:
                       with results.use():
                           kept.append(line.clone())
           print ", ".join(kept[:])
       ```
       - 7g1. `str.clone()`, a new copy of the bytes in the current arena,
         over `_str_dup`. It's `clone` rather than `copy`, since assigning
         a value is already a copy, and this one always allocates. And
         `str.clone_to_previous(Scratch tmp)`, which is `clone()` in
         `tmp.previous()`, for the common case of keeping one `str` out
         of a `Scratch`. Tests: a clone compares equal with different
         bytes, an empty clone, a clone in the previous arena that
         outlives its `Scratch`, and the debug fill when the clone is left
         out.
       - 7g2. `Arena.use(*self)`, which checks that the arena is acquired
         and returns `_ArenaSwitch(._arena=&self._state)`. `Arena.$enter`
         uses it for its own switch, so an `Arena` makes its switch only by
         constructing it. Tests: the loop above, nested `use()` of the
         arena that's already current, and `use()` after the release,
         which traps. Replaced by `with a:`, in step 8's "Decided
         (2026-12-04, revised)".
       - Left open: the lifetime rule, and lists that grow in the arena
         that holds their storage (step 8's misuse list).
   - Not in step 7: `$str`, `$format` and printing structs and lists,
     format specs and `\(x=)` ([D35](D35-interpolation-formatting.md)),
     iterating a `str` (needs a code point type), `in` (with `Dict`), and
     ordering of `str`s.
8. Real arenas. The arena and context block in the runtime, with their
   layouts known to the compiler, a `CTX` IL operation (a fixed address in
   interp.py), and the allocation helper emitting the bump from the
   context's arena. Growth finds the arena that holds a list's storage by
   address, so a collection stays in the arena it first allocated in. Then
   `with Arena()` and `into a:`, which wait on [D38](D38-defer.md).
   Planned in more detail (2026-12-03), after `with` ([D38](D38-defer.md)
   "Decided"):
   - `CTX` is the instruction for the context register
     ([D26](D26-il.md) "The context register", 2026-11-23). The context
     starts with only the current arena. Other fields (a temporary arena,
     a trap handler, allocation statistics) are added when something needs
     them. Only the compiler and the runtime know its layout.
   - Allocation stays a builtin ("Allocation is a builtin", 2026-11-30).
     In the IL it's one instruction, `ALLOC` (2026-12-03), which the
     backend expands into the inline fast path from the context's arena and
     a call to the runtime for the slow path. Expanding it in the front end
     would make every allocation about 10 lines of IL. `_next` is kept
     8-aligned and sizes are rounded up to 8, so only `align > 8` needs an
     align step.
   - An arena is one reserved range of address space, committed as it's
     used, so a list at the top of its arena can always grow in place, and
     the bump only checks for the committed end. Native arenas reserve
     64 GB. interp.py's reserve 16 MB, since it only runs tests of the
     front end. Arenas come from a free list.
   - `Arena` is a prelude struct. Its `$enter(*self)` takes a range from
     the runtime, and saves the current arena in itself and makes itself
     current. `$exit(*self)` restores the saved arena and gives the
     range back. Both are short prelude methods over builtins that read
     and write the context's arena field.
   - Native arenas could keep their fields in a header at the start of
     their own range, in the first committed page (2026-12-03), so they
     need no separate allocation and their address never changes. An
     `Arena` value would then only be a pointer to its header, which also
     can't go stale when it's copied, and that's relevant to the open
     question of long-lived arenas below. interp.py keeps the fields in the
     `Arena` struct for now.
   - Only that scoped form exists for now (2026-12-03). Allocating into an
     arena that outlives the current `with` is left open, below.
   - A reset arena is filled with a pattern in debug builds. The lifetime
     rule (a value allocated in a `with Arena()` body can't outlive it) is
     left until later.
   - Pieces:
     - 8a. `struct Arena` in the prelude (`_next`, `_end` the committed end,
       `_base`, `_limit` the reserved end, and `_saved`). interp.py gets a
       context in memory holding a `*Arena`, and a default arena that
       reserves 16 MB and commits 64 KB at a time, so tests reach the slow
       path. `luv_alloc_*` bump from the current arena. Nothing changes for
       compiled code.
     - 8b. The `CTX` instruction, in the IL, its printing, and interp.py.
     - 8c. `ALLOC`, which replaces the calls to `luv_alloc_uninit` and
       `luv_alloc_zeroed`. interp.py bumps the current arena directly.
     - 8d. `with Arena():`, over builtins that reserve and release a range
       and read and set the context's arena. A released range is filled
       with a pattern in interp.py.
     - 8e. Entering an `Arena` that's already acquired traps in the
       runtime, and a released `Arena` is zeroed so it can be used again.
       `with a.into():` was written and dropped (see below).
     - 8f. `luv_alloc_resize` grows in place when the block is at the top
       of its arena.
   - Open (2026-12-03): long-lived arenas, which are allocated into from
     inside a scratch `with Arena():`, such as a result that's built in a
     loop of scratch arenas and kept. To be decided when strings or `Dict`
     need it, since real code will show which form is hardest to misuse.
     Every form considered adds a way to get it wrong:
     - `with a.into():` on an `Arena` from `a = Arena()`. That reads as if
       `Arena()` acquires, but acquiring is in `$enter`, and `into()` on
       an `Arena` that wasn't acquired fails only at runtime.
     - `Arena.make()` and `a.release()`, with `with a:` only making `a`
       current, and `with Arena.make_scoped():` for scratch arenas. The
       release is manual, and naming a scoped guard (`with g =
       Arena.make_scoped():` then `with g:`) acquires a second time.
     - Nesting the same arena (`with a:` inside `with a:`) loses the
       outer `with`'s saved arena if it's saved in the `Arena`. It belongs
       to each `with`. One fix is for the compiler to keep `$enter`'s
       result for the `with`, bind it to the name in `with NAME = EXPR:`
       (as Python's `as` does), and pass it to `$exit`. That changes
       what [D38](D38-defer.md)'s named form binds, which is its own risk
       of misuse.
     - `$enter` acquiring only an `Arena` that isn't acquired yet. Using
       `with a:` twice on a forgotten `a = Arena()` silently gives two
       scratch arenas.
     - Decided (2026-12-04, done in 7g2, replaced by "Decided (2026-12-04,
       revised)" below): `with a.use():`, which returns an `_ArenaSwitch` guard that makes `a`
       current for its body. It's the same guard as `Scratch.previous()`
       (7d1). The arena it restores is in the guard, so nesting is safe,
       and `a` is acquired by the [D38](D38-defer.md) named form, so the
       release isn't manual:
       ```
       with results = Arena():
           for line in lines:
               with tmp = Scratch():
                   item = parse(line)
                   with results.use():
                       kept.append(item.clone())
       ```
       `use()` on an `Arena` that was never acquired, or was released,
       traps, since releasing zeroes it. An `Arena` that a struct owns
       would still need a manual acquire and release.
     - Ways to misuse these, to revisit (2026-12-04, updated for the
       revised form). The first four are
       one mistake, an allocation made while an inner arena is current and
       kept after its body, and none of them trap. The debug fill shows
       them when the value is read:
       - Returning a value that was built in the body.
       - `result += piece` on an outer variable inside a scratch body.
         `+=` makes the new `str` in the scratch arena. This is the easiest
         to write without noticing.
       - `kept.append(x)` on an outer `List` in a scratch body. Its
         storage moves into the scratch arena when it grows, so this can
         pass small tests.
       - `kept.append(x)` in `with results:`, where `x` is a `str` from the scratch
         arena. The header is in the right arena, but the bytes aren't, and
         `x.clone()` was needed. This is the hardest one to see.
       - Allocating inside a `print` or an interpolation for something
         other than the text, such as `print resize(b, 5, 30) == b`, or
         `"\(count_after_adding(xs, 1))"`, which appends to an outer
         list. The expression runs in a scratch arena, so the allocation
         is freed at the end (D35). For the same reason,
         `print _arena_get_current() == a._state` inside `with a:` is
         false, since the scratch arena is current when it's evaluated.
       - Using an arena after its release. Releasing it again, or
         allocating from it, traps until another arena reuses its range.
         After that, a stale handle allocates from the other arena.
       - Releasing an arena that a `with` made current while another arena
         is current, such as `a.release()` inside `with a:` then `with b:`.
         It isn't caught at the release, and the next allocation from `a`
         after `b`'s body traps.
       - Copying an `Arena` value is harmless, since it's a pointer to the
         header at the start of the arena's range.
       - These are checked: `with` or `release()` on a zeroed `Arena`,
         `release()` of the current arena, and `release()` of a scratch
         arena.
       - Possible fixes, for the lifetime rule later: an error for
         assigning to a variable declared outside an arena's body, unless
         it's in a `with` of an arena that was named before it (which also
         rejects safe slices of outer `str`s), and lists that grow in the
         arena that holds their storage, as this step first said.
   - Decided (2026-12-04, revised), and done in
     [implementation-steps](implementation-steps.md) "Arenas and `with`,
     revised": `with` on an arena only activates it,
     and its lifetime is separate. This replaces `use()` (7g2) and the
     forms above. An `Arena` value has had three jobs: a recipe for making
     an arena (`Arena()`), the arena itself (its state), and one `with`'s
     record of the arena to restore. Nested `with a:`, `use()` on an `Arena`
     that wasn't acquired, and copying an `Arena` all go wrong because one
     struct holds all three. Splitting them:
     - `with a:` makes the arena `a` current for the body, and makes the
       arena that was current before it current again at the end. It
       doesn't create or release `a`. Nested `with a:` is a switch to the
       arena that's already current, and costs nothing.
     - `Arena.new()` creates an arena, and `a.release()` releases it. This
       is for an arena with an owner, such as a struct that keeps results
       in it and releases it when it's done. The release is manual, since
       luv has no `defer` ([D38](D38-defer.md)).
     - `Arena.new_scoped()` returns a manager whose `$enter` creates an
       arena, activates it, and returns it, and whose `$exit` deactivates
       and releases it. R is the arena, so the arena that was current
       before is saved in the manager, which is a new temporary for each
       `with`. This is for an arena that lives for one block:
       ```
       with Arena.new_scoped() as results:
           for line in lines:
               with Arena.scratch():
                   item = parse(line)
                   with results:
                       kept.append(item.clone())
       ```
     - An `Arena` is an opaque handle, a pointer to the arena's state. The
       state is in a header at the start of the arena's own range, in
       interp.py as well as natively, so `luv_arena_new()` returns the
       pointer. Copying an `Arena` is then harmless, which takes that entry
       off the misuse list.
     - Each `with a:` keeps its own record of the arena to restore. It can't
       be in the arena, which is shared, or in `a`, which nesting would
       overwrite. It's the value `$enter` returns, which
       [D38](D38-defer.md)'s amendment keeps in the `with` and
       passes to `$exit`. The same amendment replaces `with NAME = EXPR:`
       with `with EXPR as NAME:`, binding `NAME` to that value, so that
       `results` above is the arena and not the manager. For `with a:`, R
       is the arena to restore, a `*_ArenaState`, since `$enter` can't
       return its own type by value. So `with a as x:` binds the previous
       arena, not `a`. An error for it would be better, if there's a
       reasonable way to say it.
     - `a.release()` while `a` is current traps. There's no count of open
       `with`s, which would cost an update of the header on every `with`,
       so a release while a `with a:` is open and another arena is current
       isn't caught (the misuse list above). Using an arena after its release is the same mistake as using
       any value after its arena is gone. Release fills the header, so
       releasing or allocating from it again traps (step 4 of "Arenas and
       `with`, revised" in [implementation-steps](implementation-steps.md)).
       That only lasts until another arena reuses the range, after which a
       stale handle points at a live header and allocates from the other
       arena without a trap.
     - `Arena()` shouldn't be writable, since an `Arena` only comes from
       `new()`, `new_scoped()`, or `scratch()`. That needs a way to define an opaque
       type: a distinct type with the same representation as another, whose
       values can't be made or looked into outside the module that defines
       it, as the compiler does for `TypeId` in C. A `type` top-level
       declaration is one possibility, to be designed separately. Until
       then, `Arena()` is a null handle, and using it traps.
     - `Arena.scratch()` returns a manager for a temporary arena, one of
       the context's two scratch arenas, as `Scratch()` did. It's a
       function rather than a struct literal, so that it's written as the
       other two are, and so that the manager's type can be `_` prefixed
       and later opaque. A zeroed manager used outside a `with` would be
       meaningless. The saved top and the arena to restore are in the
       manager, which is a new temporary for each `with`. R is the scratch
       arena, an `Arena`, as it is the new arena for `new_scoped()`, so
       `with tmp:` inside another `with` is the same activation as any
       `with a:`. `release()` on a scratch arena traps, since the context
       owns it. To keep something past the `with`, the arena to keep it in
       is named before it: `keep = Arena.current()`, then
       `s.clone_to(keep)` or `with keep:` in the body. `clone_to(Arena)`
       replaces `clone_to_previous()`, and `_ArenaSwitch` and `Scratch` are
       gone. Interpolation's lowering enters an `_ScratchScope`, and copies
       the result to the arena that the manager restores with
       `StrBuilder._dup_out_of`. The scratch arena is picked in
       `$enter`, so a manager that's made before it's entered still
       gets one that isn't current. `new_scoped()` also makes its arena in
       `$enter`, so a manager that's never entered doesn't leak one.
     - Names: `Arena.new()`, `Arena.new_scoped()`, and `Arena.scratch()`. A
       scratch arena isn't a separate concept, just a temporary arena.
       `new` was a keyword, so it couldn't be a method name ("Expected
       function name, found 'new'."). It became a builtin name like `len`
       and `range`, since names after `.` are looked up as methods, and
       `new(x)` keeps working where `new` isn't shadowed. That was its own
       piece, before the arena work.

Phase 2, `own`, is prototyped as item 6 in
[implementation steps](implementation-steps.md) (2026-12-06), where 9a–9g
are 6a–6h, with 5f as 6e:

9. Owning types and the copy check.
   - 9a. `own` on pointer fields, and the owning flag on struct, array and
     instance types, computed with the layout. `List._data` becomes
     `own *T`. No checks yet, so nothing changes visibly. Unit tests or an
     error for `own` on a field that isn't a pointer.
   - 9b. `move(x)`: the builtin, emitted as a copy and a `ZERO` of the
     source for owning types, and a plain copy for others. "move() needs an
     assignable value."
   - 9c. The copy check at each place in "What counts as a copy", one kind
     of place per piece if that's easier to review (assignment and
     declaration, arguments, returns, literal elements, `new`). Rvalues,
     `return local` and `return param` are allowed. Phase 1 tests and the
     prelude are changed to use `move()` in the same pieces.
   - 9d. `copy(x)` and `$copy`, with `List.$copy` in the prelude
     replacing the byte copy from step 6. "X can't be copied, because it
     has no $copy."
   - 9e. Loop variables over owning elements are an error, so `for *x in
     xs` (5f) is needed by here. Captures of owning locals are an error.
   - 9f. `swap` and `_relocate`, and `List.pop(i)` and `insert(i, x)`
     rewritten to use them.
   - 9g. A note on errors inside a generic instance saying where the
     instance came from, if 9c's errors in prelude code are hard to follow
     without one.
10. `Dict{K, V}` in the prelude as a value, with literals, indexing, `in`
    and iteration. It comes after 9c, because a copied dict header corrupts
    the table rather than only going stale (see "Dicts" in "Value lists
    and dicts"). If dicts are wanted sooner, they can come in phase 1 with
    that accepted, and the check added in 9c covers them like lists.
11. Implicit moves out of locals and parameters, with the moved-local
    error. Optional, and only if `move()` turns out to be too noisy.
12. Debug checks: poisoning the old block on growth (ASan's manual
    poisoning, as interp.py's fill does), or generation numbers in debug
    builds. These go with the arenas and the debug tooling.
13. A design note on compiler and runtime memory, for when the compiler and
    a luv program share a process (JIT). The compiler's arenas
    ([D16](D16-errors.md)) and the runtime's could share an implementation.
    Not needed until the JIT is closer.

Step 5 needs the decision on indexing and bounds checks. Step 4b needs
expected types for literals, which comprehensions in step 6 can share.

Slices were adopted (2026-12-02), so a step comes before 5, and steps 5
and 6 change, without renumbering the rest.

- S. Slices, in pieces:
  1. `Slice{T}` and `MutSlice{T}` in the prelude, used through their fields
     only.
  2. Checking `a[i:j]`: on a fixed array, a `List{T}`, a `Slice{T}` or a
     `MutSlice{T}` it's a `Slice{T}`. The bounds must be integers.
  3. Constant bounds on fixed arrays are checked at compile time.
  4. Emission: a temporary `Slice{T}` of `_data + i` and `j - i`, with a
     left out end being the length. Runtime checks come with 5b's bounds
     checks. In pieces: 4a fixed arrays, 4b `List`, `Slice` and
     `MutSlice`, 4c `str`. A `str` slice's bounds are byte offsets, and can
     cut a UTF-8 sequence, as in Go (2026-12-02). Walking code points is
     left to iteration.
  5. `&a[i:j]` is a `MutSlice{T}`, with the errors in "Making slices".
     Revised (2026-12-10): it's `a![i:j]`.
     The layouts are the same, so it only changes the type.
  6. `join` takes `Slice{str}`.

  The bounds follow Go (2026-12-02): `0 <= i <= j <= len`, and anything
  else is an error. There are no negative indexes and no clamping.
  Python's slices accept a superset, so they could be added later without
  changing what valid slices mean. Negative constant bounds, probably with
  a marker that the negative is intended like D's `$`, are the likeliest
  extension, for dropping the last element. `list_slicing.luv` is
  rewritten for Go's bounds.
- 5a to 5c are built for slices first. `List{T}` and fixed arrays get them
  through conversion, or through one-line forwarding methods. `for` over a
  fixed array, which works now, may move onto the same path.
- 5e (`&` of an rvalue) is needed less, because read-only callers take a
  slice. 5d (auto-dereference) covers `*Slice{T}` and `*MutSlice{T}` as
  well as `*List{T}`, which slices make more common (see "Pointers to
  slices").
- Implicit conversion for call arguments, if wanted, comes after 5, once
  the explicit form has been used.
- Step 6's comprehensions take any slice as their source, and always
  produce a `List`. The `compr_array_*` tests are rewritten or deleted.
- `to_list()` on a slice (or a `List{T}` constructor from one) joins the
  other prelude methods after arenas and strings. `copy()` of a slice is
  another slice of the same storage (E1's `copy` returns the same type), so
  a new list needs the named operation.

### Things the leaking version could hide

None of these make the leaking version harder to write. They're about
choosing interfaces now that don't rule out arenas later.

- **Growth.** If `_List.append` used `realloc`, or allocated, copied and
  freed, it would need rewriting for arenas. Growth instead goes through
  its own builtin, `_alloc_resize`. For now growing allocates and copies,
  and shrinking returns the same block. With arenas it first checks whether
  the block is at the top of the arena, and if it is, it grows or shrinks
  in place by moving the top. A shrink that isn't at the top leaves the tail
  as garbage until the reset. The string builder (step 7) uses the same
  function, so it gets in-place growth, and can give back an
  over-reservation when it's finished. Nothing in the prelude calls `free`
  or `realloc`.
- **Zeroing.** Decided 2026-11-30: `_alloc_uninit` returns uninitialized
  memory, and the compiler initializes everything it allocates, which it
  does anyway. Struct literals store every field from the arguments or the
  defaults, and list literals, comprehensions and `append` store every
  element before it can be read. Arenas that guarantee zeros would write
  most allocations twice. `_alloc_zeroed` is for the things that need zeros
  (a dict's slots, resizing a list). For now it's `_alloc_uninit` and a
  fill. An arena could skip the fill for memory above its high-water mark,
  which is still zero from the OS, but that's an optimization for later.
  interp.py's memory is a `bytearray` that's extended with zeros, so its
  allocator fills each new block with a pattern, so that code relying on
  zeros fails immediately.
- **Alignment.** `malloc` doesn't need it and a bump allocator does, so
  the runtime is passed an alignment from step 1, even though interp.py
  does little with it.
- **Allocation in the runtime.** Foreign runtime functions that return new
  memory (`on str foreign str join` in the prelude, until 7f) have to
  allocate in the caller's current arena, not with `malloc`. They call `luv_alloc_uninit`
  or `luv_alloc_zeroed`, which take, or will take, the context, from the
  start.
- **Allocation sites in the compiler.** `new(...)`, list literals and
  comprehensions emit their allocation through one helper. Turning
  allocation into an inline bump from `CTX`, and the lifetime rule's roots
  for allocated values, then both change in one place.
- **Static storage.** If a global list literal becomes a constant image
  ([D34](D34-constant-data.md)), its storage is in the output's data and
  was never allocated. Growth by allocating and copying works for it,
  because it's never at the top of an arena. `realloc` wouldn't.
