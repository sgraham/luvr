# D45 Dict

Written 2026-12-07, before starting `Dict{K, V}` (item 7 in
[implementation steps](implementation-steps.md), [D23](D23-arrays-lists.md)
step 10). Most of it was discussed and agreed in chat, and the open
questions are at the end.

`Dict` is before a backend because of what it needs from the front end:
`==` and hashing of a type parameter in an instance's body, indexing a user
type, what a missing key does, two loop variables, and typed `{k: v}`
literals. The table itself only needs to be good enough to exercise those.
It isn't meant to be the best possible dict.

## What already works

- `==` on a type parameter. An instance's body is parsed with its type
  arguments, so `self.v == x` in `Box{T}` is `str.__eq__` for `Box{str}` and
  an integer compare for `Box{int}`.
- Two loop variables. `for k, v in d` only needs an iterator whose
  `__next__` has two out parameters. One variable is the existing error,
  "The loop has 1 variable, but DictIter{str, int}.__next__ gives 2.", so
  `for k in d` isn't supported. Keys alone could be a `d.keys()` iterator
  later.
- `len(d)` through `__len__`.
- `in` and `not in` parse and are typed as `bool`, but aren't emitted.
- `{k: v, ...}` parses, but isn't checked or emitted.

## Indexing: lookup or insert

`d[k]` calls one protocol method that returns a pointer to the value,
inserting the key with a zero value if it's missing, as C++'s `operator[]`
does:

```
on Dict{K, V} def *V __index__(*self, K key):
```

Reads, writes, `d[k] += 1` and `groups[k].append(w)` all go through it, and
the result is an lvalue like a `List` element. The parser sees `d[k]` before
it knows whether it's read or written, so one method avoids having to delay
the choice until the next token. The alternative, a read that traps on a
missing key as Python's does, would need an ExpDesc kind that's resolved
when it's used, and a separate `setdefault` for the defaultdict case.

Performance is the same either way for reading a key that's there (one
probe) and for `d[k] = v` (one find-or-insert). `d[k] += 1` is one probe
here, and would be two with a separate get and set.

Consequences:

- Reading a missing key inserts it. A loop that reads many keys that aren't
  there fills the dict with zero values. `k in d` and `d.get(k, default)`
  read without inserting.
- A zero value has to be a valid value. A zero `List{int}` is an empty list,
  so `Dict{str, List{int}} groups` and `groups[k].append(v)` behave like
  Python's `defaultdict(list)`.
- `__index__` takes `*self`, so indexing a dict that can't be modified, such
  as a `Dict` parameter, is the existing error for modifying it. Reading one
  is `get` or `in`.
- Indexing arrays, `List`, `Slice`, `MutSlice`, pointers and `str` stays in
  the compiler, with its bounds checks and slicing. `__index__` is only
  looked up on other structs. Slicing a type with `__index__` is an error.
- The name is a dunder (decided 2026-12-07). [D44](D44-protocol-methods.md)
  is separate, and may rename every protocol method later.
- It's a requirement on every type with `__index__`: the pointer it returns
  has to stay valid while other elements are added, or `d[a] = d[b]` writes
  through a stale pointer. Someone writing their own hash table has to know
  that, and it goes in `__index__`'s documentation. A container that can't
  keep elements in place can use methods instead of `__index__`.

## Entries that don't move

`__index__` returns a pointer into the table. In a table that stores entries
in its slots, the next insert can grow the table and move every entry, which
leaves that pointer dangling. With one pass, `d[a] = d[b]` computes the
address for `d[a]` before evaluating `d[b]`, and `d[b]` may insert and grow.
`d[a] += d[b]` and `d[a].append(d[b])` have the same problem. Delaying the
`__index__` call until the value is used (as Lua's `VINDEXED` delays a table
store) fixes plain assignment, but needs a second probe for `+=`, the same
delay for a method's self, and still doesn't cover `d[a][b] = d[c]`.

So the entries never move. The table is in two parts:

- **Entries**, `{u64 hash, K key, V value}`, numbered in the order they're
  inserted, in a segment array: a fixed number of segment pointers in the
  header, where segment i holds `B << i` entries. Growing allocates one more
  segment and never moves or frees the others. Entry n is in segment
  `s = log2((n >> log2(B)) + 1)`, at offset `n - (B << s) + B`, which is a
  `clz` and a few shifts, with no extra load. B is 64, as in
  Hooper's segment array. Entry numbers are `u32`, and B segments hold
  `B·(2ⁿ - 1)` entries, so 26 segments are enough.
