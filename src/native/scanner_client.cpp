#include "scanner_client.h"

#include <cstdlib>
#include <sstream>

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

bool ParseResultLine(const std::string& line, ScanResult& out) {
    if (line.rfind("RESULT\t", 0) != 0) {
        return false;
    }

    size_t pos = 7;
    while (pos <= line.size()) {
        size_t tab = line.find('\t', pos);
        std::string token = (tab == std::string::npos) ? line.substr(pos) : line.substr(pos, tab - pos);
        size_t eq = token.find('=');
        if (eq != std::string::npos) {
            std::string k = token.substr(0, eq);
            std::string v = token.substr(eq + 1);
            if (k == "success") out.success = (v == "1");
            else if (k == "busy") out.busySkip = (v == "1");
            else if (k == "present") out.present = (v == "1");
            else if (k == "within") out.withinRange = (v == "1");
            else if (k == "conf") out.conf = std::strtod(v.c_str(), nullptr);
            else if (k == "infer_ms") out.inferMs = std::strtod(v.c_str(), nullptr);
            else if (k == "luma") out.luma = std::strtod(v.c_str(), nullptr);
            else if (k == "pan") out.panDeg = std::strtod(v.c_str(), nullptr);
            else if (k == "tilt") out.tiltDeg = std::strtod(v.c_str(), nullptr);
            else if (k == "source") out.source = Utf8ToWide(v);
            else if (k == "cam") out.cameraName = Utf8ToWide(v);
            else if (k == "format") out.formatDesc = Utf8ToWide(v);
            else if (k == "error") out.error = Utf8ToWide(v);
        }
        if (tab == std::string::npos) break;
        pos = tab + 1;
    }
    return true;
}

}  // namespace

ScannerClient::ScannerClient(std::wstring scannerExePath)
    : scannerExePath_(std::move(scannerExePath)) {
    InitializeCriticalSection(&cs_);
}

ScannerClient::~ScannerClient() {
    Stop();
    DeleteCriticalSection(&cs_);
}

bool ScannerClient::IsRunning() const {
    if (!hProcess_) return false;
    return WaitForSingleObject(hProcess_, 0) == WAIT_TIMEOUT;
}

bool ScannerClient::EnsureStarted() {
    if (IsRunning()) return true;
    Stop();

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hStdinRead = nullptr, hStdinWrite = nullptr;
    HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;

    if (!CreatePipe(&hStdinRead, &hStdinWrite, &sa, 0)) return false;
    if (!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 0)) {
        CloseHandle(hStdinRead);
        CloseHandle(hStdinWrite);
        return false;
    }

    SetHandleInformation(hStdinWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(hStdoutRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = hStdinRead;
    si.hStdOutput = hStdoutWrite;
    si.hStdError = hStdoutWrite;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + scannerExePath_ + L"\" --daemon";
    std::wstring workDir;
    size_t slash = scannerExePath_.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        workDir = scannerExePath_.substr(0, slash);
    }
    BOOL ok = CreateProcessW(
        nullptr,
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        workDir.empty() ? nullptr : workDir.c_str(),
        &si,
        &pi);

    CloseHandle(hStdinRead);
    CloseHandle(hStdoutWrite);

    if (!ok) {
        CloseHandle(hStdinWrite);
        CloseHandle(hStdoutRead);
        return false;
    }

    hProcess_ = pi.hProcess;
    hThread_ = pi.hThread;
    hStdinWrite_ = hStdinWrite;
    hStdoutRead_ = hStdoutRead;
    return true;
}

bool ScannerClient::WriteLine(const std::string& line) {
    if (!hStdinWrite_) return false;
    std::string payload = line + "\n";
    DWORD written = 0;
    return WriteFile(hStdinWrite_, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) &&
           written == payload.size();
}

bool ScannerClient::ReadLine(std::string& outLine) {
    outLine.clear();
    if (!hStdoutRead_) return false;

    char ch = 0;
    DWORD read = 0;
    while (ReadFile(hStdoutRead_, &ch, 1, &read, nullptr) && read == 1) {
        if (ch == '\n') return true;
        if (ch != '\r') outLine += ch;
        if (outLine.size() > 8192) return true;
    }
    return !outLine.empty();
}

bool ScannerClient::RunScan(ScanResult& out) {
    EnterCriticalSection(&cs_);
    out = ScanResult{};
    if (!EnsureStarted()) {
        out.error = L"Gagal menjalankan OledPresenceScanner.exe";
        LeaveCriticalSection(&cs_);
        return false;
    }

    if (!WriteLine("SCAN")) {
        Stop();
        if (!EnsureStarted() || !WriteLine("SCAN")) {
            out.error = L"Gagal mengirim perintah ke scanner";
            LeaveCriticalSection(&cs_);
            return false;
        }
    }

    std::string line;
    bool got = false;
    for (int tries = 0; tries < 20; ++tries) {
        if (!ReadLine(line)) break;
        if (ParseResultLine(line, out)) {
            got = true;
            break;
        }
    }

    if (!got) {
        out.error = L"Scanner tidak merespons";
        Stop();
    }

    LeaveCriticalSection(&cs_);
    return got;
}

void ScannerClient::ReloadSettings() {
    EnterCriticalSection(&cs_);
    if (IsRunning()) {
        std::string dummy;
        if (WriteLine("RELOAD")) {
            ReadLine(dummy);
        }
    }
    LeaveCriticalSection(&cs_);
}

void ScannerClient::Stop() {
    EnterCriticalSection(&cs_);
    if (hProcess_) {
        if (IsRunning() && hStdinWrite_) {
            WriteLine("QUIT");
            if (WaitForSingleObject(hProcess_, 700) != WAIT_OBJECT_0) {
                TerminateProcess(hProcess_, 0);
                WaitForSingleObject(hProcess_, 500);
            }
        }
        CloseHandle(hProcess_);
        hProcess_ = nullptr;
    }
    if (hThread_) {
        CloseHandle(hThread_);
        hThread_ = nullptr;
    }
    if (hStdinWrite_) {
        CloseHandle(hStdinWrite_);
        hStdinWrite_ = nullptr;
    }
    if (hStdoutRead_) {
        CloseHandle(hStdoutRead_);
        hStdoutRead_ = nullptr;
    }
    LeaveCriticalSection(&cs_);
}
