using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text;

namespace OledPresenceGuard;

internal static class Program
{
    private const string SingleInstanceMutexName = @"Local\OledPresenceGuard_SingleInstance_Mutex";

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length > 0 && string.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase))
        {
            string? logPath = args.Length > 1 ? args[1] : null;
            return RunSelfTestAsync(logPath).GetAwaiter().GetResult();
        }

        if (args.Length > 0 && string.Equals(args[0], "--test-gimbal-recovery", StringComparison.OrdinalIgnoreCase))
        {
            string? logPath = null;
            for (int i = 1; i < args.Length - 1; i++)
            {
                if (string.Equals(args[i], "--log", StringComparison.OrdinalIgnoreCase))
                {
                    logPath = args[i + 1];
                }
            }
            return RunGimbalRecoveryTestAsync(logPath).GetAwaiter().GetResult();
        }

        if (args.Length > 0 && string.Equals(args[0], "--test-all-options", StringComparison.OrdinalIgnoreCase))
        {
            string? logPath = null;
            for (int i = 1; i < args.Length - 1; i++)
            {
                if (string.Equals(args[i], "--log", StringComparison.OrdinalIgnoreCase))
                {
                    logPath = args[i + 1];
                }
            }
            return RunAllOptionsTest(logPath);
        }

        if (args.Length > 0 && string.Equals(args[0], "--test-settings-layout", StringComparison.OrdinalIgnoreCase))
        {
            string? logPath = null;
            for (int i = 1; i < args.Length - 1; i++)
            {
                if (string.Equals(args[i], "--log", StringComparison.OrdinalIgnoreCase))
                {
                    logPath = args[i + 1];
                }
            }
            return RunSettingsLayoutTest(logPath);
        }

        if (args.Length > 1 && string.Equals(args[0], "--test-image", StringComparison.OrdinalIgnoreCase))
        {
            string imagePath = args[1];
            bool cropPreview = args.Any(a => string.Equals(a, "--crop-preview", StringComparison.OrdinalIgnoreCase));
            string? logPath = null;
            for (int i = 2; i < args.Length - 1; i++)
            {
                if (string.Equals(args[i], "--log", StringComparison.OrdinalIgnoreCase))
                {
                    logPath = args[i + 1];
                }
            }
            return RunImageTest(imagePath, cropPreview, logPath);
        }

        if (args.Length > 0 && string.Equals(args[0], "--settings", StringComparison.OrdinalIgnoreCase))
        {
            return RunStandaloneUiMode(openCameraTest: false);
        }

        if (args.Length > 0 && string.Equals(args[0], "--test-camera", StringComparison.OrdinalIgnoreCase))
        {
            return RunStandaloneUiMode(openCameraTest: true);
        }

        using var mutex = new Mutex(initiallyOwned: true, SingleInstanceMutexName, out bool createdNew);
        if (!createdNew)
        {
            return 0;
        }

        NativeMethods.EnableEfficiencyMode();
        ApplicationConfiguration.Initialize();
        Application.Run(new TrayApplicationContext());
        return 0;
    }

    private static int RunStandaloneUiMode(bool openCameraTest)
    {
        ApplicationConfiguration.Initialize();
        using var hostForm = new Form
        {
            ShowInTaskbar = false,
            WindowState = FormWindowState.Minimized,
            FormBorderStyle = FormBorderStyle.None,
            Opacity = 0,
            Size = new Size(1, 1)
        };
        hostForm.CreateControl();
        _ = hostForm.Handle;

        AppSettings settings = AppSettings.Load();
        using var detector = new PresenceDetector();
        using var controller = new PresenceController(hostForm, settings, detector);

        try
        {
            if (openCameraTest)
            {
                using var form = new CameraTestForm(controller);
                Application.Run(form);
            }
            else
            {
                using var form = new SettingsForm(controller);
                Application.Run(form);
            }
        }
        finally
        {
            if (openCameraTest)
            {
                NativeMethods.NotifyNativeTrayPreviewState(false);
            }
        }

        return 0;
    }

    private static int RunAllOptionsTest(string? logPath)
    {
        var log = new StringBuilder();
        void Log(string line)
        {
            log.AppendLine(line);
            try { Console.WriteLine(line); } catch { }
        }

        int exitCode = 0;
        try
        {
            Log("=== OledPresenceGuard All-Options & UI Audit ===");

            // 1. Default AppSettings & Slouching Gimbal Check
            var defaults = new AppSettings();
            defaults.Normalize();
            Log($"[Defaults] SkipCam={defaults.SkipWhenOtherAppUsesCamera}, MicGuard={defaults.EnableMicActivityGuard}, WhitelistGuard={defaults.EnableAppWhitelistGuard}, LiveDimmer={defaults.EnableLiveDimmer}, MaxPan={defaults.MaxPanDeviationDeg}, MaxTilt={defaults.MaxTiltDeviationDeg}");
            if (!defaults.SkipWhenOtherAppUsesCamera || defaults.EnableMicActivityGuard || defaults.EnableAppWhitelistGuard || defaults.EnableLiveDimmer || defaults.MaxTiltDeviationDeg < 40.0 || defaults.MaxPanDeviationDeg < 30.0)
            {
                Log("ERROR: Unexpected default settings!");
                exitCode = 10;
            }

            bool slouchOk = Math.Abs(-3.0 - defaults.DeskCenterPanDeg) <= defaults.MaxPanDeviationDeg
                && Math.Abs(-21.0 - defaults.DeskCenterTiltDeg) <= defaults.MaxTiltDeviationDeg;
            Log($"[Slouch Gimbal Check (-3,-21)] WithinRange={slouchOk}");
            if (!slouchOk)
            {
                Log("ERROR: Slouching angle (-3, -21) still rejected!");
                exitCode = 11;
            }

            // 2. Opsi 1: Mic Activity Guard (WASAPI peak & ConsentStore\microphone)
            bool micPeakOk = AudioPeakMonitor.TryGetDefaultMicPeak(out float peak, out string micDiag);
            bool micInUse = NativeMethods.IsMicrophoneInUseByOtherApp();
            Log($"[Opsi 1 - Mic] PeakReadOk={micPeakOk}, Peak={peak:F4}, Diag={micDiag}, MicInUseByOther={micInUse}");
            if (!micPeakOk)
            {
                Log("ERROR: WASAPI microphone peak read failed!");
                exitCode = 15;
            }

            // 3. Opsi 2: App Whitelist & Fullscreen Guard
            int notifState = NativeMethods.GetUserNotificationState();
            bool fullscreen = NativeMethods.IsFullscreenAppActive();
            bool explorerRunning = NativeMethods.IsAnyWhitelistedProcessRunning("explorer");
            bool fakeRunning = NativeMethods.IsAnyWhitelistedProcessRunning("nonexistent_proc_xyz_123");
            Log($"[Opsi 2 - Whitelist/Fullscreen] NotifState={notifState}, Fullscreen={fullscreen}, ExplorerRunning={explorerRunning}, FakeRunning={fakeRunning}");
            if (!explorerRunning || fakeRunning)
            {
                Log("ERROR: Process whitelist check returned unexpected result!");
                exitCode = 12;
            }

            // 4. Opsi 3: OLED Dimmer click-through overlay
            ApplicationConfiguration.Initialize();
            using var hostForm = new Form
            {
                ShowInTaskbar = false,
                StartPosition = FormStartPosition.Manual,
                Location = new Point(-20000, -20000),
                Size = new Size(100, 100),
                Opacity = 0
            };
            hostForm.CreateControl();
            _ = hostForm.Handle;

            using var dimmer = new DimmerOverlayManager(hostForm);
            dimmer.ShowDimmer(defaults.DimmerOpacityPercent / 100.0);
            IntPtr dimHwnd = dimmer.GetPrimaryOverlayHandle();
            long exStyle = NativeMethods.GetWindowExStyle(dimHwnd);
            const long wsExTransparent = 0x00000020;
            const long wsExLayered = 0x00080000;
            bool isLayered = (exStyle & wsExLayered) != 0;
            bool isClickThrough = (exStyle & wsExTransparent) != 0;
            bool visibleAfterShow = dimmer.IsVisible;
            dimmer.HideDimmer();
            bool visibleAfterHide = dimmer.IsVisible;
            Log($"[Opsi 3 - Dimmer] VisibleOnShow={visibleAfterShow}, Layered={isLayered}, ClickThrough={isClickThrough}, VisibleAfterHide={visibleAfterHide}, ExStyle=0x{exStyle:X}");
            if (!visibleAfterShow || !isLayered || !isClickThrough || visibleAfterHide)
            {
                Log("ERROR: OLED Dimmer overlay verification failed!");
                exitCode = 13;
            }

            // 5. SettingsForm High-DPI Layout Audit (off-screen)
            using var detector = new PresenceDetector();
            using var controller = new PresenceController(hostForm, defaults, detector);
            var layoutIssues = AuditSettingsFormOffscreen(controller, out string btnSummary);
            Log(btnSummary);
            Log($"[SettingsForm Layout Audit] Issues={layoutIssues.Count}");
            foreach (string issue in layoutIssues)
            {
                Log("  ISSUE: " + issue);
            }
            if (layoutIssues.Count > 0)
            {
                exitCode = 14;
            }

            Log($"=== All-Options & UI Audit Finished (ExitCode={exitCode}) ===");
        }
        catch (Exception ex)
        {
            Log($"FATAL: {ex}");
            exitCode = 1;
        }

        if (!string.IsNullOrWhiteSpace(logPath))
        {
            string? dir = Path.GetDirectoryName(logPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(logPath, log.ToString(), Encoding.UTF8);
        }

        return exitCode;
    }

    private static int RunSettingsLayoutTest(string? logPath)
    {
        var log = new StringBuilder();
        void Log(string line)
        {
            log.AppendLine(line);
            try { Console.WriteLine(line); } catch { }
        }

        int exitCode = 0;
        try
        {
            Log("=== OledPresenceGuard Settings Layout Audit (Offscreen, No Camera) ===");
            ApplicationConfiguration.Initialize();
            using var hostForm = new Form
            {
                ShowInTaskbar = false,
                StartPosition = FormStartPosition.Manual,
                Location = new Point(-20000, -20000),
                Size = new Size(100, 100),
                Opacity = 0
            };
            hostForm.CreateControl();
            _ = hostForm.Handle;

            var settings = AppSettings.Load();
            using var detector = new PresenceDetector();
            using var controller = new PresenceController(hostForm, settings, detector);
            var issues = AuditSettingsFormOffscreen(controller, out string btnSummary);
            Log(btnSummary);
            Log($"[SettingsForm Layout Audit] Issues={issues.Count}");
            foreach (string issue in issues)
            {
                Log("  ISSUE: " + issue);
            }
            if (issues.Count > 0)
            {
                exitCode = 14;
            }
            Log($"=== Settings Layout Audit Finished (ExitCode={exitCode}) ===");
        }
        catch (Exception ex)
        {
            Log($"FATAL: {ex}");
            exitCode = 1;
        }

        if (!string.IsNullOrWhiteSpace(logPath))
        {
            string? dir = Path.GetDirectoryName(logPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(logPath, log.ToString(), Encoding.UTF8);
        }

        return exitCode;
    }

    private static List<string> AuditSettingsFormOffscreen(PresenceController controller, out string buttonSummary)
    {
        var layoutIssues = new List<string>();
        using var settingsForm = new SettingsForm(controller)
        {
            StartPosition = FormStartPosition.Manual,
            Location = new Point(-20000, -20000),
            ShowInTaskbar = false
        };
        settingsForm.Show();
        settingsForm.PerformLayout();
        Application.DoEvents();

        TabControl tabs = settingsForm.TabsForLayoutCheck;
        for (int t = 0; t < tabs.TabPages.Count; t++)
        {
            tabs.SelectedIndex = t;
            TabPage page = tabs.TabPages[t];
            page.PerformLayout();
            Application.DoEvents();
            AuditContainerLayout(page, page.Text, layoutIssues);
        }

        static Rectangle BoundsInForm(Form form, Control ctrl)
        {
            Point topLeft = form.PointToClient(ctrl.PointToScreen(Point.Empty));
            return new Rectangle(topLeft, ctrl.Size);
        }

        void ValidateBottomButton(Button btn, string name)
        {
            Control? parent = btn.Parent;
            Rectangle btnInForm = BoundsInForm(settingsForm, btn);
            Rectangle clientRect = settingsForm.ClientRectangle;

            if (!btn.Visible)
                layoutIssues.Add($"{name} is not Visible");
            if (btn.Width < 50 || btn.Height < 24)
                layoutIssues.Add($"{name} size too small: {btn.Size}");
            if (parent == null || parent.Height < 36)
                layoutIssues.Add($"{name} parent height too small: {(parent?.Height ?? 0)}");
            if (!clientRect.Contains(btnInForm))
                layoutIssues.Add($"{name} bounds {btnInForm} outside Form.ClientRectangle {clientRect}");
            if (btnInForm.IntersectsWith(tabs.Bounds))
                layoutIssues.Add($"{name} bounds {btnInForm} overlaps TabControl {tabs.Bounds}");
        }

        Button saveBtn = settingsForm.SaveButtonForLayoutCheck;
        Button cancelBtn = settingsForm.CancelButtonForLayoutCheck;
        ValidateBottomButton(saveBtn, "SaveBtn");
        ValidateBottomButton(cancelBtn, "CancelBtn");

        Rectangle saveInForm = BoundsInForm(settingsForm, saveBtn);
        Rectangle cancelInForm = BoundsInForm(settingsForm, cancelBtn);
        buttonSummary = $"[BottomButtons] Tabs={tabs.TabPages.Count}, ParentH={saveBtn.Parent?.Height ?? 0}, SaveBtn={saveInForm} (Visible={saveBtn.Visible}), CancelBtn={cancelInForm} (Visible={cancelBtn.Visible}), ClientRect={settingsForm.ClientRectangle}";

        settingsForm.Close();
        return layoutIssues;
    }

    private static void AuditContainerLayout(Control container, string path, List<string> issues)
    {
        if (container is TableLayoutPanel tlp)
        {
            var seenCells = new HashSet<(int Col, int Row)>();
            var childBounds = new List<(string Name, Rectangle Bounds)>();
            foreach (Control child in tlp.Controls)
            {
                TableLayoutPanelCellPosition pos = tlp.GetPositionFromControl(child);
                if (pos.Column >= 0 && pos.Row >= 0 && !seenCells.Add((pos.Column, pos.Row)))
                {
                    issues.Add($"{path} -> duplicate cell ({pos.Column},{pos.Row}) for '{child.Text}'");
                }
                if (child.Right > tlp.ClientSize.Width + 24)
                {
                    issues.Add($"{path} -> horizontal overflow child='{child.Text}' Right={child.Right} > PanelW={tlp.ClientSize.Width}");
                }
                foreach (var prev in childBounds)
                {
                    if (prev.Bounds.IntersectsWith(child.Bounds))
                    {
                        issues.Add($"{path} -> overlapping siblings '{prev.Name}' and '{child.Text}'");
                    }
                }
                childBounds.Add((child.Text, child.Bounds));
                AuditContainerLayout(child, $"{path}/{child.GetType().Name}", issues);
            }
            return;
        }

        foreach (Control child in container.Controls)
        {
            if (container is GroupBox && child.Right > container.ClientSize.Width + 16)
            {
                issues.Add($"{path} -> child '{child.Text}' overflows GroupBox Right={child.Right} > {container.ClientSize.Width}");
            }
            AuditContainerLayout(child, $"{path}/{child.GetType().Name}", issues);
        }
    }

    private static async Task<int> RunGimbalRecoveryTestAsync(string? logPath)
    {
        var log = new StringBuilder();
        void Log(string line)
        {
            log.AppendLine(line);
            try { Console.WriteLine(line); } catch { }
        }

        int exitCode = 0;
        try
        {
            Log("=== OledPresenceGuard Gimbal Recovery Test ===");
            IReadOnlyList<CameraInfo> cameras = await CameraService.EnumerateCamerasAsync();
            CameraInfo? picked = CameraService.PickCamera(cameras, null);
            if (picked == null)
            {
                Log("ERROR: No camera found.");
                exitCode = 1;
            }
            else if (NativeMethods.IsWebcamInUseByOtherApp())
            {
                Log("ERROR: Camera busy.");
                exitCode = 2;
            }
            else
            {
                using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(15));
                GimbalInfo drifted = await CameraService.SimulateDriftedGimbalForTestAsync(picked, 30.0, -15.0, cts.Token);
                Log($"[Simulated Drift] Supported={drifted.Supported}, Pan={drifted.PanDeg:F2} deg, Tilt={drifted.TiltDeg:F2} deg");

                await Task.Delay(500, cts.Token);

                using var detector = new PresenceDetector();
                var settings = new AppSettings();
                CameraCheckOutcome outcome = await CameraService.CheckPresenceOnceAsync(picked, detector, settings, cts.Token);
                Log($"[Recovery Check] Success={outcome.Success}, Format={outcome.FormatDescription}, Error={outcome.ErrorMessage ?? "None"}");
                Log($"[Recovered Gimbal] Supported={outcome.Gimbal.Supported}, Pan={outcome.Gimbal.PanDeg:F2} deg, Tilt={outcome.Gimbal.TiltDeg:F2} deg, WithinRange={outcome.Gimbal.WithinMonitorRange}");
                Log($"[Recovered Result] Present={outcome.Result.Present}, Source={outcome.Result.Source}, Conf={outcome.Result.Confidence:F3}, InferMs={outcome.Result.InferenceMs:F2}, Luma={outcome.Result.MeanLuma:F1}");

                if (!outcome.Success || (outcome.Gimbal.Supported && !outcome.Gimbal.WithinMonitorRange))
                {
                    Log("ERROR: Gimbal failed to recover into monitor range!");
                    exitCode = 3;
                }
            }
        }
        catch (Exception ex)
        {
            Log($"FATAL: {ex}");
            exitCode = 1;
        }

        if (!string.IsNullOrWhiteSpace(logPath))
        {
            string? dir = Path.GetDirectoryName(logPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(logPath, log.ToString(), Encoding.UTF8);
        }

        return exitCode;
    }

    private static int RunImageTest(string imagePath, bool cropPreview, string? logPath)
    {
        var log = new StringBuilder();
        void Log(string line)
        {
            log.AppendLine(line);
            try { Console.WriteLine(line); } catch { }
        }

        int exitCode = 0;
        try
        {
            using var detector = new PresenceDetector();
            using var rawBmp = new Bitmap(imagePath);

            Rectangle cropRect = new(0, 0, rawBmp.Width, rawBmp.Height);
            if (cropPreview)
            {
                int top = (int)Math.Round(rawBmp.Height * 0.18);
                int bottom = (int)Math.Round(rawBmp.Height * 0.85);
                cropRect = new Rectangle(0, top, rawBmp.Width, Math.Max(1, bottom - top));
            }

            using var bgraBmp = new Bitmap(cropRect.Width, cropRect.Height, PixelFormat.Format32bppArgb);
            using (Graphics g = Graphics.FromImage(bgraBmp))
            {
                g.DrawImage(rawBmp, new Rectangle(0, 0, bgraBmp.Width, bgraBmp.Height), cropRect, GraphicsUnit.Pixel);
            }

            BitmapData bmpData = bgraBmp.LockBits(
                new Rectangle(0, 0, bgraBmp.Width, bgraBmp.Height),
                ImageLockMode.ReadOnly,
                PixelFormat.Format32bppArgb);
            try
            {
                int byteLen = Math.Abs(bmpData.Stride) * bgraBmp.Height;
                byte[] bytes = new byte[byteLen];
                Marshal.Copy(bmpData.Scan0, bytes, 0, byteLen);

                var settings = new AppSettings();
                DetectionOptions opts = DetectionOptions.FromSettings(settings);
                DetectionResult res = detector.DetectFromBgra32(bytes, bgraBmp.Width, bgraBmp.Height, bmpData.Stride, opts);

                string boxText = res.Box.HasValue
                    ? $"({res.Box.Value.X:F2},{res.Box.Value.Y:F2},{res.Box.Value.Width:F2}x{res.Box.Value.Height:F2})"
                    : "None";
                Log($"[{Path.GetFileName(imagePath)} {bgraBmp.Width}x{bgraBmp.Height}] Present={res.Present}, Source={res.Source}, Conf={res.Confidence:F3}, Box={boxText}, InferMs={res.InferenceMs:F2}, Luma={res.MeanLuma:F1}");
            }
            finally
            {
                bgraBmp.UnlockBits(bmpData);
            }
        }
        catch (Exception ex)
        {
            Log($"ERROR [{imagePath}]: {ex}");
            exitCode = 1;
        }

        if (!string.IsNullOrWhiteSpace(logPath))
        {
            string? dir = Path.GetDirectoryName(logPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(logPath, log.ToString(), Encoding.UTF8);
        }

        return exitCode;
    }

    private static async Task<int> RunSelfTestAsync(string? logPath)
    {
        var log = new StringBuilder();
        void Log(string line)
        {
            log.AppendLine(line);
            try { Console.WriteLine(line); } catch { }
        }

        int exitCode = 0;
        try
        {
            Log("=== OledPresenceGuard Self-Test ===");
            using var detector = new PresenceDetector();
            Log(detector.DescribeModels(ensureYuNetLoaded: true).TrimEnd());

            var settings = new AppSettings();
            DetectionOptions detectOpts = DetectionOptions.FromSettings(settings);

            // 1. Synthetic black 640x360 BGRA buffer test
            const int w = 640;
            const int h = 360;
            byte[] blackFrame = new byte[w * h * 4];
            DetectionResult blackRes = detector.DetectFromBgra32(blackFrame, w, h, w * 4, detectOpts);
            Log($"[Synthetic Black 640x360] Present={blackRes.Present}, Source={blackRes.Source}, Conf={blackRes.Confidence:F3}, InferMs={blackRes.InferenceMs:F2}, Luma={blackRes.MeanLuma:F1}");
            if (blackRes.Present)
            {
                Log("ERROR: Synthetic black frame unexpectedly reported Present=True!");
                exitCode = 2;
            }

            // 2. Synthetic bright ceiling lamp test (dim room + glowing white circle in top-right corner)
            byte[] lampFrame = BuildSyntheticLampFrame(w, h);
            DetectionResult lampRes = detector.DetectFromBgra32(lampFrame, w, h, w * 4, detectOpts);
            Log($"[Synthetic Bright Lamp 640x360] Present={lampRes.Present}, Source={lampRes.Source}, Conf={lampRes.Confidence:F3}, InferMs={lampRes.InferenceMs:F2}, Luma={lampRes.MeanLuma:F1}");
            if (lampRes.Present)
            {
                Log("ERROR: Synthetic lamp frame unexpectedly reported Present=True!");
                exitCode = 4;
            }

            // 3. Enumerate cameras, probe UVC gimbal, and test 1-shot capture
            IReadOnlyList<CameraInfo> cameras = await CameraService.EnumerateCamerasAsync();
            Log($"[Cameras] Count={cameras.Count}");
            foreach (CameraInfo cam in cameras)
            {
                Log($"  - {cam.Name} ({cam.Id})");
            }

            CameraInfo? picked = CameraService.PickCamera(cameras, null);
            if (picked == null)
            {
                Log("[Camera 1-Shot] Skipped: no video capture device found.");
            }
            else
            {
                Log($"[Camera Picked] {picked.Name}");
                if (NativeMethods.IsWebcamInUseByOtherApp())
                {
                    Log("[Camera Probe & 1-Shot] Skipped: camera currently in use by another app.");
                }
                else
                {
                    string uvcReport = await CameraService.ProbeUvcCapabilitiesAsync(picked);
                    Log("[UVC Controls]\n" + uvcReport);

                    using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(10));
                    CameraCheckOutcome outcome = await CameraService.CheckPresenceOnceAsync(picked, detector, settings, cts.Token);
                    Log($"[Camera 1-Shot] Success={outcome.Success}, BusySkip={outcome.SkippedBecauseBusy}, Format={outcome.FormatDescription}, Error={outcome.ErrorMessage ?? "None"}");
                    Log($"[Camera 1-Shot Gimbal] Supported={outcome.Gimbal.Supported}, Pan={outcome.Gimbal.PanDeg:F2} deg, Tilt={outcome.Gimbal.TiltDeg:F2} deg, WithinRange={outcome.Gimbal.WithinMonitorRange}");
                    Log($"[Camera 1-Shot Result] Present={outcome.Result.Present}, Source={outcome.Result.Source}, Conf={outcome.Result.Confidence:F3}, InferMs={outcome.Result.InferenceMs:F2}, Luma={outcome.Result.MeanLuma:F1}");
                    if (!outcome.Success)
                    {
                        exitCode = 3;
                    }
                }
            }

            Log($"=== Self-Test Finished (ExitCode={exitCode}) ===");
        }
        catch (Exception ex)
        {
            Log($"FATAL: {ex}");
            exitCode = 1;
        }

        if (!string.IsNullOrWhiteSpace(logPath))
        {
            string? dir = Path.GetDirectoryName(logPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            File.WriteAllText(logPath, log.ToString(), Encoding.UTF8);
        }

        return exitCode;
    }

    private static byte[] BuildSyntheticLampFrame(int w, int h)
    {
        byte[] buf = new byte[w * h * 4];
        int cx = (int)(w * 0.88);
        int cy = (int)(h * 0.14);
        int rGlowSq = 95 * 95;
        int rBulbSq = 32 * 32;

        for (int y = 0; y < h; y++)
        {
            int row = y * w * 4;
            int dy = y - cy;
            for (int x = 0; x < w; x++)
            {
                int dx = x - cx;
                int d2 = dx * dx + dy * dy;
                byte b, g, r;
                if (d2 <= rBulbSq)
                {
                    b = 255; g = 255; r = 255;
                }
                else if (d2 <= rGlowSq)
                {
                    double t = 1.0 - Math.Sqrt(d2) / 95.0;
                    b = (byte)Math.Clamp(40 + t * 210, 0, 255);
                    g = (byte)Math.Clamp(38 + t * 205, 0, 255);
                    r = (byte)Math.Clamp(35 + t * 195, 0, 255);
                }
                else
                {
                    b = 25; g = 28; r = 32;
                }

                int idx = row + x * 4;
                buf[idx] = b;
                buf[idx + 1] = g;
                buf[idx + 2] = r;
                buf[idx + 3] = 255;
            }
        }

        return buf;
    }
}