- **The index**, an array of `u32` slots, a power of two in size, holding 0
  for empty or an entry number plus 1. Linear probing. When the count passes
  2/3 of the slots, a new index twice the size is filled from every entry's
  stored hash. No key is hashed again and no entry moves.

The header (the count, the mask, the segment pointers) and the index are
one block, with the index after the header. A `Dict` value is a pointer to
that block, `own *_DictTable`, which is null until the first insert.
Growing the index allocates a new block, copies the header into it, and
fills the new index. The old block is left in its arena, as a `List`'s old
storage is. Only the `Dict` value points at the block, so moving it is
fine. Only the entries have to stay where they are.

The pointer isn't Java's reference model: the copy check, `move()` and
`copy()` apply to `Dict` as they do to `List`, so two `Dict` values never
share a block. It's only how the value is laid out, as Go's map value is a
pointer to its header. It doesn't cost an extra load either. With the
header inline in the `Dict` value, a probe loads the index pointer from the
header, then a slot, then an entry. With the block, it loads the block
pointer from the `Dict` value, then a slot, then an entry. The header is
only 8 bytes, rather than about 230 bytes with 26 segment pointers inline,
which every `move(d)` would copy, and a `List{Dict{...}}` would have as an
element.

Lookup: `h = hash(k)`, then from slot `h & mask`, load each slot until an
empty one. For each entry number, compare the stored hash, and if it's
equal, the key.

`__index__`: look up the key, and return `&entry.value` if it's found.
Otherwise the new entry is number `count`, in a new zeroed segment if it's
the first in one. Write its hash and key, put its number in the empty slot
the lookup ended on, add one to the count, grow the index if it's past the
limit, and return the new entry's value. Growing the index doesn't touch
the entry, so the pointer is still good.

`d[a] = d[b]` with a 2-entry dict and a 4-slot index:

1. `d[a]` is missing. It becomes entry 2 in segment 0, the count goes to 3,
   which passes 2/3 of 4, so the index grows to 8 slots. The address of
   entry 2's value is kept.
2. `d[b]` is missing. It becomes entry 3 in segment 0, and its zero value is
   loaded.
3. The store writes entry 2's value, which hasn't moved.

`move(d)` copies only the header, so pointers to elements also survive a
move.

Costs, compared to entries in the slots: one more dependent load per probe
(the slot, then the entry), and a `clz`. The first insert allocates 64
entries, which is a lot for a dict that only ever holds a few.

Iteration walks the segments in order, without computing a segment per
entry. The order isn't specified. It's insertion order as long as nothing
is deleted, but nothing should depend on that. Tests that print a dict's
contents sort them first, with an insertion sort written in the test, since
`List` has no `sort` yet.

### Deletion is later

Nothing needs it yet. When it's added, the index slot becomes a tombstone,
and the entry is marked dead and put on a free list for later inserts. The
index can always be rebuilt (at the same size or smaller) to drop
tombstones, so lookups stay fast. Dead entries can't be compacted, since
that moves them, so memory never shrinks below the most the dict has held,
and iteration walks every entry up to that, live or dead. A dict filled to
a million entries and emptied to one still iterates over a million. That's
accepted. A pointer to a deleted entry dangles, as a pointer to a removed
list element does.

## Hashing

`hash(x)` is a builtin, as `copy(x)` and `len(x)` are:

- Integers and `bool` are widened to `u64` and passed to a plain prelude
  function, `def u64 _hash_int(u64 x)`, which multiplies by
  `0x9E3779B97F4A7C15` and returns `h ^ (h >> 32)`. The xor is there
  because the index takes the low bits, which a multiply alone leaves weak.
  Methods on builtin receivers other than `str` aren't recorded, and nine
  integer types would each need a method, so the compiler does the dispatch.
  If builtin receivers get methods later, this can become
  `on int def __hash__` without Dict changing.
- Any other type calls its `__hash__`. `str.__hash__` is in the prelude.
- Floats and pointers are errors for now ("X has no __hash__.").

The `str` hash is FNV-1a to start, which goes a byte at a time and is fine
for short keys. Faster ones (wyhash, rapidhash) need a 64×64→128-bit
multiply, which luv can't write, so they'd be in the runtime.

Struct keys need `__eq__` and `__hash__` on user types. `__hash__` on a
user struct already works through `hash()`. `==` on structs isn't supported
yet, so struct keys are piece 8.5.

## Where the table lives

The interpreter in `misc/interp.py` is the runtime for now, and a C runtime
comes with the backend. Foreign `luv_*` functions already work this way
(`luv_alloc_resize`, the arenas, formatting). The table doesn't have to be
written in luv.

