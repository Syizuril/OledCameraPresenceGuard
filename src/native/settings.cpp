#include "settings.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace {

template <typename T>
T ClampVal(T v, T lo, T hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

void SkipWs(const std::string& json, size_t& pos) {
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        ++pos;
    }
}

bool ParseJsonString(const std::string& json, size_t& pos, std::string& out) {
    if (pos >= json.size() || json[pos] != '\"') return false;
    ++pos;
    out.clear();
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\"') return true;
        if (c == '\\') {
            if (pos >= json.size()) return false;
            char esc = json[pos++];
            switch (esc) {
                case '\"': out += '\"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u':
                    if (pos + 4 <= json.size()) {
                        std::string hex = json.substr(pos, 4);
                        char* endPtr = nullptr;
                        unsigned long code = std::strtoul(hex.c_str(), &endPtr, 16);
                        if (endPtr && endPtr != hex.c_str()) {
                            if (code < 0x80) {
                                out += static_cast<char>(code);
                            } else {
                                wchar_t wc = static_cast<wchar_t>(code);
                                out += WideToUtf8(std::wstring(1, wc));
                            }
                        }
                        pos += 4;
                    }
                    break;
                default: out += esc; break;
            }
        } else {
            out += c;
        }
    }
    return false;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

void SkipUnknownValue(const std::string& json, size_t& pos) {
    SkipWs(json, pos);
    if (pos >= json.size()) return;
    char c = json[pos];
    if (c == '\"') {
        std::string dummy;
        ParseJsonString(json, pos, dummy);
    } else if (c == '{' || c == '[') {
        char openCh = c;
        char closeCh = (c == '{') ? '}' : ']';
        int depth = 0;
        while (pos < json.size()) {
            char cur = json[pos];
            if (cur == '\"') {
                std::string dummy;
                ParseJsonString(json, pos, dummy);
                continue;
            }
            if (cur == openCh) ++depth;
            else if (cur == closeCh) {
                --depth;
                ++pos;
                if (depth <= 0) break;
                continue;
            }
            ++pos;
        }
    } else {
        while (pos < json.size() && json[pos] != ',' && json[pos] != '}' && json[pos] != ']') {
            ++pos;
        }
    }
}

