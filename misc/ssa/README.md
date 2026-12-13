# SSA lessons

Lessons on SSA, for writing the SSA pass ([D26](../design/D26-il.md), "The
SSA pass") and then the code generator's handling of phis
([D25](../design/D25-backend.md), "Bring-up"). Each one starts from real
`luv il` output.

Figures are graphviz sources in `fig/`. `render.sh` regenerates the `.svg`
next to each `.dot`, and the `.svg` files are checked in.

| Lesson | Topic | Reading |
|---|---|---|
| [1](01-why-ssa.md) | Why SSA: variables and values, what the raw IL makes hard, phis by hand | |
| [2](02-dominance.md) | CFGs, predecessors, and dominance, and why luv's structured control flow makes one forward walk exact | EaC 9.2.1 (p. 452), 9.3.2 (p. 472) |
| [3](03-phis.md) | What a phi means: parallel copies on incoming edges, swaps, `and` and `or`, trivial phis | EaC 9.3 and 9.3.1 (pp. 469–471) |
| [4](04-classic-construction.md) | The classic construction: phi placement, minimal, semi-pruned, and pruned SSA, and renaming | EaC 9.3.3 (p. 475), 9.3.4 (p. 479) |
| [5](05-luvr-construction.md) | How luvr's pass builds SSA: the forward walk, lookups, and loop header phis from each loop's stored slots | |
| [6](06-promotion.md) | Which slots are promoted: escaped addresses and aggregates | |
| [7](07-fold-cse.md) | Folding, and CSE limited to dominating blocks | EaC 8.4.1 (p. 395), 10.5.2 (p. 544) |
| [8](08-leaving-ssa.md) | Leaving SSA: critical edges, the lost-copy and swap problems, ordering copies | EaC 9.3.5 (p. 485) |
| [9](09-registers.md) | Liveness, assigning registers on SSA, and the backward pass | EaC 9.2.2 (p. 456), 13.2 (p. 665), 13.3.2 (p. 677), 13.5.3 (p. 704) |

EaC is *Engineering a Compiler* (Cooper and Torczon, 3rd ed., 2023), with
the book's printed page numbers. The papers below are the original sources,
and are denser than the lessons or EaC.

[The cheat sheet](cheatsheet.md) lists the steps for working through a
function by hand, in order.

Lessons 5 to 9 are built around `ssa.py`, a model of the pass in Python.
It reads `luv il` output (or compiles a `.luv` file with `out/md/luv`) and
prints the SSA version. Its options show each step, so the lessons' exercises
are "predict, then run it" rather than working through by hand:

```
ssa.py file.luv                # SSA for each function
ssa.py --trace file.luv        # each lookup and phi, as it happens
ssa.py --fold --cse file.luv   # with folding and CSE
ssa.py --copies file.luv       # phis replaced by copies
ssa.py --live file.luv         # what's live after each instruction
ssa.py --dot out.dot file.luv  # a graphviz CFG
ssa.py --check ...             # also run both in interp.py and compare
```

`--func NAME` limits the output to one function. `--check` passes on every
test in `test/` that runs, with any combination of the other options except
`--no-split` and `--no-sequence`, which turn off fixes so that lesson 8 can
show what goes wrong without them.
`examples/` has inputs used by lesson 8 that are hard to make from luv
code.

## References

- Braun, Buchwald, Hack, Leißa, Mallon, Zwinkau, "Simple and Efficient
  Construction of Static Single Assignment Form", CC 2013.
- Cooper, Harvey, Kennedy, "A Simple, Fast Dominance Algorithm", 2001.
- Cytron, Ferrante, Rosen, Wegman, Zadeck, "Efficiently Computing Static
  Single Assignment Form and the Control Dependence Graph", TOPLAS 1991.
- Rastello and Bouchez Tichadou (eds.), *SSA-based Compiler Design*,
  Springer 2022 (the "SSA book"). A pre-publication draft is freely
  available online.
- Boissinot, Darte, Rastello, Dupont de Dinechin, Guillon, "Revisiting
  Out-of-SSA Translation for Correctness, Code Quality, and Efficiency",
  CGO 2009.
