using System.Diagnostics;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text;
using Windows.Devices.Enumeration;
using Windows.Graphics.Imaging;
using Windows.Media.Capture;
using Windows.Media.Capture.Frames;
using Windows.Media.Devices;
using Windows.Media.MediaProperties;
using Windows.Storage.Streams;

namespace OledPresenceGuard;

public sealed record CameraInfo(string Id, string Name);

public sealed record GimbalInfo(
    bool Supported,
    double PanDeg,
    double TiltDeg,
    double PanMinDeg,
    double PanMaxDeg,
    double TiltMinDeg,
    double TiltMaxDeg,
    bool UsesArcSeconds,
    bool WithinMonitorRange)
{
    public static GimbalInfo Unsupported() =>
        new(false, 0, 0, 0, 0, 0, 0, false, true);
}

public sealed record CameraCheckOutcome(
    bool Success,
    bool SkippedBecauseBusy,
    DetectionResult Result,
    string FormatDescription,
    GimbalInfo Gimbal,
    string? ErrorMessage = null)
{
    public static CameraCheckOutcome BusySkipped() =>
        new(true, true, new DetectionResult(true, "BusySkipped", 1f, null, 0, 0), "Skipped (Camera in use)", GimbalInfo.Unsupported());

    public static CameraCheckOutcome Failed(string error) =>
        new(false, false, DetectionResult.Absent(0, 0), "Error", GimbalInfo.Unsupported(), error);
}

public static class CameraService
{
    public static async Task<IReadOnlyList<CameraInfo>> EnumerateCamerasAsync()
    {
        DeviceInformationCollection devices = await DeviceInformation.FindAllAsync(DeviceClass.VideoCapture);
        var list = new List<CameraInfo>(devices.Count);
        foreach (DeviceInformation dev in devices)
        {
            list.Add(new CameraInfo(dev.Id, string.IsNullOrWhiteSpace(dev.Name) ? dev.Id : dev.Name));
        }
        return list;
    }

    public static CameraInfo? PickCamera(IReadOnlyList<CameraInfo> cameras, string? preferredId)
    {
        if (cameras.Count == 0)
        {
            return null;
        }

        if (!string.IsNullOrWhiteSpace(preferredId))
        {
            CameraInfo? exact = cameras.FirstOrDefault(c => string.Equals(c.Id, preferredId, StringComparison.OrdinalIgnoreCase));
            if (exact != null)
            {
                return exact;
            }
        }

        CameraInfo? link2 = cameras.FirstOrDefault(c => c.Name.Contains("Insta360 Link 2", StringComparison.OrdinalIgnoreCase));
        if (link2 != null)
        {
            return link2;
        }

        CameraInfo? insta = cameras.FirstOrDefault(c => c.Name.Contains("Insta360", StringComparison.OrdinalIgnoreCase));
        return insta ?? cameras[0];
    }

