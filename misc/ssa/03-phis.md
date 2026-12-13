# Lesson 3: What a phi means

Lessons 1 and 2 put phis in blocks. This lesson is about what a phi does
when the program runs, which is a little different from how it looks in
the dump. The short version:

- A phi doesn't run at the start of its block. It's a copy that happens on
  the way into the block, on whichever edge was taken.
- All of a block's phis copy at once. That matters when one phi's operand
  is another phi in the same block.

[The cheat sheet](cheatsheet.md) has the steps from lessons 1 and 2 in
order, for working through the examples by hand.

## A phi is a copy on an edge

From lesson 1:

```
:0
  ...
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

Read the phi as two copies, one at the end of each predecessor:

```
:2
  %18 := %3       ; the [:2 %3] operand
  JMP :3
:1
  %18 := %4       ; the [:1 %4] operand
:3
  %19 = MUL i64 %18 2
  RET i64 %19
```

That's also how a machine does it, since there's no instruction that
picks a value by where control came from. In lesson 1's x64, the copy on
the `:1` edge disappeared because `%4` and `%18` were given the same
register, and the copy on the `:2` edge became `mov rax, r8`.

`:=` isn't IL. It's only used in these lessons, for the copies a phi turns
into. In this form `%18` is assigned twice, so it isn't SSA any more. The
phi is how SSA writes these copies down while keeping one definition per
value.

Two things follow from this view.

**An operand only has to exist at the end of its predecessor.** `%3` has
to be computed by the end of `:2`, and `%4` by the end of `:1`. Neither has
to be available in `:3`. This is the exception to "a definition dominates
its uses" in lesson 2. For a phi operand, the use is at the end of the
predecessor, not at the phi.

**Phis are at the start of their block, before anything else.** There's
nothing to compute in between. Everything after the phis can use them,
because the copies have already happened by the time control is in the
block.

## Phis that use each other: fib

```
def int fib(int n):
    a = 0
    b = 1
    i = 0
    for i < n:
        t = a + b
        a = b
        b = t
        i += 1
    return a
```

```
func i64 @fib
  slot $0 i64 a
  slot $1 i64 b
  slot $2 i64 i
  slot $3 i64 t
:0
  %1 = PARAM i64 0
  ;     a = 0
  %2 = SLOT $0
  STORE i64 0 %2
  ;     b = 1
  %4 = SLOT $1
  STORE i64 1 %4
  ;     i = 0
  %6 = SLOT $2
  STORE i64 0 %6
:1
  ;     for i < n:
  %9 = SLOT $2
  %10 = LOAD i64 %9
  %11 = LT i64 %10 %1
  BR %11 :2
:3
  ;         t = a + b
  %14 = SLOT $0
  %15 = LOAD i64 %14
  %16 = SLOT $1
  %17 = LOAD i64 %16
  %18 = ADD i64 %15 %17
  %19 = SLOT $3
  STORE i64 %18 %19
  ;         a = b
  %21 = SLOT $0
  %22 = SLOT $1
  %23 = LOAD i64 %22
  STORE i64 %23 %21
  ;         b = t
  %25 = SLOT $1
  %26 = SLOT $3
  %27 = LOAD i64 %26
  STORE i64 %27 %25
  ;         i += 1
  %29 = SLOT $2
  %30 = LOAD i64 %29
  %31 = ADD i64 %30 1
  %32 = SLOT $2
  STORE i64 %31 %32
  JMP :1
:2
  ;     return a
  %36 = SLOT $0
  %37 = LOAD i64 %36
  RET i64 %37
```

The blocks are `:0 :1 :3 :2`, and `:1` is the loop header with
predecessors `:0` and `:3`. `a`, `b`, and `i` are stored in `:0` and `:3`,
so each gets a phi in `:1`. `t` is stored and then loaded in `:3`, with no
way to reach the load without passing the store first, so its load is
just `%18` and it needs no phi.

Following each load back to the value that reaches it:

- In `:3`, `%15` (`a`) and `%17` (`b`) are the phis for `a` and `b`.
- `%23` (`b`, for `a = b`) is the phi for `b`.
- `%27` (`t`, for `b = t`) is `%18`.
- `%30` (`i`) is the phi for `i`.

So at the end of `:3`, `a` is the phi for `b`, `b` is `%18`, and `i` is
`%31`. The phi for `i` replaces the load `%10` in the same block, so it
takes that number. The phis for `a` and `b` get new numbers, `%40` and
`%41`:

```
func i64 @fib
:0
  %1 = PARAM i64 0
