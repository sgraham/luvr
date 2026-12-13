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
| 5 | Braun et al.'s construction, and D26's variant with per-loop stored lists | |
| 6 | Which slots to promote: escapes and address-taken locals | |
| 7 | Folding, CSE, and value numbering under dominance | EaC 8.4.1 (p. 395), 8.5.1 (p. 411) |
| 8 | Leaving SSA: critical edges, the lost copy and swap problems, sequencing parallel copies | EaC 9.3.5 (p. 485) |
| 9 | Liveness and register allocation on SSA, and the backward pass | EaC 9.2.2 (p. 456), 13.2 and 13.5.3, "Allocation Based on SSA Names" (p. 704) |

EaC is *Engineering a Compiler* (Cooper and Torczon, 3rd ed., 2023), with
the book's printed page numbers. The papers below are the original sources,
and are denser than the lessons or EaC.

[The cheat sheet](cheatsheet.md) lists the steps for working through a
function by hand, in order.

Lessons 1 to 4 are written. Later lessons are written one at a time, and
the topics and readings may change as they are.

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
