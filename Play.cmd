@echo off
rem Starts the game (DESIGN.txt section 9). Run Install.cmd first. Options are passed on to p3fes.exe (p3fes.exe --help).
setlocal
cd /d "%~dp0"
if not exist "%~dp0build\release\p3fes.exe" (
    echo p3fes.exe was not found. Run Install.cmd first.
    exit /b 1
)
"%~dp0build\release\p3fes.exe" %*
exit /b %errorlevel%
