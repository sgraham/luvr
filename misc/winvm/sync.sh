#!/bin/sh
# sync.sh [m arguments...]
#
# Copies the working tree, including uncommitted and untracked files that
# aren't ignored, to C:\luvr in the VM, then runs `m` there with the given
# arguments if there are any. Files deleted here aren't deleted in the VM.
#
# Expects a `winvm` host in ~/.ssh/config, see README.md.
set -e
cd "$(dirname "$0")/../.."
git ls-files -z --cached --others --exclude-standard |
    tar -c --null -T - -f - |
    ssh winvm "tar -x -f - -C C:/luvr"
if [ $# -gt 0 ]; then
    ssh winvm "cd /d C:\\luvr && misc\\winvm\\vc.cmd m.bat $*"
fi
