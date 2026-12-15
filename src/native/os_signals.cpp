#include "os_signals.h"

#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <mfapi.h>
#include <mfidl.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <vector>

namespace {

struct XInputGamepadRaw {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XInputStateRaw {
    DWORD dwPacketNumber;
    XInputGamepadRaw Gamepad;
};

using FnXInputGetState = DWORD(WINAPI*)(DWORD, XInputStateRaw*);

FnXInputGetState ResolveXInput() {
    static int mode = 0;  // 0 = uninitialized, 1 = loaded, -1 = unavailable
    static FnXInputGetState fn = nullptr;
    if (mode != 0) return fn;

    HMODULE hMod = LoadLibraryW(L"xinput1_4.dll");
    if (!hMod) {
        hMod = LoadLibraryW(L"xinput9_1_0.dll");
    }
    if (hMod) {
        fn = reinterpret_cast<FnXInputGetState>(GetProcAddress(hMod, "XInputGetState"));
    }
    mode = fn ? 1 : -1;
    return fn;
}

ULONGLONG g_lastGamepadTick = 0;
DWORD g_lastGamepadPackets[4] = {};
bool g_gamepadInit[4] = {};

void PollGamepadActivity() {
    FnXInputGetState xinputGetState = ResolveXInput();
    if (!xinputGetState) return;

    ULONGLONG now = GetTickCount64();
    for (DWORD i = 0; i < 4; ++i) {
        XInputStateRaw state{};
        if (xinputGetState(i, &state) != ERROR_SUCCESS) {
            g_gamepadInit[i] = false;
            continue;
        }

        bool activeInput = state.Gamepad.wButtons != 0 ||
            state.Gamepad.bLeftTrigger > 30 ||
            state.Gamepad.bRightTrigger > 30 ||
            std::abs(static_cast<int>(state.Gamepad.sThumbLX)) > 8500 ||
            std::abs(static_cast<int>(state.Gamepad.sThumbLY)) > 8500 ||
            std::abs(static_cast<int>(state.Gamepad.sThumbRX)) > 8500 ||
            std::abs(static_cast<int>(state.Gamepad.sThumbRY)) > 8500;

        if (!g_gamepadInit[i]) {
            g_gamepadInit[i] = true;
            g_lastGamepadPackets[i] = state.dwPacketNumber;
            if (activeInput) {
                g_lastGamepadTick = now;
            }
        } else if (state.dwPacketNumber != g_lastGamepadPackets[i] || activeInput) {
            g_lastGamepadPackets[i] = state.dwPacketNumber;
            g_lastGamepadTick = now;
        }
    }
}

std::wstring ToLowerWide(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool EndsWithInsensitive(const std::wstring& value, const std::wstring& suffix) {
    if (value.size() < suffix.size()) return false;
    std::wstring tail = ToLowerWide(value.substr(value.size() - suffix.size()));
    return tail == ToLowerWide(suffix);
}

bool ContainsInsensitive(const std::wstring& value, const std::wstring& needle) {
    return ToLowerWide(value).find(ToLowerWide(needle)) != std::wstring::npos;
}

bool IsSelfProcessName(const std::wstring& nameOrPath) {
    static const wchar_t* kSelfNames[] = {
        L"OledPresenceGuard.exe",
        L"OledPresenceScanner.exe",
        L"OledPresenceGuardUI.exe"
    };
    for (const wchar_t* selfName : kSelfNames) {
        if (EndsWithInsensitive(nameOrPath, selfName) ||
            ContainsInsensitive(nameOrPath, std::wstring(L"#") + selfName) ||
            ContainsInsensitive(nameOrPath, std::wstring(L"\\") + selfName)) {
            return true;
        }
    }
    return false;
}

bool IsSelfConsentSubkey(const std::wstring& subKeyName) {
    return IsSelfProcessName(subKeyName);
}

std::wstring GetProcessExeNameByPid(DWORD pid) {
    wchar_t buf[64];
    std::swprintf(buf, 64, L"PID %lu", static_cast<unsigned long>(pid));
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) {
        return buf;
    }
    wchar_t path[MAX_PATH * 2]{};
    DWORD len = static_cast<DWORD>(std::size(path));
    std::wstring result = buf;
    if (QueryFullProcessImageNameW(hProc, 0, path, &len) && len > 0) {
        std::wstring full(path, len);
        size_t slash = full.find_last_of(L"\\/");
        result = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
    }
    CloseHandle(hProc);
    return result;
}

class SensorActivityCallback final : public IMFSensorActivitiesReportCallback {
public:
    SensorActivityCallback(bool excludeSelf, HANDLE doneEvent)
        : excludeSelf_(excludeSelf), doneEvent_(doneEvent), selfPid_(GetCurrentProcessId()) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFSensorActivitiesReportCallback)) {
            *ppvObject = static_cast<IMFSensorActivitiesReportCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        LONG ref = InterlockedDecrement(&refCount_);
        if (ref == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(ref);
    }

    HRESULT STDMETHODCALLTYPE OnActivitiesReport(IMFSensorActivitiesReport* pReport) override {
        if (!pReport) {
            SetEvent(doneEvent_);
            return S_OK;
        }

        ULONG reportCount = 0;
        if (SUCCEEDED(pReport->GetCount(&reportCount))) {
            std::wstring localApp;
            bool localFound = false;
            int localTotalEntries = 0;

            for (ULONG i = 0; i < reportCount; ++i) {
                IMFSensorActivityReport* sensorReport = nullptr;
                if (FAILED(pReport->GetActivityReport(i, &sensorReport)) || !sensorReport) {
                    continue;
                }

                ULONG procCount = 0;
                if (SUCCEEDED(sensorReport->GetProcessCount(&procCount))) {
                    for (ULONG j = 0; j < procCount; ++j) {
                        IMFSensorProcessActivity* procAct = nullptr;
                        if (FAILED(sensorReport->GetProcessActivity(j, &procAct)) || !procAct) {
                            continue;
                        }

                        ULONG pid = 0;
                        BOOL streaming = FALSE;
                        MFSensorDeviceMode mode = MFSensorDeviceMode_Controller;
                        procAct->GetProcessId(&pid);
                        procAct->GetStreamingState(&streaming);
                        procAct->GetStreamingMode(&mode);
                        procAct->Release();

                        ++localTotalEntries;
                        if (!streaming && mode != MFSensorDeviceMode_Controller) {
                            continue;
                        }

                        std::wstring exeName = GetProcessExeNameByPid(pid);
                        if (excludeSelf_ && (pid == selfPid_ || IsSelfProcessName(exeName))) {
                            continue;
                        }

                        if (!localFound) {
                            localFound = true;
                            localApp = exeName;
                        }
                    }
                }
                sensorReport->Release();
            }

            EnterCriticalSection(&cs_);
            if (localFound) {
                foundActive_ = true;
                activeApp_ = localApp;
            }
            totalEntries_ += localTotalEntries;
            reportCountSeen_ += static_cast<int>(reportCount);
            callbacksSeen_++;
            LeaveCriticalSection(&cs_);

            if (localFound) {
                SetEvent(doneEvent_);
            }
        }
        return S_OK;
    }

    bool InitLock() {
        InitializeCriticalSection(&cs_);
        return true;
    }

    ~SensorActivityCallback() {
        DeleteCriticalSection(&cs_);
    }

    bool GetResult(std::wstring& outApp, int& outReports, int& outEntries, int& outCallbacks) {
        EnterCriticalSection(&cs_);
        bool res = foundActive_;
        outApp = activeApp_;
        outReports = reportCountSeen_;
        outEntries = totalEntries_;
        outCallbacks = callbacksSeen_;
        LeaveCriticalSection(&cs_);
        return res;
    }

private:
    volatile LONG refCount_ = 1;
    bool excludeSelf_;
    HANDLE doneEvent_;
    DWORD selfPid_;
    CRITICAL_SECTION cs_{};
    bool foundActive_ = false;
    std::wstring activeApp_;
    int reportCountSeen_ = 0;
    int totalEntries_ = 0;
    int callbacksSeen_ = 0;
};

bool HasActiveConsentSubkey(HKEY parentKey) {
    DWORD index = 0;
    wchar_t nameBuf[512];
    while (true) {
        DWORD nameLen = static_cast<DWORD>(std::size(nameBuf));
        LONG enumRes = RegEnumKeyExW(parentKey, index++, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (enumRes != ERROR_SUCCESS) break;

        std::wstring subName(nameBuf, nameLen);
        if (_wcsicmp(subName.c_str(), L"NonPackaged") == 0 || IsSelfConsentSubkey(subName)) {
            continue;
        }

        HKEY subKey = nullptr;
        if (RegOpenKeyExW(parentKey, subName.c_str(), 0, KEY_READ, &subKey) == ERROR_SUCCESS) {
            ULONGLONG startVal = 0;
            ULONGLONG stopVal = 1;
            DWORD typeStart = 0, typeStop = 0;
            DWORD sizeStart = sizeof(startVal), sizeStop = sizeof(stopVal);
            bool okStart = RegQueryValueExW(subKey, L"LastUsedTimeStart", nullptr, &typeStart,
                reinterpret_cast<LPBYTE>(&startVal), &sizeStart) == ERROR_SUCCESS;
            bool okStop = RegQueryValueExW(subKey, L"LastUsedTimeStop", nullptr, &typeStop,
                reinterpret_cast<LPBYTE>(&stopVal), &sizeStop) == ERROR_SUCCESS;
            RegCloseKey(subKey);

            if (okStart && okStop && startVal > 0 && stopVal == 0) {
                return true;
            }
        }
    }
    return false;
}

bool IsConsentDeviceInUseByOtherApp(const wchar_t* subPath) {
    const HKEY hives[2] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (HKEY hive : hives) {
        HKEY root = nullptr;
        if (RegOpenKeyExW(hive, subPath, 0, KEY_READ, &root) != ERROR_SUCCESS) {
            continue;
        }

        bool inUse = HasActiveConsentSubkey(root);
        if (!inUse) {
            HKEY nonPackaged = nullptr;
            if (RegOpenKeyExW(root, L"NonPackaged", 0, KEY_READ, &nonPackaged) == ERROR_SUCCESS) {
                inUse = HasActiveConsentSubkey(nonPackaged);
                RegCloseKey(nonPackaged);
            }
        }
        RegCloseKey(root);
        if (inUse) {
            return true;
        }
    }
    return false;
}

}  // namespace

void EnableEfficiencyMode() {
    HANDLE proc = GetCurrentProcess();
    SetPriorityClass(proc, BELOW_NORMAL_PRIORITY_CLASS);

    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    SetProcessInformation(proc, ProcessPowerThrottling, &state, sizeof(state));
}

void TrimWorkingSet() {
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
}

uint64_t GetMouseKeyboardIdleMs() {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) {
        return 0;
    }
    uint32_t now32 = static_cast<uint32_t>(GetTickCount64());
    uint32_t idleMs = now32 - lii.dwTime;
    return idleMs;
}

