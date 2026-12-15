#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include "os_signals.h"
#include "overlays.h"
#include "scanner_client.h"
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

namespace {

constexpr wchar_t kTrayWindowClass[] = L"OledPresenceGuardNativeTray";
constexpr wchar_t kMutexName[] = L"Local\\OledPresenceGuard_SingleInstance_Mutex";

constexpr UINT kWmTrayIcon = WM_APP + 10;
constexpr UINT kWmScanCompleted = WM_APP + 11;
constexpr UINT_PTR kTickTimerId = 1;

enum class GuardState {
    Active,
    IdleMonitoring,
    OledDimmer,
    OledBlackout,
    MonitorSleep,
    Paused
};

enum MenuCmd : UINT {
    kCmdStatus = 1001,
    kCmdLastCheck = 1002,
    kCmdPauseResume = 1003,
    kCmdPause30Min = 1004,
    kCmdTestCamera = 1005,
    kCmdBlackoutNow = 1006,
    kCmdSettings = 1007,
    kCmdStartWithWin = 1008,
    kCmdOpenConfig = 1009,
    kCmdExit = 1010,
    kCmdDimmerNow = 1011
};

void EnablePerMonitorDpiAwareness() {
    using FnSetProcessDpiAwarenessContext = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    auto fn = reinterpret_cast<FnSetProcessDpiAwarenessContext>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (fn) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

std::wstring GetExePath() {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, len);
}

std::wstring GetExeDirectory() {
    std::wstring full = GetExePath();
    size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : full.substr(0, pos);
}

HICON CreateStatusTrayIcon(COLORREF dotColor) {
    const int size = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(screenDc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!hColor || !bits) {
        if (hColor) DeleteObject(hColor);
        return LoadIconW(nullptr, IDI_APPLICATION);
    }

    auto* px = static_cast<uint32_t*>(bits);
    const double cx = (size - 1) * 0.5;
    const double cy = (size - 1) * 0.5;
    const BYTE dotR = GetRValue(dotColor);
    const BYTE dotG = GetGValue(dotColor);
    const BYTE dotB = GetBValue(dotColor);

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double dx = x - cx;
            double dy = y - cy;
            double dist = std::sqrt(dx * dx + dy * dy);
            uint32_t argb = 0;
            if (dist <= 7.5) {
                argb = (0xFFu << 24) | (dotR << 16) | (dotG << 8) | dotB;
            } else if (dist <= 11.8) {
                argb = (0xFFu << 24) | (0x18u << 16) | (0x18u << 8) | 0x1Eu;
            } else if (dist <= 14.2) {
                argb = (0xFFu << 24) | (0xDCu << 16) | (0xE1u << 8) | 0xEBu;
            }
            px[y * size + x] = argb;
        }
    }

    HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hMask);
    DeleteObject(hColor);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

struct AppState {
    HINSTANCE hInstance = nullptr;
    HWND hwnd = nullptr;
    UINT msgReloadSettings = 0;
    UINT msgPreviewState = 0;
    UINT msgTaskbarCreated = 0;

    AppSettings settings;
    std::unique_ptr<BlackoutManager> blackout;
    std::unique_ptr<DimmerManager> dimmer;
    std::unique_ptr<ScannerClient> scanner;

    HICON icons[6]{};
    bool trayAdded = false;

    GuardState state = GuardState::Active;
    ULONGLONG pauseUntilTick = 0;
    bool hasTimedPause = false;
    int consecutiveAbsent = 0;
    ULONGLONG nextPollTick = 0;
    ULONGLONG stageEnteredTick = 0;
    ULONGLONG lastActiveEnteredTick = 0;
    ULONGLONG lastMicVoiceTick = 0;
    bool previewSuspended = false;
    HANDLE previewProcess = nullptr;
    bool scanInFlight = false;
    bool scanForWakeSleep = false;
    bool manualDimmerTest = false;

    std::wstring cameraName = L"Insta360 Link 2 (Native)";
    std::wstring lastCheckSummary = L"Menunggu idle...";
};

AppState* g_app = nullptr;

int StateToIconIndex(GuardState s) {
    switch (s) {
        case GuardState::Active: return 0;
        case GuardState::IdleMonitoring: return 1;
        case GuardState::OledDimmer: return 2;
        case GuardState::OledBlackout: return 3;
        case GuardState::MonitorSleep: return 4;
        case GuardState::Paused: return 5;
    }
    return 0;
}

std::wstring FormatStateLabel(const AppState& app) {
    if (app.previewSuspended) {
        return L"Preview Kamera Aktif (Dijeda)";
    }
    switch (app.state) {
        case GuardState::Active:
            return L"Aktif (Kamera Mati Total)";
        case GuardState::IdleMonitoring: {
            wchar_t buf[64];
            std::swprintf(buf, 64, L"Memantau Idle (%d/%d)", app.consecutiveAbsent, app.settings.consecutiveAbsentToBlackout);
            return buf;
        }
        case GuardState::OledDimmer:
            return L"OLED Dimmer (Live/Skip)";
        case GuardState::OledBlackout:
            return L"Tahap 1: OLED Blackout";
        case GuardState::MonitorSleep:
            return L"Tahap 2: Monitor Sleep";
        case GuardState::Paused:
            return app.hasTimedPause ? L"Dijeda (30 menit)" : L"Dijeda";
    }
    return L"Aktif";
}

