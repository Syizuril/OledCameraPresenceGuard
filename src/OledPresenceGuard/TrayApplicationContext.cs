using System.Diagnostics;
using System.Drawing.Drawing2D;
using System.Runtime.InteropServices;

namespace OledPresenceGuard;

public sealed class TrayApplicationContext : ApplicationContext
{
    private readonly HiddenDispatcherForm _dispatcherForm;
    private readonly PresenceDetector _detector;
    private readonly PresenceController _controller;
    private readonly NotifyIcon _trayIcon;

    private readonly ToolStripMenuItem _statusItem;
    private readonly ToolStripMenuItem _lastCheckItem;
    private readonly ToolStripMenuItem _pauseResumeItem;
    private readonly ToolStripMenuItem _pause30MinItem;
    private readonly ToolStripMenuItem _startWithWindowsItem;

    private readonly Dictionary<GuardState, Icon> _stateIcons = [];
    private SettingsForm? _settingsForm;
    private CameraTestForm? _cameraTestForm;
    private bool _disposed;

    public TrayApplicationContext()
    {
        _dispatcherForm = new HiddenDispatcherForm();
        _dispatcherForm.EnsureHandleCreated();

        AppSettings settings = AppSettings.Load();
        _detector = new PresenceDetector();
        _controller = new PresenceController(_dispatcherForm, settings, _detector);

        BuildStateIcons();

        _statusItem = new ToolStripMenuItem("Status: Memulai...") { Enabled = false };
        _lastCheckItem = new ToolStripMenuItem("Cek terakhir: -") { Enabled = false };
        _pauseResumeItem = new ToolStripMenuItem("Jeda (Pause)", null, OnPauseResumeClicked);
        _pause30MinItem = new ToolStripMenuItem("Jeda 30 Menit", null, OnPause30MinClicked);
        var testCamItem = new ToolStripMenuItem("Test Kamera & Deteksi...", null, OnTestCameraClicked);
        var blackoutNowItem = new ToolStripMenuItem("Blackout Layar Sekarang", null, OnBlackoutNowClicked);
        var settingsItem = new ToolStripMenuItem("Pengaturan...", null, OnSettingsClicked);
        _startWithWindowsItem = new ToolStripMenuItem("Start with Windows", null, OnStartWithWindowsClicked)
        {
            Checked = AppSettings.IsStartWithWindowsEnabled(),
            CheckOnClick = false
        };
        var openConfigItem = new ToolStripMenuItem("Buka Folder Konfigurasi", null, OnOpenConfigClicked);
        var exitItem = new ToolStripMenuItem("Keluar", null, OnExitClicked);

        var menu = new ContextMenuStrip();
        menu.Items.Add(_statusItem);
        menu.Items.Add(_lastCheckItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add(_pauseResumeItem);
        menu.Items.Add(_pause30MinItem);
        menu.Items.Add(testCamItem);
        menu.Items.Add(blackoutNowItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add(settingsItem);
        menu.Items.Add(_startWithWindowsItem);
        menu.Items.Add(openConfigItem);
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add(exitItem);

        _trayIcon = new NotifyIcon
        {
            Icon = _stateIcons[GuardState.Active],
            Text = "OledPresenceGuard — Aktif",
            ContextMenuStrip = menu,
            Visible = true
        };
        _trayIcon.DoubleClick += OnSettingsClicked;

        _controller.StatusChanged += OnStatusChanged;
        _ = _controller.StartAsync();
    }

    private void OnStatusChanged(StatusSnapshot snapshot)
    {
        if (_disposed || _dispatcherForm.IsDisposed)
        {
            return;
        }

        try
        {
            _dispatcherForm.BeginInvoke(() => ApplySnapshotToUi(snapshot));
        }
        catch
        {
            // Ignore during shutdown.
        }
    }

    private void ApplySnapshotToUi(StatusSnapshot snapshot)
    {
        if (_disposed) return;

        string stateLabel = snapshot.State switch
        {
            GuardState.Active => "Aktif (Kamera Mati Total)",
            GuardState.IdleMonitoring => $"Memantau Idle ({snapshot.ConsecutiveAbsent}/{snapshot.RequiredAbsent})",
            GuardState.OledDimmer => "OLED Dimmer (Live/Skip)",
            GuardState.OledBlackout => "Tahap 1: OLED Blackout",
            GuardState.MonitorSleep => "Tahap 2: Monitor Sleep",
            GuardState.Paused => snapshot.PauseUntilUtc.HasValue
                ? $"Dijeda hingga {snapshot.PauseUntilUtc.Value.ToLocalTime():HH:mm}"
                : "Dijeda",
            _ => snapshot.State.ToString()
        };

        _statusItem.Text = $"Status: {stateLabel}";
        _lastCheckItem.Text = $"Kamera: {Truncate(snapshot.CameraName, 26)} | {Truncate(snapshot.LastCheckSummary, 44)}";
        _pauseResumeItem.Text = snapshot.State == GuardState.Paused ? "Lanjutkan (Resume)" : "Jeda (Pause)";
        _startWithWindowsItem.Checked = AppSettings.IsStartWithWindowsEnabled();

        if (_stateIcons.TryGetValue(snapshot.State, out Icon? icon))
        {
            _trayIcon.Icon = icon;
        }

        // NotifyIcon.Text is capped at 127 characters in modern Windows (63 on older builds; keep <= 63 for safety)
        string tooltip = $"OledPresenceGuard: {stateLabel}";
        _trayIcon.Text = Truncate(tooltip, 63);
    }

    private void OnPauseResumeClicked(object? sender, EventArgs e)
    {
        if (_controller.GetSnapshot().State == GuardState.Paused)
        {
            _controller.Resume();
        }
        else
        {
            _controller.PauseIndefinitely();
        }
    }

    private void OnPause30MinClicked(object? sender, EventArgs e)
    {
        _controller.PauseFor(TimeSpan.FromMinutes(30));
    }

    private void OnBlackoutNowClicked(object? sender, EventArgs e)
    {
        _controller.ManualBlackoutNow();
    }

    private void OnTestCameraClicked(object? sender, EventArgs e)
    {
        if (_cameraTestForm is { IsDisposed: false })
        {
            _cameraTestForm.Activate();
            return;
        }

        _cameraTestForm = new CameraTestForm(_controller);
        _cameraTestForm.FormClosed += (_, _) => _cameraTestForm = null;
        _cameraTestForm.Show();
    }

    private void OnSettingsClicked(object? sender, EventArgs e)
    {
        if (_settingsForm is { IsDisposed: false })
        {
            _settingsForm.Activate();
            return;
        }

        _settingsForm = new SettingsForm(_controller);
        _settingsForm.FormClosed += (_, _) =>
        {
            _settingsForm = null;
            _startWithWindowsItem.Checked = AppSettings.IsStartWithWindowsEnabled();
        };
        _settingsForm.Show();
    }

    private void OnStartWithWindowsClicked(object? sender, EventArgs e)
    {
        bool next = !AppSettings.IsStartWithWindowsEnabled();
        AppSettings.SetStartWithWindows(next);
        _startWithWindowsItem.Checked = AppSettings.IsStartWithWindowsEnabled();
    }

    private void OnOpenConfigClicked(object? sender, EventArgs e)
    {
        Directory.CreateDirectory(AppSettings.ConfigFolderPath);
        Process.Start(new ProcessStartInfo
        {
            FileName = AppSettings.ConfigFolderPath,
            UseShellExecute = true
        });
    }

    private void OnExitClicked(object? sender, EventArgs e)
    {
        ExitThread();
    }

    protected override void ExitThreadCore()
    {
        Cleanup();
        base.ExitThreadCore();
    }

    private void Cleanup()
    {
        if (_disposed) return;
        _disposed = true;

        _controller.StatusChanged -= OnStatusChanged;
        _trayIcon.Visible = false;
        _trayIcon.Dispose();

        _cameraTestForm?.Close();
        _settingsForm?.Close();
        _controller.Dispose();
        _detector.Dispose();
        _dispatcherForm.Dispose();

        foreach (Icon icon in _stateIcons.Values)
        {
            icon.Dispose();
        }
        _stateIcons.Clear();
    }

    private void BuildStateIcons()
    {
        _stateIcons[GuardState.Active] = CreateStatusIcon(Color.FromArgb(34, 197, 94));
        _stateIcons[GuardState.IdleMonitoring] = CreateStatusIcon(Color.FromArgb(59, 130, 246));
        _stateIcons[GuardState.OledDimmer] = CreateStatusIcon(Color.FromArgb(99, 102, 241));
        _stateIcons[GuardState.Paused] = CreateStatusIcon(Color.FromArgb(245, 158, 11));
        _stateIcons[GuardState.OledBlackout] = CreateStatusIcon(Color.FromArgb(100, 116, 139));
        _stateIcons[GuardState.MonitorSleep] = CreateStatusIcon(Color.FromArgb(71, 85, 105));
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool DestroyIcon(IntPtr hIcon);

    private static Icon CreateStatusIcon(Color dotColor)
    {
        using var bmp = new Bitmap(32, 32);
        using (Graphics g = Graphics.FromImage(bmp))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.Clear(Color.Transparent);

            // Outer dark OLED bezel ring
            using var bezelBrush = new SolidBrush(Color.FromArgb(24, 24, 30));
            using var borderPen = new Pen(Color.FromArgb(220, 225, 235), 2.5f);
            g.FillEllipse(bezelBrush, 2, 2, 28, 28);
            g.DrawEllipse(borderPen, 2, 2, 28, 28);

            // Inner state dot
            using var dotBrush = new SolidBrush(dotColor);
            g.FillEllipse(dotBrush, 8, 8, 16, 16);
        }

        IntPtr hIcon = bmp.GetHicon();
        try
        {
            using Icon temp = Icon.FromHandle(hIcon);
            return (Icon)temp.Clone();
        }
        finally
        {
            DestroyIcon(hIcon);
        }
    }

    private static string Truncate(string value, int maxLen)
    {
        if (string.IsNullOrEmpty(value) || value.Length <= maxLen)
        {
            return value;
        }
        return value[..(maxLen - 1)] + "…";
    }

    private sealed class HiddenDispatcherForm : Form
    {
        public HiddenDispatcherForm()
        {
            ShowInTaskbar = false;
            WindowState = FormWindowState.Minimized;
            FormBorderStyle = FormBorderStyle.None;
            Opacity = 0;
            Size = new Size(1, 1);
        }

        public void EnsureHandleCreated()
        {
            if (!IsHandleCreated)
            {
                CreateHandle();
            }
        }
    }
}
