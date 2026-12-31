@echo off
setlocal
cd /d "%~dp0"
if not exist "tools\client_world.py" (
    echo This launcher needs the local tools folder. Use Start-EverwardCore.bat for the standalone server.
    exit /b 1
)
"..\.venv-win\Scripts\python.exe" -I -B -u tools\client_world.py %*
set "result=%errorlevel%"
if not "%result%"=="0" pause
exit /b %result%
