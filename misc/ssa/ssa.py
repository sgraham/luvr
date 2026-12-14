#!/usr/bin/env python3

# A prototype of the SSA pass (D26, "The SSA pass"), for the lessons in this
# directory. It reads `luv il` output, promotes slots to SSA values with phis,
# and prints the result. --trace prints each step of the lookup as it happens,
# --fold and --cse add folding and common subexpression elimination, and
# --check runs the result in interp.py and compares it with the raw IL.
#
#   ssa.py [options] file.luv|file.il
#
# A .luv file is compiled with `luv il` first. Only the functions that aren't
# in the prelude are printed, unless --func or --all says otherwise.
#
# It's a model of the C pass, not a copy of it. It has whole-function
# information the C pass gets from the front end (escapes, each loop's stored
# slots), and it computes those itself from the IL. The PHI syntax is the
# lessons' notation. interp.py doesn't run phis, so --check turns each one
# back into a slot that's stored at the end of each predecessor.

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from dataclasses import dataclass, field

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import interp  # noqa: E402

Operand = interp.Operand

PROMOTABLE_TYPES = {"i32", "i64", "f32", "f64"}

# Operations whose result only depends on their operands, so that two with
# the same operands are the same value.
PURE_OPS = (
    set(interp.ARITH) | set(interp.COMPARE) | set(interp.UNSIGNED_COMPARE)
    | set(interp.NARROW) |
    {"NEG", "TRUNC", "SEXT32", "ZEXT32", "ITOF", "UTOF", "FTOI", "FTOU", "FTRUNC", "FEXT", "SLOT"})


@dataclass
class SlotDecl:
    text: str  # the slot line as dumped
    ty: str  # a scalar type, or "#n" for an aggregate
    name: str | None
    escaped: bool  # as the front end marked it


@dataclass
class Line:
    ins: interp.Ins
    comments: list[str]  # the source lines dumped just before it


@dataclass
class Block:
    label: int
    lines: list[Line]
    # Comments after the block's last instruction, or in an empty block.
    trailing: list[str] = field(default_factory=list)
    succs: list[int] = field(default_factory=list)
    preds: list[int] = field(default_factory=list)


@dataclass
class Func:
    header: str
    name: str
    slots: list[SlotDecl]
    blocks: list[Block]  # in the dump's order


@dataclass
class Phi:
    result: int
    ty: str
    slot: int
    # One (predecessor, value) per predecessor, in the block's predecessor
    # order. The value is None until it's known.
    args: list[tuple[int, Operand | None]]


@dataclass
class OutBlock:
    label: int
    phis: list[Phi] = field(default_factory=list)
    lines: list[Line] = field(default_factory=list)
    trailing: list[str] = field(default_factory=list)


def parse_funcs(text):
    preamble = []
    funcs = []
    f = None
    comments = []
    for raw in text.split("\n"):
        line = raw.strip()
        # Aggregates and data can come between functions, for instances of
        # generics. interp.py needs them all, so they all go in the preamble.
        if line.startswith(("agg ", "data ")):
            preamble.append(raw)
            f = None
        elif line.startswith("func "):
            f = Func(line, line.split()[-1][1:], [], [])
            funcs.append(f)
            comments = []
        elif f is None:
            preamble.append(raw)
        elif not line:
            if f.blocks:
                f.blocks[-1].trailing += comments
            comments = []
        elif line.startswith("slot "):
            words = line.split()
            escaped = words[2] == "escaped"
            if escaped:
                words.pop(2)
            f.slots.append(SlotDecl(line, words[2], words[3] if len(words) > 3 else None, escaped))
        elif line.startswith(":"):
            if f.blocks:
                f.blocks[-1].trailing += comments
            comments = []
            f.blocks.append(Block(int(line.split()[0][1:]), []))
        elif line.startswith(";"):
            comments.append(line)
        else:
            f.blocks[-1].lines.append(Line(interp.parse_ins(line), comments))
            comments = []
    return "\n".join(preamble).rstrip() + "\n", funcs


def terminator(block):
    if block.lines and block.lines[-1].ins.op in ("JMP", "BR", "RET", "TRAP"):
        return block.lines[-1].ins
    return None


