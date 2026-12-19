#!/bin/sh
# Fuzzes GitHub's main for a while. history_nightly.sh runs it after the
# history log is updated, so that it doesn't disturb the measurements, and
# takes it from the main that it just fetched into repo.git.
#
# The corpus in ~/luvr/scratch/fuzz_nightly/corpus is kept between nights, so
# each run continues from the coverage of the last. Each night's crashes,
# leaks, ooms and timeouts are in runs/<date>-<rev>. Their counts, or "clean",
# are written to ~/luvr/scratch/fuzz_nightly/status.txt and nightly.log.
set -e
repo="$HOME/luvr/scratch/history/repo.git"
dir="$HOME/luvr/scratch/fuzz_nightly"
secs=${FUZZ_SECS:-1200}
mkdir -p "$dir/corpus" "$dir/runs"
rev=$(git -C "$repo" rev-parse --short main)
day=$(date +%F)
out="$dir/runs/$day-$rev"
mkdir -p "$out"
rm -rf "$dir/tree"
mkdir "$dir/tree"
git -C "$repo" archive main | tar -x -C "$dir/tree"
cd "$dir/tree"
if ! ./m f > "$out/build.log" 2>&1 || [ ! -x out/lf/luv_fuzz ]; then
    echo "fuzz $day $rev: build failed, see $out/build.log" > "$dir/status.txt"
    echo "$(date -Is) $(cat "$dir/status.txt")"
    exit 1
fi
echo "$(date -Is) fuzz $rev for ${secs}s"
# Half of the cores, as `m f fuzz` uses. Failures are expected, so the exit
# status is ignored and the artifacts are counted instead.
./out/lf/luv_fuzz -fork=16 -ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1 -timeout=10 \
    -max_total_time="$secs" -dict=out/lf/gen/fuzz.dict -artifact_prefix="$out/" \
    "$dir/corpus" out/lf/gen/seeds > "$out/fuzz.log" 2>&1 || true
counts=$(ls "$out" | sed -n 's/^\(crash\|leak\|oom\|timeout\|slow-unit\)-.*/\1/p' | sort | uniq -c |
    awk '{print $1 " " $2}' | paste -sd , - | sed 's/,/, /g')
echo "fuzz $day $rev: ${counts:-clean}" > "$dir/status.txt"
echo "$(date -Is) $(cat "$dir/status.txt")"
