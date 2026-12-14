#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <functional>
#include <vector>

class BlackoutManager {
public:
    explicit BlackoutManager(HINSTANCE hInstance, std::function<void()> onWake);
    ~BlackoutManager();

    void Show(int jitterThresholdPx);
    void Hide();
    bool IsVisible() const { return visible_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static BOOL CALLBACK EnumMonitorProc(HMONITOR, HDC, LPRECT rc, LPARAM data);
    void RegisterWindowClass();
    void TriggerWake();

    HINSTANCE hInstance_;
    std::function<void()> onWake_;
    std::vector<HWND> windows_;
    POINT initialCursor_{};
    int jitterThresholdPx_ = 5;
    ULONGLONG shownAtTick_ = 0;
    bool visible_ = false;
    bool triggering_ = false;
    bool classRegistered_ = false;
};

class DimmerManager {
public:
    explicit DimmerManager(HINSTANCE hInstance);
    ~DimmerManager();

    void Show(int opacityPercent);
    void Hide();
    bool IsVisible() const { return visible_; }
    HWND GetPrimaryHandle() const { return windows_.empty() ? nullptr : windows_[0]; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static BOOL CALLBACK EnumMonitorProc(HMONITOR, HDC, LPRECT rc, LPARAM data);
    void RegisterWindowClass();

    HINSTANCE hInstance_;
    std::vector<HWND> windows_;
    bool visible_ = false;
    bool classRegistered_ = false;
};