void ApplyJsonKey(const std::string& lowerKey, const std::string& valType, const std::string& rawVal, bool isNull, AppSettings& s) {
    auto asBool = [&](bool fallback) -> bool {
        if (valType == "bool") return rawVal == "true";
        return fallback;
    };
    auto asInt = [&](int fallback) -> int {
        if (valType == "num") {
            return static_cast<int>(std::llround(std::strtod(rawVal.c_str(), nullptr)));
        }
        return fallback;
    };
    auto asDouble = [&](double fallback) -> double {
        if (valType == "num") {
            return std::strtod(rawVal.c_str(), nullptr);
        }
        return fallback;
    };
    auto asWStr = [&]() -> std::wstring {
        if (isNull) return L"";
        if (valType == "str") return Utf8ToWide(rawVal);
        return L"";
    };

    if (lowerKey == "settingsversion") s.settingsVersion = asInt(s.settingsVersion);
    else if (lowerKey == "preferredcameraid") s.preferredCameraId = asWStr();
    else if (lowerKey == "preferredcameraname") s.preferredCameraName = asWStr();
    else if (lowerKey == "idlebeforecheckseconds") s.idleBeforeCheckSeconds = asInt(s.idleBeforeCheckSeconds);
    else if (lowerKey == "pollintervalsecondsidle" || lowerKey == "pollintervalidleseconds") s.pollIntervalIdleSeconds = asInt(s.pollIntervalIdleSeconds);
    else if (lowerKey == "consecutiveabsenttoblackout") s.consecutiveAbsentToBlackout = asInt(s.consecutiveAbsentToBlackout);
    else if (lowerKey == "enablestage1blackout") s.enableStage1Blackout = asBool(s.enableStage1Blackout);
    else if (lowerKey == "enablestage2monitorsleep") s.enableStage2MonitorSleep = asBool(s.enableStage2MonitorSleep);
    else if (lowerKey == "blackouttomonitorsleepseconds") s.blackoutToMonitorSleepSeconds = asInt(s.blackoutToMonitorSleepSeconds);
    else if (lowerKey == "pollintervalblackoutseconds") s.pollIntervalBlackoutSeconds = asInt(s.pollIntervalBlackoutSeconds);
    else if (lowerKey == "autowakefromsleep") s.autoWakeFromSleep = asBool(s.autoWakeFromSleep);
    else if (lowerKey == "pollintervalsleepseconds") s.pollIntervalSleepSeconds = asInt(s.pollIntervalSleepSeconds);
    else if (lowerKey == "capturewindowms") s.captureWindowMs = asInt(s.captureWindowMs);
    else if (lowerKey == "faceconfidencethreshold") s.faceConfidenceThreshold = asDouble(s.faceConfidenceThreshold);
    else if (lowerKey == "personconfidencethreshold") s.personConfidenceThreshold = asDouble(s.personConfidenceThreshold);
    else if (lowerKey == "enablepersonfallback") s.enablePersonFallback = asBool(s.enablePersonFallback);
    else if (lowerKey == "skipwhenotherappusescamera") s.skipWhenOtherAppUsesCamera = asBool(s.skipWhenOtherAppUsesCamera);
    else if (lowerKey == "mousewakejitterthresholdpx") s.mouseWakeJitterThresholdPx = asInt(s.mouseWakeJitterThresholdPx);
    else if (lowerKey == "roileftpercent") s.roiLeftPercent = asInt(s.roiLeftPercent);
    else if (lowerKey == "roirightpercent") s.roiRightPercent = asInt(s.roiRightPercent);
    else if (lowerKey == "roitoppercent") s.roiTopPercent = asInt(s.roiTopPercent);
    else if (lowerKey == "roibottompercent") s.roiBottomPercent = asInt(s.roiBottomPercent);
    else if (lowerKey == "enablegimbalrangeguard") s.enableGimbalRangeGuard = asBool(s.enableGimbalRangeGuard);
    else if (lowerKey == "autocentergimbaloncheck") s.autoCenterGimbalOnCheck = asBool(s.autoCenterGimbalOnCheck);
    else if (lowerKey == "deskcenterpandeg") s.deskCenterPanDeg = asDouble(s.deskCenterPanDeg);
    else if (lowerKey == "deskcentertiltdeg") s.deskCenterTiltDeg = asDouble(s.deskCenterTiltDeg);
    else if (lowerKey == "maxpandeviationdeg") s.maxPanDeviationDeg = asDouble(s.maxPanDeviationDeg);
    else if (lowerKey == "maxtiltdeviationdeg") s.maxTiltDeviationDeg = asDouble(s.maxTiltDeviationDeg);
    else if (lowerKey == "enablemicactivityguard") s.enableMicActivityGuard = asBool(s.enableMicActivityGuard);
    else if (lowerKey == "treatmicinuseaspresent") s.treatMicInUseAsPresent = asBool(s.treatMicInUseAsPresent);
    else if (lowerKey == "micpeakthresholdpercent") s.micPeakThresholdPercent = asInt(s.micPeakThresholdPercent);
    else if (lowerKey == "enableappwhitelistguard") s.enableAppWhitelistGuard = asBool(s.enableAppWhitelistGuard);
    else if (lowerKey == "pauseonfullscreenapp") s.pauseOnFullscreenApp = asBool(s.pauseOnFullscreenApp);
    else if (lowerKey == "whitelistedprocesses") s.whitelistedProcesses = asWStr();
    else if (lowerKey == "enablelivedimmer") s.enableLiveDimmer = asBool(s.enableLiveDimmer);
    else if (lowerKey == "dimmeropacitypercent") s.dimmerOpacityPercent = asInt(s.dimmerOpacityPercent);
    else if (lowerKey == "dimmeridleseconds") s.dimmerIdleSeconds = asInt(s.dimmerIdleSeconds);
}