def fill_edges(f):
    for n, b in enumerate(f.blocks):
        last = terminator(b)
        nxt = [f.blocks[n + 1].label] if n + 1 < len(f.blocks) else []
        if last is None:
            b.succs = nxt
        elif last.op == "JMP":
            b.succs = [last.operands[0].val]
        elif last.op == "BR":
            b.succs = [last.operands[1].val] + nxt
        else:
            b.succs = []


def reachable_labels(f):
    by_label = {b.label: b for b in f.blocks}
    seen = set()
    work = [f.blocks[0].label]
    while work:
        label = work.pop()
        if label in seen:
            continue
        seen.add(label)
        work += by_label[label].succs
    return seen


def fmt_operand(o):
    prefix = {"ins": "%", "block": ":", "slot": "$", "sym": "@", "agg": "#"}
    if o.kind in prefix:
        return f"{prefix[o.kind]}{o.val}"
    if o.kind == "float":
        return repr(o.val)
    return str(o.val)


def fmt_ins(ins):
    s = ""
    if ins.result is not None:
        s = f"%{ins.result} = "
    s += ins.op
    if ins.ty:
        s += " " + ins.ty
    for o in ins.operands:
        s += " " + fmt_operand(o)
    return s


def fmt_phi(phi):
    args = " ".join(f"[:{p} {fmt_operand(v) if v else '?'}]" for p, v in phi.args)
    return f"%{phi.result} = PHI {phi.ty} {args}"


def same_operand(a, b):
    return a.kind == b.kind and a.val == b.val