void UpdateTrayIcon(AppState& app) {
    if (!app.hwnd) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = app.hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = kWmTrayIcon;
    nid.hIcon = app.icons[StateToIconIndex(app.state)];

    std::wstring tip = L"OledPresenceGuard: " + FormatStateLabel(app);
    if (tip.size() > 62) {
        tip.resize(62);
        tip += L"…";
    }
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);

    if (!app.trayAdded) {
        app.trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void SetGuardState(AppState& app, GuardState newState, const std::wstring& summary) {
    if (newState == GuardState::Active && app.state != GuardState::Active) {
        app.lastActiveEnteredTick = GetTickCount64();
    }
    app.state = newState;
    app.lastCheckSummary = summary;
    UpdateTrayIcon(app);
}

void ScheduleNextTick(AppState& app, UINT delayMs) {
    if (!app.hwnd) return;
    SetTimer(app.hwnd, kTickTimerId, delayMs, nullptr);
}

bool EvaluatePassivePresenceGuards(AppState& app, std::wstring& outReason) {
    if (app.settings.skipWhenOtherAppUsesCamera) {
        std::wstring busyApp;
        if (IsWebcamInUseByOtherApp(&busyApp)) {
            outReason = busyApp.empty() ? L"Kamera dipakai app lain" : (L"Kamera dipakai: " + busyApp);
            return true;
        }
    }

    if (app.settings.enableMicActivityGuard) {
        if (app.settings.treatMicInUseAsPresent && IsMicrophoneInUseByOtherApp()) {
            outReason = L"Mikrofon aktif dipakai app lain";
            return true;
        }

        float peak = 0.0f;
        std::string diag;
        if (TryGetDefaultMicPeak(peak, diag)) {
            ULONGLONG now = GetTickCount64();
            if (peak >= app.settings.micPeakThresholdPercent / 100.0f) {
                app.lastMicVoiceTick = now;
                wchar_t buf[64];
                std::swprintf(buf, 64, L"Suara mikrofon (%.0f%%)", peak * 100.0f);
                outReason = buf;
                return true;
            }
            if (app.lastMicVoiceTick > 0 &&
                (now - app.lastMicVoiceTick) <= static_cast<ULONGLONG>(app.settings.idleBeforeCheckSeconds) * 1000ULL) {
                outReason = L"Baru ada suara di mikrofon";
                return true;
            }
        }
    }

    if (app.settings.enableAppWhitelistGuard) {
        if (app.settings.pauseOnFullscreenApp && IsFullscreenAppActive()) {
            outReason = L"Aplikasi/game fullscreen aktif";
            return true;
        }
        if (IsAnyWhitelistedProcessRunning(app.settings.whitelistedProcesses)) {
            outReason = L"Aplikasi whitelist aktif";
            return true;
        }
    }

    outReason.clear();
    return false;
}

DWORD WINAPI ScanThreadProc(LPVOID param) {
    auto* app = reinterpret_cast<AppState*>(param);
    auto* result = new ScanResult();
    app->scanner->RunScan(*result);
    if (!PostMessageW(app->hwnd, kWmScanCompleted, 0, reinterpret_cast<LPARAM>(result))) {
        delete result;
    }
    return 0;
}

void StartBackgroundScan(AppState& app, bool forWakeSleep) {
    if (app.scanInFlight) return;
    app.scanInFlight = true;
    app.scanForWakeSleep = forWakeSleep;
    HANDLE hThread = CreateThread(nullptr, 0, ScanThreadProc, &app, 0, nullptr);
    if (hThread) {
        CloseHandle(hThread);
    } else {
        app.scanInFlight = false;
    }
}

void HandleScanCompleted(AppState& app, ScanResult* resPtr) {
    std::unique_ptr<ScanResult> res(resPtr);
    app.scanInFlight = false;
    if (!res) return;

    if (!res->cameraName.empty() && res->cameraName != L"None") {
        app.cameraName = res->cameraName;
    }

    ULONGLONG now = GetTickCount64();

    if (app.state == GuardState::Paused || app.state == GuardState::Active || app.previewSuspended) {
        return;
    }

    if (app.state == GuardState::IdleMonitoring) {
        if (GetEffectiveIdleMs() < 2000) {
            app.consecutiveAbsent = 0;
            SetGuardState(app, GuardState::Active, L"Aktivitas terdeteksi");
            ScheduleNextTick(app, 1000);
            return;
        }

        if (res->busySkip) {
            app.consecutiveAbsent = 0;
            app.lastCheckSummary = L"Kamera dipakai aplikasi lain (skip)";
            app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalIdleSeconds) * 1000ULL;
            UpdateTrayIcon(app);
            return;
        }

        if (!res->success) {
            app.lastCheckSummary = L"Cek gagal: " + (res->error.empty() ? L"Unknown" : res->error);
            app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalIdleSeconds) * 1000ULL;
            UpdateTrayIcon(app);
            return;
        }

        if (res->present) {
            app.consecutiveAbsent = 0;
            wchar_t buf[160];
            std::swprintf(buf, 160, L"Hadir (%ls %.0f%%, %.0fms, Luma %.0f)",
                res->source.c_str(), res->conf * 100.0, res->inferMs, res->luma);
            app.lastCheckSummary = buf;
            app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalIdleSeconds) * 1000ULL;
            UpdateTrayIcon(app);
            return;
        }

        ++app.consecutiveAbsent;
        wchar_t buf[160];
        if (res->source == L"OutOfMonitorRange") {
            std::swprintf(buf, 160, L"Di luar rentang monitor (%d/%d, Pan %+.0f°)",
                app.consecutiveAbsent, app.settings.consecutiveAbsentToBlackout, res->panDeg);
        } else {
            std::swprintf(buf, 160, L"Tidak terdeteksi (%d/%d, Luma %.0f)",
                app.consecutiveAbsent, app.settings.consecutiveAbsentToBlackout, res->luma);
        }
        app.lastCheckSummary = buf;

        if (app.consecutiveAbsent >= app.settings.consecutiveAbsentToBlackout) {
            app.stageEnteredTick = now;
            if (app.settings.enableStage1Blackout) {
                app.blackout->Show(app.settings.mouseWakeJitterThresholdPx);
                app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalBlackoutSeconds) * 1000ULL;
                SetGuardState(app, GuardState::OledBlackout, L"Tahap 1: OLED Blackout (" + app.lastCheckSummary + L")");
            } else if (app.settings.enableStage2MonitorSleep) {
                TurnOffMonitors(app.hwnd);
                app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalSleepSeconds) * 1000ULL;
                SetGuardState(app, GuardState::MonitorSleep, L"Tahap 2: Monitor Sleep");
            }
        } else {
            app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalIdleSeconds) * 1000ULL;
            UpdateTrayIcon(app);
        }
        return;
    }

    if (app.state == GuardState::OledBlackout || app.state == GuardState::MonitorSleep) {
        bool isSleep = (app.state == GuardState::MonitorSleep);
        int intervalSec = isSleep ? app.settings.pollIntervalSleepSeconds : app.settings.pollIntervalBlackoutSeconds;

        if (res->busySkip || (res->success && res->present)) {
            if (isSleep) {
                WakeMonitors();
            }
            app.blackout->Hide();
            app.consecutiveAbsent = 0;

            wchar_t buf[160];
            if (res->busySkip) {
                std::swprintf(buf, 160, L"Kamera dipakai app lain — layar dinyalakan");
            } else {
                std::swprintf(buf, 160, L"Pengguna kembali (%ls %.0f%%, Luma %.0f)",
                    res->source.c_str(), res->conf * 100.0, res->luma);
            }
            SetGuardState(app, GuardState::Active, buf);
            ScheduleNextTick(app, 1000);
            return;
        }

        wchar_t buf[160];
        if (!res->success) {
            std::swprintf(buf, 160, L"Cek gagal: %ls", res->error.c_str());
        } else if (res->source == L"OutOfMonitorRange") {
            std::swprintf(buf, 160, L"Gimbal di luar rentang monitor (Pan %+.0f°)", res->panDeg);
        } else {
            std::swprintf(buf, 160, L"Menunggu kembali (Luma %.0f, %.0fms)", res->luma, res->inferMs);
        }
        app.lastCheckSummary = buf;
        app.nextPollTick = now + static_cast<ULONGLONG>(intervalSec) * 1000ULL;
        UpdateTrayIcon(app);
    }
}

