# Lesson 4: The classic construction

Building SSA means answering two questions:

1. **Where do the phis go?**
2. **Which value does each load become?** For the phis, which value does
   each operand get? This is called *renaming*, because in the textbook
   form each assignment to `x` gets a new name (`x1`, `x2`, ...) and each
   use is renamed to one of them.

The classic method (Cytron et al., and EaC 9.3) answers them in two
separate passes: first place every phi using dominance frontiers, then walk
the dominator tree to fill in values. luvr's pass won't work this way. It
does the lookup from lesson 1, which answers both questions together, and
lesson 5 is about that. But the classic method is what textbooks describe,
and its ideas, especially which phis are actually needed, are what to
compare against.

## Placing phis

From [the cheat sheet](cheatsheet.md), step 6: for each variable, take the
blocks that store it, and put a phi in every block of their dominance
frontiers. A phi is also a store, so its block's frontier gets phis too,
and so on until nothing new is added.

Done for every variable, this gives *minimal SSA*. "Minimal" is about the
control flow: no phi is at a block where only one value of the variable can
arrive. It isn't about whether anything uses the phi.

Here's `fib` from lesson 3 again, in short:

```
def int fib(int n):
    a = 0
    b = 1
    i = 0
    for i < n:      # :1
        t = a + b   # :3
        a = b
        b = t
        i += 1
    return a        # :2
```

The blocks are `:0 :1 :3 :2`, with the back edge from `:3` to `:1`. The
frontiers are DF(`:3`) = `{:1}` and DF(`:1`) = `{:1}`, and the others are
empty.

| Variable | Stored in | Phis |
|---|---|---|
| `a` | `:0`, `:3` | `:1` |
| `b` | `:0`, `:3` | `:1` |
| `i` | `:0`, `:3` | `:1` |
| `t` | `:3` | `:1` |

Lesson 3 found phis for `a`, `b`, and `i`, but not `t`. Minimal SSA puts
one in for `t` too, since `:3` stores `t` and `:1` is in its frontier. That
phi is useless. Every read of `t` is after the `t = a + b` in the same
iteration, so the value that comes into `:1` is never read. It's *dead*.

## Which phis are needed: the data-flow view

This is the second half of EaC 9.3.3. A phi is only needed if its value is
used, directly or through other phis. In data-flow terms, the variable has
to be *live* at the start of the block: some path from there reads it
before writing it. There are three levels of answer, each removing more
dead phis than the last.

**Minimal.** Dominance frontiers only, as above. `t` gets a phi.

**Semi-pruned.** Only variables that are ever read in a block before being
written in that block can need a phi. EaC calls these *global names*, and
finds them with two sets per block:

- *UEVar* ("upward exposed variables"): the variables the block reads
  before writing them. The value they read comes from outside the block.
- *VarKill*: the variables the block writes.

Going down each block in order, a read of a variable that isn't in
VarKill yet goes in UEVar, and a write goes in VarKill. The global names are
all the variables in any block's UEVar. Only global names get phis.

For `fib`:

| Block | UEVar | VarKill |
|---|---|---|
| `:0` | | `a b i` |
| `:1` | `i n` | |
| `:3` | `a b i` | `t a b i` |
| `:2` | `a` | |

`t` is in VarKill for `:3` but in no UEVar, because `:3` writes it before
reading it. So `t` isn't a global name, and gets no phi. The other phis
stay. A variable like `t`, which is always written before it's read
within one block, is a temporary in all but name, and this check finds
them cheaply.

**Pruned.** A global name can still be dead at a particular block. Here
`x` is a global name, but one of its phis is dead:

```
def int twice(bool c, bool d):
    x = 0
    if c:
        x = 1
    y = x
    if d:
        x = 2
    return y
```

```
func i64 @twice
  slot $0 i64 x
  slot $1 i64 y
:0
  %1 = PARAM i32 0
  %2 = PARAM i32 1
  ;     x = 0
  %3 = SLOT $0
  STORE i64 0 %3
  ;     if c:
  BR %1 :1
:2
  ;         x = 1
  %7 = SLOT $0
  STORE i64 1 %7
  JMP :3
:1
:3
  ;     y = x
  %12 = SLOT $1
  %13 = SLOT $0
  %14 = LOAD i64 %13
  STORE i64 %14 %12
  ;     if d:
  BR %2 :4
:5
  ;         x = 2
  %18 = SLOT $0
  STORE i64 2 %18
  JMP :6
:4
:6
  ;     return y
  %23 = SLOT $1
  %24 = LOAD i64 %23
  RET i64 %24
```

`x` is stored in `:0`, `:2`, and `:5`. DF(`:2`) is `{:3}` and DF(`:5`) is
`{:6}`, so minimal SSA has phis for `x` in `:3` and `:6`. `x` is read in
`:3` before it's written, so it's a global name, and semi-pruned keeps
both. But nothing reads `x` after the second `if`, so the phi in `:6` is
dead. Removing it needs liveness: knowing, for each block, which variables
might still be read later. EaC computes that with an iterative data-flow
analysis over UEVar and VarKill (LiveOut). That's *pruned SSA*.

## Are we doing this?

No, because luvr's pass gets the same effect without computing any of it.

