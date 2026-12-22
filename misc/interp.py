#!/usr/bin/env python3

# Runs the IL printed by `luv il`, to test emission before there's a back
# end.
#
#   luv il file.luv | misc/interp.py
#   misc/interp.py file.il [args...]
#
# The exit status is main's return value, as it would be for a native program.
# args are the program's arguments.

# Annotations aren't evaluated, so that `X | Y` works before Python 3.10.
from __future__ import annotations

import ast
import math
import struct
import sys
from dataclasses import dataclass, field

TYPES = {"i8", "u8", "i16", "u16", "i32", "i64", "f32", "f64"}

# Sizes of the integer types in memory. Loads of the narrow ones give i32s.
INT_SIZES = {"i8": 1, "u8": 1, "i16": 2, "u16": 2, "i32": 4, "i64": 8}
SCALAR_SIZES = INT_SIZES | {"f32": 4, "f64": 8}

# The first character of an operand says what it is, except for integer
# constants.
OPERAND_KINDS = {"%": "ins", ":": "block", "$": "slot", "@": "sym", "#": "agg"}


class Error(Exception):
    pass


# A TRAP was run, which stops the program, as a failed bounds check does.
class Trap(Exception):
    pass


# The program called exit().
class Exit(Exception):

    def __init__(self, status):
        super().__init__(f"exit status {status}")
        self.status = status


@dataclass
class Operand:
    # "int", "float", "word" for ALLOC's zero, "undef", or a value of OPERAND_KINDS.
    kind: str
    # The n of %n, :n, $n or #n, a constant, or a symbol name.
    val: int | float | str


@dataclass
class PhiArg:
    block: int
    value: Operand


# A range of data that's an error to write to, as it would be in a read-only
# section.
@dataclass
class ReadOnly:
    start: int
    end: int
    name: str  # the data's symbol name


# The start of the arenas' addresses, which is far above anything the frames
# could reach.
HEAP_BASE = 1 << 40

# Function values hold fake addresses, which are FUNC_BASE + k for the k'th
# function to be given one. Data can refer to a function that's dumped after
# it, so addresses are given out as names are found, not after parsing. They're
# below HEAP_BASE and above anything the frames could reach, so they can't be
# confused with an address in memory.
FUNC_BASE = 1 << 39

# Each arena reserves ARENA_SIZE bytes of addresses, and arena k starts at
# HEAP_BASE + k * ARENA_SIZE. Native arenas reserve far more, but these only
# run tests of the front end.
ARENA_SIZE = 16 << 20

# Arenas are committed in steps this size, which is small so that tests
# reach the slow path.
ARENA_COMMIT = 64 << 10

# The offsets of the fields of the prelude's _ArenaState, and its size.
ARENA_OFFSETOF_ALIGNED_NEXT = 0
ARENA_OFFSETOF_END = 8
ARENA_OFFSETOF_EXACT_NEXT = 16
ARENA_OFFSETOF_BASE = 24
ARENA_OFFSETOF_LIMIT = 32
ARENA_SIZEOF = 40

# The offsets of the current arena's address and the two scratch arenas'
# addresses in the context, and the context's size.
CONTEXT_OFFSETOF_ARENA = 0
CONTEXT_OFFSETOF_SCRATCH = 8
CONTEXT_SIZEOF = 24

# The layout of a dict's table, which starts with the prelude's _DictTable. The
# index's u32 slots follow the header. A slot holds 0 if it's empty, or an entry
# number plus 1. Entry n is in segment s = log2((n >> 6) + 1), which holds
# 64 << s entries. In C:
#
#   typedef struct DictTable {
#     int64_t count;
#     int64_t mask;
#     uint8_t* segments[26];
#     uint32_t index[];
#   } DictTable;
DICT_OFFSETOF_COUNT = 0
DICT_OFFSETOF_MASK = 8
DICT_OFFSETOF_SEGMENTS = 16
DICT_NUM_SEGMENTS = 26
DICT_OFFSETOF_INDEX = DICT_OFFSETOF_SEGMENTS + 8 * DICT_NUM_SEGMENTS
DICT_FIRST_SEGMENT = 64
DICT_INDEX_SLOTS = 16

# Newly committed arena memory is filled with this, so that code that relies on
# allocations being zeroed fails.
HEAP_FILL = 0xA5

# Memory that luv_alloc_resize leaves behind, and released arenas, are filled
# with this, so that a pointer into them that's used afterwards reads values
# that are obviously wrong.
HEAP_STALE_FILL = 0xDD


# All of the program's memory, in two address ranges. Address 0 is never
# used, so that it can be null.
@dataclass
class Memory:
    # The data, and above it the frames of the calls that are running. The
    # data is loaded first and never moves.
    bytes: bytearray
    # The end of the last frame. A call's frame starts at top, and returning
    # frees it by setting top back to where the frame started.
    top: int
    # The parts of the data in bytes that are read-only. Nothing in an arena
    # is read-only.
    readonly: list
    # The end of the last of them. They're all before anything that's written
    # often, so most writes only have to be compared with this.
    readonly_end: int = 0
    # The committed part of each arena, by arena number. They're separate
    # from bytes because allocations outlive the frame that made them.
    arenas: list = field(default_factory=list)
    # The numbers of the released arenas, which are reserved again before
    # new ones are.
    free_arenas: list = field(default_factory=list)
    # The address of the context, which is in bytes, after the data.
    context: int = 0
    # The size of each block from realloc, by address, so that a later realloc
    # knows how much to copy.
    c_heap: dict = field(default_factory=dict)
    # The fake address of each function that's been given one, by symbol
    # name, and the reverse, by address - FUNC_BASE.
    func_addrs: dict = field(default_factory=dict)
    func_names: list = field(default_factory=list)
    # The program's arguments, without its name.
    args: list = field(default_factory=list)


@dataclass
class Program:
    funcs: dict  # Funcs by symbol name
    data: dict  # Addresses in mem by symbol name
    aggs: dict  # Aggs by number
    mem: Memory


# The value of a RESULTAGG. It's an address like any other, but the CALL that
# it's the first argument of has to tell it apart from a pointer argument.
@dataclass
class ResultDst:
    addr: int


@dataclass
class Agg:
    size: int
    align: int


@dataclass
class Slot:
    size: int
    align: int
    name: str | None  # None for an unnamed temporary


class Ins:

    def __init__(self, result, op, ty, operands):
        self.result = result  # the n of %n, or None
        self.op = op
        self.ty = ty  # None for void
        self.operands = operands  # Operands


