#!/usr/bin/env python3

# Runs one test for ninja, or prints the summary of a run. build.ninja has an
# edge per file in test/ that runs `check_test.py one`, and the summary edge
# runs `check_test.py summary` once every test has passed. Another edge runs
# `check_test.py generator` to check bench/gen_betterbench.py.
#
# A test prints nothing if it passes, unless it's run with -v, and the reason
# and exits with 1 if it fails. It writes its result file only when it passes,
# with whether it ran with luv il, so that the summary can count them.

import io
import os
import re
import shutil
import subprocess
import sys
import traceback

import interp


# Prefixes the first line with `label`, and the rest with spaces to match.
def indent(text, label):
    pad = "\n" + " " * len(label)
    return label + pad.join(text.split("\n"))


# The expected stderr is the CERR lines, with {self} replaced by the test's
# path, and {ssss} by spaces of the same length, so that the ^ lines up with
# the source line above it both in the header and in the output. A test can
# be renamed without changing its header. Trailing whitespace is ignored,
# since editors tend to strip it from the headers.
def expected_result(path, text):
    ret = re.search(r"^# CRET: (\d+)$", text, re.M)
    lines = re.findall(r"^# CERR: (.*)$", text, re.M)
    if not ret or not lines:
        return None
    lines = [l.replace("{self}", path).replace("{ssss}", " " * len(path)).rstrip() for l in lines]
    return int(ret.group(1)), "\n".join(lines)


def luv_command(wine, out):
    if wine:
        return ["wine", os.path.join(out, "luv.exe")]
    return [os.path.join(out, "luv.exe" if sys.platform == "win32" else "luv")]


def is_error_test(path):
    return path.startswith("test/errors/") and not path.startswith("test/errors/todo/")


# Checks that the result of cmd on an error test is the error given in its
# CERR header.
def check_error(luv, cmd, path, text):
    r = subprocess.run(luv + cmd + [path], capture_output=True, text=True)
    # Calls to foreign methods can't be emitted yet, and the error for them is
    # reported before the arguments are checked.
    if cmd[0] == "il" and r.stderr.rstrip().endswith("This method call isn't supported yet."):
        return None
    expected = expected_result(path, text)
    if expected is None:
        return f"{path}: missing CRET or CERR header"
    want_ret, want = expected
    got = [l.rstrip() for l in r.stderr.strip("\n").split("\n")]
    # A note in the prelude is left out of a test's header unless it's listed,
    # so that tests don't have to change when the prelude's line numbers do.
    if "<prelude>" not in want:
        kept = []
        prev = ""
        for l in got:
            # A location line, or the caret line under it.
            if not l.startswith("<prelude>:") and not prev.startswith("<prelude>:"):
                kept.append(l)
            prev = l
        got = kept
    got = "\n".join(got)
    name = " ".join(["luv"] + cmd)
    if r.returncode != want_ret:
        return (f"{path}: expected exit status {want_ret} from {name}, got {r.returncode}\n"
                f"{indent(want, '  want: ')}")
    if got != want:
        return f"{path}: wrong error from {name}\n{indent(want, '  want: ')}\n{indent(got, '   got: ')}"
    return None


# test/*.luv and test/errors/todo/*.luv must parse. The todo/ tests are semantic
# errors that the parser doesn't detect yet. test/errors/*.luv must fail with
# the error given in their CERR header, both when only checking and when
# emitting, since the two are compiled separately.
def check_parse(luv, path, text):
    if is_error_test(path):
        return (check_error(luv, ["parse", "-q"], path, text)
                or check_error(luv, ["il"], path, text))
    r = subprocess.run(luv + ["parse", "-q", path], capture_output=True, text=True)
    if r.returncode != 0:
        return f"{path}: expected to parse\n  got: {r.stderr.strip()}"
    return None


# What interpret() returns as the exit status when the program stops at a
# TRAP. A trap's exit status depends on the target, so tests say "# TRAP"
# instead of giving one.
TRAPPED = "trap"


# Runs the dump with misc/interp.py in this process, since starting another
# Python for each test would be most of the time a test takes. Returns the
# function's result as an exit status, the output, and an error message, or
# None if there wasn't one.
def interpret(dump, name="main"):
    buf = io.BytesIO()
    out = io.TextIOWrapper(buf, encoding="utf-8", newline="")
    saved = sys.stdout
    sys.stdout = out
    try:
        prog = interp.parse(dump)
        if name not in prog.funcs:
            raise interp.Error(f"no {name}")
        ret = interp.run(prog, prog.funcs[name], [], None)
        error = None
    except interp.Trap:
        ret, error = TRAPPED, None
    except interp.Error as e:
        ret, error = 1, f"interp: {e}"
    except Exception:
        ret, error = 1, traceback.format_exc()
    finally:
        sys.stdout = saved
    out.flush()
    if ret != TRAPPED:
        ret = (ret or 0) & 0xFF
    return ret, buf.getvalue().decode("utf-8", "replace"), error


