# Lesson 6: Which slots are promoted

Lesson 5 promoted every slot in its examples. Real functions have slots
that have to stay in memory, and this lesson is about telling them apart.
It's short, because the rule is simple. The interesting part is why.

## The rule

A slot is promoted when:

1. It holds one scalar (`i32`, `i64`, `f32`, or `f64`), not a struct or an
   array.
2. Its address is only ever used as the address of a `LOAD` or `STORE` of
   that type, and for nothing else.

If either fails, the slot stays a slot. Its `SLOT`, `LOAD`, and `STORE`
instructions are copied as they are, and the code generator gives it a
place in the frame.

Narrow locals (`u8`, `i16`, and so on) aren't an exception. luv keeps them
in `i32` slots, and the front end puts the extension in when the value is
assigned (`ZEXT8 i32`, `SEXT16 i32`), so their slots are `i32` like any
other.

## An example of each

```
struct Point:
    int x
    int y

def int bump(*int p):
    *p += 1
    return *p

def int kinds(int n):
    count = n
    bump(&count)
    Point pt
    pt.x = n
    pt.y = 2
    [4]int arr
    arr[1] = n
    total = 0
    total += pt.x + pt.y + arr[1]
    return total + count
```

`ssa.py --trace` says, before walking anything:

```
  promoting $3 total
  not promoting $0 count: its address is used by CALL
  not promoting $1 pt: it's an aggregate
  not promoting $2 arr: it's an aggregate
```

The raw IL for the uses of `count`:

```
  ;     count = n
  %2 = SLOT $0
  STORE i64 %1 %2
  ;     bump(&count)
  %4 = SLOT $0
  %5 = CALL i64 @bump %4
  ...
  ;     return total + count
  %38 = SLOT $0
  %39 = LOAD i64 %38
```

`%4`, the address of `count`, is an operand of the `CALL`. That's not the
address of a `LOAD` or `STORE`, so `count` escapes.

## Why an escaped slot can't be promoted

Promoting a slot means trusting that the `STORE`s to it that appear in the
IL are the only writes. For `count`, the IL shows one store (`n`) and then
a load. If that were trusted, the load would become `%1`, and `kinds(3)`
would return `3` for `count` where it should return `4`. `bump` wrote
through the pointer, and that write doesn't name `$0` anywhere in `kinds`.

Once an address has gone somewhere the pass can't see, anything could
read or write through it, at any later point: in a call, through a pointer
stored in a struct, or through a pointer kept in a global. The pass
doesn't track where addresses go, so it treats any use of the address
other than a direct `LOAD` or `STORE` as "could be read or written
anywhere from now on".

Reading also counts. If `bump` only read through its pointer, promoting
`count` would still be wrong: its `STORE`s would disappear, and `bump`
would read whatever was in the slot's memory.

## Why aggregates aren't promoted (yet)

`pt` is a struct, so its fields are reached at offsets from its address:
`pt.y` is `ADD i64 %11 8`, then a `STORE` to that. The `ADD` is a use of
the address that isn't a direct `LOAD` or `STORE`. The same goes for
`arr[1]`. And `ZERO` and `COPY` take an aggregate's address too.

Nothing about `pt` here escapes, though. Its address is only used to reach
its own fields, at constant offsets. [D31](../design/D31-aggregates.md)
proposes that the front end split a struct like this into a slot per field
when it never escapes, so that `pt.x` and `pt.y` become two scalar slots,
and are promoted like `total`. Until then, small structs stay in memory.
An array indexed by a variable (`arr[i]`) can't be split this way, since
which element is used isn't known until the program runs.

## Where the decision is made

The prototype decides by looking at every use of every slot's address
before it starts, because it reads a finished IL dump. The C pass doesn't
need to look. The front end sets a slot's `escaped` flag whenever it
uses the slot's address for anything other than a direct `LOAD` or
`STORE` (D26, "Slots"), and that happens while the function is being
parsed. By the time the SSA pass runs, each slot is already marked.

This is why the pass runs at the end of the function and not during
parsing (D26, "Two stages"). `&count` might come after `count` has been
read and written many times, and by then those reads would already have
been turned into values.

## The temporaries are slots too

The front end's temporaries for `and`, `or`, and similar (lesson 3) are
ordinary scalar slots with no name, and nothing ever takes their address,
so they're always promoted. That's the reason the front end can use a slot
for them without costing anything.

## Exercises

Predict which slots are promoted, then check with
`misc/ssa/ssa.py --trace --func NAME file.luv` and look for the
"promoting" and "not promoting" lines.

1. ```
   def int total_len(int a, int b):
       *int p = &a
       x = a + b
       return x
   ```

   (Trick question: check whether this compiles before predicting.)

2. ```
   def int sum3(int n):
       [3]int vals
       vals[0] = n
       vals[1] = n * 2
       vals[2] = n * 3
       s = 0
       for v in vals:
           s += v
       return s
   ```

3. Suppose `bump(&count)` in `kinds` were inside an `if` that happened to
   be false on every run you tried. Would it be safe to promote `count`
   then?

## Answers

<details>
<summary>1</summary>

It doesn't compile: `luv` says "Can't take the address of non-lvalue."
`a` is a parameter, and parameters can't have their address taken. Parameters aren't slots at all (they're `PARAM`
values), so that rule is what lets them always be values (D26, "Slots").
</details>

<details>
<summary>2</summary>

`vals` isn't promoted, since it's an aggregate. `s` is, and so is `v`,
the loop variable. The `for` also makes three unnamed slots: `$2` holds
the array as a `Slice{int}`, `$4` holds the iterator's state, and `$5`
receives each element. The first two are aggregates. `$5`'s address is
passed to the iterator's `$next`, which writes the element through it. So
none of them are promoted:

```
  promoting $1 s
  promoting $3 v
  not promoting $0 vals: it's an aggregate
  not promoting $2: it's an aggregate
  not promoting $4: it's an aggregate
  not promoting $5: its address is used by CALL
```

Iteration over arrays is a case where D31's splitting, and inlining the
iterator's functions in an optimizing tier, would matter.
</details>

<details>
<summary>3</summary>

No. On those runs the answer would happen to be right, but the pass
decides once, for every run of the program, without knowing which way
branches will go. Whether an address escapes is a property of the code,
not of one run.
</details>