class Func:

    def __init__(self, name, ret):
        self.name = name
        self.ret = ret
        # Slots by slot number. A slot promoted by the SSA pass is a comment
        # line in the dump, so its number is missing.
        self.slots = {}
        self.ins = []
        # Block number -> index in ins of the block's first instruction.
        self.blocks = {}


def parse_operand(s):
    if '|' in s:
        block, ref = s.split('|')
        return PhiArg(parse_operand(block), parse_operand(ref))
    if s[0] in OPERAND_KINDS:
        v = s[1:]
        return Operand(OPERAND_KINDS[s[0]], v if s[0] == "@" else int(v))
    if s == "zero":
        return Operand("word", s)
    if s == "undef":
        return Operand("undef", s)
    # A float constant always has a '.' or an exponent, or is inf or nan.
    if any(c in s for c in ".en"):
        return Operand("float", float(s))
    if s[0].isdigit() or s[0] == "-":
        return Operand("int", int(s))
    raise Error(f"bad operand '{s}'")


def parse_ins(line):
    result = None
    if line.startswith("%"):
        lhs, line = line.split(" = ", 1)
        result = int(lhs[1:])
    words = line.split(None, 1)
    op = words[0]
    rest = words[1] if len(words) > 1 else ""
    ty = None
    first = rest.split(None, 1)
    if first and first[0] in TYPES:
        ty = first[0]
        rest = first[1] if len(first) > 1 else ""
    operands = []
    if rest:
        operands = [parse_operand(s) for s in rest.split()]
    return Ins(result, op, ty, operands)


def _alloc_uninit(mem, size, align):
    addr = (mem.top + align - 1) & -align
    mem.top = addr + size
    if mem.top > len(mem.bytes):
        mem.bytes.extend(bytes(mem.top - len(mem.bytes)))
    return addr


# Floats are packed in the target's formats.
FLOAT_FORMATS = {"f32": "<f", "f64": "<d"}


def round_to_f32(v):
    # struct raises for a value that rounds to an infinity, where IEEE 754
    # gives the infinity.
    try:
        return struct.unpack("<f", struct.pack("<f", v))[0]
    except OverflowError:
        return math.copysign(math.inf, v)


# Returns the buffer that n bytes at addr are in, and their offset in it.
def region(mem, addr, n):
    if addr < HEAP_BASE:
        return mem.bytes, addr
    k, offset = divmod(addr - HEAP_BASE, ARENA_SIZE)
    if k >= len(mem.arenas) or offset + n > len(mem.arenas[k]):
        raise Error(f"access past the committed end of an arena at {addr:#x}")
    return mem.arenas[k], offset


# Every read from memory goes through here.
def read(mem, addr, n):
    buf, offset = region(mem, addr, n)
    return buf[offset:offset + n]


# Every write to memory goes through here.
def write(mem, addr, b):
    if addr < mem.readonly_end:
        for r in mem.readonly:
            if addr < r.end and r.start < addr + len(b):
                raise Error(f"write to read-only data @{r.name}")
    buf, offset = region(mem, addr, len(b))
    buf[offset:offset + len(b)] = b


def load(mem, addr, ty):
    if ty in FLOAT_FORMATS:
        fmt = FLOAT_FORMATS[ty]
        return struct.unpack(fmt, read(mem, addr, struct.calcsize(fmt)))[0]
    if ty not in INT_SIZES:
        raise Error(f"LOAD {ty} isn't supported yet")
    n = INT_SIZES[ty]
    return int.from_bytes(read(mem, addr, n), "little", signed=ty[0] == "i")


# Values are kept in the signed range of their type, except after ZEXT32, so
# only the low bits are stored.
def store(mem, addr, ty, v):
    if ty in FLOAT_FORMATS:
        write(mem, addr, struct.pack(FLOAT_FORMATS[ty], v))
        return
    if ty not in INT_SIZES:
        raise Error(f"STORE {ty} isn't supported yet")
    n = INT_SIZES[ty]
    write(mem, addr, (v & ((1 << (8 * n)) - 1)).to_bytes(n, "little"))


def parse(text):
    funcs = {}
    data = {}
    aggs = {}
    mem = Memory(bytearray(), 8, [])
    f = None
    for lineno, raw in enumerate(text.split("\n"), 1):
        line = raw.strip()
        if not line or line.startswith(";"):
            continue
        try:
            if line.startswith("data "):
                # Examples:
                #   data @.dat0 ro align 1 "bytes"
                #   data @.dat1 ro align 8 01 @.dat0,
                #       where @.dat0 is its 8-byte address
                #   data @.dat3 ro align 8 @f 00 00 00 00 00 00 00 00,
                #       where @f is a function's 8-byte fake address
                #   data @.dat2 rw align 8 zero 16
                # Data is always dumped after the data it refers to, but can
                # refer to functions that are dumped after it.
                _, name, access, _, align, s = line.split(None, 5)
                align = int(align)
                b = bytearray()
                if s.startswith("zero "):
                    b += bytes(int(s.split()[1]))
                elif s.startswith('"'):
                    # The escapes are a subset of a Python bytes literal's.
                    b += ast.literal_eval("b" + s)
                else:
                    for tok in s.split():
                        if tok.startswith("@."):
                            if tok[1:] not in data:
                                raise Error(f"{tok} isn't defined before it's used")
                            b += data[tok[1:]].to_bytes(8, "little")
                        elif tok.startswith("@"):
                            b += func_addr(mem, tok[1:]).to_bytes(8, "little")
                        else:
                            b.append(int(tok, 16))
                addr = _alloc_uninit(mem, len(b), align)
                mem.bytes[addr:addr + len(b)] = b
                data[name[1:]] = addr
                if access == "ro":
                    mem.readonly.append(ReadOnly(addr, addr + len(b), name[1:]))
                    mem.readonly_end = addr + len(b)
            elif line.startswith("agg "):
                # agg #0 size 16 align 8 sse0, where the ABI bits are only
                # needed by a back end.
                _, name, _, size, _, align, *_ = line.split()
                aggs[int(name[1:])] = Agg(int(size), int(align))
            elif line.startswith("func "):
                # func i64 @main, func #1 @f when it returns agg #1, or func @f
                # when it returns nothing.
                words = line.split()
                ret = words[1] if len(words) == 3 else None
                f = Func(words[-1][1:], ret)
                if f.name in funcs:
                    raise Error(f"function @{f.name} is defined twice")
                funcs[f.name] = f
            elif f is None:
                raise Error("expected 'func'")
            elif line.startswith("slot "):
                # slot $0 i64 x, slot $1 i32 for an unnamed temporary, or
                # slot $2 escaped #0 s for an aggregate. Whether it's escaped
                # doesn't matter here.
                words = [w for w in line.split() if w != "escaped"]
                if words[2].startswith("#"):
                    agg = aggs[int(words[2][1:])]
                    size, align = agg.size, agg.align
                else:
                    size = align = SCALAR_SIZES[words[2]]
                f.slots[int(words[1][1:])] = Slot(size, align, words[3] if len(words) > 3 else None)
            elif line.startswith(":"):
                # :3 starts block 3, and might be followed by a comment
                # listing its predecessors.
                block_index = int(line.split()[0][1:])
                f.blocks[block_index] = len(f.ins)
                f.ins.append(Ins(None, 'BLOCK', None, [block_index]))
            else:
                f.ins.append(parse_ins(line))
        except (Error, ValueError, IndexError, SyntaxError) as e:
            raise Error(f"line {lineno}: {e}: {raw}")
    context_init(mem)
    return Program(funcs, data, aggs, mem)