uint64_t GetEffectiveIdleMs() {
    uint64_t mkIdle = GetMouseKeyboardIdleMs();
    PollGamepadActivity();
    if (g_lastGamepadTick == 0) {
        return mkIdle;
    }
    ULONGLONG now = GetTickCount64();
    uint64_t padIdle = (now >= g_lastGamepadTick) ? (now - g_lastGamepadTick) : 0;
    return (padIdle < mkIdle) ? padIdle : mkIdle;
}

uint64_t GetEffectiveIdleMs(int idleThresholdSeconds) {
    uint64_t mkIdle = GetMouseKeyboardIdleMs();
    uint64_t skipGamepadMs = static_cast<uint64_t>((std::max)(5, idleThresholdSeconds - 12)) * 1000ULL;
    if (mkIdle < skipGamepadMs) {
        return mkIdle;
    }
    return GetEffectiveIdleMs();
}

bool QuerySensorActivityMonitor(bool excludeSelf, std::wstring* outAppName, std::string* outDiag) {
    using FnMFStartup = HRESULT(WINAPI*)(ULONG, DWORD);
    using FnMFShutdown = HRESULT(WINAPI*)();
    using FnMFCreateSensorActivityMonitor = HRESULT(WINAPI*)(IMFSensorActivitiesReportCallback*, IMFSensorActivityMonitor**);

    static HMODULE hMfPlat = LoadLibraryW(L"mfplat.dll");
    static HMODULE hMfSensor = LoadLibraryW(L"mfsensorgroup.dll");
    static FnMFStartup fnStartup = hMfPlat ? reinterpret_cast<FnMFStartup>(GetProcAddress(hMfPlat, "MFStartup")) : nullptr;
    static FnMFShutdown fnShutdown = hMfPlat ? reinterpret_cast<FnMFShutdown>(GetProcAddress(hMfPlat, "MFShutdown")) : nullptr;
    static FnMFCreateSensorActivityMonitor fnCreateMonitor =
        hMfSensor ? reinterpret_cast<FnMFCreateSensorActivityMonitor>(GetProcAddress(hMfSensor, "MFCreateSensorActivityMonitor")) : nullptr;

    if (!fnCreateMonitor) {
        if (outDiag) *outDiag = "MFCreateSensorActivityMonitor unavailable";
        return false;
    }

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool needCoUninit = SUCCEEDED(coHr);
    bool mfStarted = fnStartup ? SUCCEEDED(fnStartup(MF_VERSION, MFSTARTUP_NOSOCKET)) : false;

    HANDLE doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!doneEvent) {
        if (mfStarted && fnShutdown) fnShutdown();
        if (needCoUninit) CoUninitialize();
        if (outDiag) *outDiag = "CreateEvent failed";
        return false;
    }

    auto* callback = new SensorActivityCallback(excludeSelf, doneEvent);
    callback->InitLock();

    IMFSensorActivityMonitor* monitor = nullptr;
    bool active = false;
    HRESULT hr = fnCreateMonitor(callback, &monitor);
    if (SUCCEEDED(hr) && monitor) {
        HRESULT hrStart = monitor->Start();
        if (SUCCEEDED(hrStart)) {
            WaitForSingleObject(doneEvent, 600);
            monitor->Stop();

            std::wstring foundApp;
            int reports = 0, entries = 0, callbacks = 0;
            active = callback->GetResult(foundApp, reports, entries, callbacks);
            if (active && outAppName) {
                *outAppName = foundApp;
            }
            if (outDiag) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "ok(cb=%d,reports=%d,entries=%d)", callbacks, reports, entries);
                *outDiag = buf;
            }
        } else if (outDiag) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Start failed: 0x%08X", static_cast<unsigned int>(hrStart));
            *outDiag = buf;
        }
        monitor->Release();
    } else if (outDiag) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Create failed: 0x%08X", static_cast<unsigned int>(hr));
        *outDiag = buf;
    }

    callback->Release();
    CloseHandle(doneEvent);
    if (mfStarted && fnShutdown) fnShutdown();
    if (needCoUninit) CoUninitialize();
    return active;
}

