#!/usr/bin/env python3

# Writes <out>/build.ninja for this platform and one configuration, and
# <out>/gen/prelude.h. m runs this before every build, so build.ninja has no
# rule to regenerate itself. Ninja is run from the repository root with -f, so
# sources are named relative to the root and diagnostics have the same paths
# as when building by hand. Everything written by the build is under <out>, so
# configurations don't share any state.
#
# gen_ninja.py <d|r|f> [--clang | --wine] [ninja arguments...]
#
# On Windows, --clang builds with clang-cl rather than cl. On Linux, --wine
# builds for Windows with cl and link from msvc-wine, installed in
# scratch/msvc, and runs the tests and unittest with wine.
#
# Prints the arguments for ninja: the build file, -k 0, and the rest of the
# arguments. m and m.bat pass them to ninja as they are, so that the shell
# scripts don't have to parse anything. Arguments with spaces aren't
# supported, since they're split by the shell again.

import glob
import os
import posixpath
import re
import subprocess
import sys

# The front end, without a main(). lex.c is first so that changes to the
# parser don't move lex_next. Its speed depends on its address by up to ~4% on
# dumbbench, even with functions aligned to 64 bytes.
FRONT_END = [
    "src/lex.c",
    "src/parser_check.c",
    "src/error.c",
    "src/fold.c",
    "src/const_int.c",
    "src/types.c",
    "src/il.c",
    "src/path.c",
    "src/ctx.c",
    "src/float_str.c",
    "src/libluvc.c",
]

# Linked last, so that changes in emission code don't move the code that
# `luv parse` runs, which changes its timings.
EMITTING = ["src/parser_emit.c", "src/emit.c", "src/ssa.c", "src/x64.c", "src/coff.c"]

TARGETS = {
    "luv":
    FRONT_END + ["src/luv.c"] + EMITTING + ["src/runtime.c"],
    "unittest": [
        "src/unittest.c", "src/const_int.c", "src/il.c", "src/path.c", "src/lex.c", "src/ctx.c",
        "src/ssa.c", "src/x64.c", "src/float_str.c", "src/runtime.c"
    ],
}

# Static libraries that are only built on Windows. luvrt is the runtime that a
# luv object is linked with, with the C main that calls the program's.
WINDOWS_LIBS = {
    "luvrt": ["src/runtime.c", "src/runtime_main.c", "src/float_str.c"],
}

# The f configuration only builds the fuzzer, since every object is built with
# its instrumentation.
FUZZ_TARGETS = {
    "luv_fuzz": FRONT_END + ["src/fuzz.c"] + EMITTING,
}


# Writes text to path only if it's different, so that an unchanged file
# keeps its timestamp and doesn't cause a rebuild. The new contents are
# written to a temporary file and renamed over path, so that path is never
# partially written.
def write_if_changed(path, text):
    try:
        with open(path, encoding="utf-8", newline="") as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    os.replace(tmp, path)


# The bytes of src as prelude_src, followed by LEX_PADDING zeros so that it can
# be lexed in place.
def prelude_header(src):
    data = open(src, "rb").read()
    lines = []
    for i in range(0, len(data), 16):
        lines.append("  " + ", ".join(str(b) for b in data[i:i + 16]) + ",")
    text = f"// Generated from {src} by misc/gen_ninja.py.\n"
    text += f"#define PRELUDE_LEN {len(data)}\n"
    text += "static const u8 prelude_src[PRELUDE_LEN + LEX_PADDING] = {\n"
    text += "\n".join(lines) + "\n};\n"
    return text


def quote(arg):
    return f'"{arg}"' if " " in arg else arg