class Pass:

    def __init__(self, f, fold, cse, trace):
        self.f = f
        self.do_fold = fold
        self.do_cse = cse
        self.tracing = trace
        self.out = []
        fill_edges(f)
        live = reachable_labels(f)
        self.dropped = [b.label for b in f.blocks if b.label not in live]
        f.blocks = [b for b in f.blocks if b.label in live]
        for b in f.blocks:
            b.succs = [s for s in b.succs if s in live]
        self.by_label = {b.label: b for b in f.blocks}
        for b in f.blocks:
            for s in b.succs:
                self.by_label[s].preds.append(b.label)
        self.order = {b.label: n for n, b in enumerate(f.blocks)}
        self.find_promoted()
        self.find_loops()
        self.next_result = 1 + max(
            (l.ins.result for b in f.blocks for l in b.lines if l.ins.result is not None),
            default=0)
        # The current value of each promoted slot, by block. While a block is
        # being walked, it's the value so far. After, it's the value at its end.
        self.current = {}
        self.idom = {}
        self.done = set()
        self.phis = {b.label: [] for b in f.blocks}
        # A raw instruction's result, by its number, to what replaced it.
        self.replaced = {}
        # Pure instructions seen so far, by (op, type, operands), to
        # (result, block).
        self.cse_table = {}

    def trace(self, depth, msg):
        if self.tracing:
            self.out.append("  " + "  " * depth + msg)

    def slot_desc(self, k):
        name = self.f.slots[k].name
        return f"${k} {name}" if name else f"${k}"

    # A slot is promoted if it's a scalar and its address is only ever used
    # as the address of a LOAD or STORE of its own type.
    def find_promoted(self):
        slot_of = {}
        for b in self.f.blocks:
            for l in b.lines:
                if l.ins.op == "SLOT":
                    slot_of[l.ins.result] = l.ins.operands[0].val
        self.slot_of = slot_of
        escaped = {}
        for b in self.f.blocks:
            for l in b.lines:
                ins = l.ins
                for i, o in enumerate(ins.operands):
                    if o.kind != "ins" or o.val not in slot_of:
                        continue
                    k = slot_of[o.val]
                    ty = self.f.slots[k].ty
                    direct = ((ins.op == "LOAD" and i == 0) or (ins.op == "STORE" and i == 1))
                    if not direct:
                        escaped.setdefault(k, f"its address is used by {ins.op}")
                    elif ins.ty != ty:
                        escaped.setdefault(k, f"it's accessed as {ins.ty}")
        # The front end's flag has to match exactly: a missing one would be a
        # miscompile, and an extra one a slot that isn't promoted for nothing.
        for k, s in enumerate(self.f.slots):
            found = k in escaped or s.ty not in PROMOTABLE_TYPES
            if s.escaped != found:
                sys.exit(f"@{self.f.name} ${k}: the front end's escaped is {s.escaped}, "
                         f"but the IL says {found}")
        self.promoted = set()
        self.not_promoted = {}
        for k, s in enumerate(self.f.slots):
            if s.ty not in PROMOTABLE_TYPES:
                self.not_promoted[k] = "it's an aggregate"
            elif k in escaped:
                self.not_promoted[k] = escaped[k]
            else:
                self.promoted.add(k)

    def is_promoted_addr(self, o):
        return o.kind == "ins" and self.slot_of.get(o.val) in self.promoted

    # A loop is the blocks from its header to the last block with a back
    # edge to it. Structured control flow means nothing else is in between.
    def find_loops(self):
        self.back_preds = {}
        last = {}
        for b in self.f.blocks:
            for p in b.preds:
                if self.order[p] >= self.order[b.label]:
                    self.back_preds.setdefault(b.label, []).append(p)
                    last[b.label] = max(last.get(b.label, -1), self.order[p])
        self.stored = {}
        for h, end in last.items():
            stored = []
            for b in self.f.blocks[self.order[h]:end + 1]:
                for l in b.lines:
                    if l.ins.op == "STORE" and self.is_promoted_addr(l.ins.operands[1]):
                        k = self.slot_of[l.ins.operands[1].val]
                        if k not in stored:
                            stored.append(k)
            self.stored[h] = stored

    def forward_preds(self, label):
        return [p for p in self.by_label[label].preds if self.order[p] < self.order[label]]

    def common(self, a, b):
        while a != b:
            while self.order[a] > self.order[b]:
                a = self.idom[a]
            while self.order[b] > self.order[a]:
                b = self.idom[b]
        return a

    def dominates(self, a, b):
        while self.order[b] > self.order[a]:
            b = self.idom[b]
        return a == b

    def new_result(self):
        n = self.next_result
        self.next_result += 1
        return n

    def zero(self, k):
        ty = self.f.slots[k].ty
        return Operand("float", 0.0) if ty in ("f32", "f64") else Operand("int", 0)

    def new_phi(self, label, k, depth):
        phi = Phi(self.new_result(), self.f.slots[k].ty, k,
                  [(p, None) for p in self.by_label[label].preds])
        self.phis[label].append(phi)
        value = Operand("ins", phi.result)
        self.current[label][k] = value
        return phi, value

    # The back edge operands of a header's phi come from the end of the loop.
    # If that block has already been walked, they can be found now.
    def fill_back_edges(self, label, phi, depth):
        for i, (p, v) in enumerate(phi.args):
            if v is None and p in self.done:
                self.trace(depth, f":{p} (back edge) is already done, asking it")
                phi.args[i] = (p, self.read(phi.slot, p, depth + 1))

    # The value of slot k at the current point of block label, or at its end
    # if it's already been walked.
    def read(self, k, label, depth):
        cur = self.current[label]
        if k in cur:
            self.trace(depth, f":{label} has {fmt_operand(cur[k])}")
            return cur[k]
        fwd = self.forward_preds(label)
        if not fwd:
            self.trace(
                depth, f":{label} is the start of the function, and nothing stored "
                f"{self.slot_desc(k)}, so it's zero")
            value = self.zero(k)
            cur[k] = value
            return value
        if len(fwd) == 1:
            self.trace(depth, f":{label} has nothing yet, asking its predecessor :{fwd[0]}")
            value = self.read(k, fwd[0], depth + 1)
            cur[k] = value
            return value
        names = " ".join(f":{p}" for p in fwd)
        self.trace(depth, f":{label} has nothing yet, asking its predecessors {names}")
        values = [self.read(k, p, depth + 1) for p in fwd]
        if all(same_operand(v, values[0]) for v in values):
            self.trace(depth, f"all the same, so :{label} gets {fmt_operand(values[0])}")
            cur[k] = values[0]
            return values[0]
        phi, value = self.new_phi(label, k, depth)
        for i, (p, _) in enumerate(phi.args):
            if p in fwd:
                phi.args[i] = (p, values[fwd.index(p)])
        self.trace(depth, f"different, so a phi in :{label}: {fmt_phi(phi)}")
        self.fill_back_edges(label, phi, depth)
        return value

    def map_operand(self, o):
        if o.kind == "ins" and o.val in self.replaced:
            return self.replaced[o.val]
        return o

    def fold(self, ins):
        ops = ins.operands
        consts = all(o.kind == "int" for o in ops)
        if ins.ty in interp.BITS and consts and ops:
            vals = [o.val for o in ops]
            try:
                if ins.op in interp.ARITH:
                    return Operand(
                        "int", interp.wrap(ins.ty, interp.ARITH[ins.op](interp.BITS[ins.ty],
                                                                        *vals)))
                if ins.op in interp.COMPARE:
                    return Operand("int", int(interp.COMPARE[ins.op](*vals)))
                if ins.op in interp.UNSIGNED_COMPARE:
                    n = interp.BITS[ins.ty]
                    a, b = (interp.unsigned(n, v) for v in vals)
                    return Operand("int", int(interp.COMPARE[interp.UNSIGNED_COMPARE[ins.op]](a,
                                                                                              b)))
                if ins.op in interp.NARROW:
                    bits, signed = interp.NARROW[ins.op]
                    v = interp.unsigned(bits, vals[0])
                    if signed and v >= 1 << (bits - 1):
                        v -= 1 << bits
                    return Operand("int", v)
                if ins.op in ("TRUNC", "SEXT32"):
                    return Operand("int", interp.wrap("i32", vals[0]))
                if ins.op == "ZEXT32":
                    return Operand("int", vals[0] & 0xFFFFFFFF)
                if ins.op == "NEG":
                    return Operand("int", interp.wrap(ins.ty, -vals[0]))
            except interp.Error:
                return None
        if len(ops) == 2 and ins.ty in interp.BITS:
            a, b = ops

            def is_const(o, v):
                return o.kind == "int" and o.val == v

            if ins.op in ("ADD", "OR", "XOR") and is_const(b, 0):
                return a
            if ins.op in ("ADD", "OR", "XOR") and is_const(a, 0):
                return b
            if ins.op in ("SUB", "SHL", "SHR", "SAR") and is_const(b, 0):
                return a
            if ins.op == "MUL" and is_const(b, 1):
                return a
            if ins.op == "MUL" and is_const(a, 1):
                return b
            if ins.op in ("AND", "OR") and same_operand(a, b):
                return a
        return None

    def copy(self, label, line, depth):
        ins = line.ins
        new = interp.Ins(ins.result, ins.op, ins.ty, [self.map_operand(o) for o in ins.operands])
        if self.do_fold and ins.result is not None:
            folded = self.fold(new)
            if folded is not None:
                self.trace(depth, f"{fmt_ins(new)} folds to {fmt_operand(folded)}")
                self.replaced[ins.result] = folded
                return None
        if self.do_cse and ins.result is not None and ins.op in PURE_OPS:
            key = (new.op, new.ty, tuple((o.kind, o.val) for o in new.operands))
            for value, where in self.cse_table.get(key, []):
                if self.dominates(where, label):
                    self.trace(
                        depth, f"{fmt_ins(new)} is the same as {fmt_operand(value)} "
                        f"in :{where}, which dominates :{label}")
                    self.replaced[ins.result] = value
                    return None
            self.cse_table.setdefault(key, []).append((Operand("ins", ins.result), label))
        return Line(new, line.comments)

    def run(self):
        f = self.f
        self.out.append(f"; {f.name}")
        if self.dropped:
            self.trace(0, "unreachable, dropped: " + " ".join(f":{b}" for b in self.dropped))
        for k in sorted(self.promoted):
            self.trace(0, f"promoting {self.slot_desc(k)}")
        for k, why in self.not_promoted.items():
            self.trace(0, f"not promoting {self.slot_desc(k)}: {why}")
        blocks = []
        for b in f.blocks:
            label = b.label
            self.current[label] = {}
            out = OutBlock(label, trailing=b.trailing)
            blocks.append(out)
            fwd = self.forward_preds(label)
            if fwd:
                d = fwd[0]
                for p in fwd[1:]:
                    d = self.common(d, p)
                self.idom[label] = d
            desc = f":{label}"
            if b.preds:
                desc += ", preds " + " ".join(f":{p}" for p in b.preds)
            if label in self.idom:
                desc += f", idom :{self.idom[label]}"
            self.trace(0, desc)
            if label in self.back_preds:
                stored = [self.slot_desc(k) for k in self.stored[label]]
                self.trace(
                    1, "loop header, back edges from " + " ".join(f":{p}"
                                                                  for p in self.back_preds[label]) +
                    ", stored in the loop: " + (", ".join(stored) if stored else "nothing"))
                for k in self.stored[label]:
                    phi, _ = self.new_phi(label, k, 1)
                    for i, (p, _) in enumerate(phi.args):
                        if p in fwd:
                            self.trace(2, f"{self.slot_desc(k)} from :{p}:")
                            phi.args[i] = (p, self.read(k, p, 3))
                    self.trace(1, f"phi for {self.slot_desc(k)}: {fmt_phi(phi)}")
            for line in b.lines:
                ins = line.ins
                if ins.op == "SLOT" and ins.operands[0].val in self.promoted:
                    if line.comments:
                        out.lines.append(Line(None, line.comments))
                    continue
                if ins.op == "STORE" and self.is_promoted_addr(ins.operands[1]):
                    k = self.slot_of[ins.operands[1].val]
                    value = self.map_operand(ins.operands[0])
                    self.trace(1, f"store {fmt_operand(value)} to {self.slot_desc(k)}")
                    self.current[label][k] = value
                    if line.comments:
                        out.lines.append(Line(None, line.comments))
                    continue
                if ins.op == "LOAD" and self.is_promoted_addr(ins.operands[0]):
                    k = self.slot_of[ins.operands[0].val]
                    self.trace(1, f"%{ins.result} = load of {self.slot_desc(k)}:")
                    value = self.read(k, label, 2)
                    self.replaced[ins.result] = value
                    self.trace(1, f"%{ins.result} is {fmt_operand(value)}")
                    if line.comments:
                        out.lines.append(Line(None, line.comments))
                    continue
                new = self.copy(label, line, 1)
                if new is not None:
                    out.lines.append(new)
                elif line.comments:
                    out.lines.append(Line(None, line.comments))
            self.done.add(label)
            for s in b.succs:
                if self.order[s] > self.order[label]:
                    continue
                for phi in self.phis[s]:
                    for i, (p, v) in enumerate(phi.args):
                        if p == label and v is None:
                            self.trace(1, f"back edge to :{s}, {self.slot_desc(phi.slot)}:")
                            phi.args[i] = (p, self.read(phi.slot, label, 2))
                            self.trace(1, f"now {fmt_phi(phi)}")
        # Operands that referred to a replaced value before it was replaced,
        # such as a phi's operand from a back edge.
        for out in blocks:
            out.phis = self.phis[out.label]
            for phi in out.phis:
                phi.args = [(p, self.map_operand(v)) for p, v in phi.args]
        self.blocks = blocks
        return blocks

    def text(self, lower=False):
        f = self.f
        lines = [f.header]
        for k, s in enumerate(f.slots):
            if lower or k not in self.promoted:
                lines.append("  " + s.text)
        extra = []
        if lower:
            # Each phi becomes a slot, stored at the end of each predecessor
            # and loaded at the start of its block.
            phi_slot = {}
            for out in self.blocks:
                for phi in out.phis:
                    phi_slot[phi.result] = len(f.slots) + len(extra)
                    extra.append(f"  slot ${phi_slot[phi.result]} {phi.ty}")
            lines += extra
        elif self.promoted:
            lines.append("  ; promoted: " +
                         ", ".join(self.slot_desc(k) for k in sorted(self.promoted)))
        for out in self.blocks:
            lines.append(f":{out.label}")
            for phi in out.phis:
                if lower:
                    addr = self.new_result()
                    lines.append(f"  %{addr} = SLOT ${phi_slot[phi.result]}")
                    lines.append(f"  %{phi.result} = LOAD {phi.ty} %{addr}")
                else:
                    lines.append("  " + fmt_phi(phi))
            body = []
            for line in out.lines:
                body += ["  " + c for c in line.comments]
                if line.ins is not None:
                    body.append("  " + fmt_ins(line.ins))
            if lower:
                stores = []
                for s in self.by_label[out.label].succs:
                    for phi in self.phis[s]:
                        for p, v in phi.args:
                            if p == out.label:
                                addr = self.new_result()
                                stores.append(f"  %{addr} = SLOT ${phi_slot[phi.result]}")
                                stores.append(f"  STORE {phi.ty} {fmt_operand(v)} %{addr}")
                last = out.lines[-1].ins if out.lines and out.lines[-1].ins else None
                if last is not None and last.op in ("JMP", "BR", "RET", "TRAP"):
                    body = body[:-1] + stores + body[-1:]
                else:
                    body += stores
            lines += body
            lines += ["  " + c for c in out.trailing]
        return "\n".join(lines) + "\n"


