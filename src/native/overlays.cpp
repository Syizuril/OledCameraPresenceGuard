#include "overlays.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

constexpr wchar_t kBlackoutClass[] = L"OledPresenceGuard_Blackout";
constexpr wchar_t kDimmerClass[] = L"OledPresenceGuard_Dimmer";

struct MonitorCollectContext {
    std::vector<RECT> rects;
};

}  // namespace

BlackoutManager::BlackoutManager(HINSTANCE hInstance, std::function<void()> onWake)
    : hInstance_(hInstance), onWake_(std::move(onWake)) {}

BlackoutManager::~BlackoutManager() {
    Hide();
}

void BlackoutManager::RegisterWindowClass() {
    if (classRegistered_) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance_;
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kBlackoutClass;
    wc.hCursor = nullptr;
    RegisterClassExW(&wc);
    classRegistered_ = true;
}

BOOL CALLBACK BlackoutManager::EnumMonitorProc(HMONITOR, HDC, LPRECT rc, LPARAM data) {
    if (rc && data) {
        auto* ctx = reinterpret_cast<MonitorCollectContext*>(data);
        ctx->rects.push_back(*rc);
    }
    return TRUE;
}

void BlackoutManager::Show(int jitterThresholdPx) {
    if (visible_) return;
    RegisterWindowClass();

    jitterThresholdPx_ = (std::max)(1, jitterThresholdPx);
    GetCursorPos(&initialCursor_);
    shownAtTick_ = GetTickCount64();
    triggering_ = false;

    MonitorCollectContext ctx;
    EnumDisplayMonitors(nullptr, nullptr, EnumMonitorProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.rects.empty()) {
        RECT r{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        ctx.rects.push_back(r);
    }

    for (const RECT& r : ctx.rects) {
        HWND hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kBlackoutClass,
            L"",
            WS_POPUP,
            r.left, r.top, r.right - r.left, r.bottom - r.top,
            nullptr, nullptr, hInstance_, this);
        if (hwnd) {
            windows_.push_back(hwnd);
            ShowWindow(hwnd, SW_SHOW);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        }
    }

    SetCursor(nullptr);
    visible_ = !windows_.empty();
}

void BlackoutManager::Hide() {
    for (HWND hwnd : windows_) {
        if (IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
    }
    windows_.clear();
    visible_ = false;
    triggering_ = false;
}

void BlackoutManager::TriggerWake() {
    if (triggering_) return;
    triggering_ = true;
    Hide();
    if (onWake_) {
        onWake_();
    }
}

LRESULT CALLBACK BlackoutManager::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    auto* self = reinterpret_cast<BlackoutManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_SETCURSOR:
            SetCursor(nullptr);
            return TRUE;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            FillRect(hdc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE:
            if (self && (GetTickCount64() - self->shownAtTick_) >= 300) {
                POINT cur{};
                GetCursorPos(&cur);
                if (std::abs(cur.x - self->initialCursor_.x) > self->jitterThresholdPx_ ||
                    std::abs(cur.y - self->initialCursor_.y) > self->jitterThresholdPx_) {
                    self->TriggerWake();
                }
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (self) {
                self->TriggerWake();
            }
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ==================== DimmerManager ====================

DimmerManager::DimmerManager(HINSTANCE hInstance) : hInstance_(hInstance) {}

DimmerManager::~DimmerManager() {
    Hide();
}

void DimmerManager::RegisterWindowClass() {
    if (classRegistered_) return;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance_;
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kDimmerClass;
    RegisterClassExW(&wc);
    classRegistered_ = true;
}

BOOL CALLBACK DimmerManager::EnumMonitorProc(HMONITOR, HDC, LPRECT rc, LPARAM data) {
    if (rc && data) {
        auto* ctx = reinterpret_cast<MonitorCollectContext*>(data);
        ctx->rects.push_back(*rc);
    }
    return TRUE;
}

void DimmerManager::Show(int opacityPercent) {
    RegisterWindowClass();

    int clampedPct = (opacityPercent < 30) ? 30 : ((opacityPercent > 92) ? 92 : opacityPercent);
    BYTE alpha = static_cast<BYTE>(std::lround((clampedPct / 100.0) * 255.0));

    if (visible_ && !windows_.empty()) {
        for (HWND hwnd : windows_) {
            if (IsWindow(hwnd)) {
                SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return;
    }

    Hide();

    MonitorCollectContext ctx;
    EnumDisplayMonitors(nullptr, nullptr, EnumMonitorProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.rects.empty()) {
        RECT r{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        ctx.rects.push_back(r);
    }

    for (const RECT& r : ctx.rects) {
        HWND hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kDimmerClass,
            L"",
            WS_POPUP,
            r.left, r.top, r.right - r.left, r.bottom - r.top,
            nullptr, nullptr, hInstance_, nullptr);
        if (hwnd) {
            SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
            windows_.push_back(hwnd);
            ShowWindow(hwnd, SW_SHOWNA);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            InvalidateRect(hwnd, nullptr, TRUE);
            UpdateWindow(hwnd);
        }
    }

    visible_ = !windows_.empty();
}

void DimmerManager::Hide() {
    for (HWND hwnd : windows_) {
        if (IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
    }
    windows_.clear();
    visible_ = false;
}

LRESULT CALLBACK DimmerManager::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        if (hdc) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        }
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        FillRect(hdc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