:1
  %10 = PHI i64 [:0 0] [:3 %31]     ; i
  %40 = PHI i64 [:0 0] [:3 %41]     ; a
  %41 = PHI i64 [:0 1] [:3 %18]     ; b
  %11 = LT i64 %10 %1
  BR %11 :2
:3
  %18 = ADD i64 %40 %41
  %31 = ADD i64 %10 1
  JMP :1
:2
  RET i64 %40
```

The `a` phi's operand from `:3` is `%41`, the `b` phi. Now write the
back edge's copies at the end of `:3`, one at a time:

```
:3
  %18 = ADD i64 %40 %41
  %31 = ADD i64 %10 1
  %10 := %31
  %40 := %41
  %41 := %18
  JMP :1
```

With `fib(3)`, the first time through `:3`, `a` (`%40`) is 0 and `b`
(`%41`) is 1. `%18` is 1. The copies set `a` to 1 (the old `b`) and `b` to
1. Correct.

Swap the last two copies:

```
  %41 := %18
  %40 := %41
```

Now `b` is set to 1 first, then `a` is set to the new `b`. That happens to
be 1 here too, but on the next iteration `a` is 1, `b` is 1, `%18` is 2,
and the copies set `b` to 2 and then `a` to 2, where `a` should be 1. The
program is wrong.

The phis say what they mean without an order: on the way in from `:3`,
`a` gets the value `b` had at the end of `:3`, not the one it's just been
given. So the rule is that **all of a block's phis read their operands
before any of them is written**. They're *parallel copies*. Turning them
into an ordered list of copies (*sequencing* them) means finding an order
where no copy overwrites something a later copy still needs to read.
For `fib`, writing `a` before `b` works.

## When no order works: a swap

```
def int alternate(int n):
    x = 1
    y = 2
    i = 0
    for i < n:
        t = x
        x = y
        y = t
        i += 1
    return x
```

```
func i64 @alternate
  slot $0 i64 x
  slot $1 i64 y
  slot $2 i64 i
  slot $3 i64 t
:0
  %1 = PARAM i64 0
  ;     x = 1
  %2 = SLOT $0
  STORE i64 1 %2
  ;     y = 2
  %4 = SLOT $1
  STORE i64 2 %4
  ;     i = 0
  %6 = SLOT $2
  STORE i64 0 %6
:1
  ;     for i < n:
  %9 = SLOT $2
  %10 = LOAD i64 %9
  %11 = LT i64 %10 %1
  BR %11 :2
:3
  ;         t = x
  %14 = SLOT $3
  %15 = SLOT $0
  %16 = LOAD i64 %15
  STORE i64 %16 %14
  ;         x = y
  %18 = SLOT $0
  %19 = SLOT $1
  %20 = LOAD i64 %19
  STORE i64 %20 %18
  ;         y = t
  %22 = SLOT $1
  %23 = SLOT $3
  %24 = LOAD i64 %23
  STORE i64 %24 %22
  ;         i += 1
  %26 = SLOT $2
  %27 = LOAD i64 %26
  %28 = ADD i64 %27 1
  %29 = SLOT $2
  STORE i64 %28 %29
  JMP :1
:2
  ;     return x
  %33 = SLOT $0
  %34 = LOAD i64 %33
  RET i64 %34
```

The same steps as for `fib`: `x`, `y`, and `i` get phis in `:1`. In `:3`,
`%16` (`x`) is the `x` phi, `%20` (`y`) is the `y` phi, and `%24` (`t`) is
`%16`, so it's the `x` phi too. At the end of `:3`, `x` is the `y` phi and
`y` is the `x` phi:

```
func i64 @alternate
:0
  %1 = PARAM i64 0
:1
  %10 = PHI i64 [:0 0] [:3 %28]     ; i
  %40 = PHI i64 [:0 1] [:3 %41]     ; x
  %41 = PHI i64 [:0 2] [:3 %40]     ; y
  %11 = LT i64 %10 %1
  BR %11 :2
:3
  %28 = ADD i64 %10 1
  JMP :1
:2
  RET i64 %40
```

The only instruction left in the loop body is `i += 1`. The swap, and `t`,
have become the two phis, each with the other as its operand.

As copies, the back edge needs `%40 := %41` and `%41 := %40`, both reading
the old values. In either order, the first copy destroys the value the
second one needs. No order works. The copies have to go through a
temporary:

```
  tmp := %40
  %40 := %41
  %41 := tmp
