@echo off
setlocal
set ROOT=%~dp0
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
for /f "tokens=*" %%i in ('call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set VSDIR=%%i
if not defined VSDIR ( echo Visual Studio C++ tools not found & exit /b 1 )
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist "%ROOT%bin" mkdir "%ROOT%bin"
if not exist "%ROOT%obj" mkdir "%ROOT%obj"

pushd "%ROOT%src\index"
rc /nologo /fo "%ROOT%obj\index.res" index.rc || ( popd & exit /b 1 )
popd
cl /nologo /O2 /MT /W4 /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE /Fo"%ROOT%obj\\" "%ROOT%src\index\main.cpp" "%ROOT%obj\index.res" /Fe"%ROOT%bin\umbra-index.exe" /link advapi32.lib || exit /b 1
if not exist "%ROOT%obj\shell" mkdir "%ROOT%obj\shell"
cl /nologo /c /O2 /MT /W3 /Fo"%ROOT%obj\shell\monocypher.obj" "%ROOT%deps\monocypher\monocypher.c" >nul || exit /b 1
pushd "%ROOT%src\shell"
rc /nologo /fo "%ROOT%obj\shell\shell.res" shell.rc || ( popd & exit /b 1 )
popd
cl /nologo /O2 /MT /W4 /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE /Fo"%ROOT%obj\shell\\" "%ROOT%src\shell\main.cpp" "%ROOT%src\shell\common.cpp" "%ROOT%src\shell\bar.cpp" "%ROOT%src\shell\settings.cpp" "%ROOT%src\shell\modules.cpp" "%ROOT%src\shell\radios.cpp" "%ROOT%src\shell\tray.cpp" "%ROOT%src\shell\switcher.cpp" "%ROOT%src\shell\install.cpp" "%ROOT%src\shell\update.cpp" "%ROOT%obj\shell\monocypher.obj" "%ROOT%obj\shell\shell.res" /Fe"%ROOT%bin\umbra-shell.exe" /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED || exit /b 1
echo Built bin\umbra-index.exe and bin\umbra-shell.exe
