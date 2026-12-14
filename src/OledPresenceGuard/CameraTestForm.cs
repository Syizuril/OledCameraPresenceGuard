using System.Drawing.Drawing2D;

namespace OledPresenceGuard;

public sealed class CameraTestForm : Form
{
    private readonly PresenceController _controller;
    private readonly PictureBox _pictureBox;
    private readonly Label _statusLabel;
    private readonly Label _detailLabel;
    private readonly Label _hintLabel;
    private readonly Button _setCenterBtn;
    private readonly Button _recenterBtn;

    private LiveCameraPreviewSession? _session;
    private Bitmap? _currentBitmap;
    private bool _closing;

    public CameraTestForm(PresenceController controller)
    {
        _controller = controller;

        Text = "OledPresenceGuard — Test Kamera & Deteksi";
        ClientSize = new Size(880, 600);
        MinimumSize = new Size(680, 500);
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Color.FromArgb(18, 18, 22);
        ForeColor = Color.FromArgb(235, 235, 240);
        Font = new Font("Segoe UI", 9.5f);

        var headerPanel = new Panel
        {
            Dock = DockStyle.Top,
            Height = 66,
            Padding = new Padding(14, 10, 14, 8),
            BackColor = Color.FromArgb(26, 27, 33)
        };

        _statusLabel = new Label
        {
            Dock = DockStyle.Top,
            Height = 24,
            Font = new Font("Segoe UI Semibold", 10.5f),
            Text = "Menghubungkan ke kamera...",
            ForeColor = Color.FromArgb(180, 210, 255)
        };

        _detailLabel = new Label
        {
            Dock = DockStyle.Bottom,
            Height = 20,
            AutoEllipsis = true,
            Font = new Font("Segoe UI", 8.8f),
            Text = "Menunggu frame pertama...",
            ForeColor = Color.FromArgb(175, 180, 192)
        };

        headerPanel.Controls.Add(_detailLabel);
        headerPanel.Controls.Add(_statusLabel);

        var footerPanel = new Panel
        {
            Dock = DockStyle.Bottom,
            Height = 86,
            Padding = new Padding(14, 8, 14, 8),
            BackColor = Color.FromArgb(24, 25, 30)
        };

        var buttonFlow = new FlowLayoutPanel
        {
            Dock = DockStyle.Top,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            WrapContents = false,
            FlowDirection = FlowDirection.LeftToRight,
            Margin = new Padding(0),
            Padding = new Padding(0)
        };

        _setCenterBtn = new Button
        {
            Text = "Set Posisi Depan Monitor",
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            Padding = new Padding(10, 4, 10, 4),
            Margin = new Padding(0, 0, 10, 0),
            FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(37, 99, 235),
            ForeColor = ForeColor,
            Enabled = false
        };
        _setCenterBtn.Click += OnSetCenterClicked;

        _recenterBtn = new Button
        {
            Text = "Reset Gimbal ke Tengah",
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            Padding = new Padding(10, 4, 10, 4),
            Margin = new Padding(0),
            FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(45, 49, 60),
            ForeColor = ForeColor,
            Enabled = false
        };
        _recenterBtn.Click += OnRecenterClicked;

        buttonFlow.Controls.Add(_setCenterBtn);
        buttonFlow.Controls.Add(_recenterBtn);

        _hintLabel = new Label
        {
            Dock = DockStyle.Bottom,
            AutoSize = false,
            Height = 32,
            AutoEllipsis = true,
            TextAlign = ContentAlignment.MiddleLeft,
            ForeColor = Color.FromArgb(165, 170, 182),
            Font = new Font("Segoe UI", 8.5f),
            Text = "Mode default: Wajah saja (YuNet + 5-landmark) agar kursi/pakaian tidak salah terdeteksi. Kuning = Zona Monitor (ROI)."
        };

        footerPanel.Controls.Add(_hintLabel);
        footerPanel.Controls.Add(buttonFlow);

        _pictureBox = new PictureBox
        {
            Dock = DockStyle.Fill,
            SizeMode = PictureBoxSizeMode.Zoom,
            BackColor = Color.Black
        };

        Controls.Add(_pictureBox);
        Controls.Add(footerPanel);
        Controls.Add(headerPanel);
    }