    public static async Task<CameraCheckOutcome> CheckPresenceOnceAsync(
        CameraInfo camera,
        PresenceDetector detector,
        AppSettings settings,
        CancellationToken ct)
    {
        if (settings.SkipWhenOtherAppUsesCamera && NativeMethods.IsWebcamInUseByOtherApp())
        {
            return CameraCheckOutcome.BusySkipped();
        }

        MediaCapture? capture = null;
        MediaFrameReader? reader = null;
        SemaphoreSlim? frameGate = null;
        string formatDesc = "Unknown";

        try
        {
            capture = new MediaCapture();
            var initSettings = new MediaCaptureInitializationSettings
            {
                VideoDeviceId = camera.Id,
                StreamingCaptureMode = StreamingCaptureMode.Video,
                MemoryPreference = MediaCaptureMemoryPreference.Cpu,
                SharingMode = MediaCaptureSharingMode.ExclusiveControl
            };

            await capture.InitializeAsync(initSettings);

            (MediaFrameSource? colorSource, MediaFrameFormat? bestFormat) = SelectLowestResolutionColorSource(capture);
            if (colorSource == null)
            {
                return CameraCheckOutcome.Failed("Tidak ada color video stream pada kamera.");
            }

            if (bestFormat != null)
            {
                try
                {
                    await colorSource.SetFormatAsync(bestFormat);
                }
                catch
                {
                    // Fall back to current camera format if SetFormatAsync is rejected.
                }
            }

            MediaFrameFormat activeFormat = colorSource.CurrentFormat;
            uint fw = activeFormat.VideoFormat?.Width ?? 0;
            uint fh = activeFormat.VideoFormat?.Height ?? 0;
            double fps = GetFps(activeFormat);
            formatDesc = $"{fw}x{fh} @ {fps:0.#}fps ({activeFormat.Subtype})";

            reader = await CreateReaderAsync(capture, colorSource);

            DetectionOptions detectOptions = DetectionOptions.FromSettings(settings);
            byte[]? pixelBuffer = null;
            Windows.Storage.Streams.Buffer? winrtBuffer = null;
            frameGate = new SemaphoreSlim(0, 1);
            var latestLock = new object();
            DetectionResult lastResult = DetectionResult.Absent(0, 0);
            bool hasAnyFrame = false;
            int framesEvaluated = 0;
            bool evaluationEnabled = false;

            var swWindow = new Stopwatch();
            long lastInferMs = -1000;

            void OnFrameArrived(MediaFrameReader sender, MediaFrameArrivedEventArgs args)
            {
                if (!Volatile.Read(ref evaluationEnabled))
                {
                    return;
                }

                using MediaFrameReference? frameRef = sender.TryAcquireLatestFrame();
                using SoftwareBitmap? rawBmp = frameRef?.VideoMediaFrame?.SoftwareBitmap;
                if (rawBmp == null)
                {
                    return;
                }

                long nowMs = swWindow.ElapsedMilliseconds;
                if (nowMs - lastInferMs < 180)
                {
                    return;
                }

                if (!TryCopyAsBgra8(rawBmp, ref pixelBuffer, ref winrtBuffer, out int w, out int h))
                {
                    return;
                }

                double luma = PresenceDetector.ComputeMeanLuma(pixelBuffer!, w, h, w * 4);
                if (luma < 5.0 && nowMs < 1100)
                {
                    return;
                }

                lastInferMs = nowMs;
                DetectionResult res = detector.DetectFromBgra32(pixelBuffer!, w, h, w * 4, detectOptions);

                lock (latestLock)
                {
                    hasAnyFrame = true;
                    framesEvaluated++;
                    lastResult = res;
                }

                if (res.Present || framesEvaluated >= 5)
                {
                    try { frameGate.Release(); } catch (SemaphoreFullException) { }
                }
            }

            reader.FrameArrived += OnFrameArrived;
            MediaFrameReaderStartStatus startStatus = await reader.StartAsync();
            if (startStatus != MediaFrameReaderStartStatus.Success)
            {
                return CameraCheckOutcome.Failed($"Gagal memulai MediaFrameReader: {startStatus}");
            }

            // Recenter & settle gimbal AFTER stream starts so firmware wake-up restore cannot override it.
            GimbalInfo gimbal = await RecenterAndSettleGimbalAsync(capture, settings, ct);
            if (gimbal.Supported && settings.EnableGimbalRangeGuard && !gimbal.WithinMonitorRange)
            {
                reader.FrameArrived -= OnFrameArrived;
                return new CameraCheckOutcome(
                    true,
                    false,
                    DetectionResult.Absent(0, 0, "OutOfMonitorRange"),
                    formatDesc,
                    gimbal);
            }

            swWindow.Restart();
            Volatile.Write(ref evaluationEnabled, true);

            try
            {
                await frameGate.WaitAsync(settings.CaptureWindowMs, ct);
            }
            catch (OperationCanceledException) when (!ct.IsCancellationRequested)
            {
                // Window timeout reached cleanly.
            }
            finally
            {
                reader.FrameArrived -= OnFrameArrived;
            }

            DetectionResult finalResult;
            bool gotFrame;
            lock (latestLock)
            {
                gotFrame = hasAnyFrame;
                finalResult = lastResult;
            }

            if (!gotFrame)
            {
                return CameraCheckOutcome.Failed("Kamera tidak mengirim frame dalam batas waktu warmup.");
            }

            gimbal = TryReadGimbal(capture, settings);
            if (gimbal.Supported && settings.EnableGimbalRangeGuard && !gimbal.WithinMonitorRange)
            {
                finalResult = DetectionResult.Absent(finalResult.InferenceMs, finalResult.MeanLuma, "OutOfMonitorRange");
            }

            return new CameraCheckOutcome(true, false, finalResult, formatDesc, gimbal);
        }
        catch (UnauthorizedAccessException)
        {
            return CameraCheckOutcome.Failed("Akses kamera ditolak oleh Windows Privacy Settings.");
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            return CameraCheckOutcome.Failed(ex.Message);
        }
        finally
        {
            if (reader != null)
            {
                try { await reader.StopAsync(); } catch { }
                reader.Dispose();
            }
            frameGate?.Dispose();
            capture?.Dispose();
        }
    }

