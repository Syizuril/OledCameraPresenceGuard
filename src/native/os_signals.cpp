#include "os_signals.h"

#include <mmdeviceapi.h>
#include <endpointvolume.h>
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

bool IsSelfConsentSubkey(const std::wstring& subKeyName) {
    static const wchar_t* kSelfNames[] = {
        L"OledPresenceGuard.exe",
        L"OledPresenceScanner.exe",
        L"OledPresenceGuardUI.exe"
    };
    for (const wchar_t* selfName : kSelfNames) {
        if (EndsWithInsensitive(subKeyName, selfName) ||
            ContainsInsensitive(subKeyName, std::wstring(L"#") + selfName)) {
            return true;
        }
    }
    return false;
}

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
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subPath, 0, KEY_READ, &root) != ERROR_SUCCESS) {
        return false;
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
    return inUse;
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

bool IsWebcamInUseByOtherApp() {
    return IsConsentDeviceInUseByOtherApp(
        L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\webcam");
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
