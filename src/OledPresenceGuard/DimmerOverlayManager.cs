namespace OledPresenceGuard;

public sealed class DimmerOverlayManager : IDisposable
{
    private readonly Control _uiDispatcher;
    private readonly List<DimmerForm> _forms = [];
    private bool _isVisible;
    private bool _disposed;

    public DimmerOverlayManager(Control uiDispatcher)
    {
        _uiDispatcher = uiDispatcher;
    }

    public bool IsVisible => Volatile.Read(ref _isVisible);

    public void ShowDimmer(double opacity)
    {
        if (_disposed) return;
        double clampedOpacity = Math.Clamp(opacity, 0.30, 0.92);

        RunOnUi(() =>
        {
            if (_disposed) return;

            if (_isVisible && _forms.Count > 0)
            {
                foreach (DimmerForm f in _forms)
                {
                    if (Math.Abs(f.Opacity - clampedOpacity) > 0.01)
                    {
                        f.Opacity = clampedOpacity;
                    }
                    NativeMethods.EnsureTopMost(f.Handle);
                }
                return;
            }

            ClearFormsOnUi();
            foreach (Screen screen in Screen.AllScreens)
            {
                var form = new DimmerForm(screen.Bounds, clampedOpacity);
                _forms.Add(form);
                form.Show();
                NativeMethods.EnsureTopMost(form.Handle);
            }

            Volatile.Write(ref _isVisible, true);
        });
    }

    public void HideDimmer()
    {
        if (_disposed) return;
        RunOnUi(() =>
        {
            if (_disposed) return;
            ClearFormsOnUi();
            Volatile.Write(ref _isVisible, false);
        });
    }

    public IntPtr GetPrimaryOverlayHandle()
    {
        IntPtr handle = IntPtr.Zero;
        RunOnUi(() =>
        {
            if (_forms.Count > 0 && !_forms[0].IsDisposed)
            {
                handle = _forms[0].Handle;
            }
        });
        return handle;
    }

    private void ClearFormsOnUi()
    {
        foreach (DimmerForm form in _forms)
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
    }

    private sealed class DimmerForm : Form
    {
        private const int WsExTransparent = 0x00000020;
        private const int WsExToolWindow = 0x00000080;
        private const int WsExLayered = 0x00080000;
        private const int WsExNoActivate = 0x08000000;

        public DimmerForm(Rectangle bounds, double opacity)
        {
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            Bounds = bounds;
            BackColor = Color.Black;
            ForeColor = Color.Black;
            ShowInTaskbar = false;
            TopMost = true;
            Opacity = opacity;
            DoubleBuffered = false;
        }

        protected override bool ShowWithoutActivation => true;

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= WsExLayered | WsExTransparent | WsExToolWindow | WsExNoActivate;
                return cp;
            }
        }
    }
}