```

or, on x64, an instruction that swaps two registers, `xchg`. Lesson 8 is
the general way of sequencing parallel copies, including cycles like this
one.

This is why a phi isn't "an instruction at the top of the block" when
the code is generated. If each phi were done as its own copy, in order,
`alternate` would compute the wrong answer.

## Where luv's phis come from

The parser never writes a phi. Every phi comes from a slot that's stored
on more than one path. Those slots are:

- **Locals assigned on different paths**, like `x` in `clamp_add`, and
  anything assigned in a loop, like `a`, `b`, and `i` above.
- **The temporaries for `and` and `or`.** Their value depends on which
  path was taken, so the parser stores each path's result in a temporary
  slot and loads it after the join (D26, "Two stages"). Exercise 1 is one.

## Phis that aren't needed

A phi is *trivial* when every operand is the same value, ignoring operands
that are the phi itself. Then the phi is just that value:

```
%50 = PHI i64 [:0 %7] [:3 %7]        ; %7 on both edges, so it's %7
%51 = PHI i64 [:0 %7] [:3 %51]       ; %7, or itself unchanged, so it's %7
```

The second shape is what a loop header gets for a variable that the loop
never changes: on the way in it's `%7`, and coming back around it's still
whatever it was at the top, which is the phi. A method that puts a phi in
every loop header for every variable creates lots of these, and then has
to find and remove them. Braun et al.'s method does this (lesson 5). D26's
pass mostly avoids them, because it only puts phis at a loop header for the
slots that the loop stores.

`count`'s phi in lesson 2's exercise 2, `PHI i64 [:0 0] [:5 %34] [:4 %27]`
with `%34` being itself, isn't trivial. Ignoring the `:5` operand still
leaves two different values, `0` and `%27`.

## Summary

- A phi is a copy on each incoming edge, done at the end of the
  predecessor. Its operand only has to exist at the end of that
  predecessor.
- All of a block's phis read before any is written. As separate copies,
  they have to be put in an order where nothing is overwritten before it's
  read, and a cycle like a swap needs a temporary.
- In luv, every phi comes from a slot stored on more than one path: a
  local, or the temporary for `and` and `or`.
- A phi whose operands are all one value (ignoring itself) is that value,
  and can be removed.

## Exercises

1. Write the SSA form of `either`. Then write its phi as copies at the end
   of the predecessors. On one of the two edges, the value being copied is
   always the same constant. Which edge, and why?

   ```
   def bool either(int a, int b):
       return a > 0 or b > 0
   ```

   ```
   func i32 @either
     slot $0 i32
   :0
     %1 = PARAM i64 0
     %2 = PARAM i64 1
     ;     return a > 0 or b > 0
     %3 = GT i64 %1 0
     %4 = SLOT $0
     STORE i32 %3 %4
     BR %3 :2
   :3
     JMP :1
   :2
     %10 = GT i64 %2 0
     %11 = SLOT $0
     STORE i32 %10 %11
   :1
     %14 = SLOT $0
     %15 = LOAD i32 %14
     RET i32 %15
   ```

2. Run `alternate(3)` by hand, first with the phis done as parallel
   copies, then with the back edge's copies done in order as `%40 := %41`
   then `%41 := %40`. What does each return?

3. Which of these phis are trivial, and what are they equal to?

   ```
   %60 = PHI i64 [:0 %5] [:4 %60] [:5 %60]
   %61 = PHI i64 [:0 %5] [:4 %61] [:5 %8]
   %62 = PHI i64 [:0 %61] [:3 %61]
   %63 = PHI i64 [:0 %63] [:3 %63]
   ```

4. Here are the back edge copies for three loops, written as parallel
   copies. For each, give an order that works with no temporary, or say
   why there isn't one.

   ```
   a: %40 := %41,  %41 := %42,  %42 := %18
   b: %40 := %41,  %41 := %42,  %42 := %40
   c: %40 := %18,  %41 := %18
   ```

5. (Longer.) Write Win64 x64 for `fib`'s SSA form, with `n` in `rcx` and
   the result in `rax`. Pick registers for `%10`, `%40`, and `%41`, and
   write the back edge's copies as `mov`s. Can a different choice of
   register for `%18` save a `mov`?

## Reading

*Engineering a Compiler* (Cooper and Torczon, 3rd ed.), 9.3 and 9.3.1
(pp. 469–471), where phi-functions are defined, including that a block's
phis read their arguments in parallel and then define their results in
parallel. 9.3.5 (p. 485), on translating out of SSA, covers the swap
problem and is lesson 8.

## Answers

<details>
<summary>1</summary>

The blocks are `:0 :3 :2 :1`. `:0`'s `BR %3 :2` goes to `:2` when `%3`
is zero, and falls into `:3` otherwise. `:1`'s predecessors are `:3`
(its `JMP`) and `:2` (falling through). The slot is stored in `:0` and
`:2`, and loaded in `:1`, so the phi is in `:1`:

```
func i32 @either
:0
  %1 = PARAM i64 0
  %2 = PARAM i64 1
  %3 = GT i64 %1 0
  BR %3 :2
