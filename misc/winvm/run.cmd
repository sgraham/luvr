@echo off
rem run <file.luv>...
rem
rem Builds each file to an object with luv build, links it with luvrt.lib, runs
rem it, and prints its exit status, and what was expected if that's different
rem from its RET header. A crash's exit status is negative.
rem
rem The tests in test\obj have no RET header. They're checked by disassembling
rem them, with `m d test\obj\div.luv` for example.
rem
rem This is used by run.sh, and can also be run from an x64 MSVC prompt in the
rem root of the repo, after `m d luv luvrt`. %out% is the build directory, which
rem is out\wd if it's not set.
setlocal enabledelayedexpansion
if not defined out set out=out\wd
if not exist %out%\run mkdir %out%\run
set wrong=0
for %%f in (%*) do (
    rem luv doesn't accept paths with backslashes.
    set file=%%f
    set file=!file:\=/!
    set run=%out%\run\%%~nf
    %out%\luv.exe build !file! -o !run!.obj && link /INCLUDE:main /nologo /subsystem:console /out:!run!.exe !run!.obj %out%\luvrt.lib && !run!.exe
    set result=!file!: exit status !errorlevel!
    for /f "tokens=3" %%r in ('findstr /b /c:"# RET: " "%%~ff"') do (
        if not "!result!"=="!file!: exit status %%r" (
            set result=!result!, expected %%r
            set /a wrong+=1
        )
    )
    findstr /b /c:"# RET: " "%%~ff" >nul || set result=!result!, not checked because it has no RET header
    echo !result!
)
echo !wrong! wrong
