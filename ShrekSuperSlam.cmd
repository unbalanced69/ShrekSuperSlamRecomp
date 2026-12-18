@echo off
rem Shrek SuperSlam: the game, built by scripts/setup.sh (build\shrek-recomp.exe), or under RecompLauncher the one it built
rem into RECOMPLAUNCHER_DATA. Started with --prepare: RecompLauncher's setup step (scripts/recomplauncher-prepare.sh).
rem Other arguments go to the game (README, "Run").
setlocal
set "here=%~dp0"
if /i "%~1"=="--prepare" goto prepare

set "exe=%here%build\shrek-recomp.exe"
set "discargs="
if not defined RECOMPLAUNCHER_DATA goto play
if not exist "%RECOMPLAUNCHER_DATA%\build\shrek-recomp.exe" goto play
set "exe=%RECOMPLAUNCHER_DATA%\build\shrek-recomp.exe"
set discargs=--disc-dir "%RECOMPLAUNCHER_DATA%\disc"
if not defined PS2X_USER_DIR set "PS2X_USER_DIR=%RECOMPLAUNCHER_DATA%\user"
:play
if not exist "%exe%" (
  echo Shrek SuperSlam isn't built yet: run scripts/setup.sh with your disc image, or set it up in RecompLauncher.
  exit /b 3
)
"%exe%" %discargs% %*
exit /b %errorlevel%

:prepare
set "bash="
for %%b in ("%ProgramW6432%\Git\bin\bash.exe" "%ProgramFiles%\Git\bin\bash.exe" "%ProgramFiles(x86)%\Git\bin\bash.exe" "%LOCALAPPDATA%\Programs\Git\bin\bash.exe") do (
  if not defined bash if exist "%%~b" set "bash=%%~b"
)
if not defined bash (
  echo Missing: Git for Windows ^(git-scm.com^), which runs the build scripts. Install it, then press Set Up again.
  exit /b 1
)
"%bash%" "%here%scripts\recomplauncher-prepare.sh" %*
exit /b %errorlevel%
