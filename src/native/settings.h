#pragma once

#include <string>

struct AppSettings {
    static constexpr int kCurrentSettingsVersion = 5;

    int settingsVersion = kCurrentSettingsVersion;
    std::wstring preferredCameraId;
    std::wstring preferredCameraName;

    int idleBeforeCheckSeconds = 45;
    int pollIntervalIdleSeconds = 8;
    int consecutiveAbsentToBlackout = 2;

    bool enableStage1Blackout = true;
    bool enableStage2MonitorSleep = true;
    int blackoutToMonitorSleepSeconds = 180;
    int pollIntervalBlackoutSeconds = 4;

    bool autoWakeFromSleep = true;
    int pollIntervalSleepSeconds = 7;

    int captureWindowMs = 2500;
    double faceConfidenceThreshold = 0.62;
    double personConfidenceThreshold = 0.72;
    bool enablePersonFallback = false;
    bool skipWhenOtherAppUsesCamera = true;
    int mouseWakeJitterThresholdPx = 5;

    int roiLeftPercent = 15;
    int roiRightPercent = 85;
    int roiTopPercent = 15;
    int roiBottomPercent = 100;

    bool enableGimbalRangeGuard = true;
    bool autoCenterGimbalOnCheck = true;
    double deskCenterPanDeg = 0.0;
    double deskCenterTiltDeg = 0.0;
    double maxPanDeviationDeg = 30.0;
    double maxTiltDeviationDeg = 40.0;

    // Opsi 1: Mic Activity Guard (default OFF)
    bool enableMicActivityGuard = false;
    bool treatMicInUseAsPresent = true;
    int micPeakThresholdPercent = 3;

    // Opsi 2: App Whitelist & Fullscreen Guard (default OFF)
    bool enableAppWhitelistGuard = false;
    bool pauseOnFullscreenApp = true;
    std::wstring whitelistedProcesses = L"obs64, tiktok_live_studio, Streamlabs OBS, vlc, mpv";

    // Opsi 3: OLED Dimmer during Live / Skip (default OFF)
    bool enableLiveDimmer = false;
    int dimmerOpacityPercent = 75;
    int dimmerIdleSeconds = 60;

    void Normalize();
    static std::wstring GetConfigFolderPath();
    static std::wstring GetSettingsFilePath();
    static AppSettings Load();
    bool Save() const;

    static bool IsStartWithWindowsEnabled();
    static void SetStartWithWindows(bool enabled, const std::wstring& trayExePath);
};
