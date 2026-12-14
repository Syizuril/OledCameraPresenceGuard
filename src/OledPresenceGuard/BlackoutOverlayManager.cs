namespace OledPresenceGuard;

public sealed class BlackoutOverlayManager : IDisposable
{
    private readonly Control _uiDispatcher;
    private readonly Func<int> _getJitterThresholdPx;
    private readonly List<BlackoutForm> _forms = [];
    private readonly Cursor _invisibleCursor;
    private readonly IntPtr _invisibleCursorHandle;
    private bool _isVisible;
    private bool _disposed;

    public event Action? WakeRequested;

    public BlackoutOverlayManager(Control uiDispatcher, Func<int> getJitterThresholdPx)
    {
        _uiDispatcher = uiDispatcher;
        _getJitterThresholdPx = getJitterThresholdPx;
        _invisibleCursor = NativeMethods.CreateInvisibleCursor(out _invisibleCursorHandle);
    }

    public bool IsVisible => Volatile.Read(ref _isVisible);

    public void ShowOverlays()
    {
        if (_disposed) return;
        RunOnUi(() =>
        {
            if (_disposed || _isVisible) return;

            ClearFormsOnUi();
            Point initialCursor = Cursor.Position;
            int jitterPx = _getJitterThresholdPx();

            foreach (Screen screen in Screen.AllScreens)
            {
                var form = new BlackoutForm(screen.Bounds, initialCursor, jitterPx, _invisibleCursor, OnUserWake);
                _forms.Add(form);
                form.Show();
                NativeMethods.EnsureTopMost(form.Handle);
            }

            NativeMethods.SetCursor(IntPtr.Zero);
            Volatile.Write(ref _isVisible, true);
        });
    }

    public void HideOverlays()
    {
        if (_disposed) return;
        RunOnUi(() =>
        {
            if (_disposed) return;
            ClearFormsOnUi();
            Volatile.Write(ref _isVisible, false);
        });
    }

    private void OnUserWake()
    {
        HideOverlays();
        WakeRequested?.Invoke();
    }

    private void ClearFormsOnUi()
    {
        foreach (BlackoutForm form in _forms)
        {
            try
            {
                form.Close();
                form.Dispose();
            }
            catch
            {
                // Ignore cleanup errors.
            }
        }
        _forms.Clear();
    }

    private void RunOnUi(Action action)
    {
        if (_uiDispatcher.IsDisposed)
        {
            return;
        }

        if (_uiDispatcher.InvokeRequired)
        {
            try { _uiDispatcher.Invoke(action); } catch { }
        }
        else
        {
            action();
        }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        RunOnUi(ClearFormsOnUi);
        if (_invisibleCursor != Cursors.Default)
        {
            _invisibleCursor.Dispose();
        }
        if (_invisibleCursorHandle != IntPtr.Zero)
        {
            NativeMethods.DestroyCursor(_invisibleCursorHandle);
        }
    }

    private sealed class BlackoutForm : Form
    {
        private const int WmSetCursor = 0x0020;

        private readonly Point _initialCursor;
        private readonly int _jitterThresholdPx;
        private readonly Action _onWake;
        private readonly long _shownAtTick;
        private bool _triggered;

        public BlackoutForm(
            Rectangle bounds,
            Point initialCursor,
            int jitterThresholdPx,
            Cursor invisibleCursor,
            Action onWake)
        {
            _initialCursor = initialCursor;
            _jitterThresholdPx = jitterThresholdPx;
            _onWake = onWake;
            _shownAtTick = Environment.TickCount64;

            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            Bounds = bounds;
            BackColor = Color.Black;
            ForeColor = Color.Black;
            ShowInTaskbar = false;
            TopMost = true;
            KeyPreview = true;
            Cursor = invisibleCursor;
            DoubleBuffered = false;
        }

        protected override bool ShowWithoutActivation => false;

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            NativeMethods.SetCursor(IntPtr.Zero);
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == WmSetCursor)
            {
                NativeMethods.SetCursor(IntPtr.Zero);
                m.Result = (IntPtr)1;
                return;
            }

            base.WndProc(ref m);
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            if (_triggered || (Environment.TickCount64 - _shownAtTick) < 300)
            {
                return;
            }

            Point current = Cursor.Position;
            int dx = Math.Abs(current.X - _initialCursor.X);
            int dy = Math.Abs(current.Y - _initialCursor.Y);
            if (dx > _jitterThresholdPx || dy > _jitterThresholdPx)
            {
                TriggerWake();
            }
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            TriggerWake();
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            TriggerWake();
        }

        protected override void OnPreviewKeyDown(PreviewKeyDownEventArgs e)
        {
            base.OnPreviewKeyDown(e);
            TriggerWake();
        }

        private void TriggerWake()
        {
            if (_triggered) return;
            _triggered = true;
            _onWake();
        }
    }
}