def func_addr(mem, name):
    if name not in mem.func_addrs:
        mem.func_addrs[name] = FUNC_BASE + len(mem.func_names)
        mem.func_names.append(name)
    return mem.func_addrs[name]


# The symbol name of the function that a function value's code is the fake
# address of.
def func_at(mem, addr):
    if addr == 0:
        raise Trap("call through null")
    k = addr - FUNC_BASE
    if not 0 <= k < len(mem.func_names):
        raise Trap(f"call through {addr:#x}, which isn't a function")
    return mem.func_names[k]


def value_of(values, prog, operand):
    if operand.kind in ("int", "float"):
        return operand.val
    # An undef value can be a phi's operand, but using it in any other
    # instruction raises an error.
    if operand.kind == "undef":
        return None
    if operand.kind == "ins":
        return values[operand.val]
    if operand.kind == "sym" and operand.val in prog.data:
        return prog.data[operand.val]
    if operand.kind == "sym":
        return func_addr(prog.mem, operand.val)
    raise Error(f"can't use a {operand.kind} as a value")


# Integers are kept as Python ints in the signed range of their type.
def wrap(ty, v):
    bits = {"i32": 32, "i64": 64}[ty]
    # The low bits are the two's complement result. If the top one of them is
    # set, it's negative.
    v &= (1 << bits) - 1
    if v >= 1 << (bits - 1):
        v -= 1 << bits
    return v


BITS = {"i32": 32, "i64": 64}


# Division truncates toward zero, unlike Python's //.
def div(a, b):
    if b == 0:
        raise Error("divide by zero")
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


# The remainder has the sign of the dividend.
def rem(a, b):
    return a - b * div(a, b)


# v reinterpreted as an unsigned integer of n bits.
def unsigned(n, v):
    return v & ((1 << n) - 1)


# The functions take the instruction's width in bits. A shift only uses the
# low bits of its count.
ARITH = {
    "ADD": lambda n, a, b: a + b,
    "SUB": lambda n, a, b: a - b,
    "MUL": lambda n, a, b: a * b,
    "DIV": lambda n, a, b: div(a, b),
    "UDIV": lambda n, a, b: div(unsigned(n, a), unsigned(n, b)),
    "REM": lambda n, a, b: rem(a, b),
    "UREM": lambda n, a, b: rem(unsigned(n, a), unsigned(n, b)),
    "AND": lambda n, a, b: a & b,
    "OR": lambda n, a, b: a | b,
    "XOR": lambda n, a, b: a ^ b,
    "SHL": lambda n, a, b: a << (b & (n - 1)),
    "SHR": lambda n, a, b: unsigned(n, a) >> (b & (n - 1)),
    "SAR": lambda n, a, b: a >> (b & (n - 1)),
    "MAX": lambda n, a, b: max(a, b),
    "MIN": lambda n, a, b: min(a, b),
    "UMAX": lambda n, a, b: a if unsigned(n, a) >= unsigned(n, b) else b,
    "UMIN": lambda n, a, b: a if unsigned(n, a) <= unsigned(n, b) else b,
}


# Python raises on a zero divisor, where IEEE 754 gives an infinity or NaN.
def float_div(a, b):
    if b != 0:
        return a / b
    if a == 0 or math.isnan(a):
        return math.nan
    return math.copysign(math.inf, a) * math.copysign(1, b)


# IEEE 754-2019's maximum and minimum: a NaN operand gives NaN, and 0.0 is
# greater than -0.0.
def float_max(a, b):
    if math.isnan(a) or math.isnan(b):
        return math.nan
    if a == b:
        return b if math.copysign(1, a) < 0 else a
    return max(a, b)


def float_min(a, b):
    if math.isnan(a) or math.isnan(b):
        return math.nan
    if a == b:
        return a if math.copysign(1, a) < 0 else b
    return min(a, b)


FLOAT_ARITH = {
    "ADD": lambda a, b: a + b,
    "SUB": lambda a, b: a - b,
    "MUL": lambda a, b: a * b,
    "DIV": float_div,
    "MAX": float_max,
    "MIN": float_min,
}


# Rounds the integer v to ty, rounding only once.
#
# Below 2^53, float(v) is exact, so only round_to_f32 rounds. Above that,
# float(v) rounds as well, and rounding twice can be wrong. For example,
# 2^60 + 2^36 + 1 is just over halfway between the f32s 2^60 and 2^60 + 2^37,
# so it should round up. But float(v) drops the + 1, leaving it exactly
# halfway, and round_to_f32 then rounds to even, which is down.
#
# Rounding to f32 only depends on the top 24 bits, the bit after them, and
# whether any of the bits below that are set. So v is cut to its top 26 bits,
# with the lowest one set if any of the bits cut off were. That's exact as a
# float, so round_to_f32 rounds it once, the same way it would round v.
def int_to_float(ty, v):
    if ty == "f64" or abs(v) < 1 << 53:
        return float_value(ty, float(v))
    shift = abs(v).bit_length() - 26
    m = abs(v) >> shift
    if abs(v) & ((1 << shift) - 1):
        m |= 1
    return round_to_f32(math.copysign(float(m) * 2.0**shift, v))


# Truncates v toward zero, saturating to lo or hi, and NaN gives 0.
def float_to_int(v, lo, hi):
    if math.isnan(v):
        return 0
    if v <= lo:
        return lo
    if v >= hi:
        return hi
    return math.trunc(v)


# Constant operands are read as f64, so f32 operands are rounded as well as
# results.
def float_value(ty, v):
    return round_to_f32(v) if ty == "f32" else v


