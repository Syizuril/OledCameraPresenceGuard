namespace OledPresenceGuard;

public sealed class SettingsForm : Form
{
    private readonly PresenceController _controller;
    private readonly AppSettings _working;

    private readonly TabControl _tabControl;

    // Tab 1: Umum & OLED
    private readonly ComboBox _cameraCombo;
    private readonly Button _refreshCamBtn;
    private readonly NumericUpDown _idleBeforeCheckNum;
    private readonly NumericUpDown _pollIdleNum;
    private readonly NumericUpDown _absentCountNum;
    private readonly CheckBox _stage1BlackoutChk;
    private readonly CheckBox _stage2SleepChk;
    private readonly NumericUpDown _blackoutToSleepNum;
    private readonly NumericUpDown _pollBlackoutNum;
    private readonly CheckBox _autoWakeSleepChk;
    private readonly NumericUpDown _pollSleepNum;
    private readonly CheckBox _startWithWinChk;

    // Tab 2: Deteksi & Gimbal
    private readonly NumericUpDown _roiLeftNum;
    private readonly NumericUpDown _roiRightNum;
    private readonly NumericUpDown _roiTopNum;
    private readonly NumericUpDown _roiBottomNum;
    private readonly CheckBox _autoCenterGimbalChk;
    private readonly CheckBox _gimbalGuardChk;
    private readonly NumericUpDown _maxPanDevNum;
    private readonly NumericUpDown _maxTiltDevNum;
    private readonly TrackBar _faceThresholdTrack;
    private readonly Label _faceThresholdValueLbl;
    private readonly CheckBox _personFallbackChk;
    private readonly TrackBar _personThresholdTrack;
    private readonly Label _personThresholdValueLbl;

    // Tab 3: Alternatif & Live
    private readonly CheckBox _skipBusyChk;
    private readonly CheckBox _micGuardChk;
    private readonly CheckBox _micInUseAsPresentChk;
    private readonly TrackBar _micPeakTrack;
    private readonly Label _micPeakValueLbl;
    private readonly CheckBox _appWhitelistChk;
    private readonly CheckBox _fullscreenPauseChk;
    private readonly TextBox _whitelistBox;
    private readonly CheckBox _liveDimmerChk;
    private readonly TrackBar _dimmerOpacityTrack;
    private readonly Label _dimmerOpacityValueLbl;
    private readonly NumericUpDown _dimmerIdleNum;
    private readonly Button _saveBtn;
    private readonly Button _cancelBtn;

    private List<CameraInfo> _cameras = [];

