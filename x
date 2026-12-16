#!/bin/sh
set -e
clear
./m d
echo -------------------------------------------------------------
if [ -n "$1" ]; then
  cp "$1" a.luv
fi
cat a.luv
echo -------------------------------------------------------------
case "$(uname -s)" in
Darwin) bin=out/md/luv ;;
*) bin=out/ld/luv ;;
esac
$bin il --no-ssa a.luv > a-raw.luvil
$bin il a.luv > a.luvil
set +e
echo -------------------------------------------------------------
echo " raw"
echo -------------------------------------------------------------
sed -n '/@main/,$p' a-raw.luvil
misc/interp.py a-raw.luvil
echo ret: $?
echo -------------------------------------------------------------
echo " ssa"
echo -------------------------------------------------------------
sed -n '/@main/,$p' a.luvil
misc/interp.py a.luvil
echo ret: $?
