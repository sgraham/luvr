#!/usr/bin/env python3
# Checks the x64 encoder against llvm-mc. The unittest prints each form that
# the encoder has, as its bytes and the instruction that they should be.
# llvm-mc disassembles the bytes, which must give the instruction, and
# assembles the instruction, which must not give fewer bytes. Jumps and calls
# aren't assembled, because llvm-mc doesn't accept a number as their target:
#   misc/check_x64.py <command to run unittest...>
# Exit status is 1 if any form is wrong.

from dataclasses import dataclass
import shutil
import subprocess
import sys

# The places llvm-mc is installed on the machines that run this. The Windows
# VM's LLVM doesn't include it, so this isn't run there.
LLVM_MC_PATHS = [
    "llvm-mc",
    "/opt/homebrew/opt/llvm/bin/llvm-mc",
    "llvm-mc-18",
]


@dataclass
class Form:
    hex: str
    want: str


def find_llvm_mc():
    for path in LLVM_MC_PATHS:
        found = shutil.which(path)
        if found:
            return found
    return None


# Returns the instructions in llvm-mc's output, with each run of whitespace
# made one space.
def disassembled_lines(out):
    lines = []
    for line in out.splitlines():
        line = " ".join(line.split())
        if line and not line.startswith("."):
            lines.append(line)
    return lines


# Returns the length of each instruction's encoding in llvm-mc's output for
# -show-encoding, which has lines like
#   add eax, 128 # encoding: [0x05,0x80,0x00,0x00,0x00]
def encoding_lengths(out):
    lengths = []
    for line in out.splitlines():
        if "# encoding: [" in line:
            encoding = line.split("# encoding: [")[1].rstrip("]")
            lengths.append(len(encoding.split(",")))
    return lengths


def is_jump_or_call(form):
    return form.want.startswith(("j", "call"))


def main():
    llvm_mc = find_llvm_mc()
    if not llvm_mc:
        sys.exit(f"llvm-mc not found, looked for {', '.join(LLVM_MC_PATHS)}")
    r = subprocess.run(sys.argv[1:] + ["--x64-forms"], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"unittest --x64-forms failed\n{r.stderr}")
    forms = []
    for line in r.stdout.splitlines():
        hex, want = line.split("\t")
        forms.append(Form(hex=hex.strip(), want=want))
    r = subprocess.run([llvm_mc, "--disassemble", "-triple=x86_64", "-output-asm-variant=1"],
                       input="\n".join(form.hex for form in forms) + "\n",
                       capture_output=True,
                       text=True)
    if r.returncode != 0 or r.stderr:
        sys.exit(f"llvm-mc failed\n{r.stderr}")
    got = disassembled_lines(r.stdout)
    if len(got) != len(forms):
        sys.exit(f"{len(forms)} forms disassembled to {len(got)} instructions")
    failures = [
        f"{form.hex}: want {form.want}, got {line}" for form, line in zip(forms, got)
        if line != form.want
    ]
    assembled = [form for form in forms if not is_jump_or_call(form)]
    r = subprocess.run([llvm_mc, "-triple=x86_64", "-x86-asm-syntax=intel", "-show-encoding"],
                       input="\n".join(form.want for form in assembled) + "\n",
                       capture_output=True,
                       text=True)
    if r.returncode != 0 or r.stderr:
        sys.exit(f"llvm-mc failed\n{r.stderr}")
    lengths = encoding_lengths(r.stdout)
    if len(lengths) != len(assembled):
        sys.exit(f"{len(assembled)} forms assembled to {len(lengths)} instructions")
    for form, length in zip(assembled, lengths):
        if len(form.hex.split()) > length:
            failures.append(f"{form.hex}: {form.want} is {length} bytes from llvm-mc")
    for failure in failures[:20]:
        print(failure)
    if failures:
        sys.exit(f"{len(failures)} failures in {len(forms)} x64 forms")
    print(f"{len(forms)} x64 forms match llvm-mc")


if __name__ == "__main__":
    main()
