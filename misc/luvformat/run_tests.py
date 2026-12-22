#!/usr/bin/env python3

# Tests luvformat.luv by running it with misc/interp.py on each file in
# tests/input, and comparing what it prints with the file of the same name in
# tests/expected.
#
#   run_tests.py [--luv out/md/luv] [--update] [--no-self] [name...]
#
# It also checks that:
# - formatting the output again doesn't change it,
# - the output compiles to the same IL as the input, if the input compiles,
# - CRLF line endings don't change the output, and
# - luvformat.luv is formatted.
#
# --update writes the expected files instead of comparing with them. Names are
# file names in tests/input without the .luv. Files in tests/errors can't be
# formatted, and have the expected message in a comment at the start.

import argparse
import difflib
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
INTERP = os.path.join(ROOT, "misc", "interp.py")
FORMATTER = os.path.join(HERE, "luvformat.luv")

# Formatting takes at most a few seconds for the files here, other than
# luvformat.luv itself.
MAX_SECONDS = 120


class Failure(Exception):
    pass


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


# Runs the formatter, whose IL is in formatter_il, on the file at path.
def run_formatter(formatter_il, path):
    try:
        return subprocess.run([sys.executable, INTERP, formatter_il, path],
                              capture_output=True,
                              timeout=MAX_SECONDS)
    except subprocess.TimeoutExpired:
        raise Failure(f"took more than {MAX_SECONDS} seconds")


def format_file(formatter_il, path):
    r = run_formatter(formatter_il, path)
    if r.returncode != 0:
        raise Failure(f"exit status {r.returncode}: {r.stderr.decode().strip()}")
    return r.stdout


# Returns the IL of the file at path without its comments, which have lines of
# the source in them, or None if it doesn't compile.
def compile_to_il(luv, path):
    r = subprocess.run([luv, "il", path], capture_output=True)
    if r.returncode != 0:
        return None
    return [line for line in r.stdout.split(b"\n") if not line.strip().startswith(b";")]


def diff(want, got, want_name, got_name):
    lines = difflib.unified_diff(want.decode().split("\n"),
                                 got.decode().split("\n"),
                                 want_name,
                                 got_name,
                                 lineterm="")
    return "\n".join(lines)


# Checks the output of formatting the file at path.
def check_output(luv, formatter_il, path, output):
    with tempfile.TemporaryDirectory() as tmp:
        again_path = os.path.join(tmp, os.path.basename(path))
        with open(again_path, "wb") as f:
            f.write(output)
        again = format_file(formatter_il, again_path)
        if again != output:
            raise Failure("formatting it again changes it\n" + diff(output, again, "once", "twice"))
        il = compile_to_il(luv, path)
        if il is not None and compile_to_il(luv, again_path) != il:
            raise Failure("the output's IL is different")


def test_file(args, formatter_il, name):
    path = os.path.join(HERE, "tests", "input", name + ".luv")
    expected_path = os.path.join(HERE, "tests", "expected", name + ".luv")
    output = format_file(formatter_il, path)
    check_output(args.luv, formatter_il, path, output)
    if args.update:
        with open(expected_path, "wb") as f:
            f.write(output)
        return
    expected = read_bytes(expected_path)
    if output != expected:
        raise Failure("wrong output\n" + diff(expected, output, "expected", "got"))


def test_error(formatter_il, name):
    path = os.path.join(HERE, "tests", "errors", name + ".luv")
    want = re.match(r"# (.*)", read_bytes(path).decode()).group(1)
    r = run_formatter(formatter_il, path)
    got = r.stderr.decode().strip()
    if r.returncode != 1 or r.stdout or got != want:
        raise Failure(f"wrong error\n  want: {want}\n   got: {got} (exit status {r.returncode})")


# The input isn't a file in tests/input because git can change line endings.
def test_crlf(formatter_il):
    source = read_bytes(os.path.join(HERE, "tests", "input", "strings.luv"))
    want = read_bytes(os.path.join(HERE, "tests", "expected", "strings.luv"))
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "crlf.luv")
        with open(path, "wb") as f:
            f.write(source.replace(b"\n", b"\r\n"))
        output = format_file(formatter_il, path)
    if output != want:
        raise Failure("wrong output\n" + diff(want, output, "expected", "got"))


def test_self(formatter_il):
    output = format_file(formatter_il, FORMATTER)
    source = read_bytes(FORMATTER)
    if output != source:
        raise Failure("isn't formatted\n" + diff(source, output, "luvformat.luv", "formatted"))


def names_in(directory):
    files = os.listdir(os.path.join(HERE, "tests", directory))
    return sorted(f.removesuffix(".luv") for f in files if f.endswith(".luv"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--luv", default=os.path.join(ROOT, "out", "md", "luv"))
    ap.add_argument("--update", action="store_true")
    ap.add_argument("--no-self", action="store_true", help="don't format luvformat.luv")
    ap.add_argument("names", nargs="*")
    args = ap.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        formatter_il = os.path.join(tmp, "luvformat.il")
        with open(formatter_il, "wb") as f:
            subprocess.run([args.luv, "il", FORMATTER], stdout=f, check=True)

        tests = []
        if not args.names and not args.no_self:
            tests.append(("luvformat.luv", test_self, (formatter_il, )))
        if not args.names and not args.update:
            tests.append(("crlf", test_crlf, (formatter_il, )))
        for name in names_in("input"):
            if not args.names or name in args.names:
                tests.append((f"input/{name}", test_file, (args, formatter_il, name)))
        for name in names_in("errors"):
            if not args.names or name in args.names:
                tests.append((f"errors/{name}", test_error, (formatter_il, name)))
        if not tests:
            sys.exit("no tests with those names")

        num_failed = 0
        with ThreadPoolExecutor(os.cpu_count()) as executor:
            running = [(name, executor.submit(test, *test_args)) for name, test, test_args in tests]
            for name, future in running:
                try:
                    future.result()
                except Failure as e:
                    num_failed += 1
                    print(f"FAILED {name}: {e}")
    print(f"{len(tests) - num_failed}/{len(tests)} passed")
    sys.exit(1 if num_failed else 0)


if __name__ == "__main__":
    main()
