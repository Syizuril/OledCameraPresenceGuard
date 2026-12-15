#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <string>

void EnableEfficiencyMode();
void TrimWorkingSet();

uint64_t GetMouseKeyboardIdleMs();
uint64_t GetEffectiveIdleMs();
uint64_t GetEffectiveIdleMs(int idleThresholdSeconds);

bool IsWebcamInUseByOtherApp(std::wstring* outAppName = nullptr);
bool QuerySensorActivityMonitor(bool excludeSelf, std::wstring* outAppName, std::string* outDiag);
bool IsMicrophoneInUseByOtherApp();
bool TryGetDefaultMicPeak(float& outPeak, std::string& outDiag);

int GetUserNotificationStateValue();
bool IsFullscreenAppActive();
bool IsAnyWhitelistedProcessRunning(const std::wstring& csvList);

void TurnOffMonitors(HWND hostHwnd);
void WakeMonitors();
