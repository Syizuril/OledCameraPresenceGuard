#pragma once

#include <cstdint>
#include <string>

struct IMFMediaSource;

namespace insta360 {

constexpr uint8_t kVideoModeNormal = 0x00;
constexpr uint8_t kVideoModeAutoTracking = 0x01;
constexpr uint8_t kVideoModeWhiteBoard = 0x04;
constexpr uint8_t kVideoModeOverheadShot = 0x05;
constexpr uint8_t kVideoModeDeskView = 0x06;
constexpr uint8_t kVideoModeAutoFraming = 0x07;
constexpr uint8_t kVideoModeSmartWhiteBoard = 0x08;
constexpr uint8_t kVideoModeSmartWhiteBoardQuery = 0x0A;
constexpr uint8_t kVideoModeTransitioning = 0xFF;

constexpr uint16_t kExtendFuncHorizontalMirror = 0x0008;  // bit 3
constexpr uint16_t kExtendFuncVerticalMirror = 0x1000;    // bit 12

bool IsNonFaceVideoMode(uint8_t mode);
const char* VideoModeName(uint8_t mode);

bool GetInsta360VideoMode(IMFMediaSource* source, uint8_t& outMode, unsigned long* outSize = nullptr, std::string* outDiag = nullptr);
bool SwitchInsta360ToNormalMode(IMFMediaSource* source, std::string* outDiag = nullptr);

bool GetInsta360ExtendFuncBits(IMFMediaSource* source, uint16_t& outBits, std::string* outDiag = nullptr);
bool SetInsta360MirrorFlags(IMFMediaSource* source, bool horizontalMirror, bool verticalMirror, std::string* outDiag = nullptr);
bool GetInsta360DeviceStatus(IMFMediaSource* source, std::string* outDiag = nullptr);

}  // namespace insta360