# Runs `luv il` with flags, and interprets its output. main's return value and
# the output are checked against the RET (or TRAP) and OUT headers, which
# default to 0 and nothing. Returns the failure if there was one, and what
# happened for -v.
def check_il_stage(luv, path, text, flags):
    cmd = " ".join(["luv il"] + flags)
    r = subprocess.run(luv + ["il"] + flags + [path], capture_output=True, text=True)
    if r.returncode != 0:
        return f"{path}: {cmd} failed\n{indent(r.stderr.strip(), '  got: ')}", None
    return check_interp(path, cmd, r.stdout, text, "#")


# Interprets dump, and checks main's return value and the output against the
# RET (or TRAP) and OUT headers in text, which default to 0 and nothing. The
# headers are comments starting with `comment`. Returns the failure if there
# was one, and what happened for -v.
def check_interp(path, cmd, dump, text, comment):
    got_ret, output, error = interpret(dump)
    ret = re.search(rf"^{comment} RET: (\d+)$", text, re.M)
    want_ret = int(ret.group(1)) if ret else 0
    if re.search(rf"^{comment} TRAP$", text, re.M):
        want_ret = TRAPPED
    want = "\n".join(l.rstrip() for l in re.findall(rf"^{comment} OUT: ?(.*)$", text, re.M))
    got = "\n".join(l.rstrip() for l in output.splitlines())
    if error:
        return f"{path}: interp of {cmd} failed\n{indent(error.strip(), '  got: ')}", None
    if got_ret != want_ret:
        return f"{path}: interp of {cmd} returned {got_ret}, expected {want_ret}", None
    if got != want:
        return (f"{path}: wrong output from {cmd}\n{indent(want, '  want: ')}\n"
                f"{indent(got, '   got: ')}"), None
    ran = f"{path}: ran with {cmd}\n  ret: {got_ret}"
    if got:
        ran += "\n" + indent(got, "  out: ")
    return None, ran


# Tests in test/ are also run by interpreting their IL, both before the SSA
# pass and after it. Returns the same as check_il_stage(), with what happened
# in each stage for -v.
def check_il(luv, path, text):
    failure, ran = check_il_stage(luv, path, text, ["--no-ssa"])
    if failure:
        return failure, None
    failure, ssa_ran = check_il_stage(luv, path, text, [])
    if failure:
        return failure, None
    return None, ran + "\n" + ssa_ran


# The places llvm-objdump is installed on the machines that run the tests:
# Homebrew's llvm on macOS, Ubuntu's llvm-18 package, and the LLVM installer
# on Windows, which isn't on PATH in an ssh session.
OBJDUMP_PATHS = [
    "llvm-objdump",
    "/opt/homebrew/opt/llvm/bin/llvm-objdump",
    "llvm-objdump-18",
    r"C:\Program Files\LLVM\bin\llvm-objdump.exe",
]


def find_objdump():
    for p in OBJDUMP_PATHS:
        found = shutil.which(p)
        if found:
            return found
    return None


def is_label(line):
    return line.startswith("<") and line.endswith(">:")


# Returns the lines of llvm-objdump's disassembly with the prelude's functions
# left out, and with each line's whitespace collapsed. The labels at one
# address and the instructions after them are a block, which is left out if
# all of its labels are the prelude's. Sections' labels are left out too.
# Section names start with '.', which a luv name can't.
#
# A branch target's address is replaced with 0, since it changes whenever the
# code before it does, and the <symbol+offset> after it is enough. The comment
# after an operand relative to rip is left out, because it's the address before
# relocation. Data is numbered in the order it's used, since the numbers in the
# object change whenever the prelude's data does.
def disasm_without_prelude(dump):
    blocks = []
    for l in dump.splitlines():
        l = " ".join(l.split())
        l = re.sub(r" # 0x[0-9a-f]+ <.*>$", "", l)
        l = re.sub(r"\b0x[0-9a-f]+ <", "0 <", l)
        if not l or "file format" in l or l.startswith(("Disassembly of section", "<.")):
            continue
        if is_label(l) and (not blocks or not is_label(blocks[-1][-1])):
            blocks.append([])
        blocks[-1].append(l)
    kept = []
    for block in blocks:
        if any(is_label(l) and not l.startswith("<prelude.") for l in block):
            kept += block
    names = {}
    return [
        re.sub(r"\.dat\d+\b", lambda m: names.setdefault(m[0], f".dat{len(names)}"), l)
        for l in kept
    ]


