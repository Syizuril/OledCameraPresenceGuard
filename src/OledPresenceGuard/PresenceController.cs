namespace OledPresenceGuard;

public enum GuardState
{
    Active,
    IdleMonitoring,
    OledDimmer,
    OledBlackout,
    MonitorSleep,
    Paused
}

public sealed record StatusSnapshot(
    GuardState State,
    string CameraName,
    string LastCheckSummary,
    DateTimeOffset? PauseUntilUtc,
    int ConsecutiveAbsent,
    int RequiredAbsent);

public sealed class PresenceController : IDisposable
{
    private readonly Control _uiDispatcher;
    private readonly PresenceDetector _detector;
    private readonly BlackoutOverlayManager _overlays;
    private readonly DimmerOverlayManager _dimmer;
    private readonly SemaphoreSlim _cameraLock = new(1, 1);

    private AppSettings _settings;
    private IReadOnlyList<CameraInfo> _cachedCameras = [];
    private CameraInfo? _activeCamera;

    private readonly CancellationTokenSource _cts = new();
    private Task? _loopTask;

    private GuardState _state = GuardState.Active;
    private DateTimeOffset? _pauseUntilUtc;
    private int _consecutiveAbsent;
    private long _nextPollTick;
    private long _stageEnteredTick;
    private long _lastCameraActivityTick;
    private long _lastMicVoiceTick;
    private volatile bool _suspendPollingForPreview;
    private string _lastCheckSummary = "Menunggu idle...";
    private bool _disposed;

    public event Action<StatusSnapshot>? StatusChanged;

    public PresenceController(Control uiDispatcher, AppSettings settings, PresenceDetector detector)
    {
        _uiDispatcher = uiDispatcher;
        _settings = settings.Clone();
        _detector = detector;
        _overlays = new BlackoutOverlayManager(uiDispatcher, () => _settings.MouseWakeJitterThresholdPx);
        _overlays.WakeRequested += OnOverlayWakeRequested;
        _dimmer = new DimmerOverlayManager(uiDispatcher);
    }

    public AppSettings CurrentSettings => _settings.Clone();
    public PresenceDetector Detector => _detector;

    public bool SuspendPollingForPreview
    {
        get => _suspendPollingForPreview;
        set
        {
            _suspendPollingForPreview = value;
            if (!value)
            {
                _lastCameraActivityTick = Environment.TickCount64;
            }
        }
    }

    public async Task WaitForCameraIdleAsync()
    {
        await _cameraLock.WaitAsync();
        _cameraLock.Release();
    }

    public async Task StartAsync()
    {
        await RefreshCamerasAsync();
        NotifyStatusChanged();
        _loopTask = Task.Run(() => RunLoopAsync(_cts.Token));
    }

    public async Task<IReadOnlyList<CameraInfo>> RefreshCamerasAsync()
    {
        try
        {
            _cachedCameras = await CameraService.EnumerateCamerasAsync();
            _activeCamera = CameraService.PickCamera(_cachedCameras, _settings.PreferredCameraId);
        }
        catch
        {
            _cachedCameras = [];
            _activeCamera = null;
        }
        NotifyStatusChanged();
        return _cachedCameras;
    }

    public IReadOnlyList<CameraInfo> GetCachedCameras() => _cachedCameras;
    public CameraInfo? GetActiveCamera() => _activeCamera;

    public void UpdateSettings(AppSettings newSettings)
    {
        _settings = newSettings.Clone();
        _settings.Normalize();
        _activeCamera = CameraService.PickCamera(_cachedCameras, _settings.PreferredCameraId);
        if (!_settings.EnableLiveDimmer && _state == GuardState.OledDimmer)
        {
            _dimmer.HideDimmer();
            SetState(GuardState.IdleMonitoring, "OLED Dimmer dimatikan");
            return;
        }
        NotifyStatusChanged();
    }

    public void PauseIndefinitely()
    {
        _pauseUntilUtc = null;
        _consecutiveAbsent = 0;
        _overlays.HideOverlays();
        _dimmer.HideDimmer();
        SetState(GuardState.Paused, "Dijeda oleh pengguna");
    }

    public void PauseFor(TimeSpan duration)
    {
        _pauseUntilUtc = DateTimeOffset.UtcNow.Add(duration);
        _consecutiveAbsent = 0;
        _overlays.HideOverlays();
        _dimmer.HideDimmer();
        SetState(GuardState.Paused, $"Dijeda {duration.TotalMinutes:0} menit");
    }

