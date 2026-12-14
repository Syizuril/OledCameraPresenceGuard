# OledCameraPresenceGuard

A lightweight, low-resource Windows **Human Presence Detection** utility designed to protect **OLED monitors from burn-in** using an existing webcam—without keeping the camera hot or wasting RAM/CPU.

Built as a **pure Native Win32 C++** tray daemon (~1.7 MB private RAM while active) paired with an **idle-only** Media Foundation + ONNX Runtime scanner worker and an on-demand .NET 9 settings & camera preview UI.

---

## Key Features

- **Zero-Heat Active Gate (0% Camera Usage While Working):**
  Monitors mouse, keyboard (`GetLastInputInfo`), and XInput gamepads (`XInputGetState`). As long as you are active, the webcam stays **100% closed** and the AI scanner process is **not even running**.
- **Ultra-Low Resource Architecture:**
  - **Active (`OledPresenceGuard.exe`):** Pure Win32 C++ in Windows Efficiency Mode (`EcoQoS`) — **~1.66 MB Private RAM**, **~0.38 MB Working Set**, 4 threads, near-0% CPU.
  - **Idle Scanning (`OledPresenceScanner.exe`):** Spawned only when idle/blackout/sleep, uses **Windows Media Foundation (`IMFSourceReader`)** at the lowest valid resolution and single-threaded, zero-spin **ONNX Runtime C API**, then exits completely 15 seconds after you return (`0 MB`).
  - **On-Demand UI (`ui\OledPresenceGuardUI.exe`):** Only launched when opening **Settings** or **Test Camera & Detection**, then exits on close (`0 MB`).
- **2-Stage OLED Burn-In Protection:**
  1. **Stage 1 — Instant `#000000` Blackout:** Covers all monitors in pure black pixels (turning off OLED emitters) with a **100% invisible cursor** (`WM_SETCURSOR` intercepted so no white cursor dot causes burn-in). Wakes in **0 ms** on presence or input.
  2. **Stage 2 — Monitor Power Off (`SC_MONITORPOWER`):** Cuts display signal after a configurable delay so your OLED can enter standby / automatic pixel refresh while the PC stays awake, and wakes automatically when you return.
- **Anti-False-Positive Detection (`YuNet` + 5-Landmark + Anti-Lamp + ROI):**
  - Uses aspect-preserving letterboxing, 5-landmark facial geometry validation (eyes/nose/mouth), a configurable **Monitor Zone (ROI)** to crop out ceiling lights/edges, and blown-out highlight filtering so ceiling bulbs, hanging clothes, and empty gaming chairs do not trigger false positives.
  - Optional `NanoDet` body fallback can be enabled in Settings (lazy-loaded only when enabled).
- **Insta360 Link 2 Gimbal Guard (`IAMCameraControl`):**
  - Automatically recenters and settles the gimbal *after* stream initialization (overcoming firmware wake-up drift), supports relaxed slouch-friendly tolerances by default (**Pan ±30°, Tilt ±40°**), and ignores detections if the gimbal points outside your monitor zone.
- **Livestream & Gaming Friendly (Camera-Busy Skip + 3 Optional Guards):**
  - **Default:** Automatically skips polling and treats you as present whenever OBS, Discord, Zoom, or another app is using your webcam (`ConsentStore\webcam`).
  - **Optional Guard 1 — Microphone Activity:** Uses Windows mic consent + WASAPI `IAudioMeterInformation` peak metering (~0% CPU, no audio recording).
  - **Optional Guard 2 — App Whitelist & Fullscreen:** Pauses blackout while fullscreen games (`SHQueryUserNotificationState`) or listed apps (`obs64`, `tiktok_live_studio`, `vlc`, `mpv`, etc.) are running.
  - **Optional Guard 3 — Click-Through OLED Dimmer:** Applies a semi-transparent `#000000` overlay (`WS_EX_LAYERED | WS_EX_TRANSPARENT`) when idle during a livestream so OBS/chat remain visible at reduced OLED brightness.

---

## Architecture

| Component | Technology | Lifetime | Measured RAM |
|---|---|---|---:|
| `app\OledPresenceGuard.exe` | Native C++ (Win32, GDI, COM/WASAPI) | Always in tray | **~1.66 MB Private** (`0.38 MB WS`) |
| `app\OledPresenceScanner.exe` | Native C++ (Media Foundation, `IAMCameraControl`, ONNX C API) | Idle / Blackout / Sleep only | **~18.7 MB Private** *(exits to 0 MB)* |
| `app\ui\OledPresenceGuardUI.exe` | C# / .NET 9 WinForms + WinRT preview | Only while Settings / Test window is open | **0 MB** when closed |

---

## Prerequisites & Building from Source

### Prerequisites
- Windows 10 / 11 (x64)
- [.NET 9 SDK](https://dotnet.microsoft.com/download) (also restores `Microsoft.ML.OnnxRuntime` 1.20.1 native headers/libs)
- Visual Studio 2022 (or Build Tools) with **Desktop development with C++** (`vcvars64.bat`)

### Build Everything
```bat
build_all.bat
```
This will:
1. Publish the on-demand UI helper into `app\ui\`.
2. Compile `app\OledPresenceGuard.exe` and `app\OledPresenceScanner.exe` into `app\`, and copy `onnxruntime.dll` and `models\*.onnx`.

### Run
Double-click `run.bat` or launch `app\OledPresenceGuard.exe`.

---

## Configuration & Tips

- Settings are stored at `%APPDATA%\OledPresenceGuard\settings.json` and can be edited visually via **Tray Icon → Pengaturan...** (3 tabs: **Umum & OLED**, **Deteksi & Gimbal**, **Alternatif & Live**).
- **Tray Icon Colors:**
  - **Green:** Active (webcam completely off)
  - **Blue:** Idle Monitoring (polling periodically)
  - **Indigo:** OLED Dimmer (live/skip mode)
  - **Slate / Dark Slate:** Stage 1 Blackout / Stage 2 Monitor Sleep
  - **Amber:** Paused
- **Insta360 Link 2 Tip:** If *Auto Privacy Mode (10s)* is enabled in Insta360 Link Controller, the gimbal tilts downward whenever the camera closes for 10 seconds. Disable *Auto Privacy Mode* in Link Controller if you don't want the gimbal nodding between idle checks (the camera sensor itself still remains off and cool between checks).

---

## CLI Testing Flags

- `app\OledPresenceGuard.exe --test-native-options [--log <path>]` — Validates defaults, slouching gimbal tolerances, WASAPI microphone peak reading, fullscreen/process whitelist checks, click-through dimmer window styles, and end-to-end `ScannerClient` pipe communication.
- `app\OledPresenceScanner.exe --self-test` — Loads ONNX models, tests synthetic black and bright-lamp frames, probes UVC `Pan`/`Tilt` capabilities, and runs a 1-shot camera check.
- `app\OledPresenceScanner.exe --test-image <imagePath> [--crop-preview]` — Runs presence detection on a static image via WIC.

---

## Credits

- Face detection model: [YuNet (`face_detection_yunet_2023mar.onnx`)](https://github.com/opencv/opencv_zoo/tree/main/models/face_detection_yunet) from OpenCV Zoo
- Optional person detection model: [NanoDet (`object_detection_nanodet_2022nov.onnx`)](https://github.com/opencv/opencv_zoo/tree/main/models/object_detection_nanodet) from OpenCV Zoo
- Inference engine: [ONNX Runtime](https://onnxruntime.ai/)

---

## License

Licensed under the [MIT License](LICENSE).
