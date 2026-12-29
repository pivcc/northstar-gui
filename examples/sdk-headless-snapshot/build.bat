@echo off
setlocal
cd /d "%~dp0"

set "ARCH=%~1"
if "%ARCH%"=="" set "ARCH=x64"

set "SDK_ROOT=..\..\dist\sdk"
if defined NS_SDK_ROOT set "SDK_ROOT=%NS_SDK_ROOT%"

set "TC_BIN="
if /i "%ARCH%"=="x64" (
  if defined NS_UCRT if exist "%NS_UCRT%\bin\g++.exe" set "TC_BIN=%NS_UCRT%\bin"
  if not defined TC_BIN if exist "C:\msys64\ucrt64\bin\g++.exe" set "TC_BIN=C:\msys64\ucrt64\bin"
) else (
  if defined NS_MINGW32 if exist "%NS_MINGW32%\bin\g++.exe" set "TC_BIN=%NS_MINGW32%\bin"
  if not defined TC_BIN if exist "C:\msys64\mingw32\bin\g++.exe" set "TC_BIN=C:\msys64\mingw32\bin"
)
if defined TC_BIN set "PATH=%TC_BIN%;%PATH%"

set "CC=gcc.exe"
set "CXX=g++.exe"
if defined TC_BIN (
  if exist "%TC_BIN%\gcc.exe" (
    set "CC=%TC_BIN%\gcc.exe"
  ) else if /i "%ARCH%"=="x86" if exist "%TC_BIN%\i686-w64-mingw32-gcc.exe" (
    set "CC=%TC_BIN%\i686-w64-mingw32-gcc.exe"
  )
  if exist "%TC_BIN%\g++.exe" set "CXX=%TC_BIN%\g++.exe"
)

set "HL_LIB=%SDK_ROOT%\lib\%ARCH%\libnorthstar_gui_headless.a"
if not exist "%HL_LIB%" (
  echo [ERROR] missing %HL_LIB%
  echo [HINT]  run: python scripts/build.py --target=offline --arch=%ARCH% --export-sdk
  exit /b 1
)

if not exist build mkdir build
echo [build] compiling build\headless-snapshot.exe ^(%ARCH%, zero SDL3^) ...
"%CC%" -std=c11 -Os -ffunction-sections -fdata-sections ^
  -I"%SDK_ROOT%\include" main.c "%HL_LIB%" ^
  -static-libgcc -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic ^
  -lgdi32 -lole32 -loleaut32 -luuid -ladvapi32 -luser32 -lws2_32 -lmsimg32 -lshell32 -lbcrypt -lm ^
  -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608 ^
  -o build\headless-snapshot.exe
if errorlevel 1 exit /b 1
echo [ok] built build\headless-snapshot.exe ^(zero SDL3, 0 third-party DLL^)

echo [build] compiling build\headless-snapshot-cpp.exe ^(%ARCH%, C++17, zero SDL3^) ...
"%CXX%" -std=c++17 -Os -ffunction-sections -fdata-sections ^
  -I"%SDK_ROOT%\include" main.cpp "%HL_LIB%" ^
  -static-libgcc -Wl,-Bstatic -lwinpthread -lstdc++ -Wl,-Bdynamic ^
  -lgdi32 -lole32 -loleaut32 -luuid -ladvapi32 -luser32 -lws2_32 -lmsimg32 -lshell32 -lbcrypt -lm ^
  -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608 ^
  -o build\headless-snapshot-cpp.exe
if errorlevel 1 exit /b 1
echo [ok] built build\headless-snapshot-cpp.exe ^(C++17, zero SDL3, 0 third-party DLL^)