    public void Resume()
    {
        _pauseUntilUtc = null;
        _consecutiveAbsent = 0;
        _overlays.HideOverlays();
        _dimmer.HideDimmer();
        SetState(GuardState.Active, "Aktif kembali");
    }

    public void ManualBlackoutNow()
    {
        if (_state == GuardState.Paused)
        {
            _pauseUntilUtc = null;
        }

        _dimmer.HideDimmer();
        _consecutiveAbsent = _settings.ConsecutiveAbsentToBlackout;
        _stageEnteredTick = Environment.TickCount64;

        if (_settings.EnableStage1Blackout)
        {
            _overlays.ShowOverlays();
            _nextPollTick = Environment.TickCount64 + _settings.PollIntervalBlackoutSeconds * 1000L;
            SetState(GuardState.OledBlackout, "Blackout manual diaktifkan");
        }
        else if (_settings.EnableStage2MonitorSleep)
        {
            TriggerMonitorSleepOnUi();
            _nextPollTick = Environment.TickCount64 + _settings.PollIntervalSleepSeconds * 1000L;
            SetState(GuardState.MonitorSleep, "Monitor sleep manual diaktifkan");
        }
    }

    public StatusSnapshot GetSnapshot()
    {
        return new StatusSnapshot(
            _state,
            _activeCamera?.Name ?? "Tidak ada kamera terdeteksi",
            _lastCheckSummary,
            _pauseUntilUtc,
            _consecutiveAbsent,
            _settings.ConsecutiveAbsentToBlackout);
    }

    private void OnOverlayWakeRequested()
    {
        if (_state is GuardState.OledBlackout or GuardState.MonitorSleep)
        {
            _dimmer.HideDimmer();
            _consecutiveAbsent = 0;
            SetState(GuardState.Active, "Bangun oleh input pengguna");
        }
    }

