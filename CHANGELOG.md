# Changelog

All notable changes to **OledCameraPresenceGuard** will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [1.0.1] - 2026-12-15

### Fixed
- **Live Webcam Detection on Windows 11 26H2 (`IMFSensorActivityMonitor`):** Replaced sole reliance on `ConsentStore\webcam` (which stopped updating `NonPackaged` entries on newer Windows 11 builds) with Media Foundation's `IMFSensorActivityMonitor` (lazily loaded on idle checks, `0` extra DLLs while `Active`), reliably detecting active webcam streaming/control by browsers (`msedge.exe`, `chrome.exe`), OBS, or Insta360 Link Controller.
- **Insta360 Link Controller DeskView Protection:** Skips `AutoCenterGimbalOnCheck` whenever `Insta360 Link Controller.exe` or another camera consumer is active so DeskView / Whiteboard / Overhead modes are never overridden.
- **OLED Dimmer Scheduling:** Fixed `Active` loop adaptive sleep and early dimmer evaluation so `EnableLiveDimmer` activates reliably at `DimmerIdleSeconds` even when shorter than `IdleBeforeCheckSeconds`.

## [1.0.0] - 2026-12-15

### Added
- **Pure Native Win32 C++ Tray Daemon (`OledPresenceGuard.exe`):** Ultra-low resource background monitor (~1.66 MB private RAM, ~0.38 MB working set, Windows Efficiency Mode / EcoQoS) with adaptive idle polling.
- **Idle-Only Media Foundation + ONNX Scanner (`OledPresenceScanner.exe`):** Runs only while idle/blackout/sleep and exits automatically 15s after returning to active.
- **2-Stage OLED Burn-In Protection:**
  - Stage 1: Multi-monitor `#000000` instant-wake blackout with a 100% invisible cursor (`WM_SETCURSOR`).
  - Stage 2: Display power off (`SC_MONITORPOWER`) with optional camera auto-wake.
- **YuNet Face Detection + Anti-False-Positive Filters:** Aspect-preserving letterboxing, 5-landmark facial geometry validation, Monitor Zone (ROI) filtering, and blown-out highlight rejection (preventing false positives from ceiling lights, hanging clothes, and empty chairs).
- **Insta360 Link 2 Gimbal Guard (`IAMCameraControl`):** Post-stream gimbal recenter & settle loop with slouch-friendly default tolerances (`Pan ±30°`, `Tilt ±40°`).
- **Camera-Busy Skip & 3 Optional Low-Cost Guards:**
  - Default webcam-in-use skip (`ConsentStore\webcam`).
  - Optional Guard 1: WASAPI microphone peak & mic consent monitoring.
  - Optional Guard 2: App whitelist & fullscreen detection (`SHQueryUserNotificationState`).
  - Optional Guard 3: Click-through `#000000` OLED Dimmer (`WS_EX_LAYERED | WS_EX_TRANSPARENT`).
- **On-Demand High-DPI UI (`OledPresenceGuardUI.exe`):** Tabbed Settings dialog and Live Camera Test preview with Monitor Zone ROI overlay and gimbal calibration buttons.
- **CLI Verification & GitHub Actions CI:** `--test-native-options`, `--self-test`, `--test-image`, plus automated `windows-latest` build workflow.