bool IsWebcamInUseByOtherApp(std::wstring* outAppName) {
    std::wstring appName;
    if (QuerySensorActivityMonitor(true, &appName, nullptr)) {
        if (outAppName) *outAppName = appName;
        return true;
    }

    if (IsConsentDeviceInUseByOtherApp(
            L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\webcam")) {
        if (outAppName) *outAppName = L"Aplikasi Lain";
        return true;
    }
    return false;
}

bool IsMicrophoneInUseByOtherApp() {
    return IsConsentDeviceInUseByOtherApp(
        L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\microphone");
}

bool TryGetDefaultMicPeak(float& outPeak, std::string& outDiag) {
    outPeak = 0.0f;
    outDiag = "ok";

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool needUninit = SUCCEEDED(coHr);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioMeterInformation* meter = nullptr;
    bool ok = false;

    do {
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_INPROC_SERVER,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&enumerator));
        if (FAILED(hr) || !enumerator) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "CoCreateInstance failed: 0x%08X", static_cast<unsigned int>(hr));
            outDiag = buf;
            break;
        }

        hr = enumerator->GetDefaultAudioEndpoint(eCapture, eCommunications, &device);
        if (FAILED(hr) || !device) {
            HRESULT hrConsole = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
            if (FAILED(hrConsole) || !device) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "GetDefaultAudioEndpoint failed: comm=0x%08X console=0x%08X",
                    static_cast<unsigned int>(hr), static_cast<unsigned int>(hrConsole));
                outDiag = buf;
                break;
            }
        }

        hr = device->Activate(
            __uuidof(IAudioMeterInformation),
            CLSCTX_INPROC_SERVER,
            nullptr,
            reinterpret_cast<void**>(&meter));
        if (FAILED(hr) || !meter) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Activate(IAudioMeterInformation) failed: 0x%08X", static_cast<unsigned int>(hr));
            outDiag = buf;
            break;
        }

        float rawPeak = 0.0f;
        hr = meter->GetPeakValue(&rawPeak);
        if (FAILED(hr)) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "GetPeakValue failed: 0x%08X", static_cast<unsigned int>(hr));
            outDiag = buf;
            break;
        }

        outPeak = (rawPeak < 0.0f) ? 0.0f : ((rawPeak > 1.0f) ? 1.0f : rawPeak);
        ok = true;
    } while (false);

    if (meter) meter->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (needUninit) CoUninitialize();
    return ok;
}

