@echo off
rem Installs the game from your own disc image (DESIGN.txt sections 9 and 11):
rem   1. builds the tools and the game's window (Build.cmd);
rem   2. opens the installer, where you pick your disc image; it copies the image into
rem      "Shin Megami Tensei - Persona 3 FES\", checks it, and runs the self-test, extract, census and
rem      recompile steps of p3fes-tool, explaining any failure in plain words;
rem   3. builds the translated game code into p3fes.exe (Build.cmd again).
rem Then Play.cmd starts the game.
rem
rem A disc image already in "Shin Megami Tensei - Persona 3 FES\" is used without asking.
setlocal
cd /d "%~dp0"
set "PLAY=%~dp0build\release\p3fes.exe"

echo [1/3] Building the tools
call "%~dp0Build.cmd" || goto :failed
echo [2/3] Opening the installer
"%PLAY%" --install --exit-when-done || goto :failed
echo [3/3] Building the game
call "%~dp0Build.cmd" || goto :failed

echo.
echo Done. Run Play.cmd to start the game. Your disc is verified; the findings are in knowledge\.
exit /b 0

:failed
echo.
echo Install stopped. The installer window or the message above says why; details are in data\local\reports.
exit /b 1
