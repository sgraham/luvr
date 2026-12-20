#!/bin/sh
# sync.sh [m arguments...]
#
# Replaces C:\luvr in the VM with the working tree, including uncommitted and
# untracked files that aren't ignored, then runs `m` there with the given
# arguments if there are any. C:\luvr\out is kept, and since tar keeps
# modification times, only what changed is rebuilt.
#
# Expects a `winvm` host in ~/.ssh/config, see README.md.
set -e
cd "$(dirname "$0")/../.."
git ls-files -z --cached --others --exclude-standard |
    tar --no-mac-metadata -c --null -T - -f - |
    ssh winvm "powershell -NoProfile -Command \"Get-ChildItem C:\\luvr -Force -Exclude out | Remove-Item -Recurse -Force\" <NUL && tar -x -f - -C C:/luvr"
if [ $# -gt 0 ]; then
    ssh winvm "cd /d C:\\luvr && misc\\winvm\\vc.cmd m.bat $*"
fi
