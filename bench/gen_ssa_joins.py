# Generates many short functions with no loops, each made of if/else
# statements that store some locals and read others. Nearly every read comes
# after a join, so it goes through the SSA pass's lookup, and many joins need
# a phi.
#
# Usage: gen_ssa_joins.py NFUNCS > out.luv
#
# The inputs used so far are:
#
#   ssa_joins.luv  12000 (28 MB)
import random
import sys

NUM_LOCALS = 8
NUM_IFS = 24

nfuncs = int(sys.argv[1])
rnd = random.Random(1)
out = []
for f in range(nfuncs):
    out.append(f"def int func{f}(int c0):")
    out.append("    c = c0")
    for v in range(NUM_LOCALS):
        out.append(f"    v{v} = c + {v}")
    for i in range(NUM_IFS):
        out.append(f"    if c > {i}:")
        for v in rnd.sample(range(NUM_LOCALS), 2):
            out.append(f"        v{v} = v{rnd.randrange(NUM_LOCALS)} + {i}")
        out.append("    else:")
        v = rnd.randrange(NUM_LOCALS)
        out.append(f"        v{v} = v{rnd.randrange(NUM_LOCALS)} * 2")
        if i % 4 == 3:
            out.append(f"    c = c + v{rnd.randrange(NUM_LOCALS)}")
    out.append("    return " + " + ".join(f"v{v}" for v in range(NUM_LOCALS)))
    out.append("")
out.append("def int main():")
out.append("    return func0(1)")
print("\n".join(out))