bool ParseSettingsJson(const std::string& json, AppSettings& s, int& outVersionInFile) {
    outVersionInFile = 1;
    size_t pos = 0;
    SkipWs(json, pos);
    if (pos >= json.size() || json[pos] != '{') return false;
    ++pos;

    while (pos < json.size()) {
        SkipWs(json, pos);
        if (pos >= json.size()) break;
        if (json[pos] == '}') {
            ++pos;
            return true;
        }
        if (json[pos] == ',') {
            ++pos;
            continue;
        }

        std::string key;
        if (!ParseJsonString(json, pos, key)) return false;
        std::string lowerKey = ToLowerAscii(key);

        SkipWs(json, pos);
        if (pos >= json.size() || json[pos] != ':') return false;
        ++pos;
        SkipWs(json, pos);
        if (pos >= json.size()) return false;

        char c = json[pos];
        if (c == '\"') {
            std::string strVal;
            if (!ParseJsonString(json, pos, strVal)) return false;
            ApplyJsonKey(lowerKey, "str", strVal, false, s);
        } else if (c == 't' || c == 'f') {
            bool isTrue = (json.compare(pos, 4, "true") == 0);
            bool isFalse = (json.compare(pos, 5, "false") == 0);
            if (!isTrue && !isFalse) return false;
            pos += isTrue ? 4 : 5;
            ApplyJsonKey(lowerKey, "bool", isTrue ? "true" : "false", false, s);
        } else if (c == 'n' && json.compare(pos, 4, "null") == 0) {
            pos += 4;
            ApplyJsonKey(lowerKey, "null", "", true, s);
        } else if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            size_t start = pos;
            while (pos < json.size()) {
                char nc = json[pos];
                if (std::isdigit(static_cast<unsigned char>(nc)) || nc == '-' || nc == '+' || nc == '.' || nc == 'e' || nc == 'E') {
                    ++pos;
                } else {
                    break;
                }
            }
            std::string numStr = json.substr(start, pos - start);
            if (lowerKey == "settingsversion") {
                outVersionInFile = static_cast<int>(std::strtol(numStr.c_str(), nullptr, 10));
            }
            ApplyJsonKey(lowerKey, "num", numStr, false, s);
        } else {
            SkipUnknownValue(json, pos);
        }
    }
    return true;
}

constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"OledPresenceGuard";

}  // namespace

void AppSettings::Normalize() {
    settingsVersion = kCurrentSettingsVersion;
    idleBeforeCheckSeconds = ClampVal(idleBeforeCheckSeconds, 5, 3600);
    pollIntervalIdleSeconds = ClampVal(pollIntervalIdleSeconds, 2, 120);
    consecutiveAbsentToBlackout = ClampVal(consecutiveAbsentToBlackout, 1, 20);
    blackoutToMonitorSleepSeconds = ClampVal(blackoutToMonitorSleepSeconds, 10, 7200);
    pollIntervalBlackoutSeconds = ClampVal(pollIntervalBlackoutSeconds, 2, 60);
    pollIntervalSleepSeconds = ClampVal(pollIntervalSleepSeconds, 3, 120);
    captureWindowMs = ClampVal(captureWindowMs, 800, 6000);
    faceConfidenceThreshold = ClampVal(faceConfidenceThreshold, 0.25, 0.95);
    personConfidenceThreshold = ClampVal(personConfidenceThreshold, 0.25, 0.90);
    mouseWakeJitterThresholdPx = ClampVal(mouseWakeJitterThresholdPx, 1, 50);

    roiLeftPercent = ClampVal(roiLeftPercent, 0, 90);
    roiRightPercent = ClampVal(roiRightPercent, 10, 100);
    if (roiRightPercent < roiLeftPercent + 10) {
        roiRightPercent = (std::min)(100, roiLeftPercent + 10);
        if (roiRightPercent - roiLeftPercent < 10) {
            roiLeftPercent = (std::max)(0, roiRightPercent - 10);
        }
    }

    roiTopPercent = ClampVal(roiTopPercent, 0, 90);
    roiBottomPercent = ClampVal(roiBottomPercent, 10, 100);
    if (roiBottomPercent < roiTopPercent + 10) {
        roiBottomPercent = (std::min)(100, roiTopPercent + 10);
        if (roiBottomPercent - roiTopPercent < 10) {
            roiTopPercent = (std::max)(0, roiBottomPercent - 10);
        }
    }

    deskCenterPanDeg = ClampVal(deskCenterPanDeg, -180.0, 180.0);
    deskCenterTiltDeg = ClampVal(deskCenterTiltDeg, -120.0, 120.0);
    maxPanDeviationDeg = ClampVal(maxPanDeviationDeg, 5.0, 175.0);
    maxTiltDeviationDeg = ClampVal(maxTiltDeviationDeg, 5.0, 120.0);

    micPeakThresholdPercent = ClampVal(micPeakThresholdPercent, 1, 50);
    dimmerOpacityPercent = ClampVal(dimmerOpacityPercent, 30, 92);
    dimmerIdleSeconds = ClampVal(dimmerIdleSeconds, 10, 3600);

    if (!enableStage1Blackout && !enableStage2MonitorSleep) {
        enableStage1Blackout = true;
    }
}

