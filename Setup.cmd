@echo off
rem Shrek SuperSlam: one double-click from your own disc image to the game. Checks the tools the build needs, asks for
rem your disc image, gets FFmpeg if you have none, builds the game (scripts/setup.sh) and adds Start menu and desktop
rem shortcuts. The work is done by scripts\setup-windows.ps1 (its options: the top of that file).
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\setup-windows.ps1" %*
set "status=%errorlevel%"
if not "%SHREK_SETUP_NO_PAUSE%"=="1" pause
exit /b %status%