def dot(p):

    def esc(s):
        return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")

    lines = [
        f"digraph {p.f.name.replace('.', '_')} {{",
        '    node [shape=plaintext, fontname="monospace", fontsize=11];'
    ]
    for out in p.blocks:
        rows = [f'<TR><TD ALIGN="LEFT"><B>:{out.label}</B></TD></TR>']
        for phi in out.phis:
            rows.append(f'<TR><TD ALIGN="LEFT" BGCOLOR="#d4f0d4">{esc(fmt_phi(phi))}</TD></TR>')
        for line in out.lines:
            if line.ins is not None:
                rows.append(f'<TR><TD ALIGN="LEFT">{esc(fmt_ins(line.ins))}</TD></TR>')
        table = ('<TABLE BORDER="1" CELLBORDER="0" CELLSPACING="0" CELLPADDING="2">' +
                 "".join(rows) + "</TABLE>")
        lines.append(f"    b{out.label} [label=<{table}>];")
    for b in p.f.blocks:
        for s in b.succs:
            style = " [style=bold]" if p.order[s] <= p.order[b.label] else ""
            lines.append(f"    b{b.label} -> b{s}{style};")
    lines.append("}")
    return "\n".join(lines) + "\n"


# Turns one edge's parallel copies, (destination, source) pairs, into copies
# done one at a time. A copy can be done once no other pending copy still
# reads its destination. When every pending copy's destination is still
# read by another, they're all in cycles, and one destination is saved in a
# temporary first. Returns (destination, source) pairs, where a destination
# of None is the temporary.
def sequence_copies(copies):
    pending = [(d, s) for d, s in copies if not (s.kind == "ins" and s.val == d)]
    done = []
    temp = None
    while pending:
        read = {s.val for _, s in pending if s.kind == "ins"}
        ready = [c for c in pending if c[0] not in read]
        if ready:
            done.append(ready[0])
            pending.remove(ready[0])
            continue
        d = pending[0][0]
        done.append((None, Operand("ins", d)))
        temp = Operand("temp", d)
        pending = [(dd, temp if (ss.kind == "ins" and ss.val == d) else ss) for dd, ss in pending]
    return done