std::wstring AppSettings::GetConfigFolderPath() {
    wchar_t* appData = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        base = appData;
        CoTaskMemFree(appData);
    } else {
        wchar_t buf[MAX_PATH] = {};
        DWORD len = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            base = buf;
        }
    }
    if (base.empty()) return L".";
    return base + L"\\OledPresenceGuard";
}

std::wstring AppSettings::GetSettingsFilePath() {
    return GetConfigFolderPath() + L"\\settings.json";
}

AppSettings AppSettings::Load() {
    AppSettings loaded;
    std::wstring path = GetSettingsFilePath();
    std::ifstream ifs(path, std::ios::binary);
    if (ifs.is_open()) {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        std::string content = oss.str();
        // Strip UTF-8 BOM if present
        if (content.size() >= 3 &&
            static_cast<unsigned char>(content[0]) == 0xEF &&
            static_cast<unsigned char>(content[1]) == 0xBB &&
            static_cast<unsigned char>(content[2]) == 0xBF) {
            content.erase(0, 3);
        }

        int fileVersion = 1;
        if (ParseSettingsJson(content, loaded, fileVersion)) {
            if (fileVersion < kCurrentSettingsVersion) {
                if (fileVersion < 4) {
                    loaded.enablePersonFallback = false;
                    loaded.faceConfidenceThreshold = 0.62;
                    loaded.personConfidenceThreshold = 0.72;
                }
                loaded.maxPanDeviationDeg = (std::max)(loaded.maxPanDeviationDeg, 30.0);
                loaded.maxTiltDeviationDeg = (std::max)(loaded.maxTiltDeviationDeg, 40.0);
                loaded.enableMicActivityGuard = false;
                loaded.enableAppWhitelistGuard = false;
                loaded.enableLiveDimmer = false;
                loaded.settingsVersion = kCurrentSettingsVersion;
                loaded.Normalize();
                loaded.Save();
            } else {
                loaded.Normalize();
            }
            return loaded;
        }
    }

    AppSettings defaults;
    defaults.Normalize();
    return defaults;
}