    internal static async Task<GimbalInfo> RecenterAndSettleGimbalAsync(
        MediaCapture capture,
        AppSettings settings,
        CancellationToken ct)
    {
        GimbalInfo gimbal = TryReadGimbal(capture, settings);
        if (!gimbal.Supported || !settings.AutoCenterGimbalOnCheck)
        {
            return gimbal;
        }

        // Wait briefly for Insta360 Link 2 firmware wake-up / last-position restore to run first
        await Task.Delay(250, ct);

        int consecutiveSettled = 0;
        bool initialCommandIssued = false;

        for (int elapsed = 0; elapsed <= 1350; elapsed += 150)
        {
            gimbal = TryReadGimbal(capture, settings);
            bool settled = Math.Abs(gimbal.PanDeg - settings.DeskCenterPanDeg) <= 4.0
                && Math.Abs(gimbal.TiltDeg - settings.DeskCenterTiltDeg) <= 4.0;

            if (settled)
            {
                consecutiveSettled++;
                if (consecutiveSettled >= 2)
                {
                    break;
                }
            }
            else
            {
                consecutiveSettled = 0;
                if (!initialCommandIssued || elapsed == 450 || elapsed == 900)
                {
                    TrySetGimbal(capture, settings.DeskCenterPanDeg, settings.DeskCenterTiltDeg);
                    initialCommandIssued = true;
                }
            }

            await Task.Delay(150, ct);
        }

        return TryReadGimbal(capture, settings);
    }

    internal static async Task<GimbalInfo> SimulateDriftedGimbalForTestAsync(
        CameraInfo camera,
        double panDeg,
        double tiltDeg,
        CancellationToken ct)
    {
        MediaCapture? capture = null;
        MediaFrameReader? reader = null;
        try
        {
            capture = new MediaCapture();
            await capture.InitializeAsync(new MediaCaptureInitializationSettings
            {
                VideoDeviceId = camera.Id,
                StreamingCaptureMode = StreamingCaptureMode.Video,
                MemoryPreference = MediaCaptureMemoryPreference.Cpu,
                SharingMode = MediaCaptureSharingMode.ExclusiveControl
            });

            (MediaFrameSource? colorSource, _) = SelectLowestResolutionColorSource(capture);
            if (colorSource != null)
            {
                reader = await CreateReaderAsync(capture, colorSource);
                await reader.StartAsync();
            }

            await Task.Delay(250, ct);
            TrySetGimbal(capture, panDeg, tiltDeg);
            await Task.Delay(800, ct);
            return TryReadGimbal(capture, new AppSettings());
        }
        finally
        {
            if (reader != null)
            {
                try { await reader.StopAsync(); } catch { }
                reader.Dispose();
            }
            capture?.Dispose();
        }
    }

