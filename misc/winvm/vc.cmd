@echo off
rem vc <command...>
rem
rem Runs a command with the x64 MSVC environment set up, since an ssh
rem session doesn't get it. vswhere finds whichever Build Tools version is
rem installed, so this doesn't need updating when Visual Studio does.
setlocal
set vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set vsdir=%%i
if not defined vsdir (
    echo vc: no Visual Studio with the x64 C++ tools found
    exit /b 1
)
call "%vsdir%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
%*
