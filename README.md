<div align="center">

# OledCameraPresenceGuard

**Ultra-lightweight Windows Human Presence Detection to prevent OLED monitor burn-in using your existing webcam — without camera heat, gimbal wear, or heavy RAM usage.**

[![Build Windows x64](https://github.com/Syizuril/OledCameraPresenceGuard/actions/workflows/build.yml/badge.svg)](https://github.com/Syizuril/OledCameraPresenceGuard/actions/workflows/build.yml)
[![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-0078D6?logo=windows)](https://github.com/Syizuril/OledCameraPresenceGuard)
[![Runtime](https://img.shields.io/badge/native-C%2B%2B17%20%2B%20ONNX%20Runtime-00599C?logo=cplusplus)](https://github.com/Syizuril/OledCameraPresenceGuard)
[![Idle RAM](https://img.shields.io/badge/idle%20RAM-~1.7%20MB-22C55E)](https://github.com/Syizuril/OledCameraPresenceGuard)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

</div>

---

## Table of Contents

- [Why OledCameraPresenceGuard?](#why-oledcamerapresenceguard)
- [How It Works](#how-it-works)
- [Key Features](#key-features)
- [Architecture & Resource Footprint](#architecture--resource-footprint)
- [Installation & Building from Source](#installation--building-from-source)
- [Configuration Reference](#configuration-reference)
- [Insta360 Link 2 & Low-Light Notes](#insta360-link-2--low-light-notes)
- [Privacy & Security](#privacy--security)
- [CLI Verification Flags](#cli-verification-flags)
- [Troubleshooting](#troubleshooting)
- [Contributing & Credits](#contributing--credits)

---

## Why OledCameraPresenceGuard?

OLED monitors offer unmatched contrast, but leaving a static desktop or browser UI on screen when you step away risks **burn-in**. Keeping a webcam streaming at 30 FPS 24/7 solves presence detection, **but** heats up the webcam, blocks Zoom/OBS, and wastes CPU/RAM.

**OledCameraPresenceGuard** takes a different approach:

1. **Zero camera activity while you use your PC** — mouse, keyboard, and gamepad activity keeps the webcam **100% closed**.
2. **Short single-shot polling only when idle** — opens the camera briefly at the lowest supported resolution, checks for your face in ~13 ms, and immediately closes the camera.
3. **Pure Native Win32 C++ daemon** — consumes **~1.66 MB private RAM** (`~0.38 MB` working set) in the background, spawning the Media Foundation + ONNX worker only while idle and tearing it down completely (`0 MB`) when you return.

---

## How It Works

```mermaid
flowchart TD
    A["Active (Webcam Off, ~1.7 MB RAM)"] -->|"No mouse/keyboard/gamepad for IdleBeforeCheckSeconds (45s)"| B["Idle Monitoring"]
    B -->|"User input detected"| A
    B -->|"Passive guard active (Cam busy / Mic / App Whitelist)"| G{"Live Dimmer enabled?"}
    G -->|"No"| B
    G -->|"Yes (after DimmerIdleSeconds)"| D["OLED Dimmer (Click-Through Overlay)"]
    D -->|"Input detected"| A
    D -->|"Guard ended"| B
    B -->|"2 consecutive absent webcam checks"| S1["Stage 1: #000000 OLED Blackout (0ms wake, invisible cursor)"]
    S1 -->|"User returns or input detected"| A
    S1 -->|"Still absent for BlackoutToMonitorSleepSeconds (180s)"| S2["Stage 2: Monitor Sleep (SC_MONITORPOWER)"]
    S2 -->|"User returns (Auto-Wake) or input detected"| A
```

---

## Key Features

### Core OLED Protection
- **Stage 1 — Instant `#000000` Blackout:** Covers all connected monitors in pure `#000000` pixels (turning off OLED emitters completely) while intercepting `WM_SETCURSOR` so no bright white cursor dot remains on screen. Wakes in **0 ms** on presence or input.
- **Stage 2 — Hardware Display Sleep (`SC_MONITORPOWER`):** Cuts the DisplayPort/HDMI signal after a configurable blackout duration so your OLED can run its built-in **pixel refresh / standby cycle** while the PC keeps running, and automatically wakes via `SendInput` + `SetThreadExecutionState` when you sit back down.

### Ultra-Low Resource Design
- **Windows Efficiency Mode (`EcoQoS`):** Tray daemon runs at `BelowNormal` priority with `PROCESS_POWER_THROTTLING_EXECUTION_SPEED` enabled.
- **Idle-Only Worker Lifecycle:** `OledPresenceScanner.exe` (Media Foundation + ONNX Runtime) is spawned only during idle/blackout/sleep and terminates automatically 15 seconds after returning to `Active`.
- **On-Demand UI:** The WinForms Settings and Live Camera Test windows (`ui\OledPresenceGuardUI.exe`) only load when opened from the tray menu and exit completely when closed.

### Smart Detection & Anti-False-Positive Filters
- **Face-First Pipeline (`YuNet`):** Uses aspect-preserving letterboxing, **5-landmark facial geometry validation** (eyes above mouth, nose between eyes and mouth, minimum eye span), minimum size/aspect checks, and **blown-out highlight rejection** so ceiling lamps, hanging clothes, and empty gaming chairs are ignored.
- **Configurable Monitor Zone (ROI):** Crops out ceiling lights and room edges (default ignores top `15%`, left `15%`, right `15%`), previewable as a dashed yellow rectangle in **Test Camera & Detection**.
- **Optional `NanoDet` Body Fallback:** Disabled by default (`0 MB` when off); lazy-loads only if enabled, with `chair`/`couch`/`bed` suppression.

### Insta360 Link 2 Gimbal Guard (`IAMCameraControl`)
- **Post-Stream Auto-Recenter & Settle:** Starts the video stream first, waits for firmware wake-up restore, then moves and verifies Pan/Tilt back to your calibrated desk center (`±4°` settle check).
- **Slouch-Friendly Range Guard:** Default tolerances (**Pan ±30°, Tilt ±40°**) accommodate upright or reclined/slouched posture while ignoring detections if the gimbal rotates away from your desk.

### Livestream & Gaming Guards (Camera-Busy Skip + 3 Optional Guards)
- **Camera-Busy Skip (Default: ON):** Checks `ConsentStore\webcam` passively; if OBS, Discord, Zoom, or any other app is using your camera, polling is skipped and you are treated as present.
- **Optional Guard 1 — Microphone Activity (Default: OFF):** Uses `ConsentStore\microphone` + WASAPI `IAudioMeterInformation` peak metering (~0% CPU, zero audio recording).
- **Optional Guard 2 — App Whitelist & Fullscreen (Default: OFF):** Pauses blackout during D3D/presentation fullscreen apps (`SHQueryUserNotificationState`) or listed processes (`obs64`, `tiktok_live_studio`, `Streamlabs OBS`, `vlc`, `mpv`).
- **Optional Guard 3 — Click-Through OLED Dimmer (Default: OFF):** Applies a semi-transparent `#000000` overlay (`WS_EX_LAYERED | WS_EX_TRANSPARENT`) when idle in live/skip mode so stream chat/preview stay visible at reduced OLED brightness.

---

## Architecture & Resource Footprint

| Component | Technology | Process Lifetime | Measured Footprint |
|---|---|---|---|
| `app\OledPresenceGuard.exe` | Native C++17 (Win32, GDI, COM/WASAPI) | Always running in System Tray | **~1.66 MB Private** (`0.38 MB WS`, 4 threads) |
| `app\OledPresenceScanner.exe` | Native C++17 (Media Foundation, `IAMCameraControl`, ONNX C API) | Idle / Blackout / Sleep only | **~18.7 MB Private** *(exits to 0 MB when active)* |
| `app\ui\OledPresenceGuardUI.exe` | C# / .NET 9 WinForms + WinRT Preview | Only while Settings or Camera Test is open | **0 MB** when closed |

---

## Installation & Building from Source

### Prerequisites
- **OS:** Windows 10 or Windows 11 (x64)
- **SDK:** [.NET 9 SDK](https://dotnet.microsoft.com/download) (also restores `Microsoft.ML.OnnxRuntime` 1.20.1 native headers/libs)
- **Compiler:** Visual Studio 2022 (Community/Pro/Enterprise or Build Tools) with **Desktop development with C++** (`vcvars64.bat`)

### Build & Run
```bat
git clone https://github.com/Syizuril/OledCameraPresenceGuard.git
cd OledCameraPresenceGuard
build_all.bat
run.bat
```

Right-click the circular tray icon to access **Test Kamera & Deteksi...** (live preview with Monitor Zone ROI, gimbal Pan/Tilt readout, and **Set Posisi Depan Monitor**), **Pengaturan...**, **Pause / Pause 30 Min**, **Blackout Now**, and **Start with Windows**.

### Tray Icon Status Colors
| Color | State | Description |
|---|---|---|
| **Green** | `Active` | User input active — webcam & scanner off |
| **Blue** | `IdleMonitoring` | PC idle — periodic single-shot presence checks |
| **Indigo** | `OledDimmer` | Optional click-through dimmer active (live/skip mode) |
| **Slate / Dark Slate** | `OledBlackout` / `MonitorSleep` | Stage 1 `#000000` blackout / Stage 2 signal off |
| **Amber** | `Paused` | Guard paused manually or timed |

---

## Configuration Reference

Settings are stored at `%APPDATA%\OledPresenceGuard\settings.json` and can be edited via **Pengaturan...** (3 tabs: **Umum & OLED**, **Deteksi & Gimbal**, **Alternatif & Live**):

| Setting | Default | Description |
|---|---|---|
| `IdleBeforeCheckSeconds` | `45` | Seconds without mouse/keyboard/gamepad before starting camera checks |
| `PollIntervalIdleSeconds` | `8` | Seconds between single-shot checks while idle |
| `ConsecutiveAbsentToBlackout` | `2` | Consecutive absent checks required before Stage 1 blackout |
| `EnableStage1Blackout` | `true` | Show `#000000` instant-wake overlay before cutting display power |
| `EnableStage2MonitorSleep` | `true` | Send `SC_MONITORPOWER` after `BlackoutToMonitorSleepSeconds` (`180s`) |
| `AutoWakeFromSleep` | `true` | Periodically check webcam during Stage 2 to auto-wake monitor |
| `FaceConfidenceThreshold` | `0.62` | YuNet face confidence threshold (`0.25`–`0.95`) |
| `EnablePersonFallback` | `false` | Optional NanoDet body fallback (lazy-loaded only if enabled) |
| `RoiLeft/Right/Top/BottomPercent` | `15 / 85 / 15 / 100` | Monitor detection zone in frame percentage |
| `AutoCenterGimbalOnCheck` | `true` | Recenter gimbal after stream start before evaluating frames |
| `EnableGimbalRangeGuard` | `true` | Ignore detections outside `MaxPanDeviationDeg` (`30°`) / `MaxTiltDeviationDeg` (`40°`) |
| `SkipWhenOtherAppUsesCamera` | `true` | Skip scanning when another app is actively using the webcam |
| `EnableMicActivityGuard` | `false` | Optional Guard 1 (WASAPI mic peak + mic consent) |
| `EnableAppWhitelistGuard` | `false` | Optional Guard 2 (fullscreen + process whitelist) |
| `EnableLiveDimmer` | `false` | Optional Guard 3 (click-through dimmer at `DimmerOpacityPercent` `75%`) |

---

## Insta360 Link 2 & Low-Light Notes

- **Auto Privacy Mode (10s):** If *Auto Privacy Mode* is enabled in Insta360 Link Controller, the gimbal tilts down whenever the camera closes for 10 seconds. Keeping `PollIntervalIdleSeconds <= 8` or disabling *Auto Privacy Mode* in Link Controller prevents repeated gimbal nodding while idle (the camera sensor still stays closed and cool between polls).
- **Dark Rooms:** Standard RGB webcams rely on room lighting or monitor glow to see your face once the screen is off. In pitch-black rooms, use webcam auto-off with manual mouse/keyboard wake (or keep dim ambient lighting).

---

## Privacy & Security

- **100% Local Processing:** All face detection runs locally on your CPU via ONNX Runtime. No internet access, no telemetry, and no cloud APIs.
- **Zero Recording:** Camera frames are analyzed transiently in memory and immediately discarded; audio peak metering reads a single scalar `[0..1]` amplitude without capturing audio.

See [SECURITY.md](SECURITY.md) for details and vulnerability reporting.

---

## CLI Verification Flags

- `app\OledPresenceGuard.exe --test-native-options [--log <path>]` — Verifies settings defaults, slouching gimbal tolerances, WASAPI mic peak access, fullscreen/process whitelist checks, click-through dimmer window styles, and end-to-end `ScannerClient` pipe communication.
- `app\OledPresenceScanner.exe --self-test` — Loads YuNet, tests synthetic black and bright-lamp frames, probes UVC `Pan`/`Tilt` controls, and runs a 1-shot camera capture.
- `app\OledPresenceScanner.exe --test-image <imagePath> [--crop-preview]` — Tests detection on a static image via Windows Imaging Component (WIC).

---

## Troubleshooting

- **Camera doesn't trigger after idle:** Verify Windows *Settings → Privacy & security → Camera* allows desktop apps, and make sure no other app is holding the webcam (`SkipWhenOtherAppUsesCamera`).
- **False positive on ceiling lights or background objects:** Open **Test Kamera & Deteksi...** and increase `Top %` (`RoiTopPercent`) or adjust `Left %` / `Right %` until only your seating area sits inside the dashed yellow Monitor Zone.
- **Gimbal drifts off-center on wake:** Open **Test Kamera & Deteksi...**, point the camera toward your desk, and click **Set Posisi Depan Monitor**.

---

## Contributing & Credits

Contributions are welcome! Please read [CONTRIBUTING.md](CONTRIBUTING.md) and review [CHANGELOG.md](CHANGELOG.md) before opening a Pull Request.

- **Face Detection Model:** [YuNet (`face_detection_yunet_2023mar.onnx`)](https://github.com/opencv/opencv_zoo/tree/main/models/face_detection_yunet) — OpenCV Zoo
- **Optional Person Model:** [NanoDet (`object_detection_nanodet_2022nov.onnx`)](https://github.com/opencv/opencv_zoo/tree/main/models/object_detection_nanodet) — OpenCV Zoo
- **Inference Engine:** [ONNX Runtime](https://onnxruntime.ai/)

---

## License

This project is licensed under the [MIT License](LICENSE).