    public static async Task<string> ProbeUvcCapabilitiesAsync(CameraInfo camera)
    {
        var sb = new StringBuilder();
        MediaCapture? capture = null;
        try
        {
            capture = new MediaCapture();
            await capture.InitializeAsync(new MediaCaptureInitializationSettings
            {
                VideoDeviceId = camera.Id,
                StreamingCaptureMode = StreamingCaptureMode.Video,
                MemoryPreference = MediaCaptureMemoryPreference.Cpu,
                SharingMode = MediaCaptureSharingMode.ExclusiveControl
            });

            AppendControl(sb, "Pan", capture.VideoDeviceController.Pan);
            AppendControl(sb, "Tilt", capture.VideoDeviceController.Tilt);
            AppendControl(sb, "Zoom", capture.VideoDeviceController.Zoom);

            GimbalInfo gimbal = TryReadGimbal(capture, new AppSettings());
            sb.AppendLine($"  [Converted] Supported={gimbal.Supported}, UsesArcSeconds={gimbal.UsesArcSeconds}, Pan={gimbal.PanDeg:F2} deg (range {gimbal.PanMinDeg:F1}..{gimbal.PanMaxDeg:F1}), Tilt={gimbal.TiltDeg:F2} deg (range {gimbal.TiltMinDeg:F1}..{gimbal.TiltMaxDeg:F1})");
        }
        catch (Exception ex)
        {
            sb.AppendLine($"  [Probe Error] {ex.Message}");
        }
        finally
        {
            capture?.Dispose();
        }

        return sb.ToString().TrimEnd();
    }

    private static void AppendControl(StringBuilder sb, string name, MediaDeviceControl control)
    {
        MediaDeviceControlCapabilities cap = control.Capabilities;
        if (!cap.Supported)
        {
            sb.AppendLine($"  - {name}: Supported=False");
            return;
        }

        bool ok = control.TryGetValue(out double cur);
        sb.AppendLine($"  - {name}: Supported=True, Min={cap.Min}, Max={cap.Max}, Step={cap.Step}, Default={cap.Default}, Current={(ok ? cur.ToString("F2") : "N/A")}");
    }

    internal static GimbalInfo TryReadGimbal(MediaCapture capture, AppSettings settings)
    {
        try
        {
            MediaDeviceControl panCtrl = capture.VideoDeviceController.Pan;
            MediaDeviceControl tiltCtrl = capture.VideoDeviceController.Tilt;
            if (!panCtrl.Capabilities.Supported || !tiltCtrl.Capabilities.Supported)
            {
                return GimbalInfo.Unsupported();
            }

            if (!panCtrl.TryGetValue(out double rawPan) || !tiltCtrl.TryGetValue(out double rawTilt))
            {
                return GimbalInfo.Unsupported();
            }

            MediaDeviceControlCapabilities panCap = panCtrl.Capabilities;
            MediaDeviceControlCapabilities tiltCap = tiltCtrl.Capabilities;

            bool panArcSec = Math.Max(Math.Abs(panCap.Min), Math.Abs(panCap.Max)) > 1000.0;
            bool tiltArcSec = Math.Max(Math.Abs(tiltCap.Min), Math.Abs(tiltCap.Max)) > 1000.0;
            bool usesArcSec = panArcSec || tiltArcSec;

            double panScale = panArcSec ? 3600.0 : 1.0;
            double tiltScale = tiltArcSec ? 3600.0 : 1.0;

            double panDeg = rawPan / panScale;
            double tiltDeg = rawTilt / tiltScale;

            bool withinRange = Math.Abs(panDeg - settings.DeskCenterPanDeg) <= settings.MaxPanDeviationDeg
                && Math.Abs(tiltDeg - settings.DeskCenterTiltDeg) <= settings.MaxTiltDeviationDeg;

            return new GimbalInfo(
                Supported: true,
                PanDeg: panDeg,
                TiltDeg: tiltDeg,
                PanMinDeg: panCap.Min / panScale,
                PanMaxDeg: panCap.Max / panScale,
                TiltMinDeg: tiltCap.Min / tiltScale,
                TiltMaxDeg: tiltCap.Max / tiltScale,
                UsesArcSeconds: usesArcSec,
                WithinMonitorRange: withinRange);
        }
        catch
        {
            return GimbalInfo.Unsupported();
        }
    }

