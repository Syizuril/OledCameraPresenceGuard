#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <vidcap.h>
#include <mfidl.h>

#include "insta360_xu.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>

namespace insta360 {
namespace {

// Insta360 Link / Link 2 UVC Extension Unit 1 (XU1): {FAF1672D-B71B-4793-8C91-7B1C9B7F95F8}
constexpr GUID kInsta360Xu1Guid = {
    0xFAF1672D, 0xB71B, 0x4793, {0x8C, 0x91, 0x7B, 0x1C, 0x9B, 0x7F, 0x95, 0xF8}
};

constexpr ULONG kXu1SelVideoMode = 0x02;
constexpr ULONG kXu1SelDeviceStatus = 0x0B;
constexpr ULONG kXu1SelExtendFunc = 0x1B;

std::string FormatHexBytes(const std::vector<uint8_t>& data, size_t maxBytes = 16) {
    std::ostringstream oss;
    size_t count = (std::min)(data.size(), maxBytes);
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) oss << ' ';
        char buf[4];
        std::snprintf(buf, sizeof(buf), "%02X", static_cast<unsigned int>(data[i]));
        oss << buf;
    }
    if (data.size() > count) {
        oss << " ...";
    }
    return oss.str();
}

std::string FormatHr(HRESULT hr) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
    return buf;
}

bool FindXu1Node(IMFMediaSource* source, IKsControl** outKsControl, DWORD& outNodeId, ULONG& outVideoModeSize, std::string* outDiag) {
    if (outKsControl) *outKsControl = nullptr;
    outNodeId = 0;
    outVideoModeSize = 0;

    if (!source) {
        if (outDiag) *outDiag = "source=null";
        return false;
    }

    IKsTopologyInfo* topoInfo = nullptr;
    HRESULT hr = source->QueryInterface(__uuidof(IKsTopologyInfo), reinterpret_cast<void**>(&topoInfo));
    if (FAILED(hr) || !topoInfo) {
        if (outDiag) *outDiag = "QueryInterface(IKsTopologyInfo) failed: " + FormatHr(hr);
        return false;
    }

    DWORD numNodes = 0;
    hr = topoInfo->get_NumNodes(&numNodes);
    if (FAILED(hr) || numNodes == 0) {
        topoInfo->Release();
        if (outDiag) *outDiag = "get_NumNodes failed or 0: " + FormatHr(hr);
        return false;
    }

    IKsControl* sourceKs = nullptr;
    source->QueryInterface(__uuidof(IKsControl), reinterpret_cast<void**>(&sourceKs));

    std::ostringstream diag;
    for (DWORD nodeId = 0; nodeId < numNodes; ++nodeId) {
        GUID nodeType{};
        if (FAILED(topoInfo->get_NodeType(nodeId, &nodeType))) {
            continue;
        }
        if (nodeType != KSNODETYPE_DEV_SPECIFIC) {
            continue;
        }

        IKsControl* candidateKs = nullptr;
        bool releaseCandidate = false;
        if (sourceKs) {
            candidateKs = sourceKs;
        } else {
            HRESULT hrInst = topoInfo->CreateNodeInstance(nodeId, __uuidof(IKsControl), reinterpret_cast<void**>(&candidateKs));
            if (FAILED(hrInst) || !candidateKs) {
                diag << "node" << nodeId << ":noIKsControl(" << FormatHr(hrInst) << ");";
                continue;
            }
            releaseCandidate = true;
        }

        KSP_NODE prop{};
        prop.Property.Set = kInsta360Xu1Guid;
        prop.Property.Id = kXu1SelVideoMode;
        prop.Property.Flags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY;
        prop.NodeId = nodeId;
        prop.Reserved = 0;

        ULONG bytesReturned = 0;
        HRESULT hrProbe = candidateKs->KsProperty(
            &prop.Property, sizeof(prop),
            nullptr, 0,
            &bytesReturned);

        if ((SUCCEEDED(hrProbe) || hrProbe == HRESULT_FROM_WIN32(ERROR_MORE_DATA)) && bytesReturned > 0) {
            outNodeId = nodeId;
            outVideoModeSize = bytesReturned;
            if (outKsControl) {
                if (releaseCandidate) {
                    *outKsControl = candidateKs;
                    releaseCandidate = false;
                } else {
                    candidateKs->AddRef();
                    *outKsControl = candidateKs;
                }
            }
            if (releaseCandidate) candidateKs->Release();
            if (sourceKs) sourceKs->Release();
            topoInfo->Release();
            if (outDiag) *outDiag = "ok(node=" + std::to_string(nodeId) + ",size=" + std::to_string(bytesReturned) + ")";
            return true;
        }

        if (!releaseCandidate) {
            IKsControl* nodeKs = nullptr;
            HRESULT hrInst = topoInfo->CreateNodeInstance(nodeId, __uuidof(IKsControl), reinterpret_cast<void**>(&nodeKs));
            if (SUCCEEDED(hrInst) && nodeKs) {
                ULONG nodeBytes = 0;
                HRESULT hrNodeProbe = nodeKs->KsProperty(
                    &prop.Property, sizeof(prop),
                    nullptr, 0,
                    &nodeBytes);
                if ((SUCCEEDED(hrNodeProbe) || hrNodeProbe == HRESULT_FROM_WIN32(ERROR_MORE_DATA)) && nodeBytes > 0) {
                    outNodeId = nodeId;
                    outVideoModeSize = nodeBytes;
                    if (outKsControl) {
                        *outKsControl = nodeKs;
                    } else {
                        nodeKs->Release();
                    }
                    if (sourceKs) sourceKs->Release();
                    topoInfo->Release();
                    if (outDiag) *outDiag = "ok(nodeInst=" + std::to_string(nodeId) + ",size=" + std::to_string(nodeBytes) + ")";
                    return true;
                }
                diag << "node" << nodeId << ":probe=" << FormatHr(hrProbe) << "/inst=" << FormatHr(hrNodeProbe) << ";";
                nodeKs->Release();
            } else {
                diag << "node" << nodeId << ":probe=" << FormatHr(hrProbe) << ";";
            }
        } else {
            diag << "node" << nodeId << ":probe=" << FormatHr(hrProbe) << ";";
            candidateKs->Release();
        }
    }

    if (sourceKs) sourceKs->Release();
    topoInfo->Release();
    if (outDiag) {
        std::string s = diag.str();
        *outDiag = s.empty() ? "no_xu1_dev_specific_node" : s;
    }
    return false;
}

