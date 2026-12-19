#!/bin/sh
# Prints the result of the last nightly fuzz run on the benchmark machine, from
# ~/luvr/scratch/fuzz_nightly/status.txt, unless it was clean and is recent.
# It's run by a Claude Code SessionStart hook in .claude/settings.local.json,
# so that failures are seen at the start of a session. Nothing is printed if
# the machine can't be reached, which ssh reports with exit status 255.
host=scott@192.168.1.146
status=$(ssh -n -o ConnectTimeout=3 -o BatchMode=yes "$host" cat luvr/scratch/fuzz_nightly/status.txt \
    2> /dev/null)
ret=$?
if [ $ret = 255 ]; then
    exit 0
fi
if [ $ret != 0 ]; then
    echo "The nightly fuzz run hasn't written ~/luvr/scratch/fuzz_nightly/status.txt on the benchmark machine."
    exit 0
fi
# The first line is "fuzz <date> <rev>: <counts>", or "clean" in place of the
# counts. A date more than two days old means the nightly isn't running.
day=$(echo "$status" | cut -d ' ' -f 2)
case "$status" in
*": clean")
    if [ ! "$day" \< "$(date -v-2d +%F)" ]; then
        exit 0
    fi
    echo "The nightly fuzz run hasn't run since $day: $status"
    ;;
*)
    echo "The nightly fuzz run on the benchmark machine failed: $status"
    ;;
esac