# An edge per file in test/, with a phony named after the file's path, so that
# `m d test/foo.luv` runs one test. The phony has the same name as the source
# file, which works because nothing else depends on the source file. The edges
# depend on FORCE, so they run every time, which is useful for profiling and
# for flaky tests, and because a test's result also depends on the modules it
# imports. `test` runs all of them, then prints a summary. Tests named on the
# command line are run with -v, so that a single test run shows what it did.
def test_edges(out, exe_ext, wine, named):
    py = quote(sys.executable)
    luv = f"{out}/luv{exe_ext}"
    unittest = f"{out}/unittest{exe_ext}"
    wine_flag = " --wine" if wine else ""
    run = "wine " if wine else ""
    paths = sorted(
        p.replace("\\", "/") for ext in ("luv", "luvil")
        for p in glob.glob(f"test/**/*.{ext}", recursive=True))
    text = f"""
rule check_test
  command = {py} misc/check_test.py one $verbose{wine_flag} {out} $out $test
  description = TEST $test

# The results are passed in a file, since there are too many for a command
# line on Windows.
rule test_summary
  command = {py} misc/check_test.py summary $out.rsp
  rspfile = $out.rsp
  rspfile_content = $in
  description = SUMMARY

rule run
  command = $cmd
  description = RUN $cmd

build FORCE: phony
"""
    results = []
    for p in paths:
        result = f"{out}/results/{p}"
        results.append(result)
        text += f"build {result}: check_test | {luv} FORCE\n  test = {p}\n"
        if p in named:
            text += "  verbose = -v\n"
        text += f"build {p}: phony {result}\n"
    # The unittest edge's output is never written, so it always runs. The summary
    # waits for it, so that it's only printed if the unittests pass too.
    text += f"build {out}/results/unittest: run | {unittest}\n  cmd = {run}{unittest}\n"
    # The x64 encoder is checked with llvm-mc, which the Windows VM doesn't have.
    # The encoder's output doesn't depend on the host, so the other hosts are
    # enough.
    checks = f"{out}/results/unittest"
    text += (f"build {out}/results/generator: run | {luv} FORCE\n"
             f"  cmd = {py} misc/check_test.py generator{wine_flag} {out}\n")
    checks += f" {out}/results/generator"
    if PLATFORM != "win":
        text += (f"build {out}/results/x64_forms: run | {unittest}\n"
                 f"  cmd = {py} misc/check_x64.py {run}{unittest}\n")
        checks += f" {out}/results/x64_forms"
    text += (f"build {out}/results/summary: test_summary {' '.join(results)} | FORCE "
             f"{checks}\n")
    text += f"build test: phony {out}/results/summary {out}/doc/luv.txt\n"
    return text


# The manual's chapters are found by makedoc.py from doc/manual.luv, so its edge
# always runs rather than listing them as inputs. `m d doc` writes <out>/doc/luv.txt
# and luv.html and checks the examples, and `test` includes it.
def doc_edges(out, exe_ext, wine):
    py = quote(sys.executable)
    luv = f"{out}/luv{exe_ext}"
    wine_flag = " --wine" if wine else ""
    return f"""
rule makedoc
  command = {py} misc/makedoc.py{wine_flag} --luv {luv} --out {out}/doc doc/manual.luv
  description = DOC doc/manual.luv

build {out}/doc/luv.txt {out}/doc/luv.html: makedoc | {luv} FORCE
build doc: phony {out}/doc/luv.txt
"""


# Spellings of the tokens in luvr.h, plus some other common sequences, for
# libFuzzer's -dict. Generated so that it follows the lexer.
def fuzz_dict():
    with open("src/luvr.h", encoding="utf-8") as f:
        toks = re.findall(r'(?:X|KW|TY)\([A-Z_0-9]+, "([^"<]+)"\)', f.read())
    toks += ["\\x0a    ", "\\x0a        ", "self", "range", "$iter", "$next"]
    toks += ["\\\"", "\\\"\\\"\\\"", "${", "$self"]
    toks += ["\\x0a#=== "]
    return "".join(f'"{t}"\n' for t in toks)


# Returns the test at path as a fuzz input, with each module it imports,
# directly or not, appended after a "#=== " line with its file name, as in
# src/fuzz.c. Module names are relative to path's directory, as the root's
# directory is the fuzzer's. Imports of files that don't exist are left out,
# so that the tests of those errors still fail in the same way.
def fuzz_bundle(path):
    root_dir = os.path.dirname(path)
    with open(path, encoding="utf-8") as f:
        root_text = f.read()
    parts = [root_text]
    seen = set()
    pending = [("", root_text)]
    while pending:
        mod, text = pending.pop(0)
        for imp in re.findall(r'^import "([^"]*)"', text, re.M):
            name = posixpath.normpath(posixpath.join(posixpath.dirname(mod), imp))
            file = os.path.join(root_dir, name + ".luv")
            if name in seen or name.startswith("..") or not os.path.isfile(file):
                continue
            seen.add(name)
            with open(file, encoding="utf-8") as f:
                imported = f.read()
            parts.append(f"#=== {name}.luv\n{imported}")
            pending.append((name, imported))
    return "".join(p if p.endswith("\n") else p + "\n" for p in parts)


