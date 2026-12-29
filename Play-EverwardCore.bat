@echo off
setlocal
cd /d "%~dp0"
"..\.venv-win\Scripts\python.exe" -I -B -u tools\client_world.py %*
set "result=%errorlevel%"
if not "%result%"=="0" pause
exit /b %result%