bool ProbeAndReadSelector(IKsControl* ksCtrl, DWORD nodeId, ULONG selector, ULONG minSize, std::vector<uint8_t>& outBuf, ULONG& outCtrlSize, std::string* outDiag) {
    KSP_NODE probe{};
    probe.Property.Set = kInsta360Xu1Guid;
    probe.Property.Id = selector;
    probe.Property.Flags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY;
    probe.NodeId = nodeId;
    probe.Reserved = 0;

    ULONG ctrlSize = 0;
    HRESULT hrProbe = ksCtrl->KsProperty(&probe.Property, sizeof(probe), nullptr, 0, &ctrlSize);
    if ((FAILED(hrProbe) && hrProbe != HRESULT_FROM_WIN32(ERROR_MORE_DATA)) || ctrlSize == 0) {
        ctrlSize = minSize;
    }
    outCtrlSize = ctrlSize;

    ULONG allocSize = (std::max)(minSize, ctrlSize);
    outBuf.assign(allocSize, 0);

    ULONG bytesReturned = 0;
    HRESULT hrGet = ksCtrl->KsProperty(&probe.Property, sizeof(probe), outBuf.data(), allocSize, &bytesReturned);
    if (FAILED(hrGet) || bytesReturned == 0) {
        if (outDiag) {
            *outDiag = "GET sel=0x" + FormatHexBytes({static_cast<uint8_t>(selector)}, 1) +
                       " failed: hr=" + FormatHr(hrGet) + " probeHr=" + FormatHr(hrProbe) +
                       " ctrlSize=" + std::to_string(ctrlSize);
        }
        return false;
    }

    outBuf.resize(bytesReturned);
    if (outDiag) {
        *outDiag = "ok(ctrlSize=" + std::to_string(ctrlSize) +
                   ",ret=" + std::to_string(bytesReturned) +
                   ",bytes=[" + FormatHexBytes(outBuf, 64) + "])";
    }
    return true;
}

