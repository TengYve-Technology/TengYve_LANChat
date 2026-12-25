@echo off
setlocal
pushd "%~dp0\.."
call build.bat
set "result=%errorlevel%"
popd
exit /b %result%
