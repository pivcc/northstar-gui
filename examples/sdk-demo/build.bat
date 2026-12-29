@echo off
setlocal
cd /d "%~dp0"

set "ARCH=%~1"
set "LANG=%~2"
if "%ARCH%"=="" set "ARCH=x64"
if "%LANG%"=="" set "LANG=cpp"

if /i "%ARCH%"=="x64" (
  set "TC_BIN="
  if defined NS_UCRT if exist "%NS_UCRT%\bin\g++.exe" set "TC_BIN=%NS_UCRT%\bin"
  if not defined TC_BIN if exist "C:\msys64\ucrt64\bin\g++.exe" set "TC_BIN=C:\msys64\ucrt64\bin"
  set "OUT_DIR=build\x64"
) else if /i "%ARCH%"=="x86" (
  set "TC_BIN="
  if defined NS_MINGW32 if exist "%NS_MINGW32%\bin\g++.exe" set "TC_BIN=%NS_MINGW32%\bin"
  if not defined TC_BIN if exist "C:\msys64\mingw32\bin\g++.exe" set "TC_BIN=C:\msys64\mingw32\bin"
  set "OUT_DIR=build\x86"
) else (
  echo Usage: build.bat [x64^|x86] [cpp^|c]
  exit /b 1
)

set "SDK_ROOT=..\sdk"
if defined NS_SDK_ROOT set "SDK_ROOT=%NS_SDK_ROOT%"
if not defined NS_SDK_ROOT if exist "sdk\include\northstar_gui_sdk.h" set "SDK_ROOT=sdk"
set "SDK_LIB=%SDK_ROOT%\lib\%ARCH%\libnorthstar_gui_sdk.a"

if defined TC_BIN set "PATH=%TC_BIN%;%PATH%"
set "CC=gcc.exe"
if defined TC_BIN (
  if exist "%TC_BIN%\gcc.exe" (
    set "CC=%TC_BIN%\gcc.exe"
  ) else if /i "%ARCH%"=="x86" if exist "%TC_BIN%\i686-w64-mingw32-gcc.exe" (
    set "CC=%TC_BIN%\i686-w64-mingw32-gcc.exe"
  )
)
if not exist "%SDK_LIB%" (
  echo [ERROR] missing %SDK_LIB%
  echo [HINT]  run: python scripts/build.py --target=offline --arch=%ARCH% --export-sdk
  exit /b 1
)

if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%OUT_DIR%\web" mkdir "%OUT_DIR%\web"

set "RES_OBJ="
if exist assets\app.rc (
  windres.exe assets\app.rc -O coff -o "%OUT_DIR%\app_res.o"
  if errorlevel 1 exit /b 1
  set "RES_OBJ=%OUT_DIR%\app_res.o"
)

if /i "%LANG%"=="cpp" (
  where g++.exe >nul 2>&1
  if errorlevel 1 (
    echo [ERROR] g++.exe not found for %ARCH%. Install MSYS2 ucrt64 ^(x64^) / mingw32 ^(x86^).
    exit /b 1
  )
  echo [build] compiling %OUT_DIR%\sdk-demo.exe ^(%ARCH%, C++17^) ...
  g++.exe -std=c++17 -Os -ffunction-sections -fdata-sections ^
    -I"%SDK_ROOT%\include" src\main.cpp %RES_OBJ% ^
    "%SDK_LIB%" ^
    -static-libstdc++ -static-libgcc -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic ^
    -lgdi32 -lwinmm -lshell32 -lole32 -loleaut32 -luuid -limm32 -lversion -lsetupapi -lbcrypt -ladvapi32 -luser32 -lws2_32 -lmsimg32 -lm ^
    -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608 -mwindows ^
    -o "%OUT_DIR%\sdk-demo.exe"
  if errorlevel 1 exit /b 1
  copy /y web\index.html "%OUT_DIR%\web\index.html" >nul
  echo [ok] built %OUT_DIR%\sdk-demo.exe ^(%ARCH%, C++17, 0 third-party DLL, Windows GUI^)
) else if /i "%LANG%"=="c" (
  echo [build] compiling %OUT_DIR%\sdk-demo-c.exe ^(%ARCH%, C11^) ...
  "%CC%" -std=c11 -Os -ffunction-sections -fdata-sections ^
    -I"%SDK_ROOT%\include" src\main_c_minimal.c %RES_OBJ% ^
    "%SDK_LIB%" ^
    -static-libgcc -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic ^
    -lgdi32 -lwinmm -lshell32 -lole32 -loleaut32 -luuid -limm32 -lversion -lsetupapi -lbcrypt -ladvapi32 -luser32 -lws2_32 -lmsimg32 -lm ^
    -Wl,--gc-sections -Wl,-s -Wl,--stack,8388608 -mwindows ^
    -o "%OUT_DIR%\sdk-demo-c.exe"
  if errorlevel 1 exit /b 1
  copy /y web\index.html "%OUT_DIR%\web\index.html" >nul
  echo [ok] built %OUT_DIR%\sdk-demo-c.exe ^(%ARCH%, C11, 0 third-party DLL, Windows GUI^)
) else (
  echo Usage: build.bat [x64^|x86] [cpp^|c]
  exit /b 1
)
