@echo off
rem Starts the game (DESIGN.txt section 9). Run Install.cmd first. Options are passed on to p3fes.exe (p3fes.exe --help).
setlocal
cd /d "%~dp0"
if not exist "%~dp0build\release\p3fes.exe" (
    echo p3fes.exe was not found. Run Install.cmd first.
    exit /b 1
)
rem Let a double-clicked launcher close. Options and P3FES_* diagnostics need the output and exit code.
if not "%~1"=="" goto :run
set P3FES_>nul 2>&1 && goto :run
start "" "%~dp0build\release\p3fes.exe" || exit /b 1
exit /b 0

:run
"%~dp0build\release\p3fes.exe" %*
exit /b %errorlevel%