bool IsPreviewProcessStillAlive(AppState& app) {
    if (app.previewProcess) {
        if (WaitForSingleObject(app.previewProcess, 0) == WAIT_TIMEOUT) {
            return true;
        }
        CloseHandle(app.previewProcess);
        app.previewProcess = nullptr;
        return false;
    }
    return IsAnyWhitelistedProcessRunning(L"OledPresenceGuardUI");
}

void OnTimerTick(AppState& app) {
    if (app.previewSuspended) {
        if (IsPreviewProcessStillAlive(app)) {
            ScheduleNextTick(app, 400);
            return;
        }
        app.previewSuspended = false;
        app.lastActiveEnteredTick = GetTickCount64();
        app.lastCheckSummary = L"Preview ditutup — pemantauan aktif";
        UpdateTrayIcon(app);
    }

    ULONGLONG now = GetTickCount64();

    if (app.state == GuardState::Paused) {
        if (app.hasTimedPause && now >= app.pauseUntilTick) {
            app.hasTimedPause = false;
            app.consecutiveAbsent = 0;
            SetGuardState(app, GuardState::Active, L"Jeda selesai — aktif kembali");
        }
        ScheduleNextTick(app, 1000);
        return;
    }

    int activeWakeSec = app.settings.enableLiveDimmer
        ? (std::min)(app.settings.idleBeforeCheckSeconds, app.settings.dimmerIdleSeconds)
        : app.settings.idleBeforeCheckSeconds;
    uint64_t idleMs = (app.state == GuardState::Active)
        ? GetEffectiveIdleMs(activeWakeSec)
        : GetEffectiveIdleMs();
    double idleSec = idleMs / 1000.0;

    switch (app.state) {
        case GuardState::Active: {
            if (app.settings.enableMicActivityGuard &&
                idleSec >= (std::max)(5, app.settings.idleBeforeCheckSeconds - 15)) {
                float peak = 0.0f;
                std::string diag;
                if (TryGetDefaultMicPeak(peak, diag) &&
                    peak >= app.settings.micPeakThresholdPercent / 100.0f) {
                    app.lastMicVoiceTick = now;
                }
            }

            if (idleSec >= app.settings.idleBeforeCheckSeconds) {
                app.consecutiveAbsent = 0;
                app.nextPollTick = 0;
                SetGuardState(app, GuardState::IdleMonitoring, L"PC idle — mulai evaluasi kehadiran");
                ScheduleNextTick(app, 50);
                return;
            }

            if (app.settings.enableLiveDimmer && idleSec >= app.settings.dimmerIdleSeconds) {
                std::wstring guardReason;
                if (EvaluatePassivePresenceGuards(app, guardReason)) {
                    app.consecutiveAbsent = 0;
                    app.dimmer->Show(app.settings.dimmerOpacityPercent);
                    app.stageEnteredTick = now;
                    app.nextPollTick = now + 3000ULL;
                    SetGuardState(app, GuardState::OledDimmer, L"OLED Dimmer (" + guardReason + L")");
                    ScheduleNextTick(app, 250);
                    return;
                }
            }

            if (app.scanner->IsRunning() && (now - app.lastActiveEnteredTick) >= 15000ULL) {
                app.scanner->Stop();
                TrimWorkingSet();
            }

            int nextWakeSec = app.settings.enableLiveDimmer
                ? (std::min)(app.settings.idleBeforeCheckSeconds, app.settings.dimmerIdleSeconds)
                : app.settings.idleBeforeCheckSeconds;
            double remainingMs = (std::max)(0.0, (nextWakeSec - idleSec) * 1000.0);
            UINT delayMs = static_cast<UINT>(std::clamp(static_cast<int>(remainingMs * 0.5), 1000, 10000));
            ScheduleNextTick(app, delayMs);
            break;
        }

        case GuardState::IdleMonitoring: {
            if (idleSec < 2.0) {
                app.dimmer->Hide();
                app.consecutiveAbsent = 0;
                SetGuardState(app, GuardState::Active, L"Aktivitas terdeteksi — kamera mati total");
                ScheduleNextTick(app, 1000);
                return;
            }

            if (!app.scanInFlight && now >= app.nextPollTick) {
                std::wstring guardReason;
                if (EvaluatePassivePresenceGuards(app, guardReason)) {
                    app.consecutiveAbsent = 0;
                    if (app.settings.enableLiveDimmer && idleSec >= app.settings.dimmerIdleSeconds) {
                        app.dimmer->Show(app.settings.dimmerOpacityPercent);
                        app.stageEnteredTick = now;
                        app.nextPollTick = now + 3000ULL;
                        SetGuardState(app, GuardState::OledDimmer, L"OLED Dimmer (" + guardReason + L")");
                    } else {
                        app.dimmer->Hide();
                        app.lastCheckSummary = L"Skip: " + guardReason;
                        int stepSec = (std::min)(app.settings.pollIntervalIdleSeconds, 5);
                        app.nextPollTick = now + static_cast<ULONGLONG>(stepSec) * 1000ULL;
                        UpdateTrayIcon(app);
                    }
                } else {
                    app.dimmer->Hide();
                    StartBackgroundScan(app, false);
                }
            }
            ScheduleNextTick(app, 400);
            break;
        }

        case GuardState::OledDimmer: {
            if (app.manualDimmerTest) {
                ULONGLONG elapsed = now - app.stageEnteredTick;
                if (elapsed > 1500ULL && idleSec < 1.2) {
                    app.manualDimmerTest = false;
                    app.dimmer->Hide();
                    app.consecutiveAbsent = 0;
                    SetGuardState(app, GuardState::Active, L"Test Dimmer selesai — aktivitas pengguna");
                    ScheduleNextTick(app, 1000);
                    return;
                }
                if (now >= app.nextPollTick) {
                    app.dimmer->Show(app.settings.dimmerOpacityPercent);
                    app.nextPollTick = now + 3000ULL;
                }
                ScheduleNextTick(app, 250);
                return;
            }

            if (idleSec < 1.2) {
                app.dimmer->Hide();
                app.consecutiveAbsent = 0;
                SetGuardState(app, GuardState::Active, L"Dimmer nonaktif — aktivitas pengguna");
                ScheduleNextTick(app, 1000);
                return;
            }

            if (!app.settings.enableLiveDimmer) {
                app.dimmer->Hide();
                app.nextPollTick = 0;
                SetGuardState(app, GuardState::IdleMonitoring, L"OLED Dimmer dinonaktifkan");
                ScheduleNextTick(app, 100);
                return;
            }

            if (now >= app.nextPollTick) {
                std::wstring guardReason;
                if (EvaluatePassivePresenceGuards(app, guardReason)) {
                    app.dimmer->Show(app.settings.dimmerOpacityPercent);
                    app.lastCheckSummary = L"OLED Dimmer (" + guardReason + L")";
                    app.nextPollTick = now + 3000ULL;
                    UpdateTrayIcon(app);
                } else {
                    app.dimmer->Hide();
                    app.nextPollTick = 0;
                    SetGuardState(app, GuardState::IdleMonitoring, L"Mode live/skip selesai — lanjut cek kamera");
                }
            }
            ScheduleNextTick(app, 250);
            break;
        }

        case GuardState::OledBlackout: {
            ULONGLONG elapsed = now - app.stageEnteredTick;
            if (elapsed > 1500ULL && (idleSec < 1.2 || !app.blackout->IsVisible())) {
                app.blackout->Hide();
                app.consecutiveAbsent = 0;
                SetGuardState(app, GuardState::Active, L"Bangun oleh input pengguna");
                ScheduleNextTick(app, 1000);
                return;
            }

            if (app.settings.enableStage2MonitorSleep &&
                elapsed >= static_cast<ULONGLONG>(app.settings.blackoutToMonitorSleepSeconds) * 1000ULL) {
                app.stageEnteredTick = now;
                TurnOffMonitors(app.hwnd);
                app.nextPollTick = now + static_cast<ULONGLONG>(app.settings.pollIntervalSleepSeconds) * 1000ULL;
                SetGuardState(app, GuardState::MonitorSleep, L"Tahap 2: Sinyal monitor dimatikan");
                ScheduleNextTick(app, 350);
                return;
            }

            if (!app.scanInFlight && now >= app.nextPollTick) {
                StartBackgroundScan(app, false);
            }
            ScheduleNextTick(app, 250);
            break;
        }

        case GuardState::MonitorSleep: {
            ULONGLONG elapsed = now - app.stageEnteredTick;
            if (elapsed > 1800ULL && idleSec < 1.2) {
                app.blackout->Hide();
                app.consecutiveAbsent = 0;
                SetGuardState(app, GuardState::Active, L"Layar menyala kembali oleh input");
                ScheduleNextTick(app, 1000);
                return;
            }

            if (app.settings.autoWakeFromSleep && elapsed > 1800ULL && !app.scanInFlight && now >= app.nextPollTick) {
                StartBackgroundScan(app, true);
            }
            ScheduleNextTick(app, 350);
            break;
        }
    }
}