**A. All in the prelude.** `Dict{K, V}`, its entries, the segments and the
index in luv, with one new foreign, `luv_clz64`. Once there's a backend,
hashing, probing and comparing are all luv code and can be inlined. The
cost is the most luv code: `u32` slot arrays through pointers, the segment
arithmetic, and growth, all reviewed as luv, and all of it in every
instance.

**B. Storage in the runtime, keys in the prelude.** The runtime keeps the
segments and the index, and knows only an entry's size and alignment, and
that the hash is its first 8 bytes. The prelude does everything that
depends on K and V: hashing, comparing keys, and copying or moving keys and
values in and out. Something like:

```
# The start of the runtime's block. The rest of the header and the index
# follow it, and only the runtime reads them.
struct _DictTable:
    i64 count

struct Dict{K, V}:
    own *_DictTable _t

# Returns the next entry whose hash is hash, or null. *cursor is the number
# of slots already probed. t can be null.
foreign *u8 luv_dict_find(*_DictTable t, u64 hash, *i64 cursor, i64 size)
# Appends a zeroed entry with hash, puts it in the index and returns it.
# *t is replaced when the index grows, and allocated if it's null.
foreign *u8 luv_dict_insert(**_DictTable t, u64 hash, i64 size, i64 align)
# Returns the next entry after *cursor in iteration order, or null.
foreign *u8 luv_dict_next(*_DictTable t, *u64 cursor, i64 size, i64 align)

struct _DictEntry{K, V}:
    u64 _hash
    K _key
    V _value

on Dict{K, V} def *V __index__(*self, K key):
    h = hash(key)
    i64 cursor = 0
    for:
        e = cast *_DictEntry{K, V}(luv_dict_find(self._t, h, &cursor, size))
        if e == null:
            break
        if e._key == key:
            return &e._value
    e = cast *_DictEntry{K, V}(luv_dict_insert(&self._t, h,
                                sizeof(_DictEntry{K, V}), alignof(...)))
    e._key = move(key)
    return &e._value
```

A full 64-bit hash match is rare without the keys being equal, so the
cursor loop almost always runs once. The prelude part is small and is the
part that exercises the front end. The bit work is in Python now and in C
later, where it's easier to write and review, and `str.__hash__` can call
a fast hash in the runtime. The costs: two implementations of the table
(interp.py and C), a foreign call per lookup that a backend can't inline,
and the start of `_DictTable` has to match on both sides.

**C. All in the runtime.** The runtime would also hash and compare keys,
knowing a kind for each (bytes of a size, or `str`), and struct keys would
need the runtime to call luv functions. Calls from a foreign function back
into luv don't exist, and the prelude would barely be used. Not proposed.

**Decided (2026-12-07): B**, since the luv side is the part that matters
for the front end, and the table is simpler to write outside it. A can still replace it later
without changing any luv code that uses `Dict`.

## Other parts

- **`in`** calls `__contains__(self, T x) bool`, with `x in y` calling it on
  `y`. `Dict.__contains__` looks up without inserting. `List`, `Slice`,
  `MutSlice`, `Range` and `str` (substring) get one in the prelude too,
  and arrays are sliced first as `for` does. That lets the five `in` tests
  that `luv il` can't run yet (`list_in`, `array_in`, `range_in`,
  `list_in_str`, `array_in_str`) run.
- **`get`**: `on Dict{K, V} def V get(self, K key, V default)`. For values
  that own storage, such as `Dict{str, List{int}}`, it returns a `copy()`.
  A read that neither inserts nor copies would return a nullable `*V`
  (`find`, a short loop over `luv_dict_find`). It's left until something
  needs it (decided 2026-12-07), and what it does in edge cases can change
  then.
- **Literals.** `{k: v, ...}` is typed from the expected type, as list
  literals are ([D34](D34-constant-data.md)), and otherwise from its first
  pair. It's emitted as a zeroed temporary `Dict` and an `__index__` store
  per pair. `{}` needs an expected type. The existing todo tests' messages
  are reworded to state what's wrong, without the chatty parts.
- **Printing**: `Dict.__str__`, as `{k: v, ...}` with `str`s quoted, as
  `List.__str__` shows its elements.
- **Ownership**: `_t` is `own`, so a copy is the existing error, and `Dict.__copy__` copies every key and value into a new
  table.
- **Dict comprehensions** are later, as before.

## Pieces

Each one is a crit review. Error tests are added one at a time.

