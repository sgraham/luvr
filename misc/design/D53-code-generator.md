# D53 The code generator (decided)

Written 2026-12-21. The plan for [D25](D25-backend.md) bring-up step 5:
the backward pass that selects instructions, assigns registers, and encodes
x64 for integer code, with Win64's prologues, epilogues, and unwind data.
It replaces the hand-encoded bodies in `src/x64.c` from
[D52](D52-objects-coff.md).

## Who writes what (2026-12-21)

The user writes the pass itself: selection and register assignment, from
the first single-block version through calls, slots, spilling, and phis.
Claude writes the encoder, the prologue, epilogue, and unwind data, the
COFF writer's new sections, and the test plumbing, and reviews the user's
pieces. Some of the user's pieces may move to Claude once they're reached,
if they turn out not to be interesting to write. Each piece below says
whose it is.

## What exists now

- `on_func` gets each function's IL after the SSA pass (`IlFunc.is_ssa`).
  `x64_func` in `src/x64.c` appends a `jmp rel32` to the first callee, or
  `xor eax, eax`, `ret`.
- Each `IlBlock` has its start, its predecessors (in the order of its phis'
  operands), its loop if it's a loop header, and its first phi. Each
  `IlLoop` has its header and its parent loop. A block's loop depth isn't
  stored, as D26 planned, but it can be found from the loops.
  `IlFunc.edges` has every jump, branch, and fall through.
- `IlSlot` has a type, an `AggId` for aggregates, and `escaped`. Promoted
  slots have no `SLOT`s left after the SSA pass.
- `Obj` has `.text`, its `REL32` relocations, and each function's offset.
  The COFF writer has `.text` only.
- 45 tests check only a return value (D25 said 58, which has gone down as
  tests started printing). 6 of them use `ZERO`, `COPY`, or `ALLOC`, which
  are steps 7 and 8, and `float_constants.luv` uses floats, which are step
  9, so step 5's milestone is the other 38.
- Every program includes the prelude's 45 functions. They use aggregates,
  `CTX`, `ALLOC`, and `TRAP`, which come in later steps, so the generator
  has to do something with a function that it can't compile yet (see
  "Questions").

## Win64, in detail

Only the parts that integer code needs. Floats and aggregates are steps 8
and 9.

**Registers.** In encoding order: `rax` 0, `rcx` 1, `rdx` 2, `rbx` 3,
`rsp` 4, `rbp` 5, `rsi` 6, `rdi` 7, `r8` to `r15` 8 to 15.

| | Registers |
|---|---|
| Volatile (a call may change them) | `rax rcx rdx r8 r9 r10 r11` |
| Nonvolatile (a function must restore them) | `rbx rbp rdi rsi r12 r13 r14 r15`, and `rsp` |
| Arguments, in order | `rcx rdx r8 r9`, then the stack |
| Result | `rax` |
| Reserved by luv | `r15`, the context ([D26](D26-il.md)). `r10` is the environment for `CALLENV` ([D42](D42-function-pointers.md)), but only at a `CALLENV` and at the entry of a function that reads it, so it's free otherwise. |

That leaves 14 registers to assign: 7 volatile and 7 nonvolatile
(`rbx rbp rsi rdi r12 r13 r14`). `rbp` is an ordinary register unless the
function has a frame pointer, which luv doesn't need (see "Questions").

**The stack at a call.** The stack grows toward lower addresses: `push`
subtracts 8 from `rsp` and then stores at `[rsp]`, and `sub rsp, N`
reserves the `N` bytes from `rsp` to `rsp + N - 1`. Everything in this
note is said as higher or lower addresses, or as an offset from `rsp`.

- `rsp` is a multiple of 16 just before the `call`. The `call` pushes the
  8-byte return address, so at the callee's first instruction `rsp` is 8
  more than a multiple of 16, and the return address is at `[rsp]`.