:3
  JMP :1
:2
  %10 = GT i64 %2 0
:1
  %15 = PHI i32 [:3 %3] [:2 %10]
  RET i32 %15
```

As copies:

```
:3
  %15 := %3
  JMP :1
:2
  %10 = GT i64 %2 0
  %15 := %10
:1
  RET i32 %15
```

On the edge from `:3`, `%3` is always 1. `:3` is only reached when the
`BR` didn't jump, which is when `%3` isn't zero, and a compare's result is
0 or 1. That's the short circuit of `or`: when `a > 0`, the result is true
without looking at `b`. Folding could replace the operand with `1`, but
only by knowing which way the branch went, which needs more than looking
at the instruction.
</details>

<details>
<summary>2</summary>

With parallel copies, `x` and `y` start as 1 and 2, and swap on each
iteration: (2, 1), (1, 2), (2, 1). After three iterations `x` is 2, which
is the answer.

In order, the first iteration does `%40 := %41`, so `x` is 2, then
`%41 := %40`, so `y` is also 2. Both stay 2 from then on. It returns 2
here too, by luck. `alternate(2)` would show the difference: parallel
copies give (2, 1), then (1, 2), so 1. In order gives (2, 2), then (2, 2),
so 2.
</details>

<details>
<summary>3</summary>

- `%60` is trivial. Ignoring itself, every operand is `%5`, so it's `%5`.
- `%61` isn't. Ignoring itself, there are `%5` and `%8`.
- `%62` is trivial. Both operands are `%61`, so it's `%61`.
- `%63` has no operands that aren't itself. That means the variable is
  read on a path where nothing was ever stored to it. In luv that can't
  happen for a promoted slot, since a read before any write produces zero
  (D26, "Slots"), and that zero is an operand. Braun et al. call this an
  undefined value.
</details>

<details>
<summary>4</summary>

A copy can be done once nothing still needs to read the value it
overwrites.

- a: `%42` is read by `%41 := %42`, so write `%41` before `%42`. `%41` is
  read by `%40 := %41`, so write `%40` before `%41`. `%40` isn't read.
  Order: `%40 := %41`, then `%41 := %42`, then `%42 := %18`.
- b: each of the three is read by another one: `%41` by the copy to
  `%40`, `%42` by the copy to `%41`, and `%40` by the copy to `%42`. That's
  a cycle of three, so there's no order without a temporary.
  `tmp := %40`, `%40 := %41`, `%41 := %42`, `%42 := tmp`.
- c: neither `%40` nor `%41` is read by the other copy, so either order
  works.
</details>

<details>
<summary>5</summary>

One version, with `%10` (`i`) in `rdx`, `%40` (`a`) in `rax`, and `%41`
(`b`) in `r8`:

```
    xor  edx, edx           ; %10 = 0
    xor  eax, eax           ; %40 = 0
    mov  r8d, 1             ; %41 = 1
L1:                         ; :1
    cmp  rdx, rcx           ; %11 = LT %10 %1
    jge  L2                 ; BR %11 :2
    lea  r9, [rax+r8]       ; %18 = ADD %40 %41
    inc  rdx                ; %31 = ADD %10 1, in %10's register
    mov  rax, r8            ; %40 := %41
    mov  r8, r9             ; %41 := %18
    jmp  L1
L2:                         ; :2
    ret
```

The copies are in the order from the text: `a` first, then `b`.

`%18` can't go in `r8`, `b`'s register, without breaking the copies:
`mov rax, r8` needs the old `b` after `%18` has been computed. It can go in
`rax`, `a`'s register, if the copies change to match. `%18` overwrites the
old `a`, which nothing reads afterwards:

```
    add  rax, r8            ; %18 = %40 + %41, in rax
    xchg rax, r8            ; %40 := %41, %41 := %18, at once
```

Now the two copies are a swap of `rax` and `r8`, which is one `xchg`. Each
choice of registers changes which copies there are and what order they
need. Lesson 9 is about choosing registers so that as few copies as
possible are left.
</details>
