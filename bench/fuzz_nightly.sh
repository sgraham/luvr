#!/bin/sh
# Fuzzes GitHub's main for a few hours. history_nightly.sh runs it after the
# history log is updated, so that it doesn't disturb the measurements, and
# takes it from the main that it just fetched into repo.git.
#
# The corpus in ~/luvr/scratch/fuzz_nightly/corpus is kept between nights, so
# each run continues from the coverage of the last. Each night's crashes,
# leaks, ooms and timeouts are in runs/<date>-<rev>, and a summary line is
# written to nightly.log.
set -e
repo="$HOME/luvr/scratch/history/repo.git"
dir="$HOME/luvr/scratch/fuzz_nightly"
secs=${FUZZ_SECS:-14400}
mkdir -p "$dir/corpus" "$dir/runs"
rev=$(git -C "$repo" rev-parse --short main)
out="$dir/runs/$(date +%F)-$rev"
mkdir -p "$out"
rm -rf "$dir/tree"
mkdir "$dir/tree"
git -C "$repo" archive main | tar -x -C "$dir/tree"
cd "$dir/tree"
./m f > "$out/build.log" 2>&1
echo "$(date -Is) fuzz $rev for ${secs}s"
# Half of the cores, as `m f fuzz` uses. Failures are expected, so the exit
# status is ignored and the artifacts are counted instead.
./out/lf/luv_fuzz -fork=16 -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 -timeout=10 \
    -max_total_time="$secs" -dict=out/lf/gen/fuzz.dict -seed_inputs=@out/lf/gen/seeds.txt \
    -artifact_prefix="$out/" "$dir/corpus" > "$out/fuzz.log" 2>&1 || true
counts=$(ls "$out" | sed -n 's/^\(crash\|leak\|oom\|timeout\|slow-unit\)-.*/\1/p' | sort | uniq -c |
    awk '{printf "%s %s, ", $1, $2}')
echo "$(date -Is) fuzz done: ${counts:-no failures, }$(tail -n 1 "$out/fuzz.log")"