    private async Task RunLoopAsync(CancellationToken ct)
    {
        _lastCameraActivityTick = Environment.TickCount64;

        while (!ct.IsCancellationRequested)
        {
            try
            {
                if (_suspendPollingForPreview)
                {
                    await Task.Delay(300, ct);
                    continue;
                }

                long nowTick = Environment.TickCount64;

                if (_state == GuardState.Paused)
                {
                    if (_pauseUntilUtc.HasValue && DateTimeOffset.UtcNow >= _pauseUntilUtc.Value)
                    {
                        _pauseUntilUtc = null;
                        _consecutiveAbsent = 0;
                        SetState(GuardState.Active, "Jeda selesai — aktif kembali");
                    }
                    await Task.Delay(1000, ct);
                    continue;
                }

                TimeSpan idle = _state == GuardState.Active
                    ? NativeMethods.GetEffectiveIdleDuration(_settings.IdleBeforeCheckSeconds)
                    : NativeMethods.GetEffectiveIdleDuration();

                switch (_state)
                {
                    case GuardState.Active:
                    {
                        if (_settings.EnableMicActivityGuard
                            && idle.TotalSeconds >= Math.Max(5, _settings.IdleBeforeCheckSeconds - 15)
                            && AudioPeakMonitor.TryGetDefaultMicPeak(out float warmPeak)
                            && warmPeak >= _settings.MicPeakThresholdPercent / 100f)
                        {
                            Volatile.Write(ref _lastMicVoiceTick, nowTick);
                        }

                        if (idle.TotalSeconds >= _settings.IdleBeforeCheckSeconds)
                        {
                            if (_activeCamera == null)
                            {
                                await RefreshCamerasAsync();
                            }

                            _consecutiveAbsent = 0;
                            _nextPollTick = 0;
                            SetState(GuardState.IdleMonitoring, "PC idle — mulai evaluasi kehadiran");
                        }
                        else
                        {
                            if (_detector.IsLoaded && (nowTick - _lastCameraActivityTick) >= 60_000)
                            {
                                if (_detector.UnloadSessions())
                                {
                                    GC.Collect(2, GCCollectionMode.Aggressive, blocking: true, compacting: true);
                                    GC.WaitForPendingFinalizers();
                                    GC.Collect(2, GCCollectionMode.Aggressive, blocking: true, compacting: true);
                                    NativeMethods.TrimWorkingSet();
                                }
                            }

                            double remainingMs = Math.Max(0, (_settings.IdleBeforeCheckSeconds - idle.TotalSeconds) * 1000.0);
                            int delayMs = Math.Clamp((int)(remainingMs * 0.5), 1000, 10_000);
                            await Task.Delay(delayMs, ct);
                        }
                        break;
                    }

                    case GuardState.IdleMonitoring:
                    {
                        if (idle.TotalSeconds < 2.0)
                        {
                            _dimmer.HideDimmer();
                            _consecutiveAbsent = 0;
                            SetState(GuardState.Active, "Aktivitas terdeteksi — kamera mati total");
                            break;
                        }

                        if (nowTick >= _nextPollTick)
                        {
                            if (EvaluatePassivePresenceGuards(out string guardReason))
                            {
                                _consecutiveAbsent = 0;
                                if (_settings.EnableLiveDimmer && idle.TotalSeconds >= _settings.DimmerIdleSeconds)
                                {
                                    _dimmer.ShowDimmer(_settings.DimmerOpacityPercent / 100.0);
                                    _stageEnteredTick = nowTick;
                                    _nextPollTick = nowTick + 3000;
                                    SetState(GuardState.OledDimmer, $"OLED Dimmer ({guardReason})");
                                }
                                else
                                {
                                    _dimmer.HideDimmer();
                                    _lastCheckSummary = $"Skip: {guardReason}";
                                    _nextPollTick = nowTick + Math.Min(_settings.PollIntervalIdleSeconds, 5) * 1000L;
                                    NotifyStatusChanged();
                                }
                            }
                            else
                            {
                                _dimmer.HideDimmer();
                                await PollAndHandleIdleMonitoringAsync(ct);
                            }
                        }
                        else
                        {
                            await Task.Delay(400, ct);
                        }
                        break;
                    }

                    case GuardState.OledDimmer:
                    {
                        if (idle.TotalSeconds < 1.2)
                        {
                            _dimmer.HideDimmer();
                            _consecutiveAbsent = 0;
                            SetState(GuardState.Active, "Dimmer nonaktif — aktivitas pengguna");
                            break;
                        }

                        if (!_settings.EnableLiveDimmer)
                        {
                            _dimmer.HideDimmer();
                            _nextPollTick = 0;
                            SetState(GuardState.IdleMonitoring, "OLED Dimmer dinonaktifkan");
                            break;
                        }

                        if (nowTick >= _nextPollTick)
                        {
                            if (EvaluatePassivePresenceGuards(out string guardReason))
                            {
                                _dimmer.ShowDimmer(_settings.DimmerOpacityPercent / 100.0);
                                _lastCheckSummary = $"OLED Dimmer ({guardReason})";
                                _nextPollTick = nowTick + 3000;
                                NotifyStatusChanged();
                            }
                            else
                            {
                                _dimmer.HideDimmer();
                                _nextPollTick = 0;
                                SetState(GuardState.IdleMonitoring, "Mode live/skip selesai — lanjut cek kamera");
                            }
                        }
                        else
                        {
                            await Task.Delay(250, ct);
                        }
                        break;
                    }

                    case GuardState.OledBlackout:
                    {
                        long elapsedInStage = nowTick - _stageEnteredTick;
                        if (elapsedInStage > 1500 && (idle.TotalSeconds < 1.2 || !_overlays.IsVisible))
                        {
                            _overlays.HideOverlays();
                            _consecutiveAbsent = 0;
                            SetState(GuardState.Active, "Bangun oleh input pengguna");
                            break;
                        }

                        if (_settings.EnableStage2MonitorSleep
                            && elapsedInStage >= _settings.BlackoutToMonitorSleepSeconds * 1000L)
                        {
                            _stageEnteredTick = nowTick;
                            TriggerMonitorSleepOnUi();
                            _nextPollTick = nowTick + _settings.PollIntervalSleepSeconds * 1000L;
                            SetState(GuardState.MonitorSleep, "Tahap 2: Sinyal monitor dimatikan");
                            break;
                        }

                        if (nowTick >= _nextPollTick)
                        {
                            await PollAndHandleWakeAsync(isSleepStage: false, ct);
                        }
                        else
                        {
                            await Task.Delay(250, ct);
                        }
                        break;
                    }

                    case GuardState.MonitorSleep:
                    {
                        long elapsedInStage = nowTick - _stageEnteredTick;
                        if (elapsedInStage > 1800 && idle.TotalSeconds < 1.2)
                        {
                            _overlays.HideOverlays();
                            _consecutiveAbsent = 0;
                            SetState(GuardState.Active, "Layar menyala kembali oleh input");
                            break;
                        }

                        if (_settings.AutoWakeFromSleep && elapsedInStage > 1800 && nowTick >= _nextPollTick)
                        {
                            await PollAndHandleWakeAsync(isSleepStage: true, ct);
                        }
                        else
                        {
                            await Task.Delay(350, ct);
                        }
                        break;
                    }
                }
            }
            catch (OperationCanceledException) when (ct.IsCancellationRequested)
            {
                break;
            }
            catch (Exception ex)
            {
                _lastCheckSummary = $"Error loop: {ex.Message}";
                NotifyStatusChanged();
                try { await Task.Delay(2000, ct); } catch { break; }
            }
        }
    }