    protected override async void OnShown(EventArgs e)
    {
        base.OnShown(e);
        await StartPreviewAsync();
    }

    private async Task StartPreviewAsync()
    {
        try
        {
            NativeMethods.NotifyNativeTrayPreviewState(true);
            _controller.SuspendPollingForPreview = true;
            await _controller.WaitForCameraIdleAsync();
            await Task.Delay(150);

            IReadOnlyList<CameraInfo> cameras = await _controller.RefreshCamerasAsync();
            AppSettings settings = _controller.CurrentSettings;
            CameraInfo? cam = CameraService.PickCamera(cameras, settings.PreferredCameraId);

            if (cam == null)
            {
                _statusLabel.Text = "Tidak ada kamera ditemukan";
                _statusLabel.ForeColor = Color.IndianRed;
                _detailLabel.Text = "Pastikan Insta360 Link 2 terpasang dan izin kamera Windows aktif.";
                return;
            }

            if (_closing) return;

            _statusLabel.Text = $"Kamera: {cam.Name}";
            _session = await CameraService.StartLivePreviewAsync(
                cam,
                _controller.Detector,
                settings,
                OnPreviewFrame,
                OnPreviewError);

            if (_session.TryGetGimbalInfo(out _))
            {
                _setCenterBtn.Enabled = true;
                _recenterBtn.Enabled = true;
            }
        }
        catch (Exception ex)
        {
            if (!_closing && !IsDisposed)
            {
                _statusLabel.Text = "Gagal membuka kamera";
                _statusLabel.ForeColor = Color.IndianRed;
                _detailLabel.Text = ex.Message;
            }
        }
    }

    private void OnSetCenterClicked(object? sender, EventArgs e)
    {
        if (_session == null || !_session.TryGetGimbalInfo(out GimbalInfo info))
        {
            return;
        }

        AppSettings updated = _controller.CurrentSettings;
        updated.DeskCenterPanDeg = Math.Round(info.PanDeg, 1);
        updated.DeskCenterTiltDeg = Math.Round(info.TiltDeg, 1);
        updated.Save();
        _controller.UpdateSettings(updated);
        _session.UpdateSettings(updated);
        NativeMethods.NotifyNativeTrayReloadSettings();

        _hintLabel.Text = $"Posisi depan monitor tersimpan: Pan {updated.DeskCenterPanDeg:+0.#;-0.#;0}°, Tilt {updated.DeskCenterTiltDeg:+0.#;-0.#;0}°";
    }

    private void OnRecenterClicked(object? sender, EventArgs e)
    {
        if (_session == null) return;
        AppSettings settings = _controller.CurrentSettings;
        _session.TryRecenterGimbal(settings.DeskCenterPanDeg, settings.DeskCenterTiltDeg);
    }

