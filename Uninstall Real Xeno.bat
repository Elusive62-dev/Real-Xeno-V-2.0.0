@echo off
setlocal
cd /d "%~dp0"
title Real Xeno - uninstall
call :findpython || goto :nopython
%PY% real_xeno.py uninstall %*
pause
exit /b %errorlevel%
:nopython
echo Python 3.9 or newer is needed. Install it from python.org, then run this again.
pause
exit /b 1
:findpython
where py >nul 2>nul && (set "PY=py -3" & exit /b 0)
where python >nul 2>nul && (set "PY=python" & exit /b 0)
exit /b 1
