@echo off
setlocal
cd /d "%~dp0"
title Real Xeno - check my game
call :findpython || goto :nopython
%PY% real_xeno.py diagnose --out "%~dp0real_xeno_diagnostics.txt" %*
if errorlevel 1 goto :failed
echo.
echo The report is real_xeno_diagnostics.txt, in this folder. Nothing in the game was changed.
start "" notepad "%~dp0real_xeno_diagnostics.txt"
pause
exit /b 0
:failed
echo.
echo If the game was not found, run:  %PY% real_xeno.py diagnose --game "C:\path\to\Alien Isolation"
pause
exit /b 1
:nopython
echo Python 3.9 or newer is needed. Install it from python.org, then run this again.
pause
exit /b 1
:findpython
where py >nul 2>nul && (set "PY=py -3" & exit /b 0)
where python >nul 2>nul && (set "PY=python" & exit /b 0)
exit /b 1