The lookup from lesson 1 starts at a load and asks backwards. A phi is only
created because some load needed it. In `twice`, the only load of `x` is
`%14` in `:3`, which asks `:3`'s two predecessors, gets `0` and `1`, and
creates a phi in `:3`. Nothing ever asks about `x` at `:6`, so no phi is
made there. In `fib`, nothing ever loads `t` without a store before it in
the same block, so nothing asks about `t` at `:1`. That's pruned SSA,
without liveness, UEVar, or VarKill.

There's one exception. D26's pass creates the loop header phis up front,
for every slot the loop stores, before it has seen the loop body. `fib`'s
loop stores `t`, so the pass does make a phi for `t` at `:1`, like minimal
SSA. Nothing uses it. The code generator works backwards from the uses
(D26, "The SSA pass"), so it never asks for that phi, and it costs one
instruction in the IL and nothing in the machine code. Lesson 5 covers
why the header phis are made up front.

## Renaming

Once the phis are placed, the classic method fills in values with one walk
over the dominator tree, from the entry down. It keeps, for each variable,
a stack of values. The top of the stack is the variable's current value.

At each block:

1. Each phi in the block becomes its variable's current value (push).
2. Go through the instructions. A load is replaced by its variable's
   current value. A store pushes the stored value.
3. For each successor in the CFG, fill in that successor's phi operands for
   the edge from this block, using the current values.
4. Do the same for each of this block's children in the dominator tree.
5. Pop everything this block pushed.

Step 5 is what keeps siblings apart. In `twice`, `:2` and `:1` are both
children of `:0`. The `x = 1` in `:2` mustn't be visible in `:1`, and
popping it when `:2` is done means it isn't.

Step 3 is why phi operands are filled in from the predecessor's side. Each
operand belongs to one edge, and the value for that edge is the
predecessor's current value at its end. For a back edge, the successor was
visited long ago, so its phi operand has to be filled in later, from
here.

For `fib`, the dominator tree is `:0` with child `:1`, which has children
`:3` and `:2`. With the phis for `a`, `b`, and `i` (semi-pruned, so no
`t`) numbered as in lesson 3:

| Block | What happens | Current values after |
|---|---|---|
| `:0` | stores push `0`, `1`, `0`. Fill `:1`'s operands from `:0` | `a=0 b=1 i=0` |
| `:1` | phis push `%40`, `%41`, `%10`. `%10` is the phi for `i`, used by the `LT` | `a=%40 b=%41 i=%10` |
| `:3` | loads of `a`, `b` become `%40`, `%41`. `t = %18` pushed, `a = %41` pushed, `b = %18` pushed, `i = %31` pushed. Fill `:1`'s operands from `:3` | `a=%41 b=%18 i=%31 t=%18` |
| (leave `:3`) | pop what `:3` pushed | `a=%40 b=%41 i=%10` |
| `:2` | load of `a` becomes `%40` | |

That's the same result as lesson 3.

The two methods ask the same question, "what is `x` here?". Renaming
answers it from the top down, by carrying the current values down the
dominator tree. Lesson 1's lookup answers it from the bottom up, by asking
predecessors when a load needs it. The top-down way needs the phis placed
first. The bottom-up way places them as it goes.

## Summary

- The classic method places phis first, with dominance frontiers, then
  renames with a walk down the dominator tree.
- Dominance frontiers alone (minimal SSA) can place phis that nothing
  uses. Semi-pruned SSA skips variables that are always written before
  they're read within a block (UEVar). Pruned SSA also skips phis where
  the variable isn't live, which needs a liveness analysis.
- luvr's pass only makes phis when a load asks for one, so it gets pruned
  SSA without any of that. The exception is the loop header phis from the
  stored lists, which can be dead, and which the code generator never
  asks for.

## Check yourself

1. In `twice`, does minimal SSA put a phi for `y` anywhere?
2. In `twice`, why does renaming need to pop when it leaves `:2`?
3. In `fib`, is `n` a global name? Does it need a phi?

<details>
<summary>Answers</summary>

1. No. `y` is only stored in `:3`, and DF(`:3`) is empty, since `:3`
   dominates everything after it.
2. Without the pop, `x`'s current value would still be `1` when the walk
   moves on to `:1`, the other child of `:0`, and then to `:3`. `:1` is the
   path where `c` was false, where `x` is still `0`. The fill-in for the
   edge from `:1` to `:3` would give `x`'s phi `1` instead of `0`.
3. `n` is in UEVar for `:1`, so in EaC's terms it's a global name. But it's
   a parameter, so it's never stored, and a variable that's never stored has
   no blocks to start the frontier search from. In luv's IL it's not a slot
   at all, just `%1`.
</details>

## Reading

*Engineering a Compiler* (Cooper and Torczon, 3rd ed.), 9.3.3 (p. 475):
placing phis, with global names found from UEVar and VarKill in Fig. 9.11,
and pruned SSA from LiveOut at the end of the section. 9.3.4 (p. 479):
renaming. Its Fig. 9.14 is the same five steps as above, with a stack per
name, and a counter per name for the subscripts. Live-variable analysis,
which LiveOut comes from, is 9.2.2 (p. 456).
