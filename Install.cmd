@echo off
rem Checks your copy of the game and records what it contains (implementation step 1).
rem Later steps will translate its code and build the game.
rem
rem Before running: put your disc image (.iso) in "Shin Megami Tensei - Persona 3 FES\"
setlocal
cd /d "%~dp0"
set "TOOL=%~dp0build\release\p3fes-tool.exe"

echo [1/3] Building the tools
call "%~dp0Build.cmd" || goto :failed
"%TOOL%" selftest >nul || goto :failed
echo [2/3] Checking your disc image
"%TOOL%" extract >nul || goto :failed
echo [3/3] Recording what the game contains
"%TOOL%" census >nul || goto :failed

echo.
echo Done. Your disc is verified; the findings are in knowledge\.
exit /b 0

:failed
echo.
echo Install stopped. The message above says why; details are in data\local\reports.
exit /b 1