    private bool EvaluatePassivePresenceGuards(out string reason)
    {
        if (_settings.SkipWhenOtherAppUsesCamera && NativeMethods.IsWebcamInUseByOtherApp())
        {
            reason = "Kamera dipakai app lain";
            return true;
        }

        if (_settings.EnableMicActivityGuard)
        {
            if (_settings.TreatMicInUseAsPresent && NativeMethods.IsMicrophoneInUseByOtherApp())
            {
                reason = "Mikrofon aktif dipakai app lain";
                return true;
            }

            if (AudioPeakMonitor.TryGetDefaultMicPeak(out float peak))
            {
                long now = Environment.TickCount64;
                if (peak >= _settings.MicPeakThresholdPercent / 100f)
                {
                    Volatile.Write(ref _lastMicVoiceTick, now);
                    reason = $"Suara mikrofon ({peak:P0})";
                    return true;
                }

                long lastVoice = Volatile.Read(ref _lastMicVoiceTick);
                if (lastVoice > 0 && (now - lastVoice) <= _settings.IdleBeforeCheckSeconds * 1000L)
                {
                    reason = "Baru ada suara di mikrofon";
                    return true;
                }
            }
        }

        if (_settings.EnableAppWhitelistGuard)
        {
            if (_settings.PauseOnFullscreenApp && NativeMethods.IsFullscreenAppActive())
            {
                reason = "Aplikasi/game fullscreen aktif";
                return true;
            }

            if (NativeMethods.IsAnyWhitelistedProcessRunning(_settings.WhitelistedProcesses))
            {
                reason = "Aplikasi whitelist aktif";
                return true;
            }
        }

        reason = string.Empty;
        return false;
    }

    private async Task PollAndHandleIdleMonitoringAsync(CancellationToken ct)
    {
        CameraInfo? cam = _activeCamera;
        if (cam == null)
        {
            await RefreshCamerasAsync();
            cam = _activeCamera;
            if (cam == null)
            {
                _nextPollTick = Environment.TickCount64 + _settings.PollIntervalIdleSeconds * 1000L;
                _lastCheckSummary = "Kamera tidak ditemukan";
                NotifyStatusChanged();
                return;
            }
        }

        CameraCheckOutcome outcome = await RunCameraCheckSerializedAsync(cam, ct);

        if (NativeMethods.GetEffectiveIdleDuration().TotalSeconds < 2.0)
        {
            _consecutiveAbsent = 0;
            SetState(GuardState.Active, "Aktivitas terdeteksi");
            return;
        }

        long now = Environment.TickCount64;
        if (outcome.SkippedBecauseBusy)
        {
            _consecutiveAbsent = 0;
            _lastCheckSummary = "Kamera dipakai aplikasi lain (skip)";
            _nextPollTick = now + _settings.PollIntervalIdleSeconds * 1000L;
            NotifyStatusChanged();
            return;
        }

        if (!outcome.Success)
        {
            _lastCheckSummary = $"Cek gagal: {outcome.ErrorMessage}";
            _nextPollTick = now + _settings.PollIntervalIdleSeconds * 1000L;
            NotifyStatusChanged();
            return;
        }

        if (outcome.Result.Present)
        {
            _consecutiveAbsent = 0;
            _lastCheckSummary = $"Hadir ({outcome.Result.Source} {outcome.Result.Confidence:P0}, {outcome.Result.InferenceMs:0}ms, Luma {outcome.Result.MeanLuma:0})";
            _nextPollTick = now + _settings.PollIntervalIdleSeconds * 1000L;
            NotifyStatusChanged();
            return;
        }

        _consecutiveAbsent++;
        _lastCheckSummary = outcome.Result.Source == "OutOfMonitorRange"
            ? $"Di luar rentang monitor ({_consecutiveAbsent}/{_settings.ConsecutiveAbsentToBlackout}, Pan {outcome.Gimbal.PanDeg:+0.#;-0.#;0}°)"
            : $"Tidak terdeteksi ({_consecutiveAbsent}/{_settings.ConsecutiveAbsentToBlackout}, Luma {outcome.Result.MeanLuma:0})";

        if (_consecutiveAbsent >= _settings.ConsecutiveAbsentToBlackout)
        {
            _stageEnteredTick = now;
            if (_settings.EnableStage1Blackout)
            {
                _overlays.ShowOverlays();
                _nextPollTick = now + _settings.PollIntervalBlackoutSeconds * 1000L;
                SetState(GuardState.OledBlackout, $"Tahap 1: OLED Blackout ({_lastCheckSummary})");
            }
            else if (_settings.EnableStage2MonitorSleep)
            {
                TriggerMonitorSleepOnUi();
                _nextPollTick = now + _settings.PollIntervalSleepSeconds * 1000L;
                SetState(GuardState.MonitorSleep, $"Tahap 2: Monitor Sleep ({_lastCheckSummary})");
            }
            return;
        }

        _nextPollTick = now + _settings.PollIntervalIdleSeconds * 1000L;
        NotifyStatusChanged();
    }