# Tests in test/obj/ are built with luv build and disassembled with
# llvm-objdump. The disassembly of the functions that aren't the prelude's has
# to match the DISASM headers, with whitespace collapsed in both.
def check_obj(luv, result, path, text):
    objdump = find_objdump()
    if not objdump:
        return f"{path}: llvm-objdump not found, looked for {', '.join(OBJDUMP_PATHS)}"
    obj = result + ".obj"
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    r = subprocess.run(luv + ["build", path, "-o", obj], capture_output=True, text=True)
    if r.returncode != 0:
        return f"{path}: luv build failed\n{indent(r.stderr.strip(), '  got: ')}"
    # --show-all-symbols prints each label at an address, such as luv_main's
    # with main's, rather than only one of them.
    flags = [
        "-d", "-r", "--show-all-symbols", "--no-leading-addr", "--no-show-raw-insn",
        "--x86-asm-syntax=intel"
    ]
    r = subprocess.run([objdump] + flags + [obj], capture_output=True, text=True)
    if r.returncode != 0:
        return f"{path}: llvm-objdump failed\n{indent(r.stderr.strip(), '  got: ')}"
    got = "\n".join(disasm_without_prelude(r.stdout))
    want = "\n".join(" ".join(l.split()) for l in re.findall(r"^# DISASM: (.*)$", text, re.M))
    if got != want:
        with open("want.txt", "wb") as f:
            f.write(want.encode('utf-8'))
        with open("got.txt", "wb") as f:
            f.write(got.encode('utf-8'))
        return f"{path}: wrong disassembly\n{indent(want, '  want: ')}\n{indent(got, '   got: ')}"
    return None


# Files ending in .luvil are hand-written IL, which is interpreted directly, with
# the same headers as a .luv test in ; comments. They test things in
# interp.py that luv il doesn't emit yet, so their result is empty, as for a
# test that isn't run with luv il.
#
# Files that start with '# IMPORTED' are only imported by other tests, so
# they're only checked through the tests that import them, and their result
# is "imported". Files that start with '# DISABLED: <reason>' need something
# that isn't implemented yet, so they aren't run, and their result is
# "disabled". Otherwise it's "il" for the tests that are run with luv il, and
# empty for the rest.
def run_one(verbose, wine, out, result, path):
    # The result is only ever written under the build directory, so that a
    # mistake in the arguments can't overwrite a test.
    if not os.path.abspath(result).startswith(os.path.abspath(out) + os.sep):
        sys.exit(f"check_test.py: result {result} isn't under {out}")
    luv = luv_command(wine, out)
    text = open(path, encoding="utf-8").read()
    failure = None
    status = ""
    ran = f"{path}: not run with luv il"
    if path.endswith(".luvil"):
        failure, ran = check_interp(path, "interp.py", text, text, ";")
    elif text.startswith("# IMPORTED"):
        status, ran = "imported", f"{path}: only imported"
    elif text.startswith("# DISABLED:"):
        status, ran = "disabled", f"{path}: {text.splitlines()[0][2:]}"
    else:
        failure = check_parse(luv, path, text)
        if not failure and path.startswith("test/obj/"):
            failure = check_obj(luv, result, path, text)
            ran = f"{path}: built and disassembled"
        # A test with C code can only be run once there's native code.
        if not failure and os.path.dirname(path) == "test" and "# WITH_C:" not in text:
            failure, ran = check_il(luv, path, text)
            status = "il"
    if failure:
        print(failure)
        return False
    if verbose:
        print(ran)
    os.makedirs(os.path.dirname(result), exist_ok=True)
    with open(result, "w", encoding="utf-8") as f:
        f.write(status)
    return True


# The output of bench/gen_betterbench.py has to be accepted by luv parse and luv
# il, which are what bench/history.py measures with it. This is the start of the
# file that it measures, so a construct that's rare enough to first be used
# later in that file isn't checked.
def check_generator(wine, out):
    path = f"{out}/results/betterbench.luv"
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        subprocess.run([sys.executable, "bench/gen_betterbench.py", "200"], stdout=f, check=True)
    for cmd in ("parse", "il"):
        r = subprocess.run(luv_command(wine, out) + [cmd, "-q", path],
                           capture_output=True,
                           text=True,
                           encoding="utf-8")
        if r.returncode != 0:
            print(f"bench/gen_betterbench.py: luv {cmd} failed on its output\n"
                  f"{indent(r.stderr.strip(), '  got: ')}")
            return False
    return True


def summary(rsp):
    with open(rsp, encoding="utf-8") as f:
        results = f.read().split()
    statuses = [open(r, encoding="utf-8").read() for r in results]
    tests = [s for s in statuses if s not in ("imported", "disabled")]
    disabled = statuses.count("disabled")
    print(f"{len(tests)}/{len(tests)} tests passed, {disabled} disabled, and unittest passed")
    print(f"{statuses.count('il')} tests run with luv il")


# check_test.py one [-v] [--wine] <out> <result> <path>
# check_test.py generator [--wine] <out>
# check_test.py summary <file of results>
def main():
    args = sys.argv[2:]
    verbose = args[:1] == ["-v"]
    if verbose:
        args = args[1:]
    wine = args[:1] == ["--wine"]
    if wine:
        args = args[1:]
    if sys.argv[1:2] == ["one"] and len(args) == 3:
        sys.exit(0 if run_one(verbose, wine, *args) else 1)
    if sys.argv[1:2] == ["generator"] and len(args) == 1:
        sys.exit(0 if check_generator(wine, *args) else 1)
    if sys.argv[1:2] == ["summary"] and len(sys.argv) == 3:
        summary(sys.argv[2])
        return
    sys.exit("usage: check_test.py one [-v] [--wine] <out> <result> <path>\n"
             "       check_test.py generator [--wine] <out>\n"
             "       check_test.py summary <file of results>")


if __name__ == "__main__":
    main()