    internal static bool TrySetGimbal(MediaCapture capture, double panDeg, double tiltDeg)
    {
        try
        {
            MediaDeviceControl panCtrl = capture.VideoDeviceController.Pan;
            MediaDeviceControl tiltCtrl = capture.VideoDeviceController.Tilt;
            if (!panCtrl.Capabilities.Supported || !tiltCtrl.Capabilities.Supported)
            {
                return false;
            }

            bool okPan = SetAxisDegrees(panCtrl, panDeg);
            bool okTilt = SetAxisDegrees(tiltCtrl, tiltDeg);
            return okPan || okTilt;
        }
        catch
        {
            return false;
        }
    }

    private static bool SetAxisDegrees(MediaDeviceControl control, double targetDeg)
    {
        MediaDeviceControlCapabilities cap = control.Capabilities;
        bool usesArcSec = Math.Max(Math.Abs(cap.Min), Math.Abs(cap.Max)) > 1000.0;
        double raw = usesArcSec ? targetDeg * 3600.0 : targetDeg;
        raw = Math.Clamp(raw, cap.Min, cap.Max);
        if (cap.Step > 0)
        {
            raw = Math.Round((raw - cap.Min) / cap.Step) * cap.Step + cap.Min;
            raw = Math.Clamp(raw, cap.Min, cap.Max);
        }
        return control.TrySetValue(raw);
    }

    public static async Task<LiveCameraPreviewSession> StartLivePreviewAsync(
        CameraInfo camera,
        PresenceDetector detector,
        AppSettings settings,
        Action<Bitmap, DetectionResult, string, GimbalInfo> onFrame,
        Action<string> onError)
    {
        var session = new LiveCameraPreviewSession(camera, detector, settings, onFrame, onError);
        await session.StartAsync();
        return session;
    }

    internal static (MediaFrameSource? Source, MediaFrameFormat? BestFormat) SelectLowestResolutionColorSource(MediaCapture capture)
    {
        MediaFrameSource? bestSource = null;
        MediaFrameFormat? bestFormat = null;
        long bestPixelCount = long.MaxValue;
        double bestFps = double.MaxValue;

        var candidateSources = capture.FrameSources.Values
            .Where(s => s.Info.SourceKind == MediaFrameSourceKind.Color)
            .OrderBy(s => s.Info.MediaStreamType == MediaStreamType.VideoPreview ? 0 : 1);

        foreach (MediaFrameSource source in candidateSources)
        {
            foreach (MediaFrameFormat fmt in source.SupportedFormats)
            {
                if (fmt.VideoFormat == null)
                {
                    continue;
                }

                uint w = fmt.VideoFormat.Width;
                uint h = fmt.VideoFormat.Height;
                double fps = GetFps(fmt);
                if (w < 320 || h < 180 || fps <= 0 || fps > 35)
                {
                    continue;
                }

                long pixels = (long)w * h;
                if (pixels < bestPixelCount || (pixels == bestPixelCount && fps < bestFps))
                {
                    bestPixelCount = pixels;
                    bestFps = fps;
                    bestSource = source;
                    bestFormat = fmt;
                }
            }

            if (bestSource != null)
            {
                break;
            }
        }

        if (bestSource == null)
        {
            bestSource = candidateSources.FirstOrDefault();
        }

        return (bestSource, bestFormat);
    }

    internal static async Task<MediaFrameReader> CreateReaderAsync(MediaCapture capture, MediaFrameSource source)
    {
        try
        {
            return await capture.CreateFrameReaderAsync(source, MediaEncodingSubtypes.Bgra8);
        }
        catch
        {
            return await capture.CreateFrameReaderAsync(source);
        }
    }