    public SettingsForm(PresenceController controller)
    {
        _controller = controller;
        _working = controller.CurrentSettings;

        Text = "Pengaturan OledPresenceGuard";
        AutoScaleMode = AutoScaleMode.Dpi;
        ClientSize = new Size(720, 620);
        MinimumSize = new Size(640, 540);
        FormBorderStyle = FormBorderStyle.Sizable;
        MaximizeBox = false;
        MinimizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = Color.FromArgb(20, 22, 27);
        ForeColor = Color.FromArgb(235, 237, 242);
        Font = new Font("Segoe UI", 9.5f);

        _tabControl = new TabControl
        {
            Dock = DockStyle.Fill,
            Padding = new Point(14, 6)
        };

        // ==================== TAB 1: Umum & OLED ====================
        var tabGeneral = CreateTabPage("Umum & OLED", out TableLayoutPanel generalStack);

        var camGroup = CreateGroup("Kamera", out TableLayoutPanel camGrid);
        _cameraCombo = new ComboBox
        {
            Dock = DockStyle.Fill,
            DropDownStyle = ComboBoxStyle.DropDownList,
            BackColor = Color.FromArgb(34, 37, 45),
            ForeColor = ForeColor,
            Margin = new Padding(0, 2, 10, 2)
        };
        _refreshCamBtn = CreateButton("Refresh", Color.FromArgb(42, 46, 56));
        _refreshCamBtn.Click += async (_, _) => await LoadCamerasAsync();
        camGrid.Controls.Add(_cameraCombo, 0, 0);
        camGrid.Controls.Add(_refreshCamBtn, 1, 0);
        generalStack.Controls.Add(camGroup);

        var stage1Group = CreateGroup("Deteksi Idle && Tahap 1 (OLED Blackout #000000)", out TableLayoutPanel s1Grid);
        _idleBeforeCheckNum = AddNumericRow(s1Grid, 0, "Mulai cek kamera setelah idle (detik):", 5, 3600, _working.IdleBeforeCheckSeconds);
        _pollIdleNum = AddNumericRow(s1Grid, 1, "Interval cek saat idle (detik):", 2, 120, _working.PollIntervalIdleSeconds);
        _absentCountNum = AddNumericRow(s1Grid, 2, "Gagal deteksi berturut-turut sebelum layar mati:", 1, 20, _working.ConsecutiveAbsentToBlackout);
        _stage1BlackoutChk = AddFullRowCheckBox(s1Grid, 3, "Aktifkan Tahap 1: OLED Blackout instan (0ms wake)", _working.EnableStage1Blackout);
        generalStack.Controls.Add(stage1Group);

        var stage2Group = CreateGroup("Tahap 2 (Matikan Sinyal Monitor / Pixel Refresh)", out TableLayoutPanel s2Grid);
        _stage2SleepChk = AddFullRowCheckBox(s2Grid, 0, "Aktifkan Tahap 2: Matikan sinyal monitor setelah blackout", _working.EnableStage2MonitorSleep);
        _blackoutToSleepNum = AddNumericRow(s2Grid, 1, "Jeda dari Blackout ke Monitor Sleep (detik):", 10, 7200, _working.BlackoutToMonitorSleepSeconds);
        _pollBlackoutNum = AddNumericRow(s2Grid, 2, "Interval cek saat Blackout (detik):", 2, 60, _working.PollIntervalBlackoutSeconds);
        _autoWakeSleepChk = AddFullRowCheckBox(s2Grid, 3, "Auto-nyalakan monitor dari Sleep via webcam", _working.AutoWakeFromSleep);
        _pollSleepNum = AddNumericRow(s2Grid, 4, "Interval cek saat Monitor Sleep (detik):", 3, 120, _working.PollIntervalSleepSeconds);
        generalStack.Controls.Add(stage2Group);

        var startupGroup = CreateGroup("Sistem Windows", out TableLayoutPanel startupGrid);
        _startWithWinChk = AddFullRowCheckBox(startupGrid, 0, "Jalankan otomatis saat Windows startup (Start with Windows)", AppSettings.IsStartWithWindowsEnabled());
        generalStack.Controls.Add(startupGroup);

        // ==================== TAB 2: Deteksi & Gimbal ====================
        var tabDetect = CreateTabPage("Deteksi & Gimbal", out TableLayoutPanel detectStack);

        var roiGroup = CreateGroup("Zona Monitor / Region of Interest (Abaikan Langit-Langit && Tepi)", out TableLayoutPanel roiOuter);
        var roiMatrix = new TableLayoutPanel
        {
            Dock = DockStyle.Top,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ColumnCount = 4,
            Margin = new Padding(0, 0, 0, 4)
        };
        roiMatrix.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        roiMatrix.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50f));
        roiMatrix.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        roiMatrix.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50f));

        _roiLeftNum = AddRoiCell(roiMatrix, 0, 0, "Kiri (%):", 0, 90, _working.RoiLeftPercent);
        _roiRightNum = AddRoiCell(roiMatrix, 2, 0, "Kanan (%):", 10, 100, _working.RoiRightPercent);
        _roiTopNum = AddRoiCell(roiMatrix, 0, 1, "Atas (%):", 0, 90, _working.RoiTopPercent);
        _roiBottomNum = AddRoiCell(roiMatrix, 2, 1, "Bawah (%):", 10, 100, _working.RoiBottomPercent);
        roiOuter.Controls.Add(roiMatrix, 0, 0);
        roiOuter.SetColumnSpan(roiMatrix, 2);

        AddFullRowNote(roiOuter, 1, "Atur 'Atas %' (mis. 15–25%) untuk memotong lampu plafon. Preview kotak kuning ada di Test Kamera.", Color.FromArgb(165, 175, 190));
        detectStack.Controls.Add(roiGroup);

        var gimbalGroup = CreateGroup("Gimbal Insta360 Link 2 (Rentang Depan Monitor)", out TableLayoutPanel gimbalGrid);
        _autoCenterGimbalChk = AddFullRowCheckBox(gimbalGrid, 0, "Kembalikan gimbal ke tengah meja saat mulai cek", _working.AutoCenterGimbalOnCheck);
        _gimbalGuardChk = AddFullRowCheckBox(gimbalGrid, 1, "Abaikan deteksi jika gimbal menghadap luar rentang monitor", _working.EnableGimbalRangeGuard);
        _maxPanDevNum = AddNumericRow(gimbalGrid, 2, "Toleransi Pan kanan/kiri maksimal (± derajat):", 5, 175, (int)Math.Round(_working.MaxPanDeviationDeg));
        _maxTiltDevNum = AddNumericRow(gimbalGrid, 3, "Toleransi Tilt atas/bawah maksimal (± derajat):", 5, 120, (int)Math.Round(_working.MaxTiltDeviationDeg));
        AddFullRowNote(
            gimbalGrid,
            4,
            $"Pusat tersimpan: Pan {_working.DeskCenterPanDeg:+0.#;-0.#;0}°, Tilt {_working.DeskCenterTiltDeg:+0.#;-0.#;0}° (kalibrasi via Test Kamera). Matikan Auto Privacy Mode di Link Controller agar gimbal tidak menunduk.",
            Color.FromArgb(148, 197, 255));
        detectStack.Controls.Add(gimbalGroup);

        var aiGroup = CreateGroup("Sensitivitas AI", out TableLayoutPanel aiGrid);
        (_faceThresholdTrack, _faceThresholdValueLbl) = AddTrackBarRow(aiGrid, 0, "Sensitivitas Wajah (YuNet):", 25, 90, (int)Math.Round(_working.FaceConfidenceThreshold * 100));
        _personFallbackChk = AddFullRowCheckBox(aiGrid, 1, "Aktifkan fallback Tubuh/Orang (NanoDet) — opsional (bisa salah deteksi kursi/baju)", _working.EnablePersonFallback);
        (_personThresholdTrack, _personThresholdValueLbl) = AddTrackBarRow(aiGrid, 2, "Sensitivitas Orang (NanoDet):", 25, 85, (int)Math.Round(_working.PersonConfidenceThreshold * 100));
        detectStack.Controls.Add(aiGroup);

        // ==================== TAB 3: Alternatif & Live ====================
        var tabAlt = CreateTabPage("Alternatif & Live", out TableLayoutPanel altStack);

        var camBusyGroup = CreateGroup("Prioritas Kamera (Default)", out TableLayoutPanel busyGrid);
        _skipBusyChk = AddFullRowCheckBox(busyGrid, 0, "Skip otomatis jika kamera sedang dipakai app lain (OBS/Zoom/Discord)", _working.SkipWhenOtherAppUsesCamera);
        AddFullRowNote(busyGrid, 1, "Saat kamera dipakai live streaming atau meeting, OledPresenceGuard tidak berebut webcam dan menganggap Anda hadir.", Color.FromArgb(165, 175, 190));
        altStack.Controls.Add(camBusyGroup);

        var micGroup = CreateGroup("Opsi 1 — Deteksi Aktivitas Mikrofon (Default: Nonaktif)", out TableLayoutPanel micGrid);
        _micGuardChk = AddFullRowCheckBox(micGrid, 0, "Aktifkan deteksi mikrofon (WASAPI peak & status pakai mic)", _working.EnableMicActivityGuard);
        _micInUseAsPresentChk = AddFullRowCheckBox(micGrid, 1, "Anggap hadir selama mikrofon sedang dipakai app lain (OBS/Discord)", _working.TreatMicInUseAsPresent);
        (_micPeakTrack, _micPeakValueLbl) = AddTrackBarRow(micGrid, 2, "Ambang suara mic aktif (%):", 1, 50, _working.MicPeakThresholdPercent);
        altStack.Controls.Add(micGroup);

        var appGroup = CreateGroup("Opsi 2 — Whitelist Aplikasi && Fullscreen (Default: Nonaktif)", out TableLayoutPanel appGrid);
        _appWhitelistChk = AddFullRowCheckBox(appGrid, 0, "Aktifkan guard aplikasi whitelist & fullscreen", _working.EnableAppWhitelistGuard);
        _fullscreenPauseChk = AddFullRowCheckBox(appGrid, 1, "Anggap hadir saat game/aplikasi fullscreen aktif", _working.PauseOnFullscreenApp);
        var wlLabel = CreateRowLabel("Daftar proses whitelist (pisahkan koma):");
        _whitelistBox = new TextBox
        {
            Dock = DockStyle.Fill,
            Text = _working.WhitelistedProcesses,
            BackColor = Color.FromArgb(34, 37, 45),
            ForeColor = ForeColor,
            BorderStyle = BorderStyle.FixedSingle,
            Margin = new Padding(0, 4, 0, 4)
        };
        appGrid.Controls.Add(wlLabel, 0, 2);
        appGrid.Controls.Add(_whitelistBox, 1, 2);
        altStack.Controls.Add(appGroup);

        var dimmerGroup = CreateGroup("Opsi 3 — OLED Dimmer Saat Live/Skip (Default: Nonaktif)", out TableLayoutPanel dimGrid);
        _liveDimmerChk = AddFullRowCheckBox(dimGrid, 0, "Redupkan layar otomatis (click-through) saat idle di mode live/skip", _working.EnableLiveDimmer);
        (_dimmerOpacityTrack, _dimmerOpacityValueLbl) = AddTrackBarRow(dimGrid, 1, "Tingkat kegelapan Dimmer (%):", 30, 92, _working.DimmerOpacityPercent);
        _dimmerIdleNum = AddNumericRow(dimGrid, 2, "Mulai redup setelah idle (detik):", 10, 3600, _working.DimmerIdleSeconds);
        AddFullRowNote(dimGrid, 3, "Overlay gelap tembus klik (click-through) agar preview/chat OBS tetap terlihat sambil menjaga OLED dari burn-in.", Color.FromArgb(165, 175, 190));
        altStack.Controls.Add(dimmerGroup);

        _tabControl.TabPages.Add(tabGeneral);
        _tabControl.TabPages.Add(tabDetect);
        _tabControl.TabPages.Add(tabAlt);

        var bottomPanel = new TableLayoutPanel
        {
            Dock = DockStyle.Bottom,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ColumnCount = 3,
            RowCount = 1,
            BackColor = Color.FromArgb(26, 28, 35),
            Padding = new Padding(14, 10, 14, 10),
            Margin = new Padding(0)
        };
        bottomPanel.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));
        bottomPanel.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        bottomPanel.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        bottomPanel.RowStyles.Add(new RowStyle(SizeType.AutoSize));

        _saveBtn = CreateButton("Simpan", Color.FromArgb(37, 99, 235));
        _saveBtn.Anchor = AnchorStyles.Right;
        _saveBtn.Margin = new Padding(0, 0, 10, 0);
        _saveBtn.Click += OnSaveClicked;

        _cancelBtn = CreateButton("Batal", Color.FromArgb(42, 46, 56));
        _cancelBtn.Anchor = AnchorStyles.Right;
        _cancelBtn.Margin = new Padding(0);
        _cancelBtn.Click += (_, _) =>
        {
            DialogResult = DialogResult.Cancel;
            Close();
        };

        bottomPanel.Controls.Add(_saveBtn, 1, 0);
        bottomPanel.Controls.Add(_cancelBtn, 2, 0);

        AcceptButton = _saveBtn;
        CancelButton = _cancelBtn;

        Controls.Add(_tabControl);
        Controls.Add(bottomPanel);
    }

    public TabControl TabsForLayoutCheck => _tabControl;
    public Button SaveButtonForLayoutCheck => _saveBtn;
    public Button CancelButtonForLayoutCheck => _cancelBtn;

    protected override async void OnShown(EventArgs e)
    {
        base.OnShown(e);
        await LoadCamerasAsync();
    }

    private async Task LoadCamerasAsync()
    {
        _refreshCamBtn.Enabled = false;
        try
        {
            _cameras = (await _controller.RefreshCamerasAsync()).ToList();
            _cameraCombo.Items.Clear();

            if (_cameras.Count == 0)
            {
                _cameraCombo.Items.Add("(Tidak ada kamera terdeteksi)");
                _cameraCombo.SelectedIndex = 0;
                return;
            }

            CameraInfo? selected = CameraService.PickCamera(_cameras, _working.PreferredCameraId);
            int selectedIdx = 0;
            for (int i = 0; i < _cameras.Count; i++)
            {
                _cameraCombo.Items.Add(_cameras[i].Name);
                if (selected != null && string.Equals(_cameras[i].Id, selected.Id, StringComparison.OrdinalIgnoreCase))
                {
                    selectedIdx = i;
                }
            }
            _cameraCombo.SelectedIndex = selectedIdx;
        }
        finally
        {
            _refreshCamBtn.Enabled = true;
        }
    }

    private void OnSaveClicked(object? sender, EventArgs e)
    {
        if (!_stage1BlackoutChk.Checked && !_stage2SleepChk.Checked)
        {
            MessageBox.Show(
                "Minimal salah satu dari Tahap 1 (OLED Blackout) atau Tahap 2 (Monitor Sleep) harus aktif.",
                "Pengaturan Tidak Valid",
                MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            return;
        }

        if (_cameras.Count > 0 && _cameraCombo.SelectedIndex >= 0 && _cameraCombo.SelectedIndex < _cameras.Count)
        {
            CameraInfo chosen = _cameras[_cameraCombo.SelectedIndex];
            _working.PreferredCameraId = chosen.Id;
            _working.PreferredCameraName = chosen.Name;
        }

        _working.IdleBeforeCheckSeconds = (int)_idleBeforeCheckNum.Value;
        _working.PollIntervalIdleSeconds = (int)_pollIdleNum.Value;
        _working.ConsecutiveAbsentToBlackout = (int)_absentCountNum.Value;

        _working.EnableStage1Blackout = _stage1BlackoutChk.Checked;
        _working.EnableStage2MonitorSleep = _stage2SleepChk.Checked;
        _working.BlackoutToMonitorSleepSeconds = (int)_blackoutToSleepNum.Value;
        _working.PollIntervalBlackoutSeconds = (int)_pollBlackoutNum.Value;
        _working.AutoWakeFromSleep = _autoWakeSleepChk.Checked;
        _working.PollIntervalSleepSeconds = (int)_pollSleepNum.Value;

        _working.RoiLeftPercent = (int)_roiLeftNum.Value;
        _working.RoiRightPercent = (int)_roiRightNum.Value;
        _working.RoiTopPercent = (int)_roiTopNum.Value;
        _working.RoiBottomPercent = (int)_roiBottomNum.Value;

        _working.AutoCenterGimbalOnCheck = _autoCenterGimbalChk.Checked;
        _working.EnableGimbalRangeGuard = _gimbalGuardChk.Checked;
        _working.MaxPanDeviationDeg = (double)_maxPanDevNum.Value;
        _working.MaxTiltDeviationDeg = (double)_maxTiltDevNum.Value;

        _working.FaceConfidenceThreshold = _faceThresholdTrack.Value / 100f;
        _working.EnablePersonFallback = _personFallbackChk.Checked;
        _working.PersonConfidenceThreshold = _personThresholdTrack.Value / 100f;

        _working.SkipWhenOtherAppUsesCamera = _skipBusyChk.Checked;
        _working.EnableMicActivityGuard = _micGuardChk.Checked;
        _working.TreatMicInUseAsPresent = _micInUseAsPresentChk.Checked;
        _working.MicPeakThresholdPercent = _micPeakTrack.Value;

        _working.EnableAppWhitelistGuard = _appWhitelistChk.Checked;
        _working.PauseOnFullscreenApp = _fullscreenPauseChk.Checked;
        _working.WhitelistedProcesses = _whitelistBox.Text.Trim();

        _working.EnableLiveDimmer = _liveDimmerChk.Checked;
        _working.DimmerOpacityPercent = _dimmerOpacityTrack.Value;
        _working.DimmerIdleSeconds = (int)_dimmerIdleNum.Value;

        _working.Save();
        AppSettings.SetStartWithWindows(_startWithWinChk.Checked);
        _controller.UpdateSettings(_working);
        NativeMethods.NotifyNativeTrayReloadSettings();

        DialogResult = DialogResult.OK;
        Close();
    }

    private TabPage CreateTabPage(string title, out TableLayoutPanel stack)
    {
        var page = new TabPage(title)
        {
            BackColor = Color.FromArgb(20, 22, 27),
            ForeColor = ForeColor,
            Padding = new Padding(12),
            AutoScroll = true
        };

        stack = new TableLayoutPanel
        {
            Dock = DockStyle.Top,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ColumnCount = 1,
            Margin = new Padding(0),
            Padding = new Padding(0)
        };
        stack.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));

        page.Controls.Add(stack);
        return page;
    }

    private GroupBox CreateGroup(string title, out TableLayoutPanel grid)
    {
        var group = new GroupBox
        {
            Text = title,
            Dock = DockStyle.Top,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ForeColor = Color.FromArgb(200, 210, 228),
            BackColor = Color.FromArgb(26, 28, 35),
            Margin = new Padding(0, 0, 0, 10),
            Padding = new Padding(12, 8, 12, 10)
        };

        grid = new TableLayoutPanel
        {
            Dock = DockStyle.Top,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            ColumnCount = 2,
            Margin = new Padding(0),
            Padding = new Padding(0)
        };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

        group.Controls.Add(grid);
        return group;
    }

    private Label CreateRowLabel(string text)
    {
        return new Label
        {
            Text = text,
            AutoSize = true,
            Dock = DockStyle.Fill,
            UseMnemonic = false,
            TextAlign = ContentAlignment.MiddleLeft,
            ForeColor = ForeColor,
            Margin = new Padding(0, 4, 10, 4)
        };
    }

    private NumericUpDown AddNumericRow(TableLayoutPanel grid, int row, string labelText, int min, int max, int value)
    {
        var lbl = CreateRowLabel(labelText);
        var num = new NumericUpDown
        {
            Width = 84,
            Minimum = min,
            Maximum = max,
            Value = Math.Clamp(value, min, max),
            Anchor = AnchorStyles.Right,
            BackColor = Color.FromArgb(34, 37, 45),
            ForeColor = ForeColor,
            Margin = new Padding(0, 3, 0, 3)
        };

        grid.Controls.Add(lbl, 0, row);
        grid.Controls.Add(num, 1, row);
        return num;
    }

    private NumericUpDown AddRoiCell(TableLayoutPanel matrix, int col, int row, string labelText, int min, int max, int value)
    {
        var lbl = new Label
        {
            Text = labelText,
            AutoSize = true,
            UseMnemonic = false,
            Anchor = AnchorStyles.Left,
            TextAlign = ContentAlignment.MiddleLeft,
            ForeColor = ForeColor,
            Margin = new Padding(0, 6, 6, 4)
        };
        var num = new NumericUpDown
        {
            Width = 72,
            Minimum = min,
            Maximum = max,
            Value = Math.Clamp(value, min, max),
            Anchor = AnchorStyles.Left,
            BackColor = Color.FromArgb(34, 37, 45),
            ForeColor = ForeColor,
            Margin = new Padding(0, 3, 16, 3)
        };
        matrix.Controls.Add(lbl, col, row);
        matrix.Controls.Add(num, col + 1, row);
        return num;
    }

    private CheckBox AddFullRowCheckBox(TableLayoutPanel grid, int row, string text, bool checkedVal)
    {
        var chk = new CheckBox
        {
            Text = text,
            Checked = checkedVal,
            AutoSize = true,
            Dock = DockStyle.Fill,
            UseMnemonic = false,
            ForeColor = ForeColor,
            Margin = new Padding(0, 4, 0, 4)
        };
        grid.Controls.Add(chk, 0, row);
        grid.SetColumnSpan(chk, 2);
        return chk;
    }

    private void AddFullRowNote(TableLayoutPanel grid, int row, string text, Color color)
    {
        var lbl = new Label
        {
            Text = text,
            AutoSize = true,
            Dock = DockStyle.Fill,
            UseMnemonic = false,
            ForeColor = color,
            Font = new Font("Segoe UI", 8.5f),
            Margin = new Padding(0, 4, 0, 2)
        };
        grid.Controls.Add(lbl, 0, row);
        grid.SetColumnSpan(lbl, 2);
    }

    private (TrackBar Track, Label ValueLabel) AddTrackBarRow(
        TableLayoutPanel grid,
        int row,
        string labelText,
        int min,
        int max,
        int value)
    {
        var lbl = CreateRowLabel(labelText);

        var holder = new FlowLayoutPanel
        {
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            WrapContents = false,
            Anchor = AnchorStyles.Right,
            Margin = new Padding(0, 2, 0, 2),
            Padding = new Padding(0)
        };

        var track = new TrackBar
        {
            Width = 180,
            Minimum = min,
            Maximum = max,
            TickFrequency = Math.Max(5, (max - min) / 10),
            AutoSize = true,
            Value = Math.Clamp(value, min, max),
            Margin = new Padding(0)
        };

        var valLbl = new Label
        {
            AutoSize = true,
            Text = $"{track.Value}%",
            TextAlign = ContentAlignment.MiddleRight,
            ForeColor = ForeColor,
            Margin = new Padding(6, 6, 0, 0)
        };

        track.ValueChanged += (_, _) => valLbl.Text = $"{track.Value}%";

        holder.Controls.Add(track);
        holder.Controls.Add(valLbl);

        grid.Controls.Add(lbl, 0, row);
        grid.Controls.Add(holder, 1, row);
        return (track, valLbl);
    }

    private Button CreateButton(string text, Color backColor)
    {
        return new Button
        {
            Text = text,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            Padding = new Padding(14, 5, 14, 5),
            FlatStyle = FlatStyle.Flat,
            BackColor = backColor,
            ForeColor = ForeColor
        };
    }
}