    private void OnPreviewFrame(Bitmap frameBmp, DetectionResult result, string formatDesc, GimbalInfo gimbal)
    {
        if (_closing || IsDisposed)
        {
            frameBmp.Dispose();
            return;
        }

        AppSettings settings = _controller.CurrentSettings;

        using (Graphics g = Graphics.FromImage(frameBmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;

            // Draw configured Monitor Detection Zone (ROI)
            float roiX = (settings.RoiLeftPercent / 100f) * frameBmp.Width;
            float roiY = (settings.RoiTopPercent / 100f) * frameBmp.Height;
            float roiW = ((settings.RoiRightPercent - settings.RoiLeftPercent) / 100f) * frameBmp.Width;
            float roiH = ((settings.RoiBottomPercent - settings.RoiTopPercent) / 100f) * frameBmp.Height;

            using var roiPen = new Pen(Color.FromArgb(200, 234, 179, 8), Math.Max(1.5f, frameBmp.Width / 420f))
            {
                DashStyle = DashStyle.Dash
            };
            g.DrawRectangle(roiPen, roiX, roiY, roiW, roiH);
            using var roiFont = new Font("Segoe UI", Math.Max(8f, frameBmp.Height / 42f));
            using var roiBrush = new SolidBrush(Color.FromArgb(220, 234, 179, 8));
            g.DrawString("Zona Monitor", roiFont, roiBrush, roiX + 4, roiY + 4);

            if (result.Present && result.Box.HasValue)
            {
                NormalizedBox b = result.Box.Value;
                float rx = b.X * frameBmp.Width;
                float ry = b.Y * frameBmp.Height;
                float rw = b.Width * frameBmp.Width;
                float rh = b.Height * frameBmp.Height;

                Color boxColor = result.Source.StartsWith("Face", StringComparison.Ordinal)
                    ? Color.FromArgb(34, 211, 94)
                    : Color.FromArgb(34, 211, 238);

                using var pen = new Pen(boxColor, Math.Max(2f, frameBmp.Width / 220f));
                g.DrawRectangle(pen, rx, ry, rw, rh);

                string tag = $"{result.Source} {result.Confidence:P0}";
                using var font = new Font("Segoe UI Semibold", Math.Max(9f, frameBmp.Height / 28f));
                SizeF textSize = g.MeasureString(tag, font);
                float labelY = Math.Max(0, ry - textSize.Height - 2);
                using var bgBrush = new SolidBrush(Color.FromArgb(190, 12, 14, 18));
                using var fgBrush = new SolidBrush(boxColor);
                g.FillRectangle(bgBrush, rx, labelY, textSize.Width + 6, textSize.Height + 2);
                g.DrawString(tag, font, fgBrush, rx + 3, labelY + 1);
            }
        }

        try
        {
            BeginInvoke(() =>
            {
                if (_closing || IsDisposed)
                {
                    frameBmp.Dispose();
                    return;
                }

                Bitmap? old = _currentBitmap;
                _currentBitmap = frameBmp;
                _pictureBox.Image = frameBmp;
                old?.Dispose();

                if (gimbal.Supported)
                {
                    _setCenterBtn.Enabled = true;
                    _recenterBtn.Enabled = true;
                }

                if (result.Source == "OutOfMonitorRange")
                {
                    _statusLabel.Text = "GIMBAL DI LUAR RENTANG MONITOR (Diabaikan)";
                    _statusLabel.ForeColor = Color.FromArgb(248, 113, 113);
                }
                else if (result.Present)
                {
                    _statusLabel.Text = $"TERDETEKSI: {result.Source} ({result.Confidence:P0})";
                    _statusLabel.ForeColor = result.Source.StartsWith("Face", StringComparison.Ordinal)
                        ? Color.FromArgb(74, 222, 128)
                        : Color.FromArgb(56, 189, 248);
                }
                else
                {
                    _statusLabel.Text = "TIDAK ADA ORANG TERDETEKSI";
                    _statusLabel.ForeColor = Color.FromArgb(251, 146, 60);
                }

                string gimbalText = gimbal.Supported
                    ? $"Gimbal: Pan {gimbal.PanDeg:+0.0;-0.0;0.0}° Tilt {gimbal.TiltDeg:+0.0;-0.0;0.0}° ({(gimbal.WithinMonitorRange ? "OK" : "Luar Rentang")})"
                    : "Gimbal: N/A";

                _detailLabel.Text = $"{formatDesc}  |  {result.InferenceMs:0.0} ms  |  Luma {result.MeanLuma:0.0}/255  |  {gimbalText}";
            });
        }
        catch
        {
            frameBmp.Dispose();
        }
    }

    private void OnPreviewError(string message)
    {
        if (_closing || IsDisposed) return;
        try
        {
            BeginInvoke(() =>
            {
                if (_closing || IsDisposed) return;
                _statusLabel.Text = "Error Preview Kamera";
                _statusLabel.ForeColor = Color.IndianRed;
                _detailLabel.Text = message;
            });
        }
        catch { }
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        _closing = true;
        base.OnFormClosing(e);

        LiveCameraPreviewSession? session = _session;
        _session = null;
        if (session != null)
        {
            try { Task.Run(() => session.DisposeAsync().AsTask()).Wait(1500); } catch { }
        }

        _pictureBox.Image = null;
        _currentBitmap?.Dispose();
        _currentBitmap = null;
        _controller.SuspendPollingForPreview = false;
        NativeMethods.NotifyNativeTrayPreviewState(false);
    }
}
