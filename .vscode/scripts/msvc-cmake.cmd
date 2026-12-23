@echo off
rem ============================================================
rem  Sets up the MSVC (Visual Studio Build Tools) environment
rem  and forwards all arguments to cmake.
rem
rem  Needed because Ninja + cl.exe require INCLUDE/LIB/PATH
rem  variables that vcvars64.bat sets up.
rem
rem  Usage:  msvc-cmake.cmd <cmake args...>
rem  Example (from VS Code tasks):
rem      msvc-cmake.cmd -S . -B build -G Ninja -DSDL2_PATH=D:/SDL2-2.32.10
rem      msvc-cmake.cmd --build build
rem ============================================================

setlocal EnableDelayedExpansion

rem Find Visual Studio installation via vswhere.
set "VS_PATH="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
	for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VS_PATH=%%i"
)

rem Fallback to the known local installation.
if not defined VS_PATH if exist "D:\Visual Studio\Visual Studio 2022 Build Tools\VC\Auxiliary\Build\vcvars64.bat" set "VS_PATH=D:\Visual Studio\Visual Studio 2022 Build Tools"

if not defined VS_PATH (
	echo [msvc-cmake] ERROR: Visual Studio with C++ workload not found. 1>&2
	exit /b 1
)

call "%VS_PATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
	echo [msvc-cmake] ERROR: failed to run vcvars64.bat from "%VS_PATH%". 1>&2
	exit /b 1
)

cmake %*
exit /b %errorlevel%