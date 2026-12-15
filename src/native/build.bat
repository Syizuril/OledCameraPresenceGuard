@echo off
setlocal

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  for %%P in (
    "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
  ) do (
    if not defined VCVARS if exist "%%~P" set "VCVARS=%%~P"
  )
)
if not defined VCVARS (
  echo ERROR: Visual Studio 2022 C++ Build Tools ^(vcvars64.bat^) not found.
  exit /b 1
)

call "%VCVARS%"
if errorlevel 1 exit /b 1

set "ROOT=%~dp0..\.."
set "OUTDIR=%ROOT%\app"
set "OBJDIR=%TEMP%\OledPresenceGuardNativeObj"
set "ORT_VER=1.20.1"
set "ORT_PKG=%USERPROFILE%\.nuget\packages\microsoft.ml.onnxruntime\%ORT_VER%"
set "ORT_INC=%ORT_PKG%\build\native\include"
set "ORT_LIB=%ORT_PKG%\runtimes\win-x64\native\onnxruntime.lib"
set "ORT_DLL=%ORT_PKG%\runtimes\win-x64\native\onnxruntime.dll"

if not exist "%ORT_INC%\onnxruntime_c_api.h" (
  echo ERROR: ONNX Runtime native headers not found in "%ORT_PKG%". Run build_all.bat or dotnet restore first.
  exit /b 1
)

if not exist "%OUTDIR%" mkdir "%OUTDIR%"
if not exist "%OUTDIR%\models" mkdir "%OUTDIR%\models"
if not exist "%OBJDIR%" mkdir "%OBJDIR%"

echo [1/3] Building OledPresenceGuard.exe ^(Native Win32 Tray^)...
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /Fo"%OBJDIR%\\" ^
  "%~dp0tray_main.cpp" "%~dp0settings.cpp" "%~dp0os_signals.cpp" "%~dp0overlays.cpp" "%~dp0scanner_client.cpp" ^
  /Fe"%OUTDIR%\OledPresenceGuard.exe" ^
  /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib shell32.lib advapi32.lib ole32.lib
if errorlevel 1 exit /b 1

echo [2/3] Building OledPresenceScanner.exe ^(Native Media Foundation + ONNX^)...
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 ^
  /I"%ORT_INC%" ^
  /Fo"%OBJDIR%\\" ^
  "%~dp0scanner_main.cpp" "%~dp0insta360_xu.cpp" "%~dp0settings.cpp" "%~dp0os_signals.cpp" ^
  /Fe"%OUTDIR%\OledPresenceScanner.exe" ^
  /link /SUBSYSTEM:CONSOLE ^
  ole32.lib oleaut32.lib uuid.lib advapi32.lib user32.lib shell32.lib ksuser.lib ^
  mf.lib mfplat.lib mfreadwrite.lib mfuuid.lib strmiids.lib windowscodecs.lib "%ORT_LIB%"
if errorlevel 1 exit /b 1

echo [3/3] Syncing onnxruntime.dll and models...
copy /y "%ORT_DLL%" "%OUTDIR%\onnxruntime.dll" >nul
copy /y "%ROOT%\src\OledPresenceGuard\models\*.onnx" "%OUTDIR%\models\" >nul

echo Native build succeeded!
endlocal