# `m f fuzz` runs the fuzzer until it's interrupted, with half of the cores.
# Crashes, ASSERT failures, leaks, timeouts, and running out of memory are
# written to <out>/crashes/ and the fuzzer keeps going. New inputs go in
# <out>/corpus/, which is kept between runs. The tests are the seeds, since
# they're mostly valid and so reach checking and emission. They're written to
# <out>/gen/seeds/, with each one bundled with the tests it imports. The seeds
# are given as a corpus directory, because -fork ignores -seed_inputs. The
# inputs in test/fuzz don't end in .luv, so they're neither seeds nor tests.
def fuzz_edges(out):
    seeds_dir = os.path.join(out, "gen", "seeds")
    seeds = set()
    for path in glob.glob("test/**/*.luv", recursive=True):
        name = path.replace("\\", "/").replace("/", "_")
        write_if_changed(os.path.join(seeds_dir, name), fuzz_bundle(path))
        seeds.add(name)
    for name in os.listdir(seeds_dir):
        if name not in seeds:
            os.remove(os.path.join(seeds_dir, name))
    write_if_changed(os.path.join(out, "gen", "fuzz.dict"), fuzz_dict())
    os.makedirs(os.path.join(out, "corpus"), exist_ok=True)
    os.makedirs(os.path.join(out, "crashes"), exist_ok=True)
    jobs = max(1, (os.cpu_count() or 2) // 2)
    return f"""
rule fuzz
  command = $in -fork={jobs} -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 $
      -timeout=10 -dict={out}/gen/fuzz.dict -artifact_prefix={out}/crashes/ $
      {out}/corpus {out}/gen/seeds
  description = FUZZ
  pool = console

build FORCE: phony
build fuzz: fuzz {out}/luv_fuzz | FORCE
"""


# tools is the directory of cl and link, with a trailing /, or empty to find
# them on PATH.
def windows_rules(out, debug, msvc, tools):
    cc = f"{tools}cl" if msvc else "clang-cl"
    # /Z7 keeps debug info in each .obj rather than a shared compiler .pdb, so
    # that compiles can run in parallel.
    cflags = ["/nologo", "-D_CRT_SECURE_NO_WARNINGS=0", "/Z7", "/W4", "/WX", f"/I{out}/gen"]
    ldflags = ["/nologo", "/DEBUG"]
    libflags = ["/nologo"]
    if debug:
        cflags += ["/Od", "-DBUILD_DEBUG=1", "-DLUV_RT_DEBUG=1"]
    else:
        cflags += ["/Ox", "-DBUILD_DEBUG=0", "-DLUV_RT_DEBUG=0"]
        if msvc:
            cflags += ["/GL"]
            ldflags += ["/LTCG"]
            libflags += ["/LTCG"]
    return f"""\
cflags = {" ".join(cflags)}
ldflags = {" ".join(ldflags)}
libflags = {" ".join(libflags)}

rule cc
  command = {cc} $cflags /showIncludes /c $in /Fo$out
  deps = msvc
  description = CC $in

rule link
  command = {tools}link $ldflags $in $libs /out:$out
  description = LINK $out

rule lib
  command = {tools}lib $libflags $in /out:$out
  description = LIB $out
"""


# clang-cl's compiler-rt builtins library, which has the runtime functions
# for __int128. Only unittest links it, so that it can compare ConstInt with
# __int128. If the compiler or runtime used __int128 by mistake, their links
# would still fail.
def clang_builtins_lib():
    r = subprocess.run(["clang-cl", "/clang:--rtlib=compiler-rt", "/clang:-print-libgcc-file-name"],
                       capture_output=True,
                       text=True)
    path = r.stdout.strip()
    if r.returncode != 0 or not os.path.isfile(path):
        sys.exit(f"couldn't find clang-cl's compiler-rt builtins library (got '{path}')")
    return path


def posix_rules(out, config):
    cflags = [
        "-g", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wpedantic", "-Wunreachable-code",
        "-Wimplicit-fallthrough", f"-I{out}/gen"
    ]
    ldflags = ["-g"]
    if config == "d":
        san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        cflags += ["-O0", "-DBUILD_DEBUG=1", "-DLUV_RT_DEBUG=1"] + san
        ldflags += san
    elif config == "f":
        # -fsanitize=fuzzer only adds coverage instrumentation and libFuzzer's
        # main(), so the sanitizers are listed too. -O1 runs a lot more inputs
        # per second than -O0, and ASSERTs are on so that broken invariants
        # are found and not only crashes.
        san = ["-fsanitize=fuzzer,address,undefined", "-fno-sanitize-recover=all"]
        cflags += ["-O1", "-DBUILD_DEBUG=1", "-DLUV_RT_DEBUG=1"] + san
        ldflags += san
    else:
        # Without the alignment, a size change in one file moves the
        # functions after it, and lex_next's speed varies by ~4% depending
        # on where it lands relative to 64 byte boundaries.
        cflags += ["-O2", "-DBUILD_DEBUG=0", "-DLUV_RT_DEBUG=0", "-falign-functions=64"]
    return f"""\
cflags = {" ".join(cflags)}
ldflags = {" ".join(ldflags)}

rule cc
  command = clang $cflags -MMD -MF $out.d -c $in -o $out
  depfile = $out.d
  deps = gcc
  description = CC $in

rule link
  command = clang $ldflags $in -o $out
  description = LINK $out
"""


PLATFORM = {"win32": "win", "linux": "linux", "darwin": "mac"}[sys.platform]


# Parses the configuration from the start of args and writes its files. Each
# platform and configuration builds into its own directory, e.g. out/wd for
# Windows debug or out/lr for Linux release. A --wine build is in the same
# directory as a build on Windows, e.g. out/wd. Returns the directory and the
# rest of args, or None if args don't start with a configuration.
def generate(args):
    if not args or args[0] not in ("d", "r", "f"):
        return None
    config = args[0]
    debug = config == "d"
    fuzz = config == "f"
    rest = args[1:]
    target = PLATFORM
    msvc = PLATFORM == "win"
    wine = False
    if PLATFORM == "win" and "--clang" in rest:
        msvc = False
        rest.remove("--clang")
    if "--wine" in rest:
        if PLATFORM != "linux":
            sys.exit("--wine is only supported on Linux")
        target = "win"
        msvc = True
        wine = True
        rest.remove("--wine")
    win = target == "win"
    if fuzz and PLATFORM != "linux":
        sys.exit("m f is only supported on Linux")
    if fuzz and wine:
        sys.exit("m f doesn't support --wine")
    out = f"out/{target[0]}{args[0]}"
    out += "c" if win and not msvc else ""
    obj_ext = ".obj" if win else ".o"
    exe_ext = ".exe" if win else ""

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    os.chdir(root)
    tools = ""
    if wine:
        tools = "scratch/msvc/bin/x64/"
        if not os.path.isfile(f"{tools}cl"):
            sys.exit(f"--wine needs msvc-wine installed in {tools}")
    text = f"ninja_required_version = 1.10\nbuilddir = {out}\n\n"
    text += windows_rules(out, debug, msvc, tools) if win else posix_rules(out, config)
    targets = FUZZ_TARGETS if fuzz else TARGETS
    static_libs = WINDOWS_LIBS if win else {}
    srcs = sorted({s for ss in list(targets.values()) + list(static_libs.values()) for s in ss})
    obj = {s: f"{out}/obj/{os.path.splitext(s)[0]}{obj_ext}" for s in srcs}
    text += "\n"
    for s in srcs:
        text += f"build {obj[s]}: cc {s}\n"
    text += "\n"
    # Objects are linked in the order listed in TARGETS, since that decides
    # where functions land in the executable.
    libs = {"unittest": clang_builtins_lib()} if win and not msvc and not fuzz else {}
    defaults = []
    for name, ss in targets.items():
        exe = f"{out}/{name}{exe_ext}"
        defaults.append(exe)
        text += f"build {name}: phony {exe}\n"
        text += f"build {exe}: link {' '.join(obj[s] for s in ss)}\n"
        if name in libs:
            text += f'  libs = "{libs[name]}"\n'
    for name, ss in static_libs.items():
        lib = f"{out}/{name}.lib"
        defaults.append(lib)
        text += f"build {name}: phony {lib}\n"
        text += f"build {lib}: lib {' '.join(obj[s] for s in ss)}\n"
    text += f"\ndefault {' '.join(defaults)}\n"
    if fuzz:
        text += fuzz_edges(out)
    else:
        text += test_edges(out, exe_ext, wine, {a.replace("\\", "/") for a in rest})
        text += doc_edges(out, exe_ext, wine)

    write_if_changed(os.path.join(out, "build.ninja"), text)
    write_if_changed(os.path.join(out, "gen", "prelude.h"), prelude_header("src/prelude.luv"))
    return out, rest


def main():
    generated = generate(sys.argv[1:])
    if not generated:
        sys.exit("usage: m <d|r|f> [--clang | --wine] [ninja arguments...]")
    out, rest = generated
    # -k 0 keeps going after a failure, so that every failing test is shown.
    print(" ".join([f"-f {out}/build.ninja -k 0"] + rest))


if __name__ == "__main__":
    main()
