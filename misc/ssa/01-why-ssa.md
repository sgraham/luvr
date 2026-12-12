# Lesson 1: Why SSA

This lesson is about what the SSA pass is for, using the IL that `luv il`
prints today. No algorithms yet. By the end, the goal is to be able to take
a small function's raw IL and write its SSA form by hand, and to see why
loops make doing that mechanically harder than it looks.

The `PHI` notation here (`PHI i64 [:2 %3] [:1 %4]`) is only for the lessons.
The real dump's format is decided when the pass is written.

## The function

```
def int clamp_add(int a, int b, int hi):
    x = a + b
    if x > hi:
        x = hi
    return x * 2
```

`luv il` prints this for it (the prelude's functions come first in the
dump and are left out here):

```
func i64 @clamp_add
  slot $0 i64 x
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = PARAM i64 2
  ;     x = a + b
  %4 = ADD i64 %1 %2
  %5 = SLOT $0
  STORE i64 %4 %5
  ;     if x > hi:
  %7 = SLOT $0
  %8 = LOAD i64 %7
  %9 = GT i64 %8 %3
  BR %9 :1
:2
  ;         x = hi
  %12 = SLOT $0
  STORE i64 %3 %12
  JMP :3
:1
:3
  ;     return x * 2
  %17 = SLOT $0
  %18 = LOAD i64 %17
  %19 = MUL i64 %18 2
  RET i64 %19
```

## Reading the raw IL

- `%n` is the value of the instruction at index `n` in the function's
  instruction array. Every instruction has an index, including ones with no
  value (`STORE`, `BR`, `JMP`) and the `BLOCK` that starts each block (`:2`
  and so on). Only the ones with a value print their number, which is why
  there are gaps.
- `slot $0 i64 x` is a piece of the frame, 8 bytes, for the local `x`.
  `SLOT $0` is its address, `STORE ty value addr` writes it, and
  `LOAD ty addr` reads it.
- `PARAM i64 n` is the nth parameter. Parameters can't be assigned to or
  have their address taken, so they're values already and never have a slot.
- `BR c :b` goes to block `:b` if `c` is zero, and otherwise continues into
  the next block. So `BR %9 :1` skips the `x = hi` block when `x > hi` is
  false.
- A block with no terminator continues into the next one. `:1` is empty and
  continues into `:3`. The parser makes an empty block like this where an
  `if` has no `else`.
- The `;` lines are the source lines that the following instructions came
  from.

The control flow graph (CFG) is the blocks and the edges between them. The
loads and stores of `x` are highlighted:

![clamp_add before the SSA pass](fig/01-clamp-raw.svg)

## Variables and values

The important difference in this lesson is between a variable and a value.

`%4` is a value. It's computed once, it never changes, and every use of `%4`
means that same number. Everything in the IL with a `%n` is like this.

The slot for `x` is a variable. It's a place whose contents change. At the
`LOAD` that makes `%8`, `x` holds `%4`. At the `LOAD` that makes `%18`, `x`
holds `%4` if the program came through `:1`, and `%3` if it came through
`:2`. Knowing what a `LOAD` produces requires knowing which `STORE`s could
have been the last one to write the slot before it, on every path that
reaches it. Those are the stores that *reach* the load:

| Load | Stores that reach it | So the load is |
|---|---|---|
| `%8` in `:0` | the store of `%4` | always `%4` |
| `%18` in `:3` | the store of `%4` (via `:1`), the store of `%3` (via `:2`) | `%4` or `%3`, depending on the path |

The raw IL makes every question about `x` go through memory. What value
does `x * 2` multiply? When is `x` last used, so that its register can be
reused? Is this `x` the same as that `x`? None of these can be answered by
looking at the instruction. They need a search backwards along every path
through the CFG, and two `LOAD`s of the same slot with the same address
operand aren't necessarily the same value.