# Extensions of the low bits of an i32 to all of it.
NARROW = {"SEXT8": (8, True), "ZEXT8": (8, False), "SEXT16": (16, True), "ZEXT16": (16, False)}

# Compares give 0 or 1. The unsigned ones reinterpret the operands at the
# instruction's width.
COMPARE = {
    "EQ": lambda a, b: a == b,
    "NE": lambda a, b: a != b,
    "LT": lambda a, b: a < b,
    "LE": lambda a, b: a <= b,
    "GT": lambda a, b: a > b,
    "GE": lambda a, b: a >= b,
}

UNSIGNED_COMPARE = {"ULT": "LT", "ULE": "LE", "UGT": "GT", "UGE": "GE"}


# s is the address of a str, which is {*u8 _data, int _len} as in the prelude.
def luv_write_stdout(mem, data, n):
    sys.stdout.buffer.write(read(mem, data, n))


# The same format as float_as_str_precise_slow() in float_str.c. That's repr() for an
# f64, and an f32 is laid out the same way, but with the shortest digits that
# read back as the f32, and an exponent from 1e7.
def f32_str(v):
    if math.isnan(v) or math.isinf(v):
        return repr(v)
    v = round_to_f32(v)
    mag = abs(v)
    for prec in range(9):
        s = "%.*e" % (prec, mag)
        if round_to_f32(float(s)) == mag:
            break
        # When v is a power of two, the next float down is closer than the next
        # one up, so the nearest digits can be just too low while the next
        # digits up still read back as v.
        mant, exp = s.split("e")
        up = "%de%d" % (int(mant.replace(".", "")) + 1, int(exp) - prec)
        if float(s) < mag and round_to_f32(float(up)) == mag:
            s = "%.*e" % (prec, float(up))
            break
    mant, exp = s.split("e")
    digits = mant.replace(".", "").rstrip("0") or "0"
    exp = int(exp)
    sign = "-" if math.copysign(1, v) < 0 else ""
    if exp < -4 or exp >= 7:
        rest = "." + digits[1:] if len(digits) > 1 else ""
        return "%s%s%se%s%02d" % (sign, digits[0], rest, "-" if exp < 0 else "+", abs(exp))
    if exp < 0:
        return sign + "0." + "0" * (-exp - 1) + digits
    whole = digits[:exp + 1].ljust(exp + 1, "0")
    return sign + whole + "." + (digits[exp + 1:] or "0")


# Returns the address of a new arena's _ArenaState, which is at the start of a
# range of addresses that's unused. Allocations start after it. A released
# range keeps what it had committed.
def luv_arena_new(mem):
    if mem.free_arenas:
        k = mem.free_arenas.pop()
    else:
        k = len(mem.arenas)
        mem.arenas.append(bytearray())
    buf = mem.arenas[k]
    if not buf:
        buf.extend(bytes([HEAP_FILL]) * ARENA_COMMIT)
    base = HEAP_BASE + k * ARENA_SIZE
    store(mem, base + ARENA_OFFSETOF_ALIGNED_NEXT, "i64", base + ARENA_SIZEOF)
    store(mem, base + ARENA_OFFSETOF_END, "i64", base + len(buf))
    store(mem, base + ARENA_OFFSETOF_EXACT_NEXT, "i64", base + ARENA_SIZEOF)
    store(mem, base + ARENA_OFFSETOF_BASE, "i64", base)
    store(mem, base + ARENA_OFFSETOF_LIMIT, "i64", base + ARENA_SIZE)
    return base


# The _ArenaState is filled along with the rest of the range, so using the
# arena afterwards reads obviously wrong addresses.
def luv_arena_release(mem, arena):
    arena_check_live(mem, "luv_arena_release", arena)
    if arena in context_scratch_arenas(mem):
        raise Trap("luv_arena_release: the arena is a scratch arena")
    k = (arena - HEAP_BASE) // ARENA_SIZE
    buf = mem.arenas[k]
    buf[:] = bytes([HEAP_STALE_FILL]) * len(buf)
    mem.free_arenas.append(k)


# An arena's _ArenaState is at its own base. A released arena's has been filled,
# so its base is wrong until the range is reused by another arena. The filled
# _aligned_next is past the filled _end once it's aligned, so every allocation
# from a released arena commits, and the check is only needed there, off the
# fast path.
def arena_check_live(mem, name, arena):
    if load(mem, arena + ARENA_OFFSETOF_BASE, "i64") != arena:
        raise Trap(f"{name}: the arena is released")