void WriteLeInt16(uint8_t* dst, int16_t val) {
    uint16_t u = static_cast<uint16_t>(val);
    dst[0] = static_cast<uint8_t>(u & 0xFF);
    dst[1] = static_cast<uint8_t>((u >> 8) & 0xFF);
}

void WriteLeUInt16(uint8_t* dst, uint16_t val) {
    dst[0] = static_cast<uint8_t>(val & 0xFF);
    dst[1] = static_cast<uint8_t>((val >> 8) & 0xFF);
}

void WriteLeInt32(uint8_t* dst, int32_t val) {
    uint32_t u = static_cast<uint32_t>(val);
    dst[0] = static_cast<uint8_t>(u & 0xFF);
    dst[1] = static_cast<uint8_t>((u >> 8) & 0xFF);
    dst[2] = static_cast<uint8_t>((u >> 16) & 0xFF);
    dst[3] = static_cast<uint8_t>((u >> 24) & 0xFF);
}

void WriteLeUInt32(uint8_t* dst, uint32_t val) {
    dst[0] = static_cast<uint8_t>(val & 0xFF);
    dst[1] = static_cast<uint8_t>((val >> 8) & 0xFF);
    dst[2] = static_cast<uint8_t>((val >> 16) & 0xFF);
    dst[3] = static_cast<uint8_t>((val >> 24) & 0xFF);
}

std::vector<uint8_t> BuildNormalModePayload(ULONG len) {
    std::vector<uint8_t> payload(len, 0);
    if (len == 0) return payload;

    payload[0] = kVideoModeNormal;
    if (len > 1) payload[1] = 0x00;

    if (len == 61) {
        // Insta360 Link 2 (PID 0x4c04) 61-byte XU1 0x02 NormalMode payload
        WriteLeInt32(payload.data() + 0x26, 3610);
        WriteLeInt32(payload.data() + 0x2A, 3610);
        WriteLeInt32(payload.data() + 0x2E, 3610);
        WriteLeUInt32(payload.data() + 0x32, 100);
        payload[0x36] = 0x20;
        payload[0x37] = 0x2A;
        payload[0x3C] = 0x01;
    } else if (len == 56) {
        // Insta360 Link 1 (PID 0x4c01) 56-byte XU1 0x02 NormalMode payload
        WriteLeInt32(payload.data() + 0x26, 3610);
        WriteLeInt32(payload.data() + 0x2A, 3610);
        WriteLeInt32(payload.data() + 0x2E, 3610);
        WriteLeUInt16(payload.data() + 0x32, 0);
        WriteLeInt16(payload.data() + 0x34, -450);
    } else if (len >= 8) {
        WriteLeUInt16(payload.data() + 4, 100);
    }
    return payload;
}

}  // namespace

bool IsNonFaceVideoMode(uint8_t mode) {
    return mode == kVideoModeWhiteBoard ||
           mode == kVideoModeOverheadShot ||
           mode == kVideoModeDeskView ||
           mode == kVideoModeSmartWhiteBoard ||
           mode == kVideoModeSmartWhiteBoardQuery;
}

const char* VideoModeName(uint8_t mode) {
    switch (mode) {
        case kVideoModeNormal: return "Normal";
        case kVideoModeAutoTracking: return "AutoTracking";
        case kVideoModeWhiteBoard: return "WhiteBoard";
        case kVideoModeOverheadShot: return "Overhead";
        case kVideoModeDeskView: return "DeskView";
        case kVideoModeAutoFraming: return "AutoFraming";
        case kVideoModeSmartWhiteBoard: return "SmartWhiteBoard";
        case kVideoModeSmartWhiteBoardQuery: return "SmartWhiteBoardQuery";
        case kVideoModeTransitioning: return "Transitioning";
        default: return "Unknown";
    }
}

