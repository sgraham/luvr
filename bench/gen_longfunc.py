# Generates one very long function, for measuring the SSA pass on a function
# far larger than real code has. Its locals are read and stored at random all
# through it, among ifs, if/elses, loops, and nested loops, so that lookups go
# back through many joins, and the pass's per-function tables get large.
#
# Usage: gen_longfunc.py NSTATEMENTS [SEED] > out.luv
#
# The inputs used so far are:
#
#   longfunc.luv  200000
#
# The code is valid luv: every local is stored before it's read on every
# path, no local first stored inside a loop is read after the loop, and no
# statement follows a break or continue. Arithmetic wraps, so values aren't
# kept in range.
import random
import sys

NUM_LOCALS = 64
MAX_DEPTH = 3

nstatements = int(sys.argv[1])
rnd = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
out = []
remaining = nstatements


def local():
    return f"v{rnd.randrange(NUM_LOCALS)}"


def expr(extra):
    # Mostly the function's locals, sometimes a name only defined in the
    # enclosing loop body.
    names = [local(), local()]
    if extra and rnd.random() < 0.3:
        names[1] = rnd.choice(extra)
    op = rnd.choice(["+", "-", "^", "&", "|", "*"])
    return f"{names[0]} {op} {names[1]} + {rnd.randrange(100)}"


# Emits statements at the given depth until count are done or the budget runs
# out. extra is the names first stored in the enclosing loop bodies, which can
# only be read inside them.
def block(indent, depth, count, extra, in_loop):
    global remaining
    pad = "    " * indent
    for _ in range(count):
        if remaining <= 0:
            return
        remaining -= 1
        r = rnd.random()
        if depth >= MAX_DEPTH or r < 0.6:
            out.append(f"{pad}{local()} = {expr(extra)}")
        elif r < 0.72:
            out.append(f"{pad}if {local()} > {rnd.randrange(1000)}:")
            block(indent + 1, depth + 1, rnd.randint(1, 3), extra, in_loop)
        elif r < 0.84:
            out.append(f"{pad}if {local()} < {local()}:")
            block(indent + 1, depth + 1, rnd.randint(1, 3), extra, in_loop)
            out.append(f"{pad}else:")
            block(indent + 1, depth + 1, rnd.randint(1, 3), extra, in_loop)
        elif r < 0.94:
            # The loop variable and t are first stored in the loop, so they're
            # only read inside it.
            var = f"i{depth}"
            tmp = f"t{depth}"
            out.append(f"{pad}for {var} in range({rnd.randint(1, 8)}):")
            out.append(f"{pad}    {tmp} = {var} + {local()}")
            block(indent + 1, depth + 1, rnd.randint(1, 4), extra + [var, tmp], True)
        elif in_loop:
            # A break or continue ends the block that it's in, so it's the last
            # statement of an if's body.
            out.append(f"{pad}if {local()} == {rnd.randrange(50)}:")
            out.append(f"{pad}    {rnd.choice(['break', 'continue'])}")
        else:
            out.append(f"{pad}{local()} = {expr(extra)}")


out.append("def int longfunc(int seed):")
for v in range(NUM_LOCALS):
    out.append(f"    v{v} = seed + {v}")
while remaining > 0:
    block(1, 0, 100, [], False)
out.append("    return " + " ^ ".join(f"v{v}" for v in range(NUM_LOCALS)))
out.append("")
out.append("def int main():")
out.append("    return longfunc(1) & 0")
print("\n".join(out))