    internal static bool TryCopyAsBgra8(
        SoftwareBitmap rawBitmap,
        ref byte[]? reusableBuffer,
        ref Windows.Storage.Streams.Buffer? reusableWinrtBuffer,
        out int width,
        out int height)
    {
        width = rawBitmap.PixelWidth;
        height = rawBitmap.PixelHeight;
        if (width <= 0 || height <= 0)
        {
            return false;
        }

        SoftwareBitmap? converted = null;
        try
        {
            SoftwareBitmap sourceBmp = rawBitmap;
            if (rawBitmap.BitmapPixelFormat != BitmapPixelFormat.Bgra8 || rawBitmap.BitmapAlphaMode == BitmapAlphaMode.Premultiplied)
            {
                converted = SoftwareBitmap.Convert(rawBitmap, BitmapPixelFormat.Bgra8, BitmapAlphaMode.Ignore);
                sourceBmp = converted;
            }

            int byteCount = width * height * 4;
            if (reusableBuffer == null || reusableBuffer.Length != byteCount)
            {
                reusableBuffer = new byte[byteCount];
            }

            if (reusableWinrtBuffer == null || reusableWinrtBuffer.Capacity < (uint)byteCount)
            {
                reusableWinrtBuffer = new Windows.Storage.Streams.Buffer((uint)byteCount);
            }

            sourceBmp.CopyToBuffer(reusableWinrtBuffer);
            using DataReader reader = DataReader.FromBuffer(reusableWinrtBuffer);
            reader.ReadBytes(reusableBuffer);
            return true;
        }
        catch
        {
            return false;
        }
        finally
        {
            converted?.Dispose();
        }
    }

    internal static double GetFps(MediaFrameFormat fmt)
    {
        var rate = fmt.FrameRate;
        if (rate == null || rate.Denominator == 0)
        {
            return 0;
        }
        return (double)rate.Numerator / rate.Denominator;
    }
}

public sealed class LiveCameraPreviewSession : IAsyncDisposable
{
    private readonly CameraInfo _camera;
    private readonly PresenceDetector _detector;
    private AppSettings _settings;
    private readonly Action<Bitmap, DetectionResult, string, GimbalInfo> _onFrame;
    private readonly Action<string> _onError;

    private MediaCapture? _capture;
    private MediaFrameReader? _reader;
    private string _formatDescription = "";
    private byte[]? _pixelBuffer;
    private Windows.Storage.Streams.Buffer? _winrtBuffer;
    private long _lastProcessTick;
    private int _processingFlag;
    private bool _disposed;

    internal LiveCameraPreviewSession(
        CameraInfo camera,
        PresenceDetector detector,
        AppSettings settings,
        Action<Bitmap, DetectionResult, string, GimbalInfo> onFrame,
        Action<string> onError)
    {
        _camera = camera;
        _detector = detector;
        _settings = settings.Clone();
        _onFrame = onFrame;
        _onError = onError;
    }

    public void UpdateSettings(AppSettings settings)
    {
        Volatile.Write(ref _settings, settings.Clone());
    }

    public bool TryGetGimbalInfo(out GimbalInfo info)
    {
        MediaCapture? cap = _capture;
        if (cap == null || _disposed)
        {
            info = GimbalInfo.Unsupported();
            return false;
        }

        info = CameraService.TryReadGimbal(cap, Volatile.Read(ref _settings));
        return info.Supported;
    }

    public bool TryRecenterGimbal(double panDeg, double tiltDeg)
    {
        MediaCapture? cap = _capture;
        if (cap == null || _disposed)
        {
            return false;
        }

        return CameraService.TrySetGimbal(cap, panDeg, tiltDeg);
    }