bool GetInsta360VideoMode(IMFMediaSource* source, uint8_t& outMode, unsigned long* outSize, std::string* outDiag) {
    outMode = 0;
    if (outSize) *outSize = 0;

    IKsControl* ksCtrl = nullptr;
    DWORD nodeId = 0;
    ULONG modeSize = 0;
    std::string findDiag;
    if (!FindXu1Node(source, &ksCtrl, nodeId, modeSize, &findDiag) || !ksCtrl) {
        if (outDiag) *outDiag = "FindXu1Node: " + findDiag;
        return false;
    }

    std::vector<uint8_t> buf;
    ULONG ctrlSize = 0;
    std::string readDiag;
    bool ok = ProbeAndReadSelector(ksCtrl, nodeId, kXu1SelVideoMode, (std::max)(8UL, modeSize), buf, ctrlSize, &readDiag);
    ksCtrl->Release();

    if (!ok || buf.empty()) {
        if (outDiag) *outDiag = readDiag;
        return false;
    }

    outMode = buf[0];
    if (outSize) *outSize = modeSize;
    if (outDiag) {
        *outDiag = "ok(node=" + std::to_string(nodeId) +
                   ",size=" + std::to_string(modeSize) +
                   ",ret=" + std::to_string(buf.size()) +
                   ",bytes=[" + FormatHexBytes(buf, buf.size()) + "])";
    }
    return true;
}

bool SwitchInsta360ToNormalMode(IMFMediaSource* source, std::string* outDiag) {
    IKsControl* ksCtrl = nullptr;
    DWORD nodeId = 0;
    ULONG modeSize = 0;
    std::string findDiag;
    if (!FindXu1Node(source, &ksCtrl, nodeId, modeSize, &findDiag) || !ksCtrl) {
        if (outDiag) *outDiag = "FindXu1Node: " + findDiag;
        return false;
    }

    KSP_NODE setProp{};
    setProp.Property.Set = kInsta360Xu1Guid;
    setProp.Property.Id = kXu1SelVideoMode;
    setProp.Property.Flags = KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_TOPOLOGY;
    setProp.NodeId = nodeId;
    setProp.Reserved = 0;

    std::vector<ULONG> tryLens;
    if (modeSize > 0) tryLens.push_back(modeSize);
    if (modeSize != 8) tryLens.push_back(8);

    std::ostringstream diag;
    bool ok = false;
    for (ULONG len : tryLens) {
        std::vector<uint8_t> payload = BuildNormalModePayload(len);

        ULONG bytesReturned = 0;
        HRESULT hr = ksCtrl->KsProperty(
            &setProp.Property, sizeof(setProp),
            payload.data(), static_cast<ULONG>(payload.size()),
            &bytesReturned);
        if (SUCCEEDED(hr)) {
            ok = true;
            diag << "ok(len=" << payload.size() << ")";
            break;
        }
        diag << "len" << payload.size() << "=" << FormatHr(hr) << ";";
    }

    ksCtrl->Release();
    if (outDiag) *outDiag = diag.str();
    return ok;
}

bool GetInsta360ExtendFuncBits(IMFMediaSource* source, uint16_t& outBits, std::string* outDiag) {
    outBits = 0;

    IKsControl* ksCtrl = nullptr;
    DWORD nodeId = 0;
    ULONG modeSize = 0;
    std::string findDiag;
    if (!FindXu1Node(source, &ksCtrl, nodeId, modeSize, &findDiag) || !ksCtrl) {
        if (outDiag) *outDiag = "FindXu1Node: " + findDiag;
        return false;
    }

    std::vector<uint8_t> buf;
    ULONG ctrlSize = 0;
    std::string readDiag;
    bool ok = ProbeAndReadSelector(ksCtrl, nodeId, kXu1SelExtendFunc, 2UL, buf, ctrlSize, &readDiag);
    ksCtrl->Release();

    if (!ok || buf.size() < 2) {
        if (outDiag) *outDiag = readDiag;
        return false;
    }

    outBits = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    if (outDiag) {
        bool hMirror = (outBits & kExtendFuncHorizontalMirror) != 0;
        bool vMirror = (outBits & kExtendFuncVerticalMirror) != 0;
        char hexBuf[16];
        std::snprintf(hexBuf, sizeof(hexBuf), "0x%04X", static_cast<unsigned int>(outBits));
        *outDiag = std::string(hexBuf) + " (HMirror=" + (hMirror ? "1" : "0") +
                   ",VMirror=" + (vMirror ? "1" : "0") + ") " + readDiag;
    }
    return true;
}

