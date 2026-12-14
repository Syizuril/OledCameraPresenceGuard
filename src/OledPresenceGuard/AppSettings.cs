using System.Text.Json;
using Microsoft.Win32;

namespace OledPresenceGuard;

public sealed class AppSettings
{
    private const int CurrentSettingsVersion = 5;
    private const string RunRegistryPath = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string RunValueName = "OledPresenceGuard";

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNameCaseInsensitive = true
    };

    public int SettingsVersion { get; set; } = CurrentSettingsVersion;

    public string? PreferredCameraId { get; set; }
    public string? PreferredCameraName { get; set; }

    public int IdleBeforeCheckSeconds { get; set; } = 45;
    public int PollIntervalIdleSeconds { get; set; } = 8;
    public int ConsecutiveAbsentToBlackout { get; set; } = 2;

    public bool EnableStage1Blackout { get; set; } = true;
    public bool EnableStage2MonitorSleep { get; set; } = true;
    public int BlackoutToMonitorSleepSeconds { get; set; } = 180;
    public int PollIntervalBlackoutSeconds { get; set; } = 4;

    public bool AutoWakeFromSleep { get; set; } = true;
    public int PollIntervalSleepSeconds { get; set; } = 7;

    public int CaptureWindowMs { get; set; } = 2500;
    public float FaceConfidenceThreshold { get; set; } = 0.62f;
    public float PersonConfidenceThreshold { get; set; } = 0.72f;
    public bool EnablePersonFallback { get; set; } = false;
    public bool SkipWhenOtherAppUsesCamera { get; set; } = true;
    public int MouseWakeJitterThresholdPx { get; set; } = 5;

    // Detection Zone (Region of Interest) in percentage 0..100
    public int RoiLeftPercent { get; set; } = 15;
    public int RoiRightPercent { get; set; } = 85;
    public int RoiTopPercent { get; set; } = 15;
    public int RoiBottomPercent { get; set; } = 100;

    // Gimbal Guard (Insta360 Link 2 Pan/Tilt range)
    public bool EnableGimbalRangeGuard { get; set; } = true;
    public bool AutoCenterGimbalOnCheck { get; set; } = true;
    public double DeskCenterPanDeg { get; set; } = 0.0;
    public double DeskCenterTiltDeg { get; set; } = 0.0;
    public double MaxPanDeviationDeg { get; set; } = 30.0;
    public double MaxTiltDeviationDeg { get; set; } = 40.0;

    // Opsi 1: Mic Activity Guard (default OFF)
    public bool EnableMicActivityGuard { get; set; } = false;
    public bool TreatMicInUseAsPresent { get; set; } = true;
    public int MicPeakThresholdPercent { get; set; } = 3;

    // Opsi 2: App Whitelist & Fullscreen Guard (default OFF)
    public bool EnableAppWhitelistGuard { get; set; } = false;
    public bool PauseOnFullscreenApp { get; set; } = true;
    public string WhitelistedProcesses { get; set; } = "obs64, tiktok_live_studio, Streamlabs OBS, vlc, mpv";

    // Opsi 3: OLED Dimmer during Live / Skip (default OFF)
    public bool EnableLiveDimmer { get; set; } = false;
    public int DimmerOpacityPercent { get; set; } = 75;
    public int DimmerIdleSeconds { get; set; } = 60;

    public static string ConfigFolderPath =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "OledPresenceGuard");

    public static string SettingsFilePath =>
        Path.Combine(ConfigFolderPath, "settings.json");

    public void Normalize()
    {
        SettingsVersion = CurrentSettingsVersion;
        IdleBeforeCheckSeconds = Math.Clamp(IdleBeforeCheckSeconds, 5, 3600);
        PollIntervalIdleSeconds = Math.Clamp(PollIntervalIdleSeconds, 2, 120);
        ConsecutiveAbsentToBlackout = Math.Clamp(ConsecutiveAbsentToBlackout, 1, 20);
        BlackoutToMonitorSleepSeconds = Math.Clamp(BlackoutToMonitorSleepSeconds, 10, 7200);
        PollIntervalBlackoutSeconds = Math.Clamp(PollIntervalBlackoutSeconds, 2, 60);
        PollIntervalSleepSeconds = Math.Clamp(PollIntervalSleepSeconds, 3, 120);
        CaptureWindowMs = Math.Clamp(CaptureWindowMs, 800, 6000);
        FaceConfidenceThreshold = Math.Clamp(FaceConfidenceThreshold, 0.25f, 0.95f);
        PersonConfidenceThreshold = Math.Clamp(PersonConfidenceThreshold, 0.25f, 0.90f);
        MouseWakeJitterThresholdPx = Math.Clamp(MouseWakeJitterThresholdPx, 1, 50);

        RoiLeftPercent = Math.Clamp(RoiLeftPercent, 0, 90);
        RoiRightPercent = Math.Clamp(RoiRightPercent, 10, 100);
        if (RoiRightPercent < RoiLeftPercent + 10)
        {
            RoiRightPercent = Math.Min(100, RoiLeftPercent + 10);
            if (RoiRightPercent - RoiLeftPercent < 10)
            {
                RoiLeftPercent = Math.Max(0, RoiRightPercent - 10);
            }
        }

        RoiTopPercent = Math.Clamp(RoiTopPercent, 0, 90);
        RoiBottomPercent = Math.Clamp(RoiBottomPercent, 10, 100);
        if (RoiBottomPercent < RoiTopPercent + 10)
        {
            RoiBottomPercent = Math.Min(100, RoiTopPercent + 10);
            if (RoiBottomPercent - RoiTopPercent < 10)
            {
                RoiTopPercent = Math.Max(0, RoiBottomPercent - 10);
            }
        }

        DeskCenterPanDeg = Math.Clamp(DeskCenterPanDeg, -180.0, 180.0);
        DeskCenterTiltDeg = Math.Clamp(DeskCenterTiltDeg, -120.0, 120.0);
        MaxPanDeviationDeg = Math.Clamp(MaxPanDeviationDeg, 5.0, 175.0);
        MaxTiltDeviationDeg = Math.Clamp(MaxTiltDeviationDeg, 5.0, 120.0);

        MicPeakThresholdPercent = Math.Clamp(MicPeakThresholdPercent, 1, 50);
        WhitelistedProcesses ??= string.Empty;
        DimmerOpacityPercent = Math.Clamp(DimmerOpacityPercent, 30, 92);
        DimmerIdleSeconds = Math.Clamp(DimmerIdleSeconds, 10, 3600);

        if (!EnableStage1Blackout && !EnableStage2MonitorSleep)
        {
            EnableStage1Blackout = true;
        }
    }

    public AppSettings Clone()
    {
        return new AppSettings
        {
            SettingsVersion = SettingsVersion,
            PreferredCameraId = PreferredCameraId,
            PreferredCameraName = PreferredCameraName,
            IdleBeforeCheckSeconds = IdleBeforeCheckSeconds,
            PollIntervalIdleSeconds = PollIntervalIdleSeconds,
            ConsecutiveAbsentToBlackout = ConsecutiveAbsentToBlackout,
            EnableStage1Blackout = EnableStage1Blackout,
            EnableStage2MonitorSleep = EnableStage2MonitorSleep,
            BlackoutToMonitorSleepSeconds = BlackoutToMonitorSleepSeconds,
            PollIntervalBlackoutSeconds = PollIntervalBlackoutSeconds,
            AutoWakeFromSleep = AutoWakeFromSleep,
            PollIntervalSleepSeconds = PollIntervalSleepSeconds,
            CaptureWindowMs = CaptureWindowMs,
            FaceConfidenceThreshold = FaceConfidenceThreshold,
            PersonConfidenceThreshold = PersonConfidenceThreshold,
            EnablePersonFallback = EnablePersonFallback,
            SkipWhenOtherAppUsesCamera = SkipWhenOtherAppUsesCamera,
            MouseWakeJitterThresholdPx = MouseWakeJitterThresholdPx,
            RoiLeftPercent = RoiLeftPercent,
            RoiRightPercent = RoiRightPercent,
            RoiTopPercent = RoiTopPercent,
            RoiBottomPercent = RoiBottomPercent,
            EnableGimbalRangeGuard = EnableGimbalRangeGuard,
            AutoCenterGimbalOnCheck = AutoCenterGimbalOnCheck,
            DeskCenterPanDeg = DeskCenterPanDeg,
            DeskCenterTiltDeg = DeskCenterTiltDeg,
            MaxPanDeviationDeg = MaxPanDeviationDeg,
            MaxTiltDeviationDeg = MaxTiltDeviationDeg,
            EnableMicActivityGuard = EnableMicActivityGuard,
            TreatMicInUseAsPresent = TreatMicInUseAsPresent,
            MicPeakThresholdPercent = MicPeakThresholdPercent,
            EnableAppWhitelistGuard = EnableAppWhitelistGuard,
            PauseOnFullscreenApp = PauseOnFullscreenApp,
            WhitelistedProcesses = WhitelistedProcesses,
            EnableLiveDimmer = EnableLiveDimmer,
            DimmerOpacityPercent = DimmerOpacityPercent,
            DimmerIdleSeconds = DimmerIdleSeconds
        };
    }

    public static AppSettings Load()
    {
        try
        {
            if (File.Exists(SettingsFilePath))
            {
                string json = File.ReadAllText(SettingsFilePath);
                int fileVersion = 1;
                using (JsonDocument doc = JsonDocument.Parse(json))
                {
                    if (doc.RootElement.TryGetProperty("SettingsVersion", out JsonElement verEl)
                        && verEl.ValueKind == JsonValueKind.Number
                        && verEl.TryGetInt32(out int parsedVer))
                    {
                        fileVersion = parsedVer;
                    }
                }

                var loaded = JsonSerializer.Deserialize<AppSettings>(json, JsonOptions);
                if (loaded != null)
                {
                    if (fileVersion < CurrentSettingsVersion)
                    {
                        if (fileVersion < 4)
                        {
                            loaded.EnablePersonFallback = false;
                            loaded.FaceConfidenceThreshold = 0.62f;
                            loaded.PersonConfidenceThreshold = 0.72f;
                        }

                        loaded.MaxPanDeviationDeg = Math.Max(loaded.MaxPanDeviationDeg, 30.0);
                        loaded.MaxTiltDeviationDeg = Math.Max(loaded.MaxTiltDeviationDeg, 40.0);
                        loaded.EnableMicActivityGuard = false;
                        loaded.EnableAppWhitelistGuard = false;
                        loaded.EnableLiveDimmer = false;
                        loaded.SettingsVersion = CurrentSettingsVersion;
                        loaded.Normalize();
                        loaded.Save();
                    }
                    else
                    {
                        loaded.Normalize();
                    }
                    return loaded;
                }
            }
        }
        catch
        {
            // Fall back to defaults on corrupt or unreadable config.
        }

        var defaults = new AppSettings();
        defaults.Normalize();
        return defaults;
    }

    public void Save()
    {
        Normalize();
        Directory.CreateDirectory(ConfigFolderPath);
        string json = JsonSerializer.Serialize(this, JsonOptions);
        File.WriteAllText(SettingsFilePath, json);
    }

    public static bool IsStartWithWindowsEnabled()
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunRegistryPath, writable: false);
            object? value = key?.GetValue(RunValueName);
            return value is string s && !string.IsNullOrWhiteSpace(s);
        }
        catch
        {
            return false;
        }
    }

    public static void SetStartWithWindows(bool enabled)
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunRegistryPath, writable: true)
                ?? Registry.CurrentUser.CreateSubKey(RunRegistryPath, writable: true);
            if (key == null)
            {
                return;
            }

            if (enabled)
            {
                string parentExe = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "OledPresenceGuard.exe"));
                string? exePath = File.Exists(parentExe) ? parentExe : Environment.ProcessPath;
                if (!string.IsNullOrWhiteSpace(exePath))
                {
                    key.SetValue(RunValueName, $"\"{exePath}\"");
                }
            }
            else
            {
                key.DeleteValue(RunValueName, throwOnMissingValue: false);
            }
        }
        catch
        {
            // Ignore registry permission issues gracefully.
        }
    }
}
