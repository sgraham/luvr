cls
call m d || exit /b
type a.luv
echo -------------------------------------------------------------
out\wd\luv il --no-ssa a.luv >a-raw.luvil
out\wd\luv il a.luv >a.luvil
echo -------------------------------------------------------------
echo raw
echo -------------------------------------------------------------
sed -n '/@main/,$p' a-raw.luvil
::python misc/interp.py a-raw.luvil
echo ret: %ERRORLEVEL%
echo -------------------------------------------------------------
echo ssa
echo -------------------------------------------------------------
sed -n '/@main/,$p' a.luvil
::python misc/interp.py a.luvil
out\wd\luv build a.luv -o a.obj
dumpbin /nologo /disasm a.obj
::echo ret: %ERRORLEVEL%