def copy_ins(ty, dst, src):
    # interp.py doesn't check that a value is only assigned once, so a copy
    # can be an instruction that leaves its operand unchanged.
    if ty in ("f32", "f64"):
        return interp.Ins(dst, "MUL", ty, [src, Operand("float", 1.0)])
    return interp.Ins(dst, "ADD", ty, [src, Operand("int", 0)])


# The SSA function with each phi turned into copies at the end of its
# predecessors, as a code generator would. An edge from a block with
# several successors to a block with several predecessors (a critical edge)
# has nowhere to put its copies without them also running on another edge,
# so it gets a new block. Returns the IL text and a description of each
# edge's copies.
def lower_to_copies(p, split=True, sequence=True):
    report = []
    label_next = 1 + max(b.label for b in p.f.blocks)
    blocks = [OutBlock(b.label, [], list(b.lines), b.trailing) for b in p.blocks]
    tail = []
    for out in list(blocks):
        succs = p.by_label[out.label].succs
        for s in succs:
            phis = p.phis[s]
            if not phis:
                continue
            copies = []
            for phi in phis:
                for pred, v in phi.args:
                    if pred == out.label:
                        copies.append((phi.result, v))
            ty_of = {phi.result: phi.ty for phi in phis}
            seq = sequence_copies(copies) if sequence else copies
            temp = p.new_result()
            lines = []
            desc = []
            for d, src in seq:
                ty = ty_of[d] if d is not None else ty_of[src.val]
                if src.kind == "temp":
                    src = Operand("ins", temp)
                lines.append(Line(copy_ins(ty, temp if d is None else d, src), []))
                desc.append(f"{'%' + str(temp) + ' (temp)' if d is None else '%' + str(d)} := "
                            f"{fmt_operand(src)}")
            critical = len(succs) > 1 and len(p.by_label[s].preds) > 1
            where = f"edge :{out.label} -> :{s}"
            if critical and not split:
                where += " is critical, but isn't split"
                critical = False
            elif critical:
                where += f" is critical, so it's split with a new block :{label_next}"
            report.append(f"{where}: " + ("; ".join(desc) if desc else "nothing to copy"))
            if not critical:
                last = out.lines[-1].ins if out.lines else None
                if last is not None and last.op in ("JMP", "BR", "RET", "TRAP"):
                    out.lines[-1:-1] = lines
                else:
                    out.lines += lines
                continue
            split = OutBlock(label_next, [], lines)
            last = out.lines[-1].ins
            if last.op == "BR" and last.operands[1].val == s:
                out.lines[-1] = Line(
                    interp.Ins(None, "BR", None,
                               [last.operands[0], Operand("block", label_next)]), [])
                split.lines.append(Line(interp.Ins(None, "JMP", None, [Operand("block", s)]), []))
                tail.append(split)
            else:
                blocks.insert(blocks.index(out) + 1, split)
            label_next += 1
    f = p.f
    lines = [f.header] + ["  " + sd.text for sd in f.slots]
    for out in blocks + tail:
        lines.append(f":{out.label}")
        for line in out.lines:
            lines += ["  " + c for c in line.comments]
            if line.ins is not None:
                lines.append("  " + fmt_ins(line.ins))
        lines += ["  " + c for c in out.trailing]
    return "\n".join(lines) + "\n", report