bool AppSettings::Save() const {
    AppSettings copy = *this;
    copy.Normalize();

    std::wstring dir = GetConfigFolderPath();
    CreateDirectoryW(dir.c_str(), nullptr);

    std::ostringstream oss;
    auto writeStrOrNull = [&](const std::wstring& w) {
        if (w.empty()) return std::string("null");
        return std::string("\"") + JsonEscape(WideToUtf8(w)) + "\"";
    };
    auto bStr = [](bool b) { return b ? "true" : "false"; };

    oss << "{\n"
        << "  \"SettingsVersion\": " << copy.settingsVersion << ",\n"
        << "  \"PreferredCameraId\": " << writeStrOrNull(copy.preferredCameraId) << ",\n"
        << "  \"PreferredCameraName\": " << writeStrOrNull(copy.preferredCameraName) << ",\n"
        << "  \"IdleBeforeCheckSeconds\": " << copy.idleBeforeCheckSeconds << ",\n"
        << "  \"PollIntervalIdleSeconds\": " << copy.pollIntervalIdleSeconds << ",\n"
        << "  \"ConsecutiveAbsentToBlackout\": " << copy.consecutiveAbsentToBlackout << ",\n"
        << "  \"EnableStage1Blackout\": " << bStr(copy.enableStage1Blackout) << ",\n"
        << "  \"EnableStage2MonitorSleep\": " << bStr(copy.enableStage2MonitorSleep) << ",\n"
        << "  \"BlackoutToMonitorSleepSeconds\": " << copy.blackoutToMonitorSleepSeconds << ",\n"
        << "  \"PollIntervalBlackoutSeconds\": " << copy.pollIntervalBlackoutSeconds << ",\n"
        << "  \"AutoWakeFromSleep\": " << bStr(copy.autoWakeFromSleep) << ",\n"
        << "  \"PollIntervalSleepSeconds\": " << copy.pollIntervalSleepSeconds << ",\n"
        << "  \"CaptureWindowMs\": " << copy.captureWindowMs << ",\n"
        << "  \"FaceConfidenceThreshold\": " << copy.faceConfidenceThreshold << ",\n"
        << "  \"PersonConfidenceThreshold\": " << copy.personConfidenceThreshold << ",\n"
        << "  \"EnablePersonFallback\": " << bStr(copy.enablePersonFallback) << ",\n"
        << "  \"SkipWhenOtherAppUsesCamera\": " << bStr(copy.skipWhenOtherAppUsesCamera) << ",\n"
        << "  \"MouseWakeJitterThresholdPx\": " << copy.mouseWakeJitterThresholdPx << ",\n"
        << "  \"RoiLeftPercent\": " << copy.roiLeftPercent << ",\n"
        << "  \"RoiRightPercent\": " << copy.roiRightPercent << ",\n"
        << "  \"RoiTopPercent\": " << copy.roiTopPercent << ",\n"
        << "  \"RoiBottomPercent\": " << copy.roiBottomPercent << ",\n"
        << "  \"EnableGimbalRangeGuard\": " << bStr(copy.enableGimbalRangeGuard) << ",\n"
        << "  \"AutoCenterGimbalOnCheck\": " << bStr(copy.autoCenterGimbalOnCheck) << ",\n"
        << "  \"DeskCenterPanDeg\": " << copy.deskCenterPanDeg << ",\n"
        << "  \"DeskCenterTiltDeg\": " << copy.deskCenterTiltDeg << ",\n"
        << "  \"MaxPanDeviationDeg\": " << copy.maxPanDeviationDeg << ",\n"
        << "  \"MaxTiltDeviationDeg\": " << copy.maxTiltDeviationDeg << ",\n"
        << "  \"EnableMicActivityGuard\": " << bStr(copy.enableMicActivityGuard) << ",\n"
        << "  \"TreatMicInUseAsPresent\": " << bStr(copy.treatMicInUseAsPresent) << ",\n"
        << "  \"MicPeakThresholdPercent\": " << copy.micPeakThresholdPercent << ",\n"
        << "  \"EnableAppWhitelistGuard\": " << bStr(copy.enableAppWhitelistGuard) << ",\n"
        << "  \"PauseOnFullscreenApp\": " << bStr(copy.pauseOnFullscreenApp) << ",\n"
        << "  \"WhitelistedProcesses\": \"" << JsonEscape(WideToUtf8(copy.whitelistedProcesses)) << "\",\n"
        << "  \"EnableLiveDimmer\": " << bStr(copy.enableLiveDimmer) << ",\n"
        << "  \"DimmerOpacityPercent\": " << copy.dimmerOpacityPercent << ",\n"
        << "  \"DimmerIdleSeconds\": " << copy.dimmerIdleSeconds << "\n"
        << "}\n";

    std::ofstream ofs(GetSettingsFilePath(), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    std::string out = oss.str();
    ofs.write(out.data(), static_cast<std::streamsize>(out.size()));
    return ofs.good();
}

bool AppSettings::IsStartWithWindowsEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG res = RegQueryValueExW(key, kRunValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return (res == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > sizeof(wchar_t));
}

void AppSettings::SetStartWithWindows(bool enabled, const std::wstring& trayExePath) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return;
    }
    if (enabled) {
        std::wstring quoted = L"\"" + trayExePath + L"\"";
        RegSetValueExW(
            key,
            kRunValueName,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(quoted.c_str()),
            static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunValueName);
    }
    RegCloseKey(key);
}
