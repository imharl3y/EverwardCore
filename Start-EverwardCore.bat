@echo off
setlocal
pushd "%~dp0" || exit /b 1
set "exe=bin\worldserver.exe"
if not exist "%exe%" set "exe=release\worldserver.exe"
if not exist "%exe%" set "exe=build-win\Release\worldserver.exe"
if not exist "%exe%" (
    echo Build the Release target first. See README.md.
    popd
    exit /b 1
)
if "%~1"=="" (
    "%exe%" --run
) else (
    "%exe%" %*
)
set "result=%errorlevel%"
popd
exit /b %result%