Compiling the raw IL directly gives code like this, for Win64 (`a` in
`rcx`, `b` in `rdx`, `hi` in `r8`, and the slot in the caller's home space
so that there's no prologue):

```
    lea  rax, [rcx+rdx]     ; %4
    mov  [rsp+8], rax       ; STORE x
    mov  rax, [rsp+8]       ; %8 = LOAD x
    cmp  rax, r8            ; %9
    jle  L1                 ; BR %9 :1
    mov  [rsp+8], r8        ; :2, STORE x
L1:
    mov  rax, [rsp+8]       ; :3, %18 = LOAD x
    add  rax, rax           ; %19
    ret
```

Every read and write of `x` is a memory access, because the code generator
can't tell what's in the slot without the search above.

## Static single assignment

A function is in *static single assignment* form when every value is
assigned in exactly one place in the program text. "Static" is because it's
about the text, not the run: a value in a loop body is defined at one place
in the text but is computed again on each iteration.

The raw IL's `%n` values already have this property. What isn't SSA is the
slots, since a slot is assigned by every `STORE` to it. So the SSA pass is
about the slots. For each slot that can be turned into values (*promoted*),
it removes the `STORE`s and `SLOT`s, and replaces each `LOAD` with the value
that the load would have produced.

For `%8` that's easy: only one store reaches it, so every use of `%8`
becomes a use of `%4`.

For `%18` there are two answers, depending on the path. That's what a
**phi** is for:

```
:3
  %18 = PHI i64 [:2 %3] [:1 %4]
```

This means "`%18` is `%3` if control came here from `:2`, and `%4` if it
came from `:1`". A phi isn't an instruction that runs in the usual sense.
It's at the start of a block, it has one operand for each predecessor of
the block, and it picks the operand for the edge that was taken. Lesson 3
is about what it means exactly, and why all of a block's phis take their
values at the same time.

Here's `clamp_add` after promotion. The raw numbers are kept so that the two
versions can be compared, and the phi takes the number of the load it
replaces:

```
func i64 @clamp_add
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = PARAM i64 2
  %4 = ADD i64 %1 %2
  %9 = GT i64 %4 %3
  BR %9 :1
:2
  JMP :3
:1
:3
  %18 = PHI i64 [:2 %3] [:1 %4]
  %19 = MUL i64 %18 2
  RET i64 %19
```

![clamp_add after promotion](fig/01-clamp-ssa.svg)

The slot is gone, along with the stores and loads. The variable `x` has
become three things: `%4` (its value after `x = a + b`), `%3` (its value
after `x = hi`, which is just `hi`), and `%18` (its value where the two
paths join).

## What this gives the back end

Every operand now names the one instruction that defines it. So:

- **What value is this?** Follow the reference. If `%1` and `%2` were
  constants (after inlining `clamp_add(3, 4, 5)`, say), `%4` would fold to
  `7`, `%9` to `1`, and the `BR` to a `JMP`.
- **Is this the same as that?** Two pure instructions with the same
  opcode, type, and operands compute the same value, since their operands
  can't change underneath them. That's CSE. In the raw form this wasn't
  true of two `LOAD`s of `x`.
- **Where is this used, and when for the last time?** The uses of a value
  are the instructions that refer to it, so counting them, or finding the
  last one, needs no search. A value with no uses can be dropped. This is
  what the backward code generation pass relies on.

The same function compiled from the SSA form:

```
    lea  rax, [rcx+rdx]     ; %4
    cmp  rax, r8            ; %9
    jle  L1                 ; BR %9 :1
    mov  rax, r8            ; on the edge from :2 to :3, %18 gets %3
L1:
    add  rax, rax           ; %19
    ret
```

The phi didn't become an instruction. It became a decision to keep `%4`
and `%18` in the same register, so that the edge from `:1` needs nothing,
and a `mov` on the edge from `:2`. Turning phis into moves on edges is
lesson 8.

## Loops

```
def int sum_below(int n):
    total = 0
    i = 0
    for i < n:
        total += i
        i += 1
    return total
```

![sum_below before the SSA pass](fig/01-sum-raw.svg)

`:1` is the loop header. Its predecessors are `:0`, on the way in, and
`:3`, at the end of each iteration. The edge from `:3` back to `:1` is the
*back edge*.

The load of `i` at `%8` is reached by two stores: `i = 0` in `:0`, and
`i += 1` at the end of `:3`. So `%8` becomes a phi:

```
:1
  %8 = PHI i64 [:0 0] [:3 %21]
```

But `%21` is `ADD i64 %20 1`, and `%20` is a load of `i` in `:3`. Its only
reaching definition is `%8`, the phi itself. So the phi's operand is
computed from the phi. That's fine in SSA, because the operand comes in
along the back edge, from the previous iteration. It's a problem for
building SSA in one forward walk, though. When the walk reaches `:1`, it
hasn't seen `:3` yet, so it doesn't know whether the loop stores `i`, or
what the stored value will be.

There are two common answers to this:
- Put a provisional phi at the loop header for every variable that's read
  there, and fill in or remove the phis once the loop's end is reached.
  This is Braun et al.'s approach.
- Know in advance which slots the loop stores. That's what the front end's
  per-loop stored lists ([D26](../design/D26-il.md), "Slots") are for.

Lesson 5 covers both.

## Slots that stay in memory

```
def int bump(*int p):
    *p += 1
    return *p

def int escaped():
    x = 1
    bump(&x)
    return x
```

```
func i64 @escaped
  slot $0 i64 x
:0
  %1 = SLOT $0
  STORE i64 1 %1
  %3 = SLOT $0
  %4 = CALL i64 @bump %3
  %6 = SLOT $0
  %7 = LOAD i64 %6
  RET i64 %7
```

Only one `STORE` to `x` appears in the text, but `%7` isn't `1`. `bump`
writes through the pointer it's given. Once a slot's address is used for
anything other than the address of a direct `LOAD` or `STORE`, anything
holding the address can change it, and the compiler doesn't track where
addresses go. Such a slot is *escaped*. It stays a slot, and its loads and
stores stay as they are. Lesson 6 is about which slots are promoted.

## Summary

- A slot is a variable: one place, many values over time. An SSA value is
  one value, defined in one place.
- The raw IL is already SSA apart from slots. The SSA pass promotes the
  slots that haven't escaped, by removing their stores and replacing each
  load with the value that reaches it.
- Where different values reach a load along different paths, the
  replacement is a phi at the block where the paths join.
- After the pass, "what is this value", "is this the same value", and
  "where is this used" are answered by following references, which is what
  folding, CSE, dead code removal, and the code generator need.
- Loops make the forward walk harder, because a loop header's phi needs
  values from the end of the loop body, which haven't been seen yet.

## Exercises

1. In the raw `clamp_add`, which indices between 1 and 20 don't print a
   `%n`, and what's at each one?

2. Write the SSA form of this by hand, the same way as `clamp_add`. Its
   raw IL is below.

   ```
   def int pick(int a, int b, bool c):
       x = 0
       if c:
           x = a
       else:
           x = b
       return x + 1
   ```

   ```
   func i64 @pick
     slot $0 i64 x
   :0
     %1 = PARAM i64 0
     %2 = PARAM i64 1
     %3 = PARAM i32 2
     ;     x = 0
     %4 = SLOT $0
     STORE i64 0 %4
     ;     if c:
     BR %3 :1
   :2
     ;         x = a
     %8 = SLOT $0
     STORE i64 %1 %8
     JMP :3
   :1
     ;         x = b
     %12 = SLOT $0
     STORE i64 %2 %12
   :3
     ;     return x + 1
     %15 = SLOT $0
     %16 = LOAD i64 %15
     %17 = ADD i64 %16 1
     RET i64 %17
   ```

   What happened to `x = 0`?

3. Finish `sum_below`'s SSA form. The text above did `i`. Where does
   `total` need a phi, which loads does it replace, and what are its
   operands? Write the whole function.

4. In `escaped`, there's no `STORE` between the `STORE` of `1` and the
   `LOAD` at `%7`. Why isn't that enough to replace `%7` with `1`? Would it
   be enough if `bump` only read through its pointer?

5. (Longer.) Write Win64 x64 for `sum_below`'s SSA form, with `n` in
   `rcx` and the result in `rax`. Which of the phi operands needed a `mov`,
   and which didn't, and why?

## Reading

- *SSA-based Compiler Design* (Rastello and Bouchez Tichadou, eds.),
  chapter 1, "Introduction". About ten pages covering the same ground as
  this lesson: what SSA is, what phis are, and why it's useful. It goes a
  little further, into dominance (lesson 2). A pre-publication draft of
  the book is freely available online (search for "ssabook").
- Optional: section 1 of Braun et al., "Simple and Efficient Construction
  of Static Single Assignment Form" (CC 2013). One page of motivation. The
  rest of the paper is lesson 5.

## Answers

<details>
<summary>1</summary>

6 is the `STORE` of `%4`, 10 the `BR`, 11 the `BLOCK` for `:2`, 13 the
`STORE` of `%3`, 14 the `JMP`, 15 the `BLOCK` for `:1`, 16 the `BLOCK` for
`:3`, and 20 the `RET`. Block `:0` is index 0.
</details>

<details>
<summary>2</summary>

```
func i64 @pick
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = PARAM i32 2
  BR %3 :1
:2
  JMP :3
:1
:3
  %16 = PHI i64 [:2 %1] [:1 %2]
  %17 = ADD i64 %16 1
  RET i64 %17
```

`:3`'s predecessors are `:2`, through its `JMP`, and `:1`, by continuing
into it. Note that `:1` here isn't empty, unlike in `clamp_add`. It's the
`else` block, and it continues into `:3`.

`x = 0` disappeared. Its store reaches no load, because both paths store
`x` again before the only load. Nothing had to decide that it was dead. No
load was ever replaced by its value, so nothing refers to it.
</details>

<details>
<summary>3</summary>

`total` is loaded at `%13` in `:3` and at `%27` in `:2`. Both are reached
by `total = 0` in `:0` and by the store of `%16` at the end of `:3`, which
comes around through the back edge and `:1`.

One way to find where the phi goes is to ask, at each load, "what is
`total` here?", and work backwards:

1. At `%13` in `:3`, there's no store of `total` earlier in `:3`, so the
   answer is whatever `total` is at the end of `:3`'s predecessors. `:3`
   has one predecessor, `:1`, so ask `:1`.
2. `:1` has no store of `total` either. It has two predecessors, so ask
   both: at the end of `:0`, it's `0`. At the end of `:3`, it's `%16`.
3. The answers differ, so `:1` needs a phi, `PHI [:0 0] [:3 %16]`, and
   that phi is the answer to step 1.
4. At `%27` in `:2`, the same steps go to `:2`'s only predecessor, `:1`,
   which already has the phi.

So a phi can only be in a block with more than one predecessor, since one
predecessor can only give one answer. In `sum_below` that's only `:1`. A
block with one predecessor gets its answer from that predecessor, however
far back that goes. That's why the phi is in `:1`, even though `:1` doesn't
use `total` itself.

This also gives a check on a guess. A phi has one operand for each of its
block's predecessors. Putting the phi in `:3`, next to `%13`, would mean
operands for `:0` and `:3`, but `:3`'s only predecessor is `:1`. When the
operands a phi seems to need don't match its block's predecessors, it
belongs further back, in the block whose predecessors they are.

Step 2 has a catch. Asking `:3` what `total` is at its end works here,
because `:3` stores `total`. If it didn't, `:3` would ask `:1` again, and
the question would go around the loop forever. Lesson 5 is about handling
that cycle, and it's this lookup with that fixed.

Both loads are replaced by the phi. It needs a new number, `%28` here:

```
func i64 @sum_below
:0
  %1 = PARAM i64 0
:1
  %8 = PHI i64 [:0 0] [:3 %21]
  %28 = PHI i64 [:0 0] [:3 %16]
  %9 = LT i64 %8 %1
  BR %9 :2
:3
  %16 = ADD i64 %28 %8
  %21 = ADD i64 %8 1
  JMP :1
:2
  RET i64 %28
```

That a phi can be needed in a block that never mentions the variable is one
reason the placement isn't obvious. Lessons 4 and 5 are two ways of finding
where phis go.
</details>

<details>
<summary>4</summary>

The `CALL` passes `x`'s address to `bump`, which stores through it. A store
through a pointer doesn't name the slot, so it doesn't show up as a `STORE`
to `$0` in `escaped`'s IL. If `bump` only read through the pointer, `%7`
would be `1`, but finding that out needs analysis across functions (what
`bump` does, what it passes the pointer on to), which the fast tier doesn't
do. Any slot whose address escapes is left in memory.
</details>

<details>
<summary>5</summary>

```
    xor  eax, eax           ; %28 = 0, from [:0 0]
    xor  edx, edx           ; %8 = 0, from [:0 0]
L1:                         ; :1
    cmp  rdx, rcx           ; %9 = LT %8 %1
    jge  L2                 ; BR %9 :2
    add  rax, rdx           ; %16 = ADD %28 %8
    inc  rdx                ; %21 = ADD %8 1
    jmp  L1
L2:                         ; :2
    ret
```

The operands from `:0` are constants, so they need an instruction on the
way in (here, `xor`). The operands from `:3` need nothing. `%16` was put in
the same register as `%28`, and `%21` in the same register as `%8`, so
when control goes back to `:1` the phis already hold their new values.
That's only possible because nothing uses `%28` after `%16` is computed,
and nothing uses `%8` after `%21` is. When that isn't true, the edge needs
moves, sometimes in an order that matters. That's lesson 8.
</details>
