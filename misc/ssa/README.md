# SSA lessons

Lessons on SSA, for writing the SSA pass ([D26](../design/D26-il.md), "The
SSA pass") and then the code generator's handling of phis
([D25](../design/D25-backend.md), "Bring-up"). Each one starts from real
`luv il` output.

Figures are graphviz sources in `fig/`. `render.sh` regenerates the `.svg`
next to each `.dot`, and the `.svg` files are checked in.

| Lesson | Topic | Reading |
|---|---|---|
| [1](01-why-ssa.md) | Why SSA: variables and values, what the raw IL makes hard, phis by hand | SSA book ch. 1. Braun et al. §1 (optional) |
| [2](02-dominance.md) | CFGs, predecessors, and dominance, and why luv's structured control flow makes one forward walk exact | Cooper, Harvey, and Kennedy. SSA book ch. 2–3 |
| 3 | What a phi means: parallel copies on incoming edges. `and`, `or`, and comprehension accumulators | SSA book ch. 1–2 |
| 4 | The classic construction: dominance frontiers, phi placement, renaming | Cytron et al. SSA book ch. 3 |
| 5 | Braun et al.'s construction, and D26's variant with per-loop stored lists | Braun et al. (all of it) |
| 6 | Which slots to promote: escapes and address-taken locals | |
| 7 | Folding, CSE, and value numbering under dominance | SSA book, the value numbering chapters |
| 8 | Leaving SSA: critical edges, the lost copy and swap problems, sequencing parallel copies | Boissinot et al. SSA book, destruction chapters |
| 9 | Liveness and register allocation on SSA, chordal interference, and the backward pass | SSA book, register allocation chapters |

Lessons 1 and 2 are written. Later lessons are written one at a time, and the
topics and readings may change as they are.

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