    private async Task PollAndHandleWakeAsync(bool isSleepStage, CancellationToken ct)
    {
        CameraInfo? cam = _activeCamera;
        long now = Environment.TickCount64;
        int intervalSec = isSleepStage ? _settings.PollIntervalSleepSeconds : _settings.PollIntervalBlackoutSeconds;

        if (cam == null)
        {
            _nextPollTick = now + intervalSec * 1000L;
            return;
        }

        CameraCheckOutcome outcome = await RunCameraCheckSerializedAsync(cam, ct);
        now = Environment.TickCount64;

        if (outcome.SkippedBecauseBusy || (outcome.Success && outcome.Result.Present))
        {
            string reason = outcome.SkippedBecauseBusy
                ? "Kamera dipakai app lain — layar dinyalakan"
                : $"Pengguna kembali ({outcome.Result.Source} {outcome.Result.Confidence:P0}, Luma {outcome.Result.MeanLuma:0})";

            if (isSleepStage)
            {
                NativeMethods.WakeMonitors();
            }

            _overlays.HideOverlays();
            _consecutiveAbsent = 0;
            SetState(GuardState.Active, reason);
            return;
        }

        _lastCheckSummary = !outcome.Success
            ? $"Cek gagal: {outcome.ErrorMessage}"
            : outcome.Result.Source == "OutOfMonitorRange"
                ? $"Gimbal di luar rentang monitor (Pan {outcome.Gimbal.PanDeg:+0.#;-0.#;0}°)"
                : $"Menunggu kembali (Luma {outcome.Result.MeanLuma:0}, {outcome.Result.InferenceMs:0}ms)";
        _nextPollTick = now + intervalSec * 1000L;
        NotifyStatusChanged();
    }

    private async Task<CameraCheckOutcome> RunCameraCheckSerializedAsync(CameraInfo camera, CancellationToken ct)
    {
        await _cameraLock.WaitAsync(ct);
        try
        {
            return await CameraService.CheckPresenceOnceAsync(camera, _detector, _settings, ct);
        }
        finally
        {
            _lastCameraActivityTick = Environment.TickCount64;
            _cameraLock.Release();
            NativeMethods.TrimWorkingSet();
        }
    }

    private void TriggerMonitorSleepOnUi()
    {
        if (_uiDispatcher.IsDisposed) return;

        if (_uiDispatcher.InvokeRequired)
        {
            try { _uiDispatcher.Invoke(() => NativeMethods.TurnOffMonitors(_uiDispatcher.Handle)); } catch { }
        }
        else
        {
            NativeMethods.TurnOffMonitors(_uiDispatcher.Handle);
        }
    }

    private void SetState(GuardState newState, string summary)
    {
        _state = newState;
        _lastCheckSummary = summary;
        NotifyStatusChanged();
    }

    private void NotifyStatusChanged()
    {
        StatusSnapshot snapshot = GetSnapshot();
        StatusChanged?.Invoke(snapshot);
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;

        _cts.Cancel();
        try { _loopTask?.Wait(1500); } catch { }
        _overlays.WakeRequested -= OnOverlayWakeRequested;
        _overlays.Dispose();
        _dimmer.Dispose();
        _cts.Dispose();
        _cameraLock.Dispose();
    }
}