1. Hashing. Done 2026-12-07 as 1a (`_range`, and then `_hash_int`, recorded
   as they're declared in the prelude, so that the prelude can call `range()`
   and `hash()` anywhere), 1b (`hash(x)` for integers), 1c (`str.__hash__`,
   and `hash()` calling `__hash__`), and 1d (`__hash__`'s signature).
2. Done 2026-12-07. The table: `_DictTable`, `_DictEntry`, `Dict`, and the runtime's find and
   insert (B), in pieces: 2a (`__index__`, with a fixed 16-slot index,
   tested by calling `__index__` as a method), 2b (growing the index, with a
   test that inserts a few hundred keys), 2c (`get`, sharing `_find` with
   `__index__`), and 2d (`__len__`).
3. `in` through `__contains__`, with `Dict.__contains__`. Done 2026-12-07.
4. `d[k]` through `__index__` on a user struct, then
   `dict_subscript_wrong_type` and `dict_wrong_value_type`, one at a time.
   Done 2026-12-07 as 4a (`d[k]`), 4b (dereferencing pointers for `d[k]`
   and `in`), 4c (`__index__`'s signature), 4d, and 4e.
5. Iteration: `__iter__` and `DictIter`, enabling `dict_iterate` and
   `dict_iter_break` with their output sorted. Done 2026-12-07 as 5a
   (`luv_dict_next`, `DictIter`, and `__iter__`), 5b (the two tests,
   rewritten without literals), and 5c (`dict_iterate_only_one_iter`).
6. Literals, then the four literal error tests one at a time (key
   mismatch, value mismatch, `{}` with no type, `{}` with the wrong type). Done 2026-12-08 as 6a
   (declared type), 6b (inferred from the first pair), and 6c-6f (tests).
7. `Dict.__str__`, enabling `dict_literal` and `dict_simple`. Done 2026-12-08.
   It reads entries in place with `luv_dict_next`, so values that own
   storage can be printed. The two tests expect the current insertion order,
   which is fine until the hash or table changes.
8. `own` on `_t`, and `Dict.__copy__`. Done 2026-12-08 as 8a (`own`) and
   8b (`__copy__`, adding each entry with its stored hash).
8.5. Struct keys (2026-12-08). `==` and `!=` on structs call `__eq__`, then
   `__eq__`'s signature, and a struct with no `__eq__` is an error ("X has no
   __eq__."), as a missing `__str__` is. No `__eq__` is generated. Then a
   dict test with a struct key that has `__eq__` and `__hash__`.
   Done 2026-12-08 as 8.5a (`==`/`!=` call `__eq__`), 8.5f (str's `==`
   through the same path), 8.5b (no `__eq__`), 8.5c (`__eq__(self, X other)`
   returning bool), 8.5d (`dict_struct_key`), and 8.5e ("Can't order X." for
   `<`, `<=`, `>`, and `>=` on structs and str, until `__lt__` is added for
   `List.sort`).
9. `__contains__` for `List`, then arrays, then `Range`, then `str`, each
   enabling its `*_in` test. Last, so that the pieces before it are only
   about `Dict` (2026-12-07).
   Done 2026-12-08 as 9a (`Slice.__contains__`, with `List` and `MutSlice`
   through `self[:]`), 9b (arrays sliced first, as `for` does), 9c
   (`Range.__contains__`, with unsigned distances), and 9d
   (`str.__contains__`, a substring search). `str_in_str` stays disabled
   until a str can be iterated.

`dict_collect_and_join` also needs `List.sort`, so it stays disabled.

## Later

- No index for small dicts. Up to about 8 entries, scanning the stored
  hashes is likely faster than probing, and a dict that small wouldn't
  allocate an index. It's only in the runtime, so no luv code changes.
- Smaller first segments for small dicts, which needs the segment formula
  to change.
- `find`, deletion, and dict comprehensions, as above.
- Iterating a dict whose values own storage. `for k, v in d` is the copy
  error from `DictIter.__next__`, as `for row in grid` is for a `List` of
  lists. `for *k, v in d` would make the key a pointer too, and writing
  through it would change the key without moving its index slot. A `*` on
  each loop variable (`for k, *v in d`) is the grammar that was intended
  (2026-12-07). It wasn't noticed sooner, since a dict is the first iterable
  with two loop variables. So `__iter_ptr__` has to be rethought, as its
  `__next__` would need to say which of its outputs are pointers. Until
  then, `for k in d.keys():` with `d[k]` would work, at the cost of a second
  lookup.
- Better errors for a mismatched operand of `in` and a mismatched key in
  `d[k]`. Both reuse the call argument's "Argument 1 is X, but the parameter
  is Y.", which reads poorly where there's no visible argument list, and
  worse for an untyped constant ("Argument 1 is an integer constant, ...").
