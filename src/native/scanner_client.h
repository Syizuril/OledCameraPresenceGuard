#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

struct ScanResult {
    bool success = false;
    bool busySkip = false;
    bool present = false;
    bool withinRange = true;
    double conf = 0.0;
    double inferMs = 0.0;
    double luma = 0.0;
    double panDeg = 0.0;
    double tiltDeg = 0.0;
    std::wstring source = L"None";
    std::wstring cameraName;
    std::wstring formatDesc;
    std::wstring error;
};

class ScannerClient {
public:
    explicit ScannerClient(std::wstring scannerExePath);
    ~ScannerClient();

    bool IsRunning() const;
    bool RunScan(ScanResult& out);
    void ReloadSettings();
    void Stop();

private:
    bool EnsureStarted();
    bool WriteLine(const std::string& line);
    bool ReadLine(std::string& outLine);

    std::wstring scannerExePath_;
    HANDLE hProcess_ = nullptr;
    HANDLE hThread_ = nullptr;
    HANDLE hStdinWrite_ = nullptr;
    HANDLE hStdoutRead_ = nullptr;
    CRITICAL_SECTION cs_{};
};
