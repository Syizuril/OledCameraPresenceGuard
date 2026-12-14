@echo off
setlocal
set "ROOT=%~dp0"

echo [1/2] Publishing on-demand Settings ^& Camera Test UI...
dotnet publish "%ROOT%src\OledPresenceGuard\OledPresenceGuard.csproj" -c Release -r win-x64 --no-self-contained -o "%ROOT%app\ui"
if errorlevel 1 exit /b 1

echo [2/2] Building Native C++ tray daemon and webcam/ONNX scanner...
call "%ROOT%src\native\build.bat"
if errorlevel 1 exit /b 1

echo.
echo Full build complete! Run "%ROOT%run.bat" to start OledPresenceGuard.
endlocal