int GetUserNotificationStateValue() {
    QUERY_USER_NOTIFICATION_STATE state = QUNS_NOT_PRESENT;
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        return static_cast<int>(state);
    }
    return -1;
}

bool IsFullscreenAppActive() {
    int state = GetUserNotificationStateValue();
    return state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE;
}

bool IsAnyWhitelistedProcessRunning(const std::wstring& csvList) {
    if (csvList.empty()) return false;

    std::vector<std::wstring> targets;
    size_t i = 0;
    while (i < csvList.size()) {
        size_t sep = csvList.find_first_of(L",;\r\n", i);
        std::wstring token = (sep == std::wstring::npos) ? csvList.substr(i) : csvList.substr(i, sep - i);
        i = (sep == std::wstring::npos) ? csvList.size() : (sep + 1);

        // Trim whitespace
        while (!token.empty() && std::iswspace(token.front())) token.erase(token.begin());
        while (!token.empty() && std::iswspace(token.back())) token.pop_back();
        if (token.empty()) continue;

        token = ToLowerWide(token);
        if (!EndsWithInsensitive(token, L".exe")) {
            token += L".exe";
        }
        targets.push_back(token);
    }

    if (targets.empty()) return false;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring exeName = ToLowerWide(pe.szExeFile);
            for (const std::wstring& target : targets) {
                if (exeName == target) {
                    found = true;
                    break;
                }
            }
            if (found) break;
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    return found;
}

void TurnOffMonitors(HWND hostHwnd) {
    if (hostHwnd) {
        PostMessageW(hostHwnd, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    }
}

void WakeMonitors() {
    SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

    INPUT inputs[2]{};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dx = 1;
    inputs[0].mi.dy = 0;
    inputs[0].mi.dwFlags = MOUSEEVENTF_MOVE;

    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dx = -1;
    inputs[1].mi.dy = 0;
    inputs[1].mi.dwFlags = MOUSEEVENTF_MOVE;

    SendInput(2, inputs, sizeof(INPUT));
}
