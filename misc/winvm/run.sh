#!/bin/sh
# run.sh <d|r> <file.luv>
#
# Builds file to an object with luv build in the VM, links it with
# luvrt.lib, runs it, and prints its exit status. file is a path in the
# working tree, which is synced to the VM first. The object and executable
# are in out\w<d|r>\run.
set -e
if [ $# -ne 2 ] || { [ "$1" != d ] && [ "$1" != r ]; }; then
    echo "usage: run.sh <d|r> <file.luv>" >&2
    exit 2
fi
cd "$(dirname "$0")/../.."
out="out\\w$1"
run="$out\\run\\$(basename "$2" .luv)"
misc/winvm/sync.sh "$1" luv luvrt
ssh winvm "cd /d C:\\luvr && (if not exist $out\\run mkdir $out\\run) && $out\\luv.exe build $2 -o $run.obj && misc\\winvm\\vc.cmd link /nologo /subsystem:console /out:$run.exe $run.obj $out\\luvrt.lib"
set +e
ssh winvm "C:\\luvr\\$run.exe"
echo "exit status $?"