def ins_uses(ins):
    return [o.val for o in ins.operands if o.kind == "ins"]


# Which SSA values are live (computed, and still to be used) at each point. A
# phi's operand is used at the end of its predecessor, and a phi's result is
# defined at the start of its block.
def liveness(p):
    live_in = {b.label: set() for b in p.blocks}
    live_out = {b.label: set() for b in p.blocks}

    def scan(out, after):
        live = set(after)
        rows = []
        for line in reversed(out.lines):
            if line.ins is None:
                continue
            rows.append((line.ins, set(live)))
            if line.ins.result is not None:
                live.discard(line.ins.result)
            live.update(ins_uses(line.ins))
        rows.reverse()
        top = set(live)
        for phi in out.phis:
            live.discard(phi.result)
        return live, rows, top

    changed = True
    while changed:
        changed = False
        for out in reversed(p.blocks):
            after = set()
            for s in p.by_label[out.label].succs:
                after |= live_in[s]
                for phi in p.phis[s]:
                    after.update(v.val for pred, v in phi.args
                                 if pred == out.label and v.kind == "ins")
            live, _, _ = scan(out, after)
            if after != live_out[out.label] or live != live_in[out.label]:
                live_out[out.label], live_in[out.label] = after, live
                changed = True

    def names(vals):
        return " ".join(f"%{v}" for v in sorted(vals)) or "nothing"

    lines = [f"; liveness of {p.f.name}"]
    most = 0
    width = max([len(fmt_ins(l.ins)) for o in p.blocks for l in o.lines if l.ins] +
                [len(fmt_phi(phi)) for o in p.blocks for phi in o.phis] + [0])
    for out in p.blocks:
        lines.append(f":{out.label}  live in: {names(live_in[out.label])}")
        _, rows, after_phis = scan(out, live_out[out.label])
        if out.phis:
            for phi in out.phis:
                lines.append(f"  {fmt_phi(phi)}")
            lines.append(f"  {'':{width}}   live: {names(after_phis)}")
            most = max(most, len(after_phis))
        for ins, live in rows:
            lines.append(f"  {fmt_ins(ins):{width}}   live: {names(live)}")
            most = max(most, len(live))
        lines.append(f"  live out: {names(live_out[out.label])}")
    lines.append(f"; at most {most} values are live at once")
    return "\n".join(lines) + "\n"


