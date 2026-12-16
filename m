#!/bin/sh

# m <d|r|f> [--wine] [ninja arguments...]
#
# Writes build.ninja with misc/gen_ninja.py, and runs ninja with the rest of
# the arguments. For example, `m d` builds everything, `m d test` runs all of
# the tests, and `m d test/add_int.luv` runs one. `m f` builds the fuzzer
# (Linux only), and `m f fuzz` runs it. On Linux, `m d --wine` builds for
# Windows with msvc-wine and runs the tests with wine.

cd "$(dirname "$0")" || exit 1
ctags --kinds-c=+px src/*
case "$(uname -s)" in
Darwin) ninja=third_party/ninja/mac/ninja ;;
*) ninja=third_party/ninja/linux/ninja ;;
esac
args=$(python3 misc/gen_ninja.py "$@") || exit 1
# args is split into words on purpose.
exec $ninja $args
