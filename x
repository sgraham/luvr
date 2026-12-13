#!/bin/sh
set -e
clear
./m r
echo -------------------------------------------------------------
if [ -n "$1" ]; then
  cp "$1" a.luv
fi
cat a.luv
echo -------------------------------------------------------------
case "$(uname -s)" in
Darwin) bin=out/mr/luv ;;
*) bin=out/lr/luv ;;
esac
$bin il a.luv | tee a.luvil
echo -------------------------------------------------------------
set +e
misc/interp.py a.luvil
echo ret: $?
