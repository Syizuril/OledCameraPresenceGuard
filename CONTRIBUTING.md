# Contributing to OledCameraPresenceGuard

Thank you for considering contributing to **OledCameraPresenceGuard**!

## Development Setup

1. Install **Windows 10/11 (x64)**, [.NET 9 SDK](https://dotnet.microsoft.com/download), and **Visual Studio 2022** (or Build Tools) with **Desktop development with C++**.
2. Clone the repository and build everything from the root directory:
   ```bat
   git clone https://github.com/Syizuril/OledCameraPresenceGuard.git
   cd OledCameraPresenceGuard
   build_all.bat
   ```
   `build_all.bat` restores the `Microsoft.ML.OnnxRuntime` NuGet package, publishes the on-demand UI (`app\ui\OledPresenceGuardUI.exe`), and compiles both native C++ binaries (`app\OledPresenceGuard.exe` and `app\OledPresenceScanner.exe`).

## Project Structure

- `src/native/` — Pure Win32 C++17 tray daemon, Media Foundation + `IAMCameraControl` + ONNX Runtime scanner, OS signal monitors, and blackout/dimmer overlays.
- `src/OledPresenceGuard/` — On-demand .NET 9 WinForms Settings & Live Camera Test UI (`OledPresenceGuardUI.exe`) and bundled `.onnx` models.
- `build_all.bat` & `src/native/build.bat` — Full build scripts.

## Coding Guidelines

- Keep `OledPresenceGuard.exe` strictly native Win32 C++ with zero `.NET` or `onnxruntime.dll` dependencies so idle RAM stays minimal (~1–2 MB).
- Avoid adding compiler warnings (`/W3` should compile cleanly with 0 warnings).
- Preserve all existing privacy guarantees (100% local processing, no telemetry, no disk frame/audio storage).

## Verification Before Submitting a PR

Run the full build and verification checks locally:

```bat
build_all.bat
app\OledPresenceGuard.exe --test-native-options --log native_opts.log
app\OledPresenceScanner.exe --self-test
```

If modifying detection thresholds or letterboxing, also test with `--test-image <path>` on representative bright/dim/empty scenes.
