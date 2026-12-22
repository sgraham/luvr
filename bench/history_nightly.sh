#!/bin/sh
# Measures the commits on GitHub's main that aren't in the history log yet. Runs
# on the benchmark machine from cron, from a copy in ~/luvr/scratch/history:
#
#   30 23 * * * $HOME/luvr/scratch/history/history_nightly.sh --fuzz >> $HOME/luvr/scratch/history/nightly.log 2>&1
#
# With --fuzz, it runs bench/fuzz_nightly.sh afterwards. history.py and
# fuzz_nightly.sh are taken from the newest main each time, so only this script
# has to be copied again when it changes. bench/history_sync.sh copies the log back.
set -e
dir="$HOME/luvr/scratch/history"
inputs="$HOME/luvr/scratch/inputs"
cd "$dir"
# A run that's still going when the next one starts, finishes for both.
exec 9> "$dir/nightly.lock"
if ! flock -n 9; then
    echo "$(date -Is) already running"
    exit 0
fi
echo "$(date -Is) start"
# The Windows VM (misc/winvm) is paused while measuring so that it doesn't add
# noise. Nothing happens if it isn't running.
vm_monitor="$HOME/luvr/scratch/windows-11/windows-11-monitor.socket"
vm() {
    [ -S "$vm_monitor" ] && echo "$1" | socat - "unix-connect:$vm_monitor" > /dev/null 2>&1 || true
}
vm stop
trap 'vm cont' EXIT
if [ ! -d repo.git ]; then
    git init -q --bare repo.git
fi
git -C repo.git fetch -q https://github.com/sgraham/luvr.git +main:main
git -C repo.git show main:bench/history.py > history.py
python3 history.py --repo repo.git --log history.json \
    --generate betterbench=150000 --cache "$inputs/generated" \
    --input dumbbench="$inputs/dumbbench.luv"
echo "$(date -Is) done"
vm cont
# history_sync.sh --now doesn't pass --fuzz, so that it doesn't wait for it.
# The lock is still held, so a measurement can't start while fuzzing.
if [ "$1" = "--fuzz" ] && git -C repo.git cat-file -e main:bench/fuzz_nightly.sh 2>/dev/null; then
    git -C repo.git show main:bench/fuzz_nightly.sh > fuzz_nightly.sh
    sh fuzz_nightly.sh
fi
