#!/bin/sh
# run.sh <d|r> [file.luv...]
#
# Runs run.cmd in the VM, which builds, links, and runs each file, and checks its
# exit status. The files are paths in the working tree, which is synced to the VM
# first. The default is all of the tests that only check main's return value. The
# objects and executables are in out\w<d|r>\run.
set -e
if [ "$1" != d ] && [ "$1" != r ]; then
    echo "usage: run.sh <d|r> [file.luv...]" >&2
    exit 2
fi
cd "$(dirname "$0")/../.."
config=$1
shift
if [ $# -eq 0 ]; then
    set -- $(grep -L "^# OUT" $(grep -l "^# RET" test/*.luv))
fi
misc/winvm/sync.sh "$config" luv luvrt
ssh winvm "cd /d C:\\luvr && set out=out\\w$config&& misc\\winvm\\vc.cmd misc\\winvm\\run.cmd $*"