# Commits the arena at arena up to at least end. New memory is filled with
# HEAP_FILL.
def arena_commit(mem, name, arena, end):
    arena_check_live(mem, name, arena)
    base = load(mem, arena + ARENA_OFFSETOF_BASE, "i64")
    limit = load(mem, arena + ARENA_OFFSETOF_LIMIT, "i64")
    end = (end + ARENA_COMMIT - 1) & -ARENA_COMMIT
    if end > limit:
        raise Error(f"{name}: the arena is full")
    buf = mem.arenas[(base - HEAP_BASE) // ARENA_SIZE]
    buf.extend(bytes([HEAP_FILL]) * (end - base - len(buf)))
    store(mem, arena + ARENA_OFFSETOF_END, "i64", end)


# The context is after the data, before the first frame. The arena that's
# current when main starts and the two scratch arenas are new arenas.
def context_init(mem):
    mem.context = _alloc_uninit(mem, CONTEXT_SIZEOF, 8)
    for offset in (CONTEXT_OFFSETOF_ARENA, CONTEXT_OFFSETOF_SCRATCH, CONTEXT_OFFSETOF_SCRATCH + 8):
        store(mem, mem.context + offset, "i64", luv_arena_new(mem))


def context_scratch_arenas(mem):
    first = load(mem, mem.context + CONTEXT_OFFSETOF_SCRATCH, "i64")
    second = load(mem, mem.context + CONTEXT_OFFSETOF_SCRATCH + 8, "i64")
    return first, second


def luv_scratch_arena(mem):
    first, second = context_scratch_arenas(mem)
    if first == load(mem, mem.context + CONTEXT_OFFSETOF_ARENA, "i64"):
        return second
    return first


# Puts the arena's top back to a top that was saved earlier. interp.py is a
# debug runtime, so it fills what was allocated since.
def luv_arena_reset_top(mem, arena, aligned, exact):
    top = load(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64")
    write(mem, aligned, bytes([HEAP_STALE_FILL]) * (top - aligned))
    store(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64", aligned)
    store(mem, arena + ARENA_OFFSETOF_EXACT_NEXT, "i64", exact)


# Returns the address of count values of size bytes each from the current
# arena, and the number of bytes. name is the runtime function, for errors.
# The arena's next stays 8-aligned.
def arena_alloc(mem, name, count, size, align):
    n = alloc_size(name, count, size)
    arena = load(mem, mem.context + CONTEXT_OFFSETOF_ARENA, "i64")
    start = (load(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64") + align - 1) & -align
    arena_bump(mem, name, arena, start + n)
    return start, n


# Returns the number of bytes in count values of size bytes each. name is the
# runtime function, for errors.
def alloc_size(name, count, size):
    if count < 0:
        raise Error(f"{name}: negative count {count}")
    n = count * size
    if n >= 1 << 63:
        raise Error(f"{name}: {count} * {size} bytes is too large")
    return n


# Moves the arena's aligned next to end, rounded up so that it stays 8-aligned,
# and commits up to it.
def arena_bump(mem, name, arena, end):
    next_ = (end + 7) & -8
    if next_ > load(mem, arena + ARENA_OFFSETOF_END, "i64"):
        arena_commit(mem, name, arena, next_)
    store(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64", next_)


# Shrinking returns old, and gives back the dropped bytes if old is at the top
# of the current arena. Growing returns old too if it's at the top, and
# otherwise moves to a new block. The block's end is compared exactly, since a
# str that's a prefix of the block at the top ends at the same address rounded
# up to 8. interp.py is a debug runtime, so it fills what's left behind if
# fill_if_debug is set.
def luv_alloc_resize(mem, old, old_count, new_count, size, align, fill_if_debug):
    if old_count < 0 or new_count < 0:
        raise Error("luv_alloc_resize: negative count")
    if old == 0 and old_count != 0:
        raise Error(f"luv_alloc_resize: null with a count of {old_count}")
    arena = load(mem, mem.context + CONTEXT_OFFSETOF_ARENA, "i64")
    is_top = old != 0 and arena_is_top(mem, arena, old + old_count * size)
    if new_count <= old_count:
        new_end = old + new_count * size
        if fill_if_debug:
            write(mem, new_end, bytes([HEAP_STALE_FILL]) * ((old_count - new_count) * size))
        if is_top:
            store(mem, arena + ARENA_OFFSETOF_EXACT_NEXT, "i64", new_end)
            store(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64", (new_end + 7) & -8)
        return old
    if is_top:
        n = alloc_size("luv_alloc_resize", new_count, size)
        arena_bump(mem, "luv_alloc_resize", arena, old + n)
        store(mem, arena + ARENA_OFFSETOF_EXACT_NEXT, "i64", old + n)
        return old
    start, new_n = arena_alloc(mem, "luv_alloc_resize", new_count, size, align)
    store(mem, arena + ARENA_OFFSETOF_EXACT_NEXT, "i64", start + new_n)
    n = old_count * size
    write(mem, start, read(mem, old, n))
    if fill_if_debug:
        write(mem, old, bytes([HEAP_STALE_FILL]) * n)
    return start


# Returns whether a block that ends at end is at the top of the arena. ALLOC
# doesn't set the exact next, but any allocation of at least one byte moves the
# aligned next past the exact next rounded up.
def arena_is_top(mem, arena, end):
    exact = load(mem, arena + ARENA_OFFSETOF_EXACT_NEXT, "i64")
    aligned = load(mem, arena + ARENA_OFFSETOF_ALIGNED_NEXT, "i64")
    return end == exact and (exact + 7) & -8 == aligned


def luv_format(mem, dst, text):
    b = text.encode()
    write(mem, dst, b)
    return len(b)


# Returns the length of the valid UTF-8 sequence that starts at b[i], or 0 if it
# isn't one. Python's decoder rejects overlong forms, surrogates, and code
# points past U+10FFFF, as the runtime does.
def utf8_seq_len(b, i):
    n = 2 if b[i] < 0xe0 else 3 if b[i] < 0xf0 else 4
    try:
        b[i:i + n].decode("utf-8")
    except UnicodeDecodeError:
        return 0
    return n


NAMED_ESCAPES = {ord("\\"): "\\\\", ord("\n"): "\\n", ord("\t"): "\\t", ord("\r"): "\\r"}


def luv_format_ptr(mem, dst, v):
    return luv_format(mem, dst, hex(v) if v else "null")


# Returns the literal text for the character at b[i], and its length in bytes,
# in a literal quoted by quote. Control characters and invalid UTF-8 are
# escaped, and so is '$' in a str.
def quoted_char(b, i, quote='"'):
    c = b[i]
    if c == ord(quote) or (c == ord("$") and quote == '"'):
        return "\\" + chr(c), 1
    if c in NAMED_ESCAPES:
        return NAMED_ESCAPES[c], 1
    if c < 0x20 or c == 0x7f:
        return "\\x%02x" % c, 1
    if c < 0x80:
        return chr(c), 1
    n = utf8_seq_len(b, i)
    if n == 0:
        return "\\x%02x" % c, 1
    cp = ord(b[i:i + n].decode("utf-8"))
    if cp < 0xa0:
        return "\\u{%x}" % cp, n
    return chr(cp), n


# Writes the n bytes at src as a quoted luv string literal.
def luv_format_quoted(mem, dst, src, n):
    b = read(mem, src, n) if n else b""
    out = ['"']
    i = 0
    while i < len(b):
        text, width = quoted_char(b, i)
        out.append(text)
        i += width
    out.append('"')
    return luv_format(mem, dst, "".join(out))


# Writes the code point c as a quoted luv codepoint literal. A value that isn't
# a Unicode scalar value is written as U+FFFD, as it's printed.
def luv_format_quoted_codepoint(mem, dst, c):
    c &= 0xffffffff
    if c > 0x10ffff or 0xd800 <= c <= 0xdfff:
        c = 0xfffd
    text, _ = quoted_char(chr(c).encode("utf-8"), 0, "'")
    return luv_format(mem, dst, "'" + text + "'")


# Returns the address of entry n of the table at t, whose entries are size
# bytes each. In C:
#
#   uint8_t* dict_entry(DictTable* t, int64_t n, int64_t size) {
#     int s = 63 - __builtin_clzll((uint64_t)(n >> 6) + 1);
#     return t->segments[s] + (n - ((int64_t)64 << s) + 64) * size;
#   }
def dict_entry(mem, t, n, size):
    s = ((n >> 6) + 1).bit_length() - 1
    segment = load(mem, t + DICT_OFFSETOF_SEGMENTS + 8 * s, "i64")
    return segment + (n - (DICT_FIRST_SEGMENT << s) + DICT_FIRST_SEGMENT) * size


# Returns the next entry whose hash is h, or 0 if there's none. The cursor at
# cursor_addr is the number of slots already probed, starting at slot
# h & mask, and starts at 0. In C:
#
#   uint8_t* luv_dict_find(DictTable* t, uint64_t h, int64_t* cursor, int64_t size) {
#     if (!t) {
#       return NULL;
#     }
#     for (int64_t probed = *cursor;;) {
#       uint32_t slot = t->index[(h + probed) & t->mask];
#       if (slot == 0) {
#         return NULL;
#       }
#       ++probed;
#       uint8_t* e = dict_entry(t, slot - 1, size);
#       if (*(uint64_t*)e == h) {
#         *cursor = probed;
#         return e;
#       }
#     }
#   }
def luv_dict_find(mem, t, h, cursor_addr, size):
    if t == 0:
        return 0
    mask = load(mem, t + DICT_OFFSETOF_MASK, "i64")
    probed = load(mem, cursor_addr, "i64")
    while True:
        i = (h + probed) & mask
        slot = load(mem, t + DICT_OFFSETOF_INDEX + 4 * i, "i32") & 0xFFFFFFFF
        if slot == 0:
            return 0
        probed += 1
        e = dict_entry(mem, t, slot - 1, size)
        if load(mem, e, "i64") == h:
            store(mem, cursor_addr, "i64", probed)
            return e


# Returns a new table with slots index slots, which are all empty, and the
# rest of its header zeroed. In C, with arena_alloc_zeroed() allocating in the
# current arena:
#
#   DictTable* dict_alloc_table(int64_t slots) {
#     DictTable* t = arena_alloc_zeroed(sizeof(DictTable) + slots * sizeof(uint32_t), 8);
#     t->mask = slots - 1;
#     return t;
#   }
def dict_alloc_table(mem, slots):
    n = DICT_OFFSETOF_INDEX + 4 * slots
    t, _ = arena_alloc(mem, "luv_dict_insert", n, 1, 8)
    write(mem, t, bytes(n))
    store(mem, t + DICT_OFFSETOF_MASK, "i64", slots - 1)
    return t


# Puts entry n, whose hash is h, in the first empty slot at or after slot
# h & mask, wrapping around. In C:
#
#   void dict_index_add(DictTable* t, uint64_t h, int64_t n) {
#     uint64_t i = h & t->mask;
#     while (t->index[i] != 0) {
#       i = (i + 1) & t->mask;
#     }
#     t->index[i] = (uint32_t)(n + 1);
#   }
def dict_index_add(mem, t, h, n):
    mask = load(mem, t + DICT_OFFSETOF_MASK, "i64")
    i = h & mask
    while load(mem, t + DICT_OFFSETOF_INDEX + 4 * i, "i32") != 0:
        i = (i + 1) & mask
    store(mem, t + DICT_OFFSETOF_INDEX + 4 * i, "i32", n + 1)


# Returns a copy of the table at t with twice as many index slots, refilled
# from the hashes stored in the entries, which don't move. interp.py is a
# debug runtime, so it fills the old table. In C:
#
#   DictTable* dict_grow(DictTable* t, int64_t size) {
#     DictTable* grown = dict_alloc_table(2 * (t->mask + 1));
#     grown->count = t->count;
#     memcpy(grown->segments, t->segments, sizeof(t->segments));
#     for (int64_t n = 0; n < t->count; ++n) {
#       dict_index_add(grown, *(uint64_t*)dict_entry(grown, n, size), n);
#     }
#     return grown;
#   }
def dict_grow(mem, t, size):
    mask = load(mem, t + DICT_OFFSETOF_MASK, "i64")
    count = load(mem, t + DICT_OFFSETOF_COUNT, "i64")
    grown = dict_alloc_table(mem, 2 * (mask + 1))
    store(mem, grown + DICT_OFFSETOF_COUNT, "i64", count)
    segments = 8 * DICT_NUM_SEGMENTS
    write(mem, grown + DICT_OFFSETOF_SEGMENTS, read(mem, t + DICT_OFFSETOF_SEGMENTS, segments))
    for n in range(count):
        dict_index_add(mem, grown, load(mem, dict_entry(mem, grown, n, size), "i64"), n)
    write(mem, t, bytes([HEAP_STALE_FILL]) * (DICT_OFFSETOF_INDEX + 4 * (mask + 1)))
    return grown


# Adds a zeroed entry with hash h to the table at *table_addr, puts it in the
# index, and returns it. The caller has already found that its key isn't in
# the table. A null table is allocated first. The index is grown to keep it
# at most 2/3 full, which replaces *table_addr. In C:
#
#   uint8_t* luv_dict_insert(DictTable** table, uint64_t h, int64_t size, int64_t align) {
#     DictTable* t = *table;
#     if (!t) {
#       t = dict_alloc_table(16);
#     }
#     int64_t count = t->count;
#     int s = 63 - __builtin_clzll((uint64_t)(count >> 6) + 1);
#     if (count == ((int64_t)64 << s) - 64) {
#       t->segments[s] = arena_alloc_zeroed(((int64_t)64 << s) * size, align);
#     }
#     uint8_t* e = dict_entry(t, count, size);
#     *(uint64_t*)e = h;
#     dict_index_add(t, h, count);
#     t->count = count + 1;
#     if (3 * t->count > 2 * (t->mask + 1)) {
#       t = dict_grow(t, size);
#     }
#     *table = t;
#     return e;
#   }
def luv_dict_insert(mem, table_addr, h, size, align):
    t = load(mem, table_addr, "i64")
    if t == 0:
        t = dict_alloc_table(mem, DICT_INDEX_SLOTS)
    count = load(mem, t + DICT_OFFSETOF_COUNT, "i64")
    s = ((count >> 6) + 1).bit_length() - 1
    if count == (DICT_FIRST_SEGMENT << s) - DICT_FIRST_SEGMENT:
        segment, n = arena_alloc(mem, "luv_dict_insert", DICT_FIRST_SEGMENT << s, size, align)
        write(mem, segment, bytes(n))
        store(mem, t + DICT_OFFSETOF_SEGMENTS + 8 * s, "i64", segment)
    e = dict_entry(mem, t, count, size)
    store(mem, e, "i64", h)
    dict_index_add(mem, t, h, count)
    store(mem, t + DICT_OFFSETOF_COUNT, "i64", count + 1)
    mask = load(mem, t + DICT_OFFSETOF_MASK, "i64")
    if 3 * (count + 1) > 2 * (mask + 1):
        t = dict_grow(mem, t, size)
    store(mem, table_addr, "i64", t)
    return e


# Returns entry *cursor_addr and advances the cursor, or returns 0 after the
# last entry. Entries are in the order they were added. In C:
#
#   uint8_t* luv_dict_next(DictTable* t, int64_t* cursor, int64_t size) {
#     if (!t || *cursor == t->count) {
#       return NULL;
#     }
#     return dict_entry(t, (*cursor)++, size);
#   }
def luv_dict_next(mem, t, cursor_addr, size):
    n = load(mem, cursor_addr, "i64")
    if t == 0 or n == load(mem, t + DICT_OFFSETOF_COUNT, "i64"):
        return 0
    store(mem, cursor_addr, "i64", n + 1)
    return dict_entry(mem, t, n, size)


# Returns a copy of b in the current arena. The copy has at least one byte, so that
# its address is never one that's also given to a later allocation.
def arena_copy(mem, name, b):
    start, _ = arena_alloc(mem, name, max(len(b), 1), 1, 1)
    write(mem, start, b)
    return start


def luv_read_file(mem, path, path_len, len_addr):
    try:
        with open(read(mem, path, path_len).decode("utf-8", "surrogateescape"), "rb") as f:
            contents = f.read()
    except (OSError, ValueError):
        return 0
    store(mem, len_addr, "i64", len(contents))
    return arena_copy(mem, "luv_read_file", contents)


def luv_write_stderr(mem, data, n):
    sys.stderr.buffer.write(read(mem, data, n))
    sys.stderr.flush()


def luv_arg(mem, i, len_addr):
    arg = mem.args[i].encode("utf-8", "surrogateescape")
    store(mem, len_addr, "i64", len(arg))
    return arena_copy(mem, "luv_arg", arg)


def luv_exit(mem, status):
    raise Exit(status)


# The runtime's functions, by symbol name. Each is passed the Memory first.
RUNTIME = {
    "luv_write_stdout": luv_write_stdout,
    "luv_alloc_resize": luv_alloc_resize,
    "luv_arena_new": luv_arena_new,
    "luv_arena_release": luv_arena_release,
    "luv_scratch_arena": luv_scratch_arena,
    "luv_arena_reset_top": luv_arena_reset_top,
    "luv_dict_find": luv_dict_find,
    "luv_dict_insert": luv_dict_insert,
    "luv_dict_next": luv_dict_next,
    "luv_read_file": luv_read_file,
    "luv_write_stderr": luv_write_stderr,
    "luv_num_args": lambda mem: len(mem.args),
    "luv_arg": luv_arg,
    "luv_exit": luv_exit,
    "luv_format_i64": lambda mem, dst, v: luv_format(mem, dst, str(v)),
    "luv_format_u64": lambda mem, dst, v: luv_format(mem, dst, str(v & ((1 << 64) - 1))),
    "luv_format_f64": lambda mem, dst, v: luv_format(mem, dst, repr(v)),
    "luv_format_f32": lambda mem, dst, v: luv_format(mem, dst, f32_str(v)),
    "luv_format_bool": lambda mem, dst, v: luv_format(mem, dst, "true" if v else "false"),
    "luv_format_ptr": luv_format_ptr,
    "luv_format_quoted": luv_format_quoted,
    "luv_format_quoted_codepoint": luv_format_quoted_codepoint,
}


# Passing a null pointer to memcmp or memcpy isn't valid in C, even with a
# length of 0, so it's an error here too.
def check_not_null(name, *pointers):
    if 0 in pointers:
        raise Error(f"{name}: a null pointer")


def memcmp(mem, a, b, n):
    check_not_null("memcmp", a, b)
    x, y = read(mem, a, n), read(mem, b, n)
    return (x > y) - (x < y)


def memcpy(mem, dst, src, n):
    check_not_null("memcpy", dst, src)
    write(mem, dst, read(mem, src, n))
    return dst


def memchr(mem, s, c, n):
    check_not_null("memchr", s)
    i = read(mem, s, n).find(bytes([c & 0xff]))
    return 0 if i < 0 else s + i


# Blocks are allocated from the current arena, and never reused.
def realloc(mem, old, n):
    new, _ = arena_alloc(mem, "realloc", n, 1, 16)
    if old:
        write(mem, new, read(mem, old, min(mem.c_heap.pop(old), n)))
    mem.c_heap[new] = n
    return new


def free(mem, addr):
    if addr:
        del mem.c_heap[addr]


# The C functions that foreign declarations can call, by symbol name. Each is
# passed the Memory first.
FOREIGN = {
    "free": free,
    "memchr": memchr,
    "memcmp": memcmp,
    "memcpy": memcpy,
    "realloc": realloc,
}


# result_dst is the address that a function returning an aggregate copies its
# result to, from the caller's RESULTAGG.
def run(prog, f, args, result_dst):
    values = {}
    mem = prog.mem
    frame_base = mem.top
    slot_addrs = {n: _alloc_uninit(mem, s.size, s.align) for n, s in f.slots.items()}
    prev_block = -1
    cur_block = -1
    pc = 0
    while pc < len(f.ins):
        ins = f.ins[pc]
        pc += 1
        # The most common operations are first.
        if ins.ty in FLOAT_FORMATS and ins.op in FLOAT_ARITH:
            a, b = (float_value(ins.ty, value_of(values, prog, o)) for o in ins.operands)
            values[ins.result] = float_value(ins.ty, FLOAT_ARITH[ins.op](a, b))
            continue
        if ins.op in ARITH:
            a, b = (value_of(values, prog, o) for o in ins.operands)
            values[ins.result] = wrap(ins.ty, ARITH[ins.op](BITS[ins.ty], a, b))
            continue
        if ins.op == "LOAD":
            values[ins.result] = load(mem, value_of(values, prog, ins.operands[0]), ins.ty)
            continue
        if ins.op == "STORE":
            addr = value_of(values, prog, ins.operands[1])
            store(mem, addr, ins.ty, value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "BLOCK":
            prev_block = cur_block
            cur_block = ins.operands[0]
            phis = []
            into = []
            while f.ins[pc].op == "PHI":
                ops = f.ins[pc].operands
                for args in ops:
                    assert args.block.kind == "block"
                    if args.block.val == prev_block:
                        phis.append(args.value)
                        break
                else:
                    raise Error(f"no matching arm for phi node {ops=} {prev_block=} {cur_block=}")
                into.append(f.ins[pc].result)
                pc += 1
            vals = [value_of(values, prog, x) for x in phis]
            for i, p in zip(into, vals):
                values[i] = p
            continue
        if ins.op == "JMP":
            pc = f.blocks[ins.operands[0].val]
            continue
        if ins.op == "BR":
            if value_of(values, prog, ins.operands[0]) == 0:
                pc = f.blocks[ins.operands[1].val]
            continue
        if ins.op in COMPARE and ins.ty in FLOAT_FORMATS:
            # Python's float compares already treat NaN as IEEE 754 does.
            a, b = (float_value(ins.ty, value_of(values, prog, o)) for o in ins.operands)
            values[ins.result] = int(COMPARE[ins.op](a, b))
            continue
        if ins.op in COMPARE:
            a, b = (value_of(values, prog, o) for o in ins.operands)
            values[ins.result] = int(COMPARE[ins.op](a, b))
            continue
        if ins.op == "SLOT":
            values[ins.result] = slot_addrs[ins.operands[0].val]
            continue
        if ins.op in ("CALL", "CALLENV"):
            callee = ins.operands[0]
            args = [value_of(values, prog, o) for o in ins.operands[1:]]
            name = callee.val
            if ins.op == "CALLENV":
                # Nothing reads the environment yet.
                args.pop(0)
                name = func_at(mem, value_of(values, prog, callee))
            dst = None
            if args and isinstance(args[0], ResultDst):
                dst = args.pop(0).addr
            if name in prog.funcs:
                r = run(prog, prog.funcs[name], args, dst)
            elif name in RUNTIME:
                r = RUNTIME[name](mem, *args)
            elif name in FOREIGN:
                r = FOREIGN[name](mem, *args)
            else:
                raise Error(f"{f.name}: can't call {name}")
            if ins.result is not None:
                values[ins.result] = r
            continue
        if ins.op in ("PARAM", "PARAMAGG"):
            values[ins.result] = args[ins.operands[0].val]
            continue
        if ins.op == "RESULTAGG":
            values[ins.result] = ResultDst(value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "ARGAGG":
            # The callee gets its own copy, made when the argument is
            # evaluated. It's in the caller's frame, which outlives the call.
            src = value_of(values, prog, ins.operands[0])
            agg = prog.aggs[ins.operands[1].val]
            addr = _alloc_uninit(mem, agg.size, agg.align)
            write(mem, addr, read(mem, src, agg.size))
            values[ins.result] = addr
            continue
        if ins.op == "CTX":
            values[ins.result] = mem.context
            continue
        if ins.op == "ALLOC":
            count, size, align = (value_of(values, prog, o) for o in ins.operands[:3])
            start, n = arena_alloc(mem, "ALLOC", count, size, align)
            if len(ins.operands) > 3:
                write(mem, start, bytes(n))
            values[ins.result] = start
            continue
        if ins.op == "ZERO":
            addr = value_of(values, prog, ins.operands[0])
            size = prog.aggs[ins.operands[1].val].size
            write(mem, addr, bytes(size))
            continue
        if ins.op == "COPY":
            dst, src = (value_of(values, prog, o) for o in ins.operands[:2])
            size = prog.aggs[ins.operands[2].val].size
            write(mem, dst, read(mem, src, size))
            continue
        if ins.op in UNSIGNED_COMPARE:
            a, b = (unsigned(BITS[ins.ty], value_of(values, prog, o)) for o in ins.operands)
            values[ins.result] = int(COMPARE[UNSIGNED_COMPARE[ins.op]](a, b))
            continue
        if ins.op == "NEG" and ins.ty in FLOAT_FORMATS:
            values[ins.result] = -float_value(ins.ty, value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "NEG":
            values[ins.result] = wrap(ins.ty, -value_of(values, prog, ins.operands[0]))
            continue
        if ins.op in NARROW:
            bits, signed = NARROW[ins.op]
            v = unsigned(bits, value_of(values, prog, ins.operands[0]))
            if signed and v >= 1 << (bits - 1):
                v -= 1 << bits
            values[ins.result] = v
            continue
        if ins.op in ("ITOF", "UTOF"):
            v = value_of(values, prog, ins.operands[0])
            if ins.op == "UTOF":
                v = unsigned(64, v)
            values[ins.result] = int_to_float(ins.ty, v)
            continue
        if ins.op in ("FTOI", "FTOU"):
            v = value_of(values, prog, ins.operands[0])
            bits = ins.operands[1].val
            signed = ins.op == "FTOI"
            lo = -(1 << (bits - 1)) if signed else 0
            hi = (1 << (bits - 1)) - 1 if signed else (1 << bits) - 1
            values[ins.result] = wrap(ins.ty, float_to_int(v, lo, hi))
            continue
        if ins.op == "FTRUNC":
            values[ins.result] = round_to_f32(value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "FEXT":
            # A constant operand is read as an f64, so it's rounded here.
            values[ins.result] = round_to_f32(value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "TRUNC":
            values[ins.result] = wrap("i32", value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "SEXT32":
            values[ins.result] = wrap("i32", value_of(values, prog, ins.operands[0]))
            continue
        if ins.op == "ZEXT32":
            values[ins.result] = value_of(values, prog, ins.operands[0]) & 0xFFFFFFFF
            continue
        if ins.op == "RET" and f.ret is not None and f.ret.startswith("#"):
            # The callee doesn't know where the caller wants the result,
            # because RESULTAGG isn't one of its parameters. So the RET is of
            # wherever the callee built it, which is often a local or a
            # temporary in its own frame, and it's copied to the caller's
            # destination here, before that frame is freed.
            src = value_of(values, prog, ins.operands[0])
            size = prog.aggs[int(f.ret[1:])].size
            write(mem, result_dst, read(mem, src, size))
            mem.top = frame_base
            return None
        if ins.op == "RET":
            mem.top = frame_base
            return value_of(values, prog, ins.operands[0]) if ins.operands else None
        if ins.op == "TRAP":
            raise Trap(f"{f.name}: trapped")
        if ins.op == "PHI":
            # Evaluated in BLOCK.
            continue
        if ins.op == "NOP":
            continue
        raise Error(f"{f.name}: {ins.op} isn't supported yet")
    raise Error(f"{f.name}: ran off the end")


def main():
    text = open(sys.argv[1]).read() if len(sys.argv) > 1 else sys.stdin.read()
    try:
        prog = parse(text)
        if "main" not in prog.funcs:
            raise Error("no main")
        prog.mem.args = sys.argv[2:]
        ret = run(prog, prog.funcs["main"], [], None)
    except Exit as e:
        ret = e.status
    except (Error, Trap) as e:
        sys.exit(f"interp: {e}")
    sys.exit((ret or 0) & 0xFF)


if __name__ == "__main__":
    main()
