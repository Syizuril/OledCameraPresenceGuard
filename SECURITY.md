# Security & Privacy Policy

## Privacy Guarantees

**OledCameraPresenceGuard** is designed to run 100% locally on your machine:

- **No Network Calls / No Telemetry:** Neither `OledPresenceGuard.exe`, `OledPresenceScanner.exe`, nor `OledPresenceGuardUI.exe` opens outbound network sockets or sends analytics.
- **No Frame Storage:** Camera frames are decoded into transient memory buffers for on-device ONNX inference and immediately discarded. Nothing is written to disk.
- **No Audio Recording:** The optional Microphone Activity Guard only reads Windows microphone consent status (`ConsentStore\microphone`) and a single scalar peak amplitude (`IAudioMeterInformation::GetPeakValue`). No audio stream is captured or stored.

## Supported Versions

| Version | Supported |
|---|---|
| `1.0.x` (`main`) | Yes |

## Reporting a Vulnerability

If you discover a security issue (for example, privilege escalation, unsafe path handling, or pipe/IPC vulnerabilities), please report it privately via GitHub Security Advisories or contact the repository maintainer before opening a public issue.
