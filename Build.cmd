@echo off
rem Builds the project with Clang/LLVM, CMake and Ninja.
rem Usage: Build.cmd [windows-release ^| windows-debug ^| windows-setup ^| pgo]
rem   pgo: trains profile-guided optimization on the benchmark scenarios (DESIGN.txt section 7): builds the
rem   instrumented windows-pgo-gen preset, runs `p3fes-tool bench` with it (the scenarios' input scripts are local:
rem   knowledge/bench_scenarios.tsv), merges the profiles into data\local\pgo\p3fes.profdata and builds windows-release,
rem   which uses that profile from then on. Train again after regenerating the guest code.
setlocal
set "PRESET=%~1"
if "%PRESET%"=="" set "PRESET=windows-release"
cd /d "%~dp0"

if not defined VCToolsInstallDir call :vs_environment || exit /b 1
if /i "%PRESET%"=="pgo" goto :pgo

cmake --preset %PRESET% || exit /b 1
cmake --build --preset %PRESET% || exit /b 1
exit /b 0

:pgo
cmake --preset windows-pgo-gen || exit /b 1
cmake --build --preset windows-pgo-gen || exit /b 1
if exist "data\local\pgo\raw" rmdir /s /q "data\local\pgo\raw"
mkdir "data\local\pgo\raw" || exit /b 1
rem Each process of the benchmark writes its own profile (%%p is its process id).
set "LLVM_PROFILE_FILE=%~dp0data\local\pgo\raw\p3fes-%%p.profraw"
"build\pgo-gen\p3fes-tool.exe" bench --repeat 1 --no-profile --out "data\local\pgo\training_bench.json" || exit /b 1
set "LLVM_PROFILE_FILE="
llvm-profdata merge -o "data\local\pgo\p3fes.profdata" "data\local\pgo\raw" || exit /b 1
cmake --preset windows-release -DP3FES_PGO=AUTO || exit /b 1
cmake --build --preset windows-release || exit /b 1
exit /b 0

:vs_environment
rem clang-cl uses the MSVC runtime libraries and the Windows SDK.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Visual Studio with C++ build tools is required: vswhere.exe was not found.
    exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio C++ build tools were not found.
    exit /b 1
)
rem vcvars looks for vswhere.exe on PATH.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
exit /b 0