def run_interp(text):
    r = subprocess.run([sys.executable, os.path.join(HERE, "..", "interp.py")],
                       input=text.encode(),
                       capture_output=True)
    return r.returncode, r.stdout, r.stderr


def main():
    ap = argparse.ArgumentParser(description="Prototype SSA pass over `luv il` output.")
    ap.add_argument("file", help="a .luv file, or `luv il` output")
    ap.add_argument("--trace", action="store_true", help="print each step")
    ap.add_argument("--fold", action="store_true", help="fold constants and identities")
    ap.add_argument("--cse", action="store_true", help="reuse equal pure instructions")
    ap.add_argument("--func", action="append", help="only this function (repeatable)")
    ap.add_argument("--all", action="store_true", help="include the prelude's functions")
    ap.add_argument("--raw", action="store_true", help="print the raw IL too")
    ap.add_argument("--dot", help="write the first printed function's CFG here")
    ap.add_argument("--copies", action="store_true", help="turn phis into copies on edges")
    ap.add_argument("--no-split",
                    action="store_true",
                    help="with --copies, put copies at the end of a critical edge's source")
    ap.add_argument("--no-sequence",
                    action="store_true",
                    help="with --copies, do each edge's copies in phi order")
    ap.add_argument("--live", action="store_true", help="print the values live at each point")
    ap.add_argument("--check", action="store_true", help="run raw and SSA in interp.py, compare")
    ap.add_argument("--luv", default=os.path.join(HERE, "..", "..", "out", "md", "luv"))
    args = ap.parse_args()

    if args.file.endswith(".luv"):
        r = subprocess.run([args.luv, "il", args.file], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit(r.stderr.rstrip())
        text = r.stdout
    else:
        text = open(args.file).read()

    preamble, funcs = parse_funcs(text)
    raw_texts = {}
    lowered = []
    shown = []
    for f in funcs:
        show = (f.name in args.func) if args.func else (args.all
                                                        or not f.name.startswith("prelude."))
        if show and args.raw:
            raw_texts[f.name] = text[text.index(f.header):].split("\n\n")[0] + "\n"
        p = Pass(f, args.fold, args.cse, args.trace and show)
        p.run()
        if show:
            shown.append(p)
        if args.copies:
            copies_text, report = lower_to_copies(p,
                                                  split=not args.no_split,
                                                  sequence=not args.no_sequence)
            lowered.append(copies_text)
            if show:
                p.copies = (copies_text, report)
        else:
            lowered.append(p.text(lower=True))

    for p in shown:
        if args.raw:
            print(raw_texts[p.f.name])
        if args.trace:
            print("\n".join(p.out) + "\n")
        print(p.text())
        if args.copies:
            copies_text, report = p.copies
            print(f"; copies for the phis of {p.f.name}")
            print("\n".join("; " + r for r in report))
            print(copies_text)
        if args.live:
            print(liveness(p))
    if args.dot and shown:
        with open(args.dot, "w") as out:
            out.write(dot(shown[0]))

    if args.check:
        want = run_interp(text)
        got = run_interp(preamble + "\n" + "\n".join(lowered))
        if want[:2] == got[:2]:
            print(f"check: same result ({want[0]}) and output")
        else:
            sys.exit(f"check: raw gave {want[0]} {want[1]!r} {want[2].decode()}\n"
                     f"       ssa gave {got[0]} {got[1]!r} {got[2].decode()}")


if __name__ == "__main__":
    main()