- The caller always reserves 32 bytes of *home space*, at the 32 addresses
  just higher than the return address: `[rsp + 8]` to `[rsp + 39]` at the
  callee's entry. The callee may save `rcx`, `rdx`, `r8`, and `r9` there if
  it wants. It's reserved even when there are fewer than four arguments.
- Argument 5 onwards are at `[rsp + 32]`, `[rsp + 40]`, ... just before
  the `call`, at higher addresses than the home space. At the callee's
  entry, before it pushes anything, argument `i` (counting from 0,
  `i >= 4`) is at `[rsp + 8 + 8 * i]`.
- There's no red zone. Memory at addresses lower than `rsp` can be
  overwritten at any time (by the debugger or an exception), so a function
  keeps nothing there. Everything it stores is at `[rsp]` or higher.

**A function's frame**, after its prologue, from the highest address to
the lowest. `k` is the number of nonvolatile registers pushed, `N` is the
size of the `sub rsp, N`, and `A` is the size of the outgoing area.

| Offset from `rsp` | Contents |
|---|---|
| `N + 8k + 40 + 8 * (i - 4)` | incoming argument `i`, for `i >= 4` (in the caller's frame) |
| `N + 8k + 8` to `N + 8k + 39` | incoming home space (in the caller's frame) |
| `N + 8k` | the return address |
| `N` to `N + 8k - 1` | the pushed registers. The first one pushed is at the highest address, `N + 8k - 8`. |
| `A` to `N - 1` | the slots, then the homes and spill slots, at increasing offsets, then padding to make `N + 8k + 8` a multiple of 16 |
| `0` to `A - 1` | the outgoing area: home space for the functions this one calls at `0` to `31`, then their stack arguments from `32` |

For example, `push rbx`, `push rsi`, `sub rsp, 40` with an outgoing area
of 32 bytes: the outgoing area is `[rsp]` to `[rsp + 31]`, bytes 32 to 39
are free for slots or padding, `rsi` is at `[rsp + 40]`, `rbx` at
`[rsp + 48]`, the return address at `[rsp + 56]`, and the caller's home
space from `[rsp + 64]`. 2 pushes, 40, and the return address's 8 make 64,
a multiple of 16.

**Narrow values.** A 32-bit argument or result has undefined upper 32
bits. A 32-bit operation on x64 zeroes the upper half of its destination,
so an `i32` that's computed in a register is fine to pass. One that's read
as a parameter must be used with 32-bit operations only, or extended first.
The `u8`/`i16`-to-C cases belong to the ABI step with foreign calls
(step 7).

**What needs unwind data.** A function that changes `rsp` or saves a
nonvolatile register needs a `RUNTIME_FUNCTION` in `.pdata`, pointing at
an `UNWIND_INFO` in `.xdata`. A leaf function that does neither (only
volatile registers, no stack) needs none, and the unwinder treats `[rsp]`
as its return address. Without unwind data, a debugger can't walk the
stack past the function, and an exception passing through it ends the
process.

**The prologue** is a fixed form: push the nonvolatile registers that are
used, then `sub rsp, N`. The pushes plus `N` plus the return address make
`rsp` a multiple of 16 (when the function calls anything, and in every
function, for simplicity). A frame of 4096 bytes or more has to touch each
page as it goes, which the CRT's `__chkstk` does, or an inline loop.

**The epilogue** has to be in the exact form that the unwinder recognizes,
because during an exception it decides whether `rip` is in an epilogue by
reading the instructions there: `add rsp, N` (or `lea rsp, [...]`), then
the `pop`s in the reverse order of the pushes, then `ret` (or a `jmp` for a
tail call). Nothing else can be in between.

**`.pdata`** is 12 bytes per function: the start, the end, and the
`UNWIND_INFO`, each as a 32-bit address relative to the image base, which
in an object is an `IMAGE_REL_AMD64_ADDR32NB` relocation (3) against a
symbol. Entries are sorted by start address, which emission order gives.

**`.xdata`** has an `UNWIND_INFO` per function, 4-byte aligned:

| Bytes | Field |
|---|---|
| 1 | version (1) in bits 0–2, flags in bits 3–7 (0: no handler) |
| 1 | size of the prologue in bytes |
| 1 | count of 2-byte unwind code slots |
| 1 | frame register in bits 0–3, scaled offset in bits 4–7 (both 0 without one) |
| 2 each | the unwind codes, in the reverse order of the prologue, padded to an even count |

An unwind code is the offset of the end of its prologue instruction (1
byte), and an operation (4 bits) with its info (4 bits):

- `UWOP_PUSH_NONVOL` (0), info the register: one slot.
- `UWOP_ALLOC_SMALL` (2), info `(N - 8) / 8`: one slot, for `N` from 8 to
  128.
- `UWOP_ALLOC_LARGE` (1), info 0 and `N / 8` in the next slot: two slots,
  for `N` up to 512K - 8.

For `push rbx; push rsi; sub rsp, 40`, the prologue is 1 + 1 + 4 bytes,
and the codes are `{6, ALLOC_SMALL, 4}`, `{2, PUSH_NONVOL, rsi}`,
`{1, PUSH_NONVOL, rbx}`.

## The pass

The outline, for the user to fill in and change. Going backwards over the
function, the last block first and the last instruction of each block
first:

- **A use** of a value that has no register is its last use, so it's given
  one there. A use of a value that has one uses it.
- **A definition** is where its value's register becomes free. The
  instruction writes its result to that register. A pure instruction whose
  value has no register when it's reached was never used, and is skipped
  without encoding anything (D26, "The SSA pass").
- **Constants** aren't values with registers. They become immediates where
  x64 has a form for one (a signed 32-bit immediate in most instructions),
  and are put in a register at the use otherwise (`xor r32, r32` for 0,
  `mov r32, imm32` for values that fit in 32 bits unsigned, `mov r64,
  imm64` otherwise).
- **Two-operand forms.** x64's arithmetic is `dst = dst op src`. For
  `%3 = ADD %1 %2`, if `%1` has no register yet (this is its last use), it
  can be given `%3`'s register and no `mov` is needed. Otherwise it's `mov
  r3, r1` then `add r3, r2`, or `lea r3, [r1 + r2]`, or swapped for a
  commutative operation.
- **Fixed registers** come from the ABI and from instructions: arguments
  and results, `rax` and `rdx` for `DIV` and `REM`, `cl` for a shift
  count. A value that's needed in a fixed register can be given that
  register when it's first seen (a hint), and moved otherwise.

State, in arrays indexed by instruction (D26, "Instruction format"):

- each value's register, or none,
- each value's stack home or spill slot, or none,

and for each register, the value in it. A 16-bit mask of free registers
makes "find a free one" a bit scan.

### Fusing

Because the pass reaches uses before definitions, an instruction knows how
its value is used when it's encoded:

- **A compare whose only use is the `BR` after it** sets the flags, and
  the `BR` is a `jcc`. `BR c, b` goes to `b` when `c` is zero, so the
  `jcc` has the inverted condition: `BR (LT a, b), :2` is `cmp a, b`,
  `jge :2`.
- **An address `ADD ptr, KINT off`** whose only uses are `LOAD`s and
  `STORE`s becomes `[ptr + off]` in each of them. A `SLOT` used only as an
  address is `[rsp + slot's offset]`.

Both need to know that a value has only one use (or only address uses),
which going backwards doesn't tell you at the first use seen. `ssa_run`
counts the uses (see "Decisions").

### Calls

At a `CALL`, every volatile register is changed by the callee. Going
backwards, the values that hold a volatile register when the `CALL` is
reached are used after it and defined before it, so they're live across
it. Each is moved to a free nonvolatile register, or spilled. Before the
`CALL` in execution order (which the backward walk reaches after the
`CALL`), the arguments are put in `rcx`, `rdx`, `r8`, `r9`, and
`[rsp + 32 + 8 * (i - 4)]`, and the result is in `rax`. The outgoing area,
the home space and stack arguments, starts at `[rsp]`, at the frame's
lowest addresses, and is as large as the largest call needs.

A value that's live across many calls is better off in a nonvolatile
register from the start, which the pass can't know at its last use.
Whether to find that out first (a use's position against the calls) is
left to the pieces.

### Blocks, in two stages

Going backwards, a block's successors have been done before it, except for
a loop's header, which is reached through a back edge before the header
itself (lesson 9, "The backward pass"). So which register a value is in at
a block's start is known for a successor that's later in the order, and
unknown for a back edge.

**Stage 1: values crossing blocks live in memory.** A value that's used in
a block other than the one that defines it, and every phi, gets an 8-byte
home in the frame. Inside a block, values are in registers as above. At a
block's boundaries, no register holds a value:

- A definition of a value with a home also stores it to the home.
- At the start of a block (reached last, going backwards), a value that
  holds a register but wasn't defined in the block is loaded from its home
  there.
- On each edge into a block with phis, the end of the predecessor copies
  each phi operand to the phi's home. The copies are parallel (lesson 8,
  "Ordering"), and so they're sequenced, with a register for a cycle.
- A critical edge (from a `BR`, into a block with several predecessors)
  gets its copies in a stub, out of line (lesson 8, "Critical edges").

This is simple, and correct for any control flow, including back edges.
Its cost is a load and a store for every value that crosses a block,
including `n` in each iteration of `sum_below`'s loop. It gets the
milestone tests running before the hard part.

**Stage 2: values in registers across blocks.** The design question that
lesson 9 left open: finding what's live at each loop header before the
pass, choosing registers for those values first, taking a block's
registers at its end from its successors' starts, and coalescing phis with
their operands. It's decided in a section of this note once stage 1 runs,
with stage 1's code to read. Stage 1's homes become the spill slots.

### Blocks in the output

Blocks are encoded in the IL's order, which is source order. The trap
block is at the end.

- A `JMP` to the next block is nothing.
- A jump forward, going backwards, is to a block that's already been
  encoded, so its distance is known. It's a `rel8` when that fits, and a
  `rel32` otherwise.
- A back edge's target isn't encoded yet, so it's a `jmp rel32` that's
  patched when the header's start is reached.

## Questions for the user

1. **Which direction the code is written.**
   - *Backwards, into a buffer that's filled toward its lowest address*, as
     LuaJIT does. The body's last instruction is written first, ending at
     the buffer's highest address, `E`. Each instruction after that is
     written at the addresses just lower than the instruction that follows
     it in execution. When the function's done, the bytes that were written
     are copied into `Obj.text`, and the relocations' offsets, which are
     recorded as how many bytes lower than `E` they are, are converted to
     offsets in `.text`. The prologue is written last, at the lowest
     addresses, once the nonvolatile registers that were used and the frame
     size are known. The epilogue's contents are unknown when a `RET` is
     reached, since that's the start of the walk. So the epilogue is
     appended to `Obj.text` after the body has been copied there, so it
     starts where the body ends, and each `RET` is a `jmp` to it. The
     `jmp`'s distance is known when it's written, because `E` is fixed. The
     buffer is a fixed 64 MB, 8 bytes for each of the IL's 8M instructions,
     so nothing in it ever moves, and a function that needs more is
     "Function too large.", as for the IL. A `RET` that's the body's last
     instruction needs no `jmp`, and runs into the epilogue.
   - *Forwards*, from a record of the backward pass's decisions. A second
     walk, and a record format to design, but the epilogue can be written
     at each `RET`.

   Suggested: backwards. Offsets from `rsp` don't depend on what's found
   later if the frame is laid out from `[rsp]` toward higher addresses, as
   in the frame table above: the outgoing area (its size from the forward
   scan), the slots (known from `IlFunc.slots`), then the homes and spill
   slots as they're made. Only the pushed registers, the return address,
   and the incoming arguments have offsets that depend on `N` and `k`.
   Of those, the code only refers to the incoming stack arguments, and
   their `PARAM`s are in the entry block, which is reached last, when `N`
   and `k` are known.

2. **Use counts and the other facts the pass needs first.** A forward scan
   in `x64.c` before the backward pass, filling: each value's use count
   (for fusing), whether it's used outside its block (for stage 1's
   homes), and the largest outgoing area. It's target independent except
   for the outgoing area, and could move into the SSA pass if it's
   measured to matter. Suggested: the scan in `x64.c`.

3. **Functions the generator can't compile yet**, such as the prelude's.
   Suggested: the forward scan also notes any instruction that isn't
   supported yet, and the function's body is then `ud2`, with no frame, so
   it needs no unwind data. A test that calls one crashes at once. It's
   removed when the last operation is supported (D25 step 9). The other
   way is to compile only the functions that are reachable from `main`,
   but functions are compiled as they're finished, before that's known.

4. **No frame pointer.** Everything is addressed from `rsp`, since luv has
   no `alloca` (an `ALLOC` is from the arena), so `rsp` doesn't move
   between the prologue and the epilogue. `rbp` is then an ordinary
   nonvolatile register. Debuggers walk the stack from the unwind data.
   Suggested: none.

5. **Frames of 4 KB or more.** Suggested: a `CHECK` until a test needs one,
   then an inline probe loop rather than `__chkstk`, so that a CRT-free
   runtime ([D54](D54-own-linker.md)) doesn't need it.

## Decisions (2026-12-21)

1. **The code is written backwards**, into a buffer that's filled toward
   its lowest address, with the epilogue starting at `E` and each `RET` a
   `jmp` to it, as in question 1. LuaJIT and QBE both emit in this order.
   The cost is that the encoder's calls in the pass read in the reverse of
   execution order, so the pieces' summaries show the generated code in
   execution order next to the walk.
2. **The facts that the pass needs first are found by `ssa_run`**, as it
   writes the new instructions, so that there's no extra walk over the
   function. This was going to be a forward scan in `x64.c`, but a separate
   scan has to find the phis again and work out which predecessor each
   operand is for, and `ssa_run` already knows that. The results are in
   `Ssa`, and don't depend on the target:
   - `num_uses`: how many operands are each instruction's value.
   - `crosses_blocks`: whether the value is used outside the block that
     defines it. A phi's operand is used at the end of the predecessor it's
     for, and a phi always counts as crossing.
   - `calls`: the index of each `CALL` and `CALLENV`. The size of the
     outgoing area depends on the target, so each target finds it from this
     list. On Win64, every argument takes one 8-byte position, so only the
     number of arguments matters (`x64_outgoing_size`). On SysV and arm64 it
     depends on the arguments' types.
3. **`ud2` bodies** for functions with operations that aren't supported
   yet. There's no separate check for them. When the backward pass reaches
   an operation that it doesn't handle, it discards what it's written for
   the function and writes a `ud2` instead.
4. **No frame pointer.** `rbp` is assigned like the other nonvolatile
   registers.
5. **A `CHECK` on frames of 4 KB or more**, until a test needs one.

## Checking it

- **`test/obj/` DISASM tests**, as in D52, show what's generated for small
  functions. Each piece adds one or two.
- **The encoder against `llvm-mc`.** A unittest mode prints the encoder's
  bytes for a list of instruction forms over every register, and a script
  assembles the same text with `llvm-mc -triple x86_64 --show-encoding`
  and compares. That covers the irregular cases (`rsp` and `r12` need a
  SIB byte, `rbp` and `r13` need a displacement, `sil`/`dil` need a REX
  prefix) without writing them out by hand.
- **Unwind data** with `llvm-readobj --unwind` on the Mac and `dumpbin
  /unwindinfo` in the VM. It's only used for real by a debugger or an
  exception before step 6, so the pieces that write it also check a stack
  walk through a frame in the VM by hand, if `cdb` is available there.
- **Running the return-value tests on Windows.** `misc/winvm/run.sh d` runs
  all 45 in the VM, and compares their exit statuses with their `RET`
  headers. `misc\winvm\run.cmd` does the same for the files it's given,
  natively on Windows. The count of wrong ones goes down as the pieces
  land. Step 6 replaces it with native runs in `check_test.py`.

## The pieces

Each is one crit review. "User" or "Claude" is who writes it, from "Who
writes what". Claude writes the tests and the summary for each piece,
including the user's, unless the user would rather.

| # | Piece | Who |
|---|---|---|
| 1a | The encoder's core: register numbers, the downward buffer and its copy into `Obj.text` with relocations, REX, ModRM, SIB, and displacements, and `mov`, `add`/`sub`/`and`/`or`/`xor`/`cmp` (register, immediate, and memory forms), `lea`, `push`, `pop`, `ret`. With the `llvm-mc` check. | Claude |
| 1b | The rest of the integer forms: `imul`, `cqo`, `idiv`/`div`, `neg`, shifts by `cl` and by an immediate, `setcc`, `movzx`/`movsx`/`movsxd`, `cmovcc`, `jcc`/`jmp` with `rel8` and `rel32`, `call rel32` with its relocation, and `ud2`. | Claude |
| 1c | The facts found by `ssa_run` (use counts, uses outside the block, the calls), the outgoing area's size, and the VM test script. The generated bodies still return 0 until 2a. | Claude |
| 2a | The backward pass in one block, with no calls and no spilling: `PARAM` in registers, constants, `ADD` to `XOR`, `RET`. Only the 7 volatile registers, with a `CHECK` on running out. A `ud2` body for a function with any other operation. | User |
| 2b | Fixed registers and hints: parameters 1 to 4 arrive in `rcx`, `rdx`, `r8`, `r9`, the result goes in `rax`, and values are given the register that they'll be needed in where possible. | User |
| 2c | `MUL`, `DIV`, `UDIV`, `REM`, `UREM` (`rax`/`rdx`), shifts (`cl`), `NEG`, `MIN`/`MAX` with `cmov`, extensions and `TRUNC`, and compares that make 0 or 1 (`setcc`). | User |
| 2d | The frame: prologue and epilogue. The pass reports which nonvolatile registers it used and the frame's size, and the nonvolatile registers can then be assigned. `.xdata`, `.pdata`, and `ADDR32NB` in the COFF writer were part of this, and are deferred (2026-12-27) until native code is debugged or exceptions have to pass through it. | Claude |
| 3a | `SLOT`, `LOAD`, `STORE`: the slots' layout in the frame, narrow loads and stores, and fusing addresses. Parameters from 5 on, from the stack. | User |
| 3b | Direct `CALL`s: arguments, the home space and stack arguments, the result, and values live across the call. | User |
| 3d | `ZERO` and `COPY`, moved here from step 8. See "After 3a". | User |
| 3e1 | The data sections and relocations in the object, and memory operands relative to `rip`, moved here from step 7. See "After 3a". | Claude |
| 3e2 | Addresses of data in the code generator. See "After 3a". | User |
| 3c | Spilling within a block, when more values are live than there are registers. | User |
| 4a | Several blocks, with stage 1's homes: `BLOCK`, `JMP`, `BR`, forward and back edge jumps, and fusing a compare with its `BR`. | User |
| 4b | Phis, through their homes: the copies on each edge, their order, and stubs for critical edges. Milestone: the 38 tests pass in the VM. | User |
| 4c | Stage 2, written up in this note first. | User |

### After 3a (2026-12-28)

3a gives variables a place in the frame, but a struct or array variable
also needs `ZERO` or `COPY` for its initial value, and a global needs its
address. Those were in later steps ([D25](D25-backend.md) steps 7 and 8).
Neither needs the ABI or runtime parts of those steps, so they're done
here, as 3d and 3e. The order is 3a, 3d, 3e, 3c, and then 4a to 4c. 3b is
done.

**3d: `ZERO` and `COPY`.** Both have addresses as operands, and the size and
alignment are in the `AggInfo`. `ZERO addr, agg` has the `AggId` as its
second operand, and `COPY dst, src` has it in the `EXT` that follows it.

- *Small ones* are a `mov` for each 8 bytes, and then for the 4, 2, and 1
  that are left, using a volatile register as a temporary. The offsets are
  added to the operand's address, so a slot is `[rsp + offset]` as it is for
  3a's loads and stores, and needs no register for its address.
- *Large ones* are `rep stosb` or `rep movsb`. These need `rdi`, `rcx`, and
  `rax`, or `rdi`, `rsi`, and `rcx`, which is what `reserve_specific_regs`
  and `operand_to_specific_reg` are for. `rdi` and `rsi` are nonvolatile, so
  they also have to be in `used_regs`, for the prologue to save them. The
  encoder needs both instructions.
- *The limit between them* is suggested as 64 bytes. It hasn't been measured.

A frame of 4 KB or more is still a `CHECK`, so a large array variable fails
there.

**3e: addresses of data.** A constant of type `IT_DATA` is an address, and
can be any operand. The front end only uses a function's address (`IT_SYM`)
directly as the callee of a `CALL`. A function value is constant data with
the function's address in it.

- *3e1, the object (2026-12-30)*: an `ObjReloc` can refer to data. The COFF
  writer writes `.rdata`, `.data`, and `.bss`, with `ADDR64` relocations for
  the addresses inside data ([D52](D52-objects-coff.md)). An `X64Mem` can be
  data plus an offset, which is encoded as `[rip + offset]` with a `REL32`
  relocation.
- *3e2, the code generator*: a `LOAD`, `STORE`, `ZERO`, or `COPY` uses the
  data's `X64Mem` directly, through `operand_to_mem`. Where the address is
  needed in a register, it's a `lea`. The constant's value is the `DataId`,
  so it must never be used as an immediate.

After it, globals, string constants, and the initial values of structs can
be used in `test/obj/`.

**What's left for later steps.** Every operation without a piece in the
table above:

| Operation | Step in D25 |
|---|---|
| Scalar `foreign` calls whose result is narrower than 32 bits. Only `al` or `ax` is defined for these in Win64, so the result has to be extended after the call. Until then all of `eax` is used, which can give the wrong value with no error. | 7 |
| `CTX`, `ALLOC` | 7 |
| `PARAMAGG`, `ARGAGG`, `RESULTAGG`, and `RET` of an aggregate | 8 |
| `TRAP`, `CALLENV`, `CALL`s to a function value | 9 |
| Floats: `f32` and `f64` in every operation that can have them, and `FEXT`, `FTRUNC`, `ITOF`, `UTOF`, `FTOI`, and `FTOU` | 9 |

Claude's pieces 1a to 1c come first, so that 2a starts with the encoder,
the use counts, and the VM script in place. 2d can be written while the user
writes 2b and 2c.

## Still open

- Stage 2's design (piece 4c).
- Whether values live across calls are found before the pass, to put them
  in nonvolatile registers from the start (3b).
- The spill choice for stage 2 (4c). 3c evicts the value defined earliest
  (the lowest instruction index), decided 2026-12-30. In stage 1 it's rarely
  needed: no block in the tests or luvformat has more than 12 values live at
  once, and at a call the value in the way is the one that's evicted. With
  values in registers across blocks, luvformat has functions with up to 27
  live, and the earliest definition is often one from before a loop that uses
  it, so 4c needs a choice that knows about loops and later uses.
