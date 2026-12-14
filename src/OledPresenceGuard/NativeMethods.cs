using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32;

namespace OledPresenceGuard;

internal static class NativeMethods
{
    private const int WmSysCommand = 0x0112;
    private static readonly IntPtr ScMonitorPower = new(0xF170);
    private static readonly IntPtr MonitorPowerOff = new(2);
    private static readonly IntPtr HwndTopMost = new(-1);
    private const uint SwpNoMove = 0x0002;
    private const uint SwpNoSize = 0x0001;
    private const uint SwpNoActivate = 0x0010;
    private const uint SwpShowWindow = 0x0040;

    private const uint InputMouse = 0;
    private const uint MouseEventFMove = 0x0001;

    [Flags]
    private enum ExecutionState : uint
    {
        EsSystemRequired = 0x00000001,
        EsDisplayRequired = 0x00000002
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct LastInputInfo
    {
        public uint cbSize;
        public uint dwTime;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct XInputGamepad
    {
        public ushort wButtons;
        public byte bLeftTrigger;
        public byte bRightTrigger;
        public short sThumbLX;
        public short sThumbLY;
        public short sThumbRX;
        public short sThumbRY;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct XInputState
    {
        public uint dwPacketNumber;
        public XInputGamepad Gamepad;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Input
    {
        public uint type;
        public InputUnion U;
    }

    [StructLayout(LayoutKind.Explicit)]
    private struct InputUnion
    {
        [FieldOffset(0)]
        public MouseInput mi;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MouseInput
    {
        public int dx;
        public int dy;
        public uint mouseData;
        public uint dwFlags;
        public uint time;
        public IntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IconInfo
    {
        public bool fIcon;
        public int xHotspot;
        public int yHotspot;
        public IntPtr hbmMask;
        public IntPtr hbmColor;
    }

    [DllImport("user32.dll")]
    private static extern bool GetLastInputInfo(ref LastInputInfo plii);

    [DllImport("kernel32.dll")]
    private static extern ulong GetTickCount64();

    [DllImport("user32.dll")]
    private static extern bool PostMessage(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint nInputs, Input[] pInputs, int cbSize);

    [DllImport("kernel32.dll")]
    private static extern uint SetThreadExecutionState(ExecutionState esFlags);

    [DllImport("user32.dll")]
    private static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int x, int y, int cx, int cy, uint uFlags);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr CreateCursor(
        IntPtr hInst,
        int xHotSpot,
        int yHotSpot,
        int nWidth,
        int nHeight,
        byte[] pvANDPlane,
        byte[] pvXORPlane);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool DestroyCursor(IntPtr hCursor);

    [DllImport("user32.dll")]
    public static extern IntPtr SetCursor(IntPtr hCursor);

    private const int ProcessPowerThrottling = 4;
    private const uint ProcessPowerThrottlingCurrentVersion = 1;
    private const uint ProcessPowerThrottlingExecutionSpeed = 0x1;

    [StructLayout(LayoutKind.Sequential)]
    private struct ProcessPowerThrottlingState
    {
        public uint Version;
        public uint ControlMask;
        public uint StateMask;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetProcessInformation(
        IntPtr hProcess,
        int processInformationClass,
        ref ProcessPowerThrottlingState processInformation,
        uint processInformationSize);

    [DllImport("shell32.dll")]
    private static extern int SHQueryUserNotificationState(out int pquns);

    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")]
    private static extern IntPtr GetWindowLongPtr64(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll", EntryPoint = "GetWindowLongW")]
    private static extern int GetWindowLong32(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr FindWindowW(string lpClassName, string? lpWindowName);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern uint RegisterWindowMessageW(string lpString);

    [DllImport("kernel32.dll")]
    private static extern bool SetProcessWorkingSetSize(IntPtr hProcess, IntPtr dwMinimumWorkingSetSize, IntPtr dwMaximumWorkingSetSize);

    [DllImport("xinput1_4.dll", EntryPoint = "XInputGetState")]
    private static extern uint XInputGetState14(uint dwUserIndex, out XInputState pState);

    [DllImport("xinput9_1_0.dll", EntryPoint = "XInputGetState")]
    private static extern uint XInputGetState910(uint dwUserIndex, out XInputState pState);

    private static readonly uint[] LastGamepadPackets = new uint[4];
    private static readonly bool[] GamepadInitialized = new bool[4];
    private static long _lastGamepadActivityTick = 0;
    private static int _xinputMode = 0; // 0 = auto, 1 = 1_4, 2 = 9_1_0, -1 = unavailable

    public static TimeSpan GetMouseKeyboardIdleDuration()
    {
        var lii = new LastInputInfo
        {
            cbSize = (uint)Marshal.SizeOf<LastInputInfo>()
        };
        if (!GetLastInputInfo(ref lii))
        {
            return TimeSpan.Zero;
        }

        // dwTime wraps every ~49.7 days (uint32 milliseconds); subtract in uint32 to handle wrap cleanly.
        uint now32 = unchecked((uint)GetTickCount64());
        uint idleMs = unchecked(now32 - lii.dwTime);
        return TimeSpan.FromMilliseconds(idleMs);
    }

    public static TimeSpan GetEffectiveIdleDuration()
    {
        TimeSpan mkIdle = GetMouseKeyboardIdleDuration();
        PollGamepadActivity();

        long lastPad = Volatile.Read(ref _lastGamepadActivityTick);
        if (lastPad == 0)
        {
            return mkIdle;
        }

        long now = Environment.TickCount64;
        long padIdleMs = Math.Max(0, now - lastPad);
        TimeSpan padIdle = TimeSpan.FromMilliseconds(padIdleMs);
        return padIdle < mkIdle ? padIdle : mkIdle;
    }

    public static TimeSpan GetEffectiveIdleDuration(int idleThresholdSeconds)
    {
        TimeSpan mkIdle = GetMouseKeyboardIdleDuration();
        double skipGamepadThreshold = Math.Max(5.0, idleThresholdSeconds - 12.0);
        if (mkIdle.TotalSeconds < skipGamepadThreshold)
        {
            return mkIdle;
        }

        return GetEffectiveIdleDuration();
    }

    public static bool HasRecentGamepadActivity(int withinMs = 1000)
    {
        PollGamepadActivity();
        long lastPad = Volatile.Read(ref _lastGamepadActivityTick);
        if (lastPad == 0)
        {
            return false;
        }

        return (Environment.TickCount64 - lastPad) <= withinMs;
    }

    private static void PollGamepadActivity()
    {
        if (_xinputMode == -1)
        {
            return;
        }

        for (uint i = 0; i < 4; i++)
        {
            if (!TryGetXInputState(i, out XInputState state))
            {
                GamepadInitialized[i] = false;
                continue;
            }

            bool activeInput = state.Gamepad.wButtons != 0
                || state.Gamepad.bLeftTrigger > 30
                || state.Gamepad.bRightTrigger > 30
                || Math.Abs((int)state.Gamepad.sThumbLX) > 8500
                || Math.Abs((int)state.Gamepad.sThumbLY) > 8500
                || Math.Abs((int)state.Gamepad.sThumbRX) > 8500
                || Math.Abs((int)state.Gamepad.sThumbRY) > 8500;

            if (!GamepadInitialized[i])
            {
                GamepadInitialized[i] = true;
                LastGamepadPackets[i] = state.dwPacketNumber;
                if (activeInput)
                {
                    Volatile.Write(ref _lastGamepadActivityTick, Environment.TickCount64);
                }
            }
            else if (state.dwPacketNumber != LastGamepadPackets[i] || activeInput)
            {
                LastGamepadPackets[i] = state.dwPacketNumber;
                Volatile.Write(ref _lastGamepadActivityTick, Environment.TickCount64);
            }
        }
    }

    private static bool TryGetXInputState(uint userIndex, out XInputState state)
    {
        state = default;
        if (_xinputMode == 0 || _xinputMode == 1)
        {
            try
            {
                uint res = XInputGetState14(userIndex, out state);
                _xinputMode = 1;
                return res == 0;
            }
            catch (DllNotFoundException)
            {
                _xinputMode = 2;
            }
            catch (EntryPointNotFoundException)
            {
                _xinputMode = 2;
            }
        }

        if (_xinputMode == 2)
        {
            try
            {
                uint res = XInputGetState910(userIndex, out state);
                return res == 0;
            }
            catch (DllNotFoundException)
            {
                _xinputMode = -1;
            }
            catch (EntryPointNotFoundException)
            {
                _xinputMode = -1;
            }
        }

        return false;
    }

    public static void TurnOffMonitors(IntPtr hostWindowHandle)
    {
        if (hostWindowHandle != IntPtr.Zero)
        {
            PostMessage(hostWindowHandle, WmSysCommand, ScMonitorPower, MonitorPowerOff);
        }
    }

    public static void WakeMonitors()
    {
        SetThreadExecutionState(ExecutionState.EsDisplayRequired | ExecutionState.EsSystemRequired);

        var inputs = new Input[2];
        inputs[0] = new Input
        {
            type = InputMouse,
            U = new InputUnion
            {
                mi = new MouseInput
                {
                    dx = 1,
                    dy = 0,
                    dwFlags = MouseEventFMove
                }
            }
        };
        inputs[1] = new Input
        {
            type = InputMouse,
            U = new InputUnion
            {
                mi = new MouseInput
                {
                    dx = -1,
                    dy = 0,
                    dwFlags = MouseEventFMove
                }
            }
        };

        SendInput((uint)inputs.Length, inputs, Marshal.SizeOf<Input>());
    }

    public static void EnsureTopMost(IntPtr hwnd)
    {
        if (hwnd != IntPtr.Zero)
        {
            SetWindowPos(hwnd, HwndTopMost, 0, 0, 0, 0, SwpNoMove | SwpNoSize | SwpNoActivate | SwpShowWindow);
        }
    }

    public static Cursor CreateInvisibleCursor(out IntPtr rawHandle)
    {
        // 32x32 1bpp planes = 128 bytes each.
        // In Windows GDI cursors: AND=1 & XOR=0 => 100% transparent pixel.
        byte[] andPlane = new byte[128];
        Array.Fill(andPlane, (byte)0xFF);
        byte[] xorPlane = new byte[128];

        rawHandle = CreateCursor(IntPtr.Zero, 0, 0, 32, 32, andPlane, xorPlane);
        if (rawHandle != IntPtr.Zero)
        {
            return new Cursor(rawHandle);
        }

        return Cursors.Default;
    }

    public static void EnableEfficiencyMode()
    {
        try
        {
            using Process proc = Process.GetCurrentProcess();
            proc.PriorityClass = ProcessPriorityClass.BelowNormal;

            var state = new ProcessPowerThrottlingState
            {
                Version = ProcessPowerThrottlingCurrentVersion,
                ControlMask = ProcessPowerThrottlingExecutionSpeed,
                StateMask = ProcessPowerThrottlingExecutionSpeed
            };
            SetProcessInformation(
                proc.Handle,
                ProcessPowerThrottling,
                ref state,
                (uint)Marshal.SizeOf<ProcessPowerThrottlingState>());
        }
        catch
        {
            // Ignore on older Windows versions or restricted environments.
        }
    }

    public static void NotifyNativeTrayReloadSettings()
    {
        try
        {
            IntPtr hwnd = FindWindowW("OledPresenceGuardNativeTray", null);
            if (hwnd != IntPtr.Zero)
            {
                uint msg = RegisterWindowMessageW("OledPresenceGuard_ReloadSettings");
                if (msg != 0)
                {
                    PostMessage(hwnd, unchecked((int)msg), IntPtr.Zero, IntPtr.Zero);
                }
            }
        }
        catch { }
    }

    public static void NotifyNativeTrayPreviewState(bool suspended)
    {
        try
        {
            IntPtr hwnd = FindWindowW("OledPresenceGuardNativeTray", null);
            if (hwnd != IntPtr.Zero)
            {
                uint msg = RegisterWindowMessageW("OledPresenceGuard_PreviewState");
                if (msg != 0)
                {
                    PostMessage(hwnd, unchecked((int)msg), suspended ? new IntPtr(1) : IntPtr.Zero, IntPtr.Zero);
                }
            }
        }
        catch { }
    }

    public static void TrimWorkingSet()
    {
        try
        {
            using Process proc = Process.GetCurrentProcess();
            SetProcessWorkingSetSize(proc.Handle, new IntPtr(-1), new IntPtr(-1));
        }
        catch
        {
            // Best-effort memory trim.
        }
    }

    public static bool IsWebcamInUseByOtherApp() =>
        IsConsentDeviceInUseByOtherApp(@"Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\webcam");

    public static bool IsMicrophoneInUseByOtherApp() =>
        IsConsentDeviceInUseByOtherApp(@"Software\Microsoft\Windows\CurrentVersion\CapabilityAccessManager\ConsentStore\microphone");

    public static int GetUserNotificationState()
    {
        try
        {
            return SHQueryUserNotificationState(out int state) == 0 ? state : -1;
        }
        catch
        {
            return -1;
        }
    }

    public static bool IsFullscreenAppActive()
    {
        int state = GetUserNotificationState();
        // 2 = QUNS_BUSY, 3 = QUNS_RUNNING_D3D_FULL_SCREEN, 4 = QUNS_PRESENTATION_MODE
        return state is 2 or 3 or 4;
    }

    public static bool IsAnyWhitelistedProcessRunning(string csvList)
    {
        if (string.IsNullOrWhiteSpace(csvList))
        {
            return false;
        }

        string[] tokens = csvList.Split([',', ';', '\r', '\n'], StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        foreach (string rawToken in tokens)
        {
            string name = rawToken.Trim();
            if (name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase))
            {
                name = name[..^4].Trim();
            }

            if (string.IsNullOrWhiteSpace(name))
            {
                continue;
            }

            try
            {
                Process[] procs = Process.GetProcessesByName(name);
                try
                {
                    if (procs.Length > 0)
                    {
                        return true;
                    }
                }
                finally
                {
                    foreach (Process p in procs)
                    {
                        p.Dispose();
                    }
                }
            }
            catch
            {
                // Ignore invalid process query names.
            }
        }

        return false;
    }

    public static long GetWindowExStyle(IntPtr hwnd)
    {
        if (hwnd == IntPtr.Zero) return 0;
        const int gwlExStyle = -20;
        return IntPtr.Size == 8
            ? GetWindowLongPtr64(hwnd, gwlExStyle).ToInt64()
            : GetWindowLong32(hwnd, gwlExStyle);
    }

    private static bool IsConsentDeviceInUseByOtherApp(string consentPath)
    {
        string selfExeName = Path.GetFileName(Environment.ProcessPath ?? "OledPresenceGuard.exe");

        try
        {
            using RegistryKey? root = Registry.CurrentUser.OpenSubKey(consentPath, writable: false);
            if (root == null)
            {
                return false;
            }

            if (HasActiveConsentSubkey(root, selfExeName))
            {
                return true;
            }

            using RegistryKey? nonPackaged = root.OpenSubKey("NonPackaged", writable: false);
            if (nonPackaged != null && HasActiveConsentSubkey(nonPackaged, selfExeName))
            {
                return true;
            }
        }
        catch
        {
            // Ignore registry access failures.
        }

        return false;
    }

    private static bool HasActiveConsentSubkey(RegistryKey parent, string selfExeName)
    {
        foreach (string subKeyName in parent.GetSubKeyNames())
        {
            if (string.Equals(subKeyName, "NonPackaged", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (subKeyName.EndsWith(selfExeName, StringComparison.OrdinalIgnoreCase)
                || subKeyName.Contains($"#{selfExeName}", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            try
            {
                using RegistryKey? sub = parent.OpenSubKey(subKeyName, writable: false);
                if (sub == null)
                {
                    continue;
                }

                object? startObj = sub.GetValue("LastUsedTimeStart");
                object? stopObj = sub.GetValue("LastUsedTimeStop");
                if (startObj is long start && stopObj is long stop && start > 0 && stop == 0)
                {
                    return true;
                }
            }
            catch
            {
                // Ignore individual subkey read issues.
            }
        }

        return false;
    }
}