void LaunchUiHelper(AppState& app, const wchar_t* arg, bool trackAsPreview) {
    std::wstring uiDir = GetExeDirectory() + L"\\ui";
    std::wstring uiExe = uiDir + L"\\OledPresenceGuardUI.exe";
    if (!trackAsPreview) {
        ShellExecuteW(nullptr, L"open", uiExe.c_str(), arg, uiDir.c_str(), SW_SHOWNORMAL);
        return;
    }

    if (app.previewProcess) {
        CloseHandle(app.previewProcess);
        app.previewProcess = nullptr;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + uiExe + L"\" " + arg;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, uiDir.c_str(), &si, &pi)) {
        app.previewProcess = pi.hProcess;
        CloseHandle(pi.hThread);
    } else {
        ShellExecuteW(nullptr, L"open", uiExe.c_str(), arg, uiDir.c_str(), SW_SHOWNORMAL);
    }
}

void ShowTrayContextMenu(AppState& app) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    std::wstring statusText = L"Status: " + FormatStateLabel(app);
    std::wstring lastText = L"Info: " + app.lastCheckSummary;
    if (lastText.size() > 64) {
        lastText.resize(63);
        lastText += L"…";
    }

    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, kCmdStatus, statusText.c_str());
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, kCmdLastCheck, lastText.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdPauseResume, (app.state == GuardState::Paused) ? L"Lanjutkan (Resume)" : L"Jeda (Pause)");
    AppendMenuW(menu, MF_STRING, kCmdPause30Min, L"Jeda 30 Menit");
    AppendMenuW(menu, MF_STRING, kCmdTestCamera, L"Test Kamera & Deteksi...");
    AppendMenuW(menu, MF_STRING, kCmdBlackoutNow, L"Blackout Layar Sekarang");
    AppendMenuW(menu, MF_STRING, kCmdDimmerNow, L"Test OLED Dimmer Sekarang");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdSettings, L"Pengaturan...");
    UINT startFlags = MF_STRING | (AppSettings::IsStartWithWindowsEnabled() ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(menu, startFlags, kCmdStartWithWin, L"Start with Windows");
    AppendMenuW(menu, MF_STRING, kCmdOpenConfig, L"Buka Folder Konfigurasi");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"Keluar");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(app.hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, app.hwnd, nullptr);
    PostMessageW(app.hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdPauseResume:
            if (app.state == GuardState::Paused) {
                app.hasTimedPause = false;
                app.consecutiveAbsent = 0;
                SetGuardState(app, GuardState::Active, L"Aktif kembali");
                ScheduleNextTick(app, 1000);
            } else {
                app.hasTimedPause = false;
                app.manualDimmerTest = false;
                app.consecutiveAbsent = 0;
                app.blackout->Hide();
                app.dimmer->Hide();
                app.scanner->Stop();
                SetGuardState(app, GuardState::Paused, L"Dijeda oleh pengguna");
            }
            break;

        case kCmdPause30Min:
            app.hasTimedPause = true;
            app.manualDimmerTest = false;
            app.pauseUntilTick = GetTickCount64() + 30ULL * 60ULL * 1000ULL;
            app.consecutiveAbsent = 0;
            app.blackout->Hide();
            app.dimmer->Hide();
            app.scanner->Stop();
            SetGuardState(app, GuardState::Paused, L"Dijeda 30 menit");
            break;

        case kCmdTestCamera:
            app.scanner->Stop();
            LaunchUiHelper(app, L"--test-camera", true);
            break;

        case kCmdBlackoutNow:
            if (app.previewSuspended && !IsPreviewProcessStillAlive(app)) {
                app.previewSuspended = false;
            }
            app.hasTimedPause = false;
            app.manualDimmerTest = false;
            app.dimmer->Hide();
            app.consecutiveAbsent = app.settings.consecutiveAbsentToBlackout;
            app.stageEnteredTick = GetTickCount64();
            if (app.settings.enableStage1Blackout) {
                app.blackout->Show(app.settings.mouseWakeJitterThresholdPx);
                app.nextPollTick = app.stageEnteredTick + static_cast<ULONGLONG>(app.settings.pollIntervalBlackoutSeconds) * 1000ULL;
                SetGuardState(app, GuardState::OledBlackout, L"Blackout manual diaktifkan");
                ScheduleNextTick(app, 250);
            } else if (app.settings.enableStage2MonitorSleep) {
                TurnOffMonitors(app.hwnd);
                app.nextPollTick = app.stageEnteredTick + static_cast<ULONGLONG>(app.settings.pollIntervalSleepSeconds) * 1000ULL;
                SetGuardState(app, GuardState::MonitorSleep, L"Monitor sleep manual diaktifkan");
                ScheduleNextTick(app, 350);
            }
            break;

        case kCmdDimmerNow:
            if (app.previewSuspended && !IsPreviewProcessStillAlive(app)) {
                app.previewSuspended = false;
            }
            app.hasTimedPause = false;
            app.manualDimmerTest = true;
            app.blackout->Hide();
            app.consecutiveAbsent = 0;
            app.dimmer->Show(app.settings.dimmerOpacityPercent);
            app.stageEnteredTick = GetTickCount64();
            app.nextPollTick = app.stageEnteredTick + 3000ULL;
            SetGuardState(app, GuardState::OledDimmer, L"Test OLED Dimmer (gerakkan mouse/keyboard untuk keluar)");
            ScheduleNextTick(app, 250);
            break;

        case kCmdSettings:
            LaunchUiHelper(app, L"--settings", false);
            break;

        case kCmdStartWithWin: {
            bool next = !AppSettings::IsStartWithWindowsEnabled();
            AppSettings::SetStartWithWindows(next, GetExePath());
            break;
        }

        case kCmdOpenConfig: {
            std::wstring cfgDir = AppSettings::GetConfigFolderPath();
            CreateDirectoryW(cfgDir.c_str(), nullptr);
            ShellExecuteW(nullptr, L"open", cfgDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }

        case kCmdExit:
            DestroyWindow(app.hwnd);
            break;
    }
}

LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!g_app) return DefWindowProcW(hwnd, msg, wParam, lParam);

    if (msg == g_app->msgTaskbarCreated && g_app->msgTaskbarCreated != 0) {
        g_app->trayAdded = false;
        UpdateTrayIcon(*g_app);
        return 0;
    }

    if (msg == g_app->msgReloadSettings && g_app->msgReloadSettings != 0) {
        g_app->settings = AppSettings::Load();
        g_app->scanner->ReloadSettings();
        if (g_app->state == GuardState::OledDimmer && !g_app->manualDimmerTest) {
            if (!g_app->settings.enableLiveDimmer) {
                g_app->dimmer->Hide();
                SetGuardState(*g_app, GuardState::IdleMonitoring, L"OLED Dimmer dimatikan");
            } else {
                g_app->dimmer->Show(g_app->settings.dimmerOpacityPercent);
                UpdateTrayIcon(*g_app);
            }
        } else {
            if (g_app->state == GuardState::Active) {
                g_app->lastCheckSummary = L"Pengaturan diperbarui";
            }
            UpdateTrayIcon(*g_app);
        }
        ScheduleNextTick(*g_app, 500);
        return 0;
    }

    if (msg == g_app->msgPreviewState && g_app->msgPreviewState != 0) {
        bool suspend = (wParam != 0);
        g_app->previewSuspended = suspend;
        if (suspend) {
            g_app->manualDimmerTest = false;
            g_app->dimmer->Hide();
            g_app->blackout->Hide();
            g_app->scanner->Stop();
        } else {
            if (g_app->previewProcess && WaitForSingleObject(g_app->previewProcess, 0) == WAIT_OBJECT_0) {
                CloseHandle(g_app->previewProcess);
                g_app->previewProcess = nullptr;
            }
            g_app->lastActiveEnteredTick = GetTickCount64();
        }
        UpdateTrayIcon(*g_app);
        return 0;
    }

    switch (msg) {
        case kWmTrayIcon:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                ShowTrayContextMenu(*g_app);
            } else if (lParam == WM_LBUTTONDBLCLK) {
                LaunchUiHelper(*g_app, L"--settings", false);
            }
            return 0;

        case kWmScanCompleted:
            HandleScanCompleted(*g_app, reinterpret_cast<ScanResult*>(lParam));
            return 0;

        case WM_TIMER:
            if (wParam == kTickTimerId) {
                OnTimerTick(*g_app);
            }
            return 0;

        case WM_DESTROY: {
            KillTimer(hwnd, kTickTimerId);
            if (g_app->trayAdded) {
                NOTIFYICONDATAW nid{};
                nid.cbSize = sizeof(nid);
                nid.hWnd = hwnd;
                nid.uID = 1;
                Shell_NotifyIconW(NIM_DELETE, &nid);
                g_app->trayAdded = false;
            }
            g_app->blackout->Hide();
            g_app->dimmer->Hide();
            g_app->scanner->Stop();
            if (g_app->previewProcess) {
                CloseHandle(g_app->previewProcess);
                g_app->previewProcess = nullptr;
            }
            PostQuitMessage(0);
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int RunNativeOptionsTest(HINSTANCE hInstance, const std::wstring& logPath) {
    std::ostringstream oss;
    int exitCode = 0;

    oss << "=== OledPresenceGuard Native Options Self-Test ===\n";
    AppSettings defaults;
    defaults.Normalize();
    oss << "[Defaults] SkipCam=" << (defaults.skipWhenOtherAppUsesCamera ? "True" : "False")
        << ", MicGuard=" << (defaults.enableMicActivityGuard ? "True" : "False")
        << ", WhitelistGuard=" << (defaults.enableAppWhitelistGuard ? "True" : "False")
        << ", LiveDimmer=" << (defaults.enableLiveDimmer ? "True" : "False")
        << ", MaxPan=" << defaults.maxPanDeviationDeg
        << ", MaxTilt=" << defaults.maxTiltDeviationDeg << "\n";

    if (!defaults.skipWhenOtherAppUsesCamera || defaults.enableMicActivityGuard ||
        defaults.enableAppWhitelistGuard || defaults.enableLiveDimmer ||
        defaults.maxPanDeviationDeg < 30.0 || defaults.maxTiltDeviationDeg < 40.0) {
        oss << "ERROR: Unexpected defaults!\n";
        exitCode = 10;
    }

    bool slouchOk = std::fabs(-3.0 - defaults.deskCenterPanDeg) <= defaults.maxPanDeviationDeg &&
                    std::fabs(-21.0 - defaults.deskCenterTiltDeg) <= defaults.maxTiltDeviationDeg;
    oss << "[Slouch Gimbal (-3,-21)] WithinRange=" << (slouchOk ? "True" : "False") << "\n";
    if (!slouchOk) exitCode = 11;

    float peak = 0.0f;
    std::string diag;
    bool peakOk = TryGetDefaultMicPeak(peak, diag);
    bool micInUse = IsMicrophoneInUseByOtherApp();
    oss << "[Opsi 1 - Mic] PeakReadOk=" << (peakOk ? "True" : "False")
        << ", Peak=" << peak << ", Diag=" << diag
        << ", MicInUseByOther=" << (micInUse ? "True" : "False") << "\n";
    if (!peakOk) exitCode = 12;

    int notifState = GetUserNotificationStateValue();
    bool fullscreen = IsFullscreenAppActive();
    bool explorerRunning = IsAnyWhitelistedProcessRunning(L"explorer");
    bool fakeRunning = IsAnyWhitelistedProcessRunning(L"nonexistent_proc_xyz_123");
    oss << "[Opsi 2 - Whitelist/Fullscreen] NotifState=" << notifState
        << ", Fullscreen=" << (fullscreen ? "True" : "False")
        << ", ExplorerRunning=" << (explorerRunning ? "True" : "False")
        << ", FakeRunning=" << (fakeRunning ? "True" : "False") << "\n";
    if (!explorerRunning || fakeRunning) exitCode = 13;

    DimmerManager dimmer(hInstance);
    dimmer.Show(defaults.dimmerOpacityPercent);
    HWND dimHwnd = dimmer.GetPrimaryHandle();
    LONG_PTR exStyle = dimHwnd ? GetWindowLongPtrW(dimHwnd, GWL_EXSTYLE) : 0;
    bool layered = (exStyle & WS_EX_LAYERED) != 0;
    bool clickThrough = (exStyle & WS_EX_TRANSPARENT) != 0;
    bool visibleOnShow = dimmer.IsVisible();
    dimmer.Hide();
    bool visibleAfterHide = dimmer.IsVisible();
    oss << "[Opsi 3 - Dimmer] VisibleOnShow=" << (visibleOnShow ? "True" : "False")
        << ", Layered=" << (layered ? "True" : "False")
        << ", ClickThrough=" << (clickThrough ? "True" : "False")
        << ", VisibleAfterHide=" << (visibleAfterHide ? "True" : "False")
        << ", ExStyle=0x" << std::hex << exStyle << std::dec << "\n";
    if (!visibleOnShow || !layered || !clickThrough || visibleAfterHide) exitCode = 14;

    auto w2u = [](const std::wstring& w) {
        if (w.empty()) return std::string();
        int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
        return s;
    };

    std::wstring sensorApp;
    std::string sensorDiag;
    bool sensorIdleActive = QuerySensorActivityMonitor(true, &sensorApp, &sensorDiag);
    oss << "[SensorMonitor Idle] Active=" << (sensorIdleActive ? "True" : "False")
        << ", App=" << (sensorApp.empty() ? "None" : w2u(sensorApp))
        << ", Diag=" << sensorDiag << "\n";

    // 5. End-to-end ScannerClient pipe check
    ScannerClient client(GetExeDirectory() + L"\\OledPresenceScanner.exe");
    ScanResult scanRes;
    bool pipeOk = client.RunScan(scanRes);
    bool runningDuringScan = client.IsRunning();
    client.Stop();
    bool stoppedCleanly = !client.IsRunning();

    oss << "[ScannerClient Pipe] PipeOk=" << (pipeOk ? "True" : "False")
        << ", RunningDuringScan=" << (runningDuringScan ? "True" : "False")
        << ", StoppedCleanly=" << (stoppedCleanly ? "True" : "False")
        << ", Success=" << (scanRes.success ? "True" : "False")
        << ", BusySkip=" << (scanRes.busySkip ? "True" : "False")
        << ", Present=" << (scanRes.present ? "True" : "False")
        << ", Source=" << w2u(scanRes.source)
        << ", Conf=" << scanRes.conf
        << ", Pan=" << scanRes.panDeg
        << ", Tilt=" << scanRes.tiltDeg
        << ", Cam=" << w2u(scanRes.cameraName)
        << ", Format=" << w2u(scanRes.formatDesc)
        << ", Error=" << (scanRes.error.empty() ? "None" : w2u(scanRes.error)) << "\n";
    if (!pipeOk || !scanRes.success || !stoppedCleanly) exitCode = 15;

    oss << "=== Native Options Self-Test Finished (ExitCode=" << exitCode << ") ===\n";

    if (!logPath.empty()) {
        std::ofstream ofs(logPath, std::ios::binary | std::ios::trunc);
        std::string txt = oss.str();
        ofs.write(txt.data(), static_cast<std::streamsize>(txt.size()));
    }
    return exitCode;
}

}  // namespace

