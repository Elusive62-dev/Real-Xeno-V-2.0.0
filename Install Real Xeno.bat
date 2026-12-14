@echo off
setlocal
cd /d "%~dp0"
title Real Xeno - install
call :findpython || goto :nopython
%PY% real_xeno.py install %*
if errorlevel 1 goto :failed
echo.
echo Done. Close this window and start Alien: Isolation.
pause
exit /b 0
:failed
echo.
echo Install did not complete, and no game file was left half-changed.
echo If the game was not found, run:  %PY% real_xeno.py install --game "C:\path\to\Alien Isolation"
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