bool SetInsta360MirrorFlags(IMFMediaSource* source, bool horizontalMirror, bool verticalMirror, std::string* outDiag) {
    IKsControl* ksCtrl = nullptr;
    DWORD nodeId = 0;
    ULONG modeSize = 0;
    std::string findDiag;
    if (!FindXu1Node(source, &ksCtrl, nodeId, modeSize, &findDiag) || !ksCtrl) {
        if (outDiag) *outDiag = "FindXu1Node: " + findDiag;
        return false;
    }

    std::vector<uint8_t> curBuf;
    ULONG ctrlSize = 0;
    std::string readDiag;
    if (!ProbeAndReadSelector(ksCtrl, nodeId, kXu1SelExtendFunc, 2UL, curBuf, ctrlSize, &readDiag) || curBuf.size() < 2) {
        ksCtrl->Release();
        if (outDiag) *outDiag = "Read 0x1b failed: " + readDiag;
        return false;
    }

    uint16_t bits = static_cast<uint16_t>(curBuf[0]) | (static_cast<uint16_t>(curBuf[1]) << 8);
    if (horizontalMirror) bits |= kExtendFuncHorizontalMirror;
    else bits &= static_cast<uint16_t>(~kExtendFuncHorizontalMirror);

    if (verticalMirror) bits |= kExtendFuncVerticalMirror;
    else bits &= static_cast<uint16_t>(~kExtendFuncVerticalMirror);

    KSP_NODE setProp{};
    setProp.Property.Set = kInsta360Xu1Guid;
    setProp.Property.Id = kXu1SelExtendFunc;
    setProp.Property.Flags = KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_TOPOLOGY;
    setProp.NodeId = nodeId;
    setProp.Reserved = 0;

    std::vector<std::vector<uint8_t>> candidates;
    std::vector<uint8_t> exactBuf = curBuf;
    if (ctrlSize > exactBuf.size()) exactBuf.resize(ctrlSize, 0);
    exactBuf[0] = static_cast<uint8_t>(bits & 0xFF);
    exactBuf[1] = static_cast<uint8_t>((bits >> 8) & 0xFF);
    candidates.push_back(exactBuf);

    if (exactBuf.size() != 2) {
        candidates.push_back({static_cast<uint8_t>(bits & 0xFF), static_cast<uint8_t>((bits >> 8) & 0xFF)});
    }

    std::ostringstream diag;
    bool ok = false;
    for (const auto& payload : candidates) {
        ULONG bytesReturned = 0;
        HRESULT hr = ksCtrl->KsProperty(
            &setProp.Property, sizeof(setProp),
            const_cast<uint8_t*>(payload.data()), static_cast<ULONG>(payload.size()),
            &bytesReturned);
        if (SUCCEEDED(hr)) {
            ok = true;
            char hexBuf[16];
            std::snprintf(hexBuf, sizeof(hexBuf), "0x%04X", static_cast<unsigned int>(bits));
            diag << "ok(len=" << payload.size() << ",bits=" << hexBuf << ")";
            break;
        }
        diag << "len" << payload.size() << "=" << FormatHr(hr) << ";";
    }

    ksCtrl->Release();
    if (outDiag) *outDiag = diag.str();
    return ok;
}

bool GetInsta360DeviceStatus(IMFMediaSource* source, std::string* outDiag) {
    IKsControl* ksCtrl = nullptr;
    DWORD nodeId = 0;
    ULONG modeSize = 0;
    std::string findDiag;
    if (!FindXu1Node(source, &ksCtrl, nodeId, modeSize, &findDiag) || !ksCtrl) {
        if (outDiag) *outDiag = "FindXu1Node: " + findDiag;
        return false;
    }

    std::vector<uint8_t> buf;
    ULONG ctrlSize = 0;
    bool ok = ProbeAndReadSelector(ksCtrl, nodeId, kXu1SelDeviceStatus, 8UL, buf, ctrlSize, outDiag);
    ksCtrl->Release();
    return ok;
}

}  // namespace insta360