int RunProbeSensorCli(const std::wstring& logPath) {
    std::wstring app;
    std::string diag;
    bool activeAll = QuerySensorActivityMonitor(false, &app, &diag);
    auto w2u = [](const std::wstring& w) {
        if (w.empty()) return std::string();
        int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
        return s;
    };

    std::ostringstream oss;
    oss << "SensorActive=" << (activeAll ? "True" : "False")
        << ", App=" << (app.empty() ? "None" : w2u(app))
        << ", Diag=" << diag << "\n";
    if (!logPath.empty()) {
        std::ofstream ofs(logPath, std::ios::binary | std::ios::trunc);
        std::string txt = oss.str();
        ofs.write(txt.data(), static_cast<std::streamsize>(txt.size()));
    }
    return activeAll ? 0 : 1;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1 && _wcsicmp(argv[1], L"--test-native-options") == 0) {
        std::wstring logPath;
        for (int i = 2; i < argc - 1; ++i) {
            if (_wcsicmp(argv[i], L"--log") == 0) {
                logPath = argv[i + 1];
            }
        }
        int code = RunNativeOptionsTest(hInstance, logPath);
        LocalFree(argv);
        return code;
    }
    if (argv && argc > 1 && _wcsicmp(argv[1], L"--probe-sensor") == 0) {
        std::wstring logPath;
        for (int i = 2; i < argc - 1; ++i) {
            if (_wcsicmp(argv[i], L"--log") == 0) {
                logPath = argv[i + 1];
            }
        }
        int code = RunProbeSensorCli(logPath);
        LocalFree(argv);
        return code;
    }
    if (argv) LocalFree(argv);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    EnablePerMonitorDpiAwareness();
    EnableEfficiencyMode();

    AppState app;
    g_app = &app;
    app.hInstance = hInstance;
    app.settings = AppSettings::Load();
    app.msgReloadSettings = RegisterWindowMessageW(L"OledPresenceGuard_ReloadSettings");
    app.msgPreviewState = RegisterWindowMessageW(L"OledPresenceGuard_PreviewState");
    app.msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    app.icons[0] = CreateStatusTrayIcon(RGB(34, 197, 94));   // Active (Green)
    app.icons[1] = CreateStatusTrayIcon(RGB(59, 130, 246));  // IdleMonitoring (Blue)
    app.icons[2] = CreateStatusTrayIcon(RGB(99, 102, 241));  // OledDimmer (Indigo)
    app.icons[3] = CreateStatusTrayIcon(RGB(100, 116, 139)); // OledBlackout (Slate)
    app.icons[4] = CreateStatusTrayIcon(RGB(71, 85, 105));   // MonitorSleep (Dark Slate)
    app.icons[5] = CreateStatusTrayIcon(RGB(245, 158, 11));  // Paused (Amber)

    app.scanner = std::make_unique<ScannerClient>(GetExeDirectory() + L"\\OledPresenceScanner.exe");
    app.dimmer = std::make_unique<DimmerManager>(hInstance);
    app.blackout = std::make_unique<BlackoutManager>(hInstance, [&app]() {
        if (app.state == GuardState::OledBlackout || app.state == GuardState::MonitorSleep) {
            app.consecutiveAbsent = 0;
            SetGuardState(app, GuardState::Active, L"Bangun oleh input pengguna");
            ScheduleNextTick(app, 1000);
        }
    });

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TrayWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kTrayWindowClass;
    RegisterClassExW(&wc);

    app.hwnd = CreateWindowExW(
        0, kTrayWindowClass, L"OledPresenceGuard", 0,
        0, 0, 1, 1, nullptr, nullptr, hInstance, nullptr);

    app.lastActiveEnteredTick = GetTickCount64();
    UpdateTrayIcon(app);
    TrimWorkingSet();
    ScheduleNextTick(app, 2000);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    for (HICON icon : app.icons) {
        if (icon) DestroyIcon(icon);
    }
    g_app = nullptr;
    CloseHandle(mutex);
    return 0;
}