    public async Task StartAsync()
    {
        try
        {
            _capture = new MediaCapture();
            await _capture.InitializeAsync(new MediaCaptureInitializationSettings
            {
                VideoDeviceId = _camera.Id,
                StreamingCaptureMode = StreamingCaptureMode.Video,
                MemoryPreference = MediaCaptureMemoryPreference.Cpu,
                SharingMode = MediaCaptureSharingMode.ExclusiveControl
            });

            (MediaFrameSource? colorSource, MediaFrameFormat? bestFormat) = CameraService.SelectLowestResolutionColorSource(_capture);
            if (colorSource == null)
            {
                _onError("Kamera tidak memiliki color video stream.");
                return;
            }

            if (bestFormat != null)
            {
                try { await colorSource.SetFormatAsync(bestFormat); } catch { }
            }

            MediaFrameFormat activeFormat = colorSource.CurrentFormat;
            _formatDescription = $"{activeFormat.VideoFormat?.Width}x{activeFormat.VideoFormat?.Height} @ {CameraService.GetFps(activeFormat):0.#}fps ({activeFormat.Subtype})";

            _reader = await CameraService.CreateReaderAsync(_capture, colorSource);
            _reader.FrameArrived += OnFrameArrived;
            MediaFrameReaderStartStatus status = await _reader.StartAsync();
            if (status != MediaFrameReaderStartStatus.Success)
            {
                _onError($"Gagal memulai kamera preview: {status}");
            }
            else if (Volatile.Read(ref _settings).AutoCenterGimbalOnCheck &&
                     !NativeMethods.IsAnyWhitelistedProcessRunning("Insta360 Link Controller"))
            {
                _ = Task.Run(async () =>
                {
                    try
                    {
                        await Task.Delay(300);
                        if (_disposed || _capture == null) return;
                        AppSettings s = Volatile.Read(ref _settings);
                        GimbalInfo g = CameraService.TryReadGimbal(_capture, s);
                        if (g.Supported && !g.WithinMonitorRange)
                        {
                            CameraService.TrySetGimbal(_capture, s.DeskCenterPanDeg, s.DeskCenterTiltDeg);
                        }
                    }
                    catch { }
                });
            }
        }
        catch (Exception ex)
        {
            _onError(ex.Message);
        }
    }

    private void OnFrameArrived(MediaFrameReader sender, MediaFrameArrivedEventArgs args)
    {
        if (_disposed || _capture == null) return;

        long now = Environment.TickCount64;
        if (now - Volatile.Read(ref _lastProcessTick) < 90)
        {
            return;
        }

        if (Interlocked.CompareExchange(ref _processingFlag, 1, 0) != 0)
        {
            return;
        }

        try
        {
            using MediaFrameReference? frameRef = sender.TryAcquireLatestFrame();
            using SoftwareBitmap? rawBmp = frameRef?.VideoMediaFrame?.SoftwareBitmap;
            if (rawBmp == null)
            {
                return;
            }

            if (!CameraService.TryCopyAsBgra8(rawBmp, ref _pixelBuffer, ref _winrtBuffer, out int w, out int h) || _pixelBuffer == null)
            {
                return;
            }

            Volatile.Write(ref _lastProcessTick, now);

            AppSettings currentSettings = Volatile.Read(ref _settings);
            GimbalInfo gimbal = CameraService.TryReadGimbal(_capture, currentSettings);
            DetectionOptions detectOpts = DetectionOptions.FromSettings(currentSettings);

            DetectionResult result = (gimbal.Supported && currentSettings.EnableGimbalRangeGuard && !gimbal.WithinMonitorRange)
                ? DetectionResult.Absent(0, PresenceDetector.ComputeMeanLuma(_pixelBuffer, w, h, w * 4), "OutOfMonitorRange")
                : _detector.DetectFromBgra32(_pixelBuffer, w, h, w * 4, detectOpts);

            var bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb);
            BitmapData bmpData = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
            try
            {
                int rowBytes = w * 4;
                if (bmpData.Stride == rowBytes)
                {
                    Marshal.Copy(_pixelBuffer, 0, bmpData.Scan0, _pixelBuffer.Length);
                }
                else
                {
                    for (int y = 0; y < h; y++)
                    {
                        Marshal.Copy(_pixelBuffer, y * rowBytes, bmpData.Scan0 + y * bmpData.Stride, rowBytes);
                    }
                }
            }
            finally
            {
                bmp.UnlockBits(bmpData);
            }

            _onFrame(bmp, result, _formatDescription, gimbal);
        }
        catch
        {
            // Ignore transient frame errors during preview teardown.
        }
        finally
        {
            Interlocked.Exchange(ref _processingFlag, 0);
        }
    }

    public async ValueTask DisposeAsync()
    {
        if (_disposed) return;
        _disposed = true;

        if (_reader != null)
        {
            _reader.FrameArrived -= OnFrameArrived;
            try { await _reader.StopAsync(); } catch { }
            _reader.Dispose();
            _reader = null;
        }

        _capture?.Dispose();
        _capture = null;
        _pixelBuffer = null;
        _winrtBuffer = null;
    }
}
