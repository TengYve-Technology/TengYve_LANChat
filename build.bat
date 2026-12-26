@echo off
setlocal

set SODIUM=.\libsodium-1.0.22-mingw\libsodium-win64

g++ -std=c++17 -O2 -msse4.2 -mwindows ^
  -DUNICODE -D_UNICODE ^
  -Isrc -IWebView2\include ^
  -I"%SODIUM%\include" ^
  src\main.cpp ^
  -static-libgcc -static-libstdc++ ^
  -L"%SODIUM%\lib" ^
  -lole32 -luuid -lws2_32 -liphlpapi -luser32 -lgdi32 -lshell32 -lshlwapi -lcrypt32 -ladvapi32 -lwinhttp -lbcrypt ^
  "%SODIUM%\lib\libsodium.a" ^
  -o lanchat.exe

if errorlevel 1 (
  echo BUILD FAILED
) else (
  echo BUILD OK
)
pause

del /q "*.dat"

rmdir /s /q "webview_data"
rmdir /s /q "webview_toasts"

pause