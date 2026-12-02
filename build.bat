@echo off
rem Usage: build.bat [release|debug]   (default: release)
setlocal
pushd "%~dp0"
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=release

for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if not defined VSDIR (
    echo Visual Studio C++ build tools not found.
    popd & exit /b 1
)
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || (popd & exit /b 1)

cmake --preset %CONFIG% || (popd & exit /b 1)
cmake --build --preset %CONFIG% || (popd & exit /b 1)
echo Built: build\%CONFIG%\picv.exe
popd
