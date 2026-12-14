using System.Runtime.InteropServices;

namespace OledPresenceGuard;

internal static class AudioPeakMonitor
{
    private static readonly Guid ClsidMMDeviceEnumerator = new("BCDE0395-E52F-467C-8E3D-C4579291692E");
    private static readonly Guid IidIAudioMeterInformation = new("C02216F6-8C67-4B5B-9D00-D008E73E0064");

    private const int ECapture = 1;
    private const int EConsole = 0;
    private const int ECommunications = 2;
    private const int ClsCtxInprocServer = 0x1;

    [ComImport]
    [Guid("A95664D2-9614-4F35-A746-DE8DB63617E6")]
    [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDeviceEnumerator
    {
        [PreserveSig]
        int EnumAudioEndpoints(int dataFlow, uint dwStateMask, [MarshalAs(UnmanagedType.IUnknown)] out object ppDevices);

        [PreserveSig]
        int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice? ppEndpoint);
    }

    [ComImport]
    [Guid("D666063F-1587-4E43-81F1-B948E807363F")]
    [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDevice
    {
        [PreserveSig]
        int Activate(
            ref Guid iid,
            int dwClsCtx,
            IntPtr pActivationParams,
            [MarshalAs(UnmanagedType.IUnknown)] out object? ppInterface);
    }

    [ComImport]
    [Guid("C02216F6-8C67-4B5B-9D00-D008E73E0064")]
    [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IAudioMeterInformation
    {
        [PreserveSig]
        int GetPeakValue(out float pfPeak);
    }

    public static bool TryGetDefaultMicPeak(out float peak) =>
        TryGetDefaultMicPeak(out peak, out _);

    public static bool TryGetDefaultMicPeak(out float peak, out string diagnostic)
    {
        peak = 0f;
        diagnostic = "ok";
        IMMDeviceEnumerator? enumerator = null;
        IMMDevice? device = null;
        object? meterObj = null;

        try
        {
            Type? enumType = Type.GetTypeFromCLSID(ClsidMMDeviceEnumerator);
            if (enumType == null)
            {
                diagnostic = "CLSID type null";
                return false;
            }

            enumerator = Activator.CreateInstance(enumType) as IMMDeviceEnumerator;
            if (enumerator == null)
            {
                diagnostic = "Activator returned null IMMDeviceEnumerator";
                return false;
            }

            int hr = enumerator.GetDefaultAudioEndpoint(ECapture, ECommunications, out device);
            if (hr != 0 || device == null)
            {
                int hrConsole = enumerator.GetDefaultAudioEndpoint(ECapture, EConsole, out device);
                if (hrConsole != 0 || device == null)
                {
                    diagnostic = $"GetDefaultAudioEndpoint failed: comm=0x{hr:X8}, console=0x{hrConsole:X8}";
                    return false;
                }
            }

            Guid iid = IidIAudioMeterInformation;
            hr = device.Activate(ref iid, ClsCtxInprocServer, IntPtr.Zero, out meterObj);
            if (hr != 0 || meterObj is not IAudioMeterInformation meter)
            {
                diagnostic = $"Activate(IAudioMeterInformation) failed: hr=0x{hr:X8}, meterObj={(meterObj == null ? "null" : meterObj.GetType().Name)}";
                return false;
            }

            hr = meter.GetPeakValue(out float rawPeak);
            if (hr != 0)
            {
                diagnostic = $"GetPeakValue failed: hr=0x{hr:X8}";
                return false;
            }

            peak = Math.Clamp(rawPeak, 0f, 1f);
            return true;
        }
        catch (Exception ex)
        {
            peak = 0f;
            diagnostic = $"Exception: {ex.GetType().Name}: {ex.Message}";
            return false;
        }
        finally
        {
            if (meterObj != null && Marshal.IsComObject(meterObj))
            {
                Marshal.ReleaseComObject(meterObj);
            }
            if (device != null && Marshal.IsComObject(device))
            {
                Marshal.ReleaseComObject(device);
            }
            if (enumerator != null && Marshal.IsComObject(enumerator))
            {
                Marshal.ReleaseComObject(enumerator);
            }
        }
    }
}
