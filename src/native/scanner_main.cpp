#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dshow.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wincodec.h>

#include <onnxruntime_c_api.h>

#include "insta360_xu.h"
#include "os_signals.h"
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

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

std::wstring ToLowerWide(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return s;
}

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring full(path, len);
    size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : full.substr(0, pos);
}

std::string SanitizeSingleLine(std::string s) {
    for (char& c : s) {
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    }
    return s;
}

struct NormalizedBox {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct DetectionResult {
    bool present = false;
    std::string source = "None";
    float confidence = 0.0f;
    bool hasBox = false;
    NormalizedBox box{};
    double inferenceMs = 0.0;
    double meanLuma = 0.0;
};

struct LetterboxTransform {
    int padX = 0;
    int padY = 0;
    int scaledW = 1;
    int scaledH = 1;
};

NormalizedBox MapLetterboxRectToNormalized(float px1, float py1, float px2, float py2, const LetterboxTransform& lb) {
    auto clamp01 = [](float v) { return (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v); };
    float x1 = clamp01((px1 - lb.padX) / lb.scaledW);
    float y1 = clamp01((py1 - lb.padY) / lb.scaledH);
    float x2 = clamp01((px2 - lb.padX) / lb.scaledW);
    float y2 = clamp01((py2 - lb.padY) / lb.scaledH);
    return NormalizedBox{x1, y1, (std::max)(0.0f, x2 - x1), (std::max)(0.0f, y2 - y1)};
}

double ComputeMeanLuma(const uint8_t* bgra, int width, int height, int stride) {
    long long sum = 0;
    long long count = 0;
    for (int y = 0; y < height; y += 4) {
        const uint8_t* row = bgra + static_cast<size_t>(y) * stride;
        for (int x = 0; x < width; x += 4) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4;
            sum += (29 * px[0] + 150 * px[1] + 77 * px[2]) >> 8;
            ++count;
        }
    }
    return count > 0 ? static_cast<double>(sum) / count : 0.0;
}

void ComputeBoxLumaStats(const uint8_t* bgra, int width, int height, int stride, const NormalizedBox& box,
                         double& outMeanLuma, double& outClippedWhiteRatio) {
    int x0 = std::clamp(static_cast<int>(box.x * width), 0, width - 1);
    int y0 = std::clamp(static_cast<int>(box.y * height), 0, height - 1);
    int x1 = std::clamp(static_cast<int>((box.x + box.width) * width), x0 + 1, width);
    int y1 = std::clamp(static_cast<int>((box.y + box.height) * height), y0 + 1, height);

    long long lumaSum = 0;
    long long clippedCount = 0;
    long long total = 0;

    for (int y = y0; y < y1; y += 2) {
        const uint8_t* row = bgra + static_cast<size_t>(y) * stride;
        for (int x = x0; x < x1; x += 2) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4;
            uint8_t b = px[0], g = px[1], r = px[2];
            int luma = (29 * b + 150 * g + 77 * r) >> 8;
            lumaSum += luma;
            if (luma >= 235 || (r >= 245 && g >= 245 && b >= 245)) {
                ++clippedCount;
            }
            ++total;
        }
    }

    if (total == 0) {
        outMeanLuma = 0.0;
        outClippedWhiteRatio = 0.0;
    } else {
        outMeanLuma = static_cast<double>(lumaSum) / total;
        outClippedWhiteRatio = static_cast<double>(clippedCount) / total;
    }
}

bool IsCenterInsideRoi(const NormalizedBox& box, const AppSettings& s) {
    float cx = box.x + box.width * 0.5f;
    float cy = box.y + box.height * 0.5f;
    float left = std::clamp(s.roiLeftPercent / 100.0f, 0.0f, 1.0f);
    float right = std::clamp(s.roiRightPercent / 100.0f, 0.0f, 1.0f);
    float top = std::clamp(s.roiTopPercent / 100.0f, 0.0f, 1.0f);
    float bottom = std::clamp(s.roiBottomPercent / 100.0f, 0.0f, 1.0f);
    return cx >= left && cx <= right && cy >= top && cy <= bottom;
}

bool BoxesOverlapOrNear(const NormalizedBox& face, const NormalizedBox& person) {
    float expandW = person.width * 0.15f;
    float expandH = person.height * 0.15f;
    float px1 = person.x - expandW;
    float py1 = person.y - expandH;
    float px2 = person.x + person.width + expandW;
    float py2 = person.y + person.height + expandH;

    return face.x <= px2 && (face.x + face.width) >= px1 &&
           face.y <= py2 && (face.y + face.height) >= py1;
}

LetterboxTransform LetterboxBgraToBgrFloatPlanar(
    const uint8_t* src, int srcW, int srcH, int srcStride,
    float* dstPlanarBgr, int dstW, int dstH, bool normalize) {

    constexpr float kMean[3] = {103.53f, 116.28f, 123.675f};
    constexpr float kInvStd[3] = {1.0f / 57.375f, 1.0f / 57.12f, 1.0f / 58.395f};

    const int planeSize = dstW * dstH;
    float* planeB = dstPlanarBgr;
    float* planeG = dstPlanarBgr + planeSize;
    float* planeR = dstPlanarBgr + 2 * planeSize;

    const float padB = normalize ? (-kMean[0] * kInvStd[0]) : 0.0f;
    const float padG = normalize ? (-kMean[1] * kInvStd[1]) : 0.0f;
    const float padR = normalize ? (-kMean[2] * kInvStd[2]) : 0.0f;

    std::fill_n(planeB, planeSize, padB);
    std::fill_n(planeG, planeSize, padG);
    std::fill_n(planeR, planeSize, padR);

    float scale = (std::min)(static_cast<float>(dstW) / srcW, static_cast<float>(dstH) / srcH);
    int scaledW = (std::max)(1, static_cast<int>(std::lround(srcW * scale)));
    int scaledH = (std::max)(1, static_cast<int>(std::lround(srcH * scale)));
    int padX = (dstW - scaledW) / 2;
    int padY = (dstH - scaledH) / 2;

    float scaleX = static_cast<float>(srcW) / scaledW;
    float scaleY = static_cast<float>(srcH) / scaledH;

    std::vector<int> srcXOffsets(static_cast<size_t>(scaledW));
    for (int dx = 0; dx < scaledW; ++dx) {
        int sx = std::clamp(static_cast<int>((dx + 0.5f) * scaleX), 0, srcW - 1);
        srcXOffsets[static_cast<size_t>(dx)] = sx * 4;
    }

    for (int dy = 0; dy < scaledH; ++dy) {
        int sy = std::clamp(static_cast<int>((dy + 0.5f) * scaleY), 0, srcH - 1);
        const uint8_t* srcRow = src + static_cast<size_t>(sy) * srcStride;
        int dstRow = (padY + dy) * dstW + padX;

        if (normalize) {
            for (int dx = 0; dx < scaledW; ++dx) {
                const uint8_t* px = srcRow + srcXOffsets[static_cast<size_t>(dx)];
                int outIdx = dstRow + dx;
                planeB[outIdx] = (px[0] - kMean[0]) * kInvStd[0];
                planeG[outIdx] = (px[1] - kMean[1]) * kInvStd[1];
                planeR[outIdx] = (px[2] - kMean[2]) * kInvStd[2];
            }
        } else {
            for (int dx = 0; dx < scaledW; ++dx) {
                const uint8_t* px = srcRow + srcXOffsets[static_cast<size_t>(dx)];
                int outIdx = dstRow + dx;
                planeB[outIdx] = static_cast<float>(px[0]);
                planeG[outIdx] = static_cast<float>(px[1]);
                planeR[outIdx] = static_cast<float>(px[2]);
            }
        }
    }

    return LetterboxTransform{padX, padY, scaledW, scaledH};
}

class NativeDetector {
public:
    NativeDetector() {
        ort_ = OrtGetApiBase()->GetApi(ORT_API_VERSION);
        std::wstring modelsDir = GetExeDirectory() + L"\\models";
        yunetPath_ = modelsDir + L"\\face_detection_yunet_2023mar.onnx";
        nanodetPath_ = modelsDir + L"\\object_detection_nanodet_2022nov.onnx";

        if (ort_) {
            OrtStatus* st = ort_->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "OledPresenceScanner", &env_);
            if (st) {
                ort_->ReleaseStatus(st);
                env_ = nullptr;
            }
            st = ort_->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memInfo_);
            if (st) {
                ort_->ReleaseStatus(st);
                memInfo_ = nullptr;
            }
            st = ort_->GetAllocatorWithDefaultOptions(&allocator_);
            if (st) {
                ort_->ReleaseStatus(st);
                allocator_ = nullptr;
            }
        }
    }

    ~NativeDetector() {
        UnloadSessions();
        if (ort_) {
            if (memInfo_) ort_->ReleaseMemoryInfo(memInfo_);
            if (env_) ort_->ReleaseEnv(env_);
        }
    }

    void UnloadSessions() {
        if (!ort_) return;
        if (yunetSession_) {
            ort_->ReleaseSession(yunetSession_);
            yunetSession_ = nullptr;
        }
        if (nanodetSession_) {
            ort_->ReleaseSession(nanodetSession_);
            nanodetSession_ = nullptr;
        }
        yunetInputBuf_.clear();
        yunetInputBuf_.shrink_to_fit();
        nanodetInputBuf_.clear();
        nanodetInputBuf_.shrink_to_fit();
    }

    bool EnsureYuNetLoaded() {
        if (yunetSession_) return true;
        if (!ort_ || !env_ || !allocator_) return false;
        if (GetFileAttributesW(yunetPath_.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

        OrtSessionOptions* opts = CreateSessionOpts();
        if (!opts) return false;
        OrtStatus* st = ort_->CreateSession(env_, yunetPath_.c_str(), opts, &yunetSession_);
        ort_->ReleaseSessionOptions(opts);
        if (st) {
            ort_->ReleaseStatus(st);
            yunetSession_ = nullptr;
            return false;
        }

        InspectSessionIO(yunetSession_, yunetInputName_, yunetFixedW_, yunetFixedH_, yunetOutputNames_);
        if (yunetFixedW_ <= 0) yunetFixedW_ = 640;
        if (yunetFixedH_ <= 0) yunetFixedH_ = 640;
        return true;
    }

    bool EnsureNanoDetLoaded() {
        if (nanodetSession_) return true;
        if (!ort_ || !env_ || !allocator_) return false;
        if (GetFileAttributesW(nanodetPath_.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

        OrtSessionOptions* opts = CreateSessionOpts();
        if (!opts) return false;
        OrtStatus* st = ort_->CreateSession(env_, nanodetPath_.c_str(), opts, &nanodetSession_);
        ort_->ReleaseSessionOptions(opts);
        if (st) {
            ort_->ReleaseStatus(st);
            nanodetSession_ = nullptr;
            return false;
        }

        InspectSessionIO(nanodetSession_, nanodetInputName_, nanodetInputW_, nanodetInputH_, nanodetOutputNames_);
        if (nanodetInputW_ <= 0) nanodetInputW_ = 416;
        if (nanodetInputH_ <= 0) nanodetInputH_ = 416;
        return true;
    }

    std::string DescribeModels(bool ensureYuNet) {
        if (ensureYuNet) EnsureYuNetLoaded();
        std::ostringstream oss;
        if (yunetSession_) {
            oss << "[YuNet] Loaded input=" << yunetInputName_ << " [1, 3, " << yunetFixedH_ << ", " << yunetFixedW_ << "] outputs=" << yunetOutputNames_.size() << "\n";
        } else {
            oss << "[YuNet] Not loaded\n";
        }
        if (nanodetSession_) {
            oss << "[NanoDet] Loaded input=" << nanodetInputName_ << " [1, 3, " << nanodetInputH_ << ", " << nanodetInputW_ << "] outputs=" << nanodetOutputNames_.size() << "\n";
        } else {
            oss << "[NanoDet] Lazy/Available (" << WideToUtf8(nanodetPath_) << ")\n";
        }
        return oss.str();
    }

    DetectionResult DetectFromBgra32(const uint8_t* bgra, int width, int height, int stride, const AppSettings& settings) {
        DetectionResult res;
        if (!bgra || width <= 0 || height <= 0) return res;

        res.meanLuma = ComputeMeanLuma(bgra, width, height, stride);

        LARGE_INTEGER freq{}, t0{}, t1{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);

        if (!EnsureYuNetLoaded()) return res;

        float faceScore = 0.0f;
        NormalizedBox faceBox{};
        bool hasFace = RunYuNet(bgra, width, height, stride, settings, faceScore, faceBox);

        std::vector<std::pair<float, NormalizedBox>> persons;
        bool personsComputed = false;

        if (hasFace) {
            double strongThresh = (std::max)(0.84, settings.faceConfidenceThreshold);
            if (!settings.enablePersonFallback || faceScore >= strongThresh) {
                QueryPerformanceCounter(&t1);
                res.present = true;
                res.source = "Face";
                res.confidence = faceScore;
                res.hasBox = true;
                res.box = faceBox;
                res.inferenceMs = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
                return res;
            }

            if (EnsureNanoDetLoaded()) {
                persons = RunNanoDetPersons(bgra, width, height, stride, settings);
                personsComputed = true;
                for (const auto& p : persons) {
                    if (BoxesOverlapOrNear(faceBox, p.second)) {
                        QueryPerformanceCounter(&t1);
                        res.present = true;
                        res.source = "Face+Person";
                        res.confidence = faceScore;
                        res.hasBox = true;
                        res.box = faceBox;
                        res.inferenceMs = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
                        return res;
                    }
                }
            }
        }

        if (settings.enablePersonFallback && EnsureNanoDetLoaded()) {
            if (!personsComputed) {
                persons = RunNanoDetPersons(bgra, width, height, stride, settings);
            }
            if (!persons.empty()) {
                QueryPerformanceCounter(&t1);
                res.present = true;
                res.source = "Person";
                res.confidence = persons[0].first;
                res.hasBox = true;
                res.box = persons[0].second;
                res.inferenceMs = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
                return res;
            }
        }

        QueryPerformanceCounter(&t1);
        res.inferenceMs = (t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
        return res;
    }

private:
    OrtSessionOptions* CreateSessionOpts() {
        OrtSessionOptions* opts = nullptr;
        if (ort_->CreateSessionOptions(&opts) != nullptr || !opts) return nullptr;
        auto rel = [&](OrtStatus* st) { if (st) ort_->ReleaseStatus(st); };
        rel(ort_->SetIntraOpNumThreads(opts, 1));
        rel(ort_->SetInterOpNumThreads(opts, 1));
        rel(ort_->SetSessionExecutionMode(opts, ORT_SEQUENTIAL));
        rel(ort_->SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL));
        rel(ort_->DisableCpuMemArena(opts));
        rel(ort_->DisableMemPattern(opts));
        rel(ort_->AddSessionConfigEntry(opts, "session.intra_op.allow_spinning", "0"));
        rel(ort_->AddSessionConfigEntry(opts, "session.inter_op.allow_spinning", "0"));
        return opts;
    }

    void InspectSessionIO(OrtSession* session, std::string& inputName, int& fixedW, int& fixedH, std::vector<std::string>& outputNames) {
        outputNames.clear();
        fixedW = 0;
        fixedH = 0;
        size_t inCount = 0;
        if (OrtStatus* st = ort_->SessionGetInputCount(session, &inCount)) {
            ort_->ReleaseStatus(st);
        } else if (inCount > 0) {
            char* namePtr = nullptr;
            if (OrtStatus* st2 = ort_->SessionGetInputName(session, 0, allocator_, &namePtr)) {
                ort_->ReleaseStatus(st2);
            } else if (namePtr) {
                inputName = namePtr;
                ort_->AllocatorFree(allocator_, namePtr);
            }

            OrtTypeInfo* typeInfo = nullptr;
            if (OrtStatus* st3 = ort_->SessionGetInputTypeInfo(session, 0, &typeInfo)) {
                ort_->ReleaseStatus(st3);
            } else if (typeInfo) {
                const OrtTensorTypeAndShapeInfo* tensorInfo = nullptr;
                if (OrtStatus* st4 = ort_->CastTypeInfoToTensorInfo(typeInfo, &tensorInfo)) {
                    ort_->ReleaseStatus(st4);
                } else if (tensorInfo) {
                    size_t dimsCount = 0;
                    if (OrtStatus* st5 = ort_->GetDimensionsCount(tensorInfo, &dimsCount)) {
                        ort_->ReleaseStatus(st5);
                    } else if (dimsCount == 4) {
                        int64_t dims[4]{};
                        if (OrtStatus* st6 = ort_->GetDimensions(tensorInfo, dims, 4)) {
                            ort_->ReleaseStatus(st6);
                        } else if (dims[2] > 0 && dims[3] > 0) {
                            fixedH = static_cast<int>(dims[2]);
                            fixedW = static_cast<int>(dims[3]);
                        }
                    }
                }
                ort_->ReleaseTypeInfo(typeInfo);
            }
        }

        size_t outCount = 0;
        if (OrtStatus* st = ort_->SessionGetOutputCount(session, &outCount)) {
            ort_->ReleaseStatus(st);
            return;
        }
        for (size_t i = 0; i < outCount; ++i) {
            char* namePtr = nullptr;
            if (OrtStatus* st2 = ort_->SessionGetOutputName(session, i, allocator_, &namePtr)) {
                ort_->ReleaseStatus(st2);
            } else if (namePtr) {
                outputNames.emplace_back(namePtr);
                ort_->AllocatorFree(allocator_, namePtr);
            }
        }
    }

    bool RunYuNet(const uint8_t* bgra, int srcW, int srcH, int srcStride, const AppSettings& settings,
                  float& outScore, NormalizedBox& outBox) {
        int dstW = yunetFixedW_;
        int dstH = yunetFixedH_;
        size_t required = static_cast<size_t>(3) * dstW * dstH;
        if (yunetInputBuf_.size() < required) yunetInputBuf_.resize(required);

        LetterboxTransform lb = LetterboxBgraToBgrFloatPlanar(
            bgra, srcW, srcH, srcStride, yunetInputBuf_.data(), dstW, dstH, false);

        int64_t inputShape[4] = {1, 3, dstH, dstW};
        OrtValue* inputTensor = nullptr;
        if (OrtStatus* st = ort_->CreateTensorWithDataAsOrtValue(
                memInfo_, yunetInputBuf_.data(), required * sizeof(float), inputShape, 4,
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inputTensor)) {
            ort_->ReleaseStatus(st);
            return false;
        }

        const char* inNames[1] = {yunetInputName_.c_str()};
        std::vector<const char*> outNamePtrs;
        outNamePtrs.reserve(yunetOutputNames_.size());
        for (const auto& s : yunetOutputNames_) outNamePtrs.push_back(s.c_str());

        std::vector<OrtValue*> outputs(yunetOutputNames_.size(), nullptr);
        OrtStatus* runSt = ort_->Run(
            yunetSession_, nullptr, inNames, &inputTensor, 1,
            outNamePtrs.data(), outNamePtrs.size(), outputs.data());
        ort_->ReleaseValue(inputTensor);
        if (runSt) {
            ort_->ReleaseStatus(runSt);
            for (OrtValue* v : outputs) if (v) ort_->ReleaseValue(v);
            return false;
        }

        std::map<std::string, size_t> nameToIdx;
        for (size_t i = 0; i < yunetOutputNames_.size(); ++i) {
            nameToIdx[yunetOutputNames_[i]] = i;
        }

        auto getTensorData = [&](const std::string& name, const float*& ptr, size_t& len, std::vector<int64_t>& dims) -> bool {
            auto it = nameToIdx.find(name);
            if (it == nameToIdx.end() || !outputs[it->second]) return false;
            OrtValue* val = outputs[it->second];
            float* rawPtr = nullptr;
            if (OrtStatus* st = ort_->GetTensorMutableData(val, reinterpret_cast<void**>(&rawPtr))) {
                ort_->ReleaseStatus(st);
                return false;
            }
            OrtTensorTypeAndShapeInfo* info = nullptr;
            if (OrtStatus* st = ort_->GetTensorTypeAndShape(val, &info)) {
                ort_->ReleaseStatus(st);
                return false;
            }
            size_t elemCount = 0;
            size_t dimCount = 0;
            OrtStatus* st1 = ort_->GetTensorShapeElementCount(info, &elemCount);
            OrtStatus* st2 = ort_->GetDimensionsCount(info, &dimCount);
            if (st1 || st2) {
                if (st1) ort_->ReleaseStatus(st1);
                if (st2) ort_->ReleaseStatus(st2);
                ort_->ReleaseTensorTypeAndShapeInfo(info);
                return false;
            }
            dims.resize(dimCount);
            if (dimCount > 0) {
                if (OrtStatus* st3 = ort_->GetDimensions(info, dims.data(), dimCount)) {
                    ort_->ReleaseStatus(st3);
                    ort_->ReleaseTensorTypeAndShapeInfo(info);
                    return false;
                }
            }
            ort_->ReleaseTensorTypeAndShapeInfo(info);
            ptr = rawPtr;
            len = elemCount;
            return ptr != nullptr;
        };

        struct Cand {
            float score;
            NormalizedBox box;
        };
        std::vector<Cand> candidates;
        constexpr int kStrides[3] = {8, 16, 32};

        for (int stride : kStrides) {
            const float *clsPtr = nullptr, *objPtr = nullptr, *bboxPtr = nullptr, *kpsPtr = nullptr;
            size_t clsLen = 0, objLen = 0, bboxLen = 0, kpsLen = 0;
            std::vector<int64_t> clsDims, objDims, bboxDims, kpsDims;

            if (!getTensorData("cls_" + std::to_string(stride), clsPtr, clsLen, clsDims) ||
                !getTensorData("obj_" + std::to_string(stride), objPtr, objLen, objDims) ||
                !getTensorData("bbox_" + std::to_string(stride), bboxPtr, bboxLen, bboxDims)) {
                continue;
            }

            int cols = dstW / stride;
            int rows = dstH / stride;
            size_t expectedCells = static_cast<size_t>(rows) * cols;
            if (clsLen < expectedCells || objLen < expectedCells || bboxLen < expectedCells * 4) {
                continue;
            }

            bool hasKps = getTensorData("kps_" + std::to_string(stride), kpsPtr, kpsLen, kpsDims) && (kpsLen >= expectedCells * 10);
            bool bboxNchw = (bboxDims.size() == 4 && bboxDims[1] == 4);
            bool kpsNchw = hasKps && (kpsDims.size() == 4 && kpsDims[1] == 10);

            for (int r = 0; r < rows; ++r) {
                size_t rowBase = static_cast<size_t>(r) * cols;
                for (int c = 0; c < cols; ++c) {
                    size_t idx = rowBase + c;
                    float clsScore = std::clamp(clsPtr[idx], 0.0f, 1.0f);
                    float objScore = std::clamp(objPtr[idx], 0.0f, 1.0f);
                    float score = std::sqrt(clsScore * objScore);
                    if (score < settings.faceConfidenceThreshold) continue;

                    float bx, by, bw, bh;
                    if (bboxNchw) {
                        bx = bboxPtr[idx];
                        by = bboxPtr[expectedCells + idx];
                        bw = bboxPtr[2 * expectedCells + idx];
                        bh = bboxPtr[3 * expectedCells + idx];
                    } else {
                        size_t bOff = idx * 4;
                        bx = bboxPtr[bOff];
                        by = bboxPtr[bOff + 1];
                        bw = bboxPtr[bOff + 2];
                        bh = bboxPtr[bOff + 3];
                    }

                    float cx = (c + bx) * stride;
                    float cy = (r + by) * stride;
                    float w = std::exp(bw) * stride;
                    float h = std::exp(bh) * stride;

                    if (hasKps) {
                        float reX, reY, leX, leY, noseY, rcmY, lcmY;
                        if (kpsNchw) {
                            reX = (c + kpsPtr[0 * expectedCells + idx]) * stride;
                            reY = (r + kpsPtr[1 * expectedCells + idx]) * stride;
                            leX = (c + kpsPtr[2 * expectedCells + idx]) * stride;
                            leY = (r + kpsPtr[3 * expectedCells + idx]) * stride;
                            noseY = (r + kpsPtr[5 * expectedCells + idx]) * stride;
                            rcmY = (r + kpsPtr[7 * expectedCells + idx]) * stride;
                            lcmY = (r + kpsPtr[9 * expectedCells + idx]) * stride;
                        } else {
                            size_t kOff = idx * 10;
                            reX = (c + kpsPtr[kOff + 0]) * stride;
                            reY = (r + kpsPtr[kOff + 1]) * stride;
                            leX = (c + kpsPtr[kOff + 2]) * stride;
                            leY = (r + kpsPtr[kOff + 3]) * stride;
                            noseY = (r + kpsPtr[kOff + 5]) * stride;
                            rcmY = (r + kpsPtr[kOff + 7]) * stride;
                            lcmY = (r + kpsPtr[kOff + 9]) * stride;
                        }

                        float eyeY = (reY + leY) * 0.5f;
                        float mouthY = (rcmY + lcmY) * 0.5f;
                        if (mouthY <= eyeY) continue;
                        if (noseY < eyeY - h * 0.25f || noseY > mouthY + h * 0.25f) continue;
                        if (std::fabs(leX - reX) < w * 0.05f) continue;
                    }

                    float pixelAspect = w / (std::max)(h, 1.0f);
                    if (pixelAspect < 0.35f || pixelAspect > 2.2f) continue;

                    NormalizedBox origBox = MapLetterboxRectToNormalized(
                        cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f, lb);
                    if (origBox.width < 0.03f || origBox.height < 0.04f) continue;
                    if (!IsCenterInsideRoi(origBox, settings)) continue;

                    candidates.push_back(Cand{score, origBox});
                }
            }
        }

        for (OrtValue* v : outputs) if (v) ort_->ReleaseValue(v);

        if (candidates.empty()) return false;

        std::sort(candidates.begin(), candidates.end(), [](const Cand& a, const Cand& b) {
            return a.score > b.score;
        });

        int checkedCount = 0;
        for (const Cand& cand : candidates) {
            double boxLuma = 0.0, clippedRatio = 0.0;
            ComputeBoxLumaStats(bgra, srcW, srcH, srcStride, cand.box, boxLuma, clippedRatio);
            if (clippedRatio > 0.18 || boxLuma > 220.0) {
                ++checkedCount;
                if (checkedCount >= 12) break;
                continue;
            }
            outScore = cand.score;
            outBox = cand.box;
            return true;
        }
        return false;
    }

    std::vector<std::pair<float, NormalizedBox>> RunNanoDetPersons(
        const uint8_t* bgra, int srcW, int srcH, int srcStride, const AppSettings& settings) {
        std::vector<std::pair<float, NormalizedBox>> results;
        if (!nanodetSession_) return results;

        int dstW = nanodetInputW_;
        int dstH = nanodetInputH_;
        size_t required = static_cast<size_t>(3) * dstW * dstH;
        if (nanodetInputBuf_.size() < required) nanodetInputBuf_.resize(required);

        LetterboxTransform lb = LetterboxBgraToBgrFloatPlanar(
            bgra, srcW, srcH, srcStride, nanodetInputBuf_.data(), dstW, dstH, true);

        int64_t inputShape[4] = {1, 3, dstH, dstW};
        OrtValue* inputTensor = nullptr;
        if (OrtStatus* st = ort_->CreateTensorWithDataAsOrtValue(
                memInfo_, nanodetInputBuf_.data(), required * sizeof(float), inputShape, 4,
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inputTensor)) {
            ort_->ReleaseStatus(st);
            return results;
        }

        const char* inNames[1] = {nanodetInputName_.c_str()};
        std::vector<const char*> outNamePtrs;
        outNamePtrs.reserve(nanodetOutputNames_.size());
        for (const auto& s : nanodetOutputNames_) outNamePtrs.push_back(s.c_str());

        std::vector<OrtValue*> outputs(nanodetOutputNames_.size(), nullptr);
        OrtStatus* runSt = ort_->Run(
            nanodetSession_, nullptr, inNames, &inputTensor, 1,
            outNamePtrs.data(), outNamePtrs.size(), outputs.data());
        ort_->ReleaseValue(inputTensor);
        if (runSt) {
            ort_->ReleaseStatus(runSt);
            for (OrtValue* v : outputs) if (v) ort_->ReleaseValue(v);
            return results;
        }

        struct TensorSlice {
            const float* ptr;
            int cells;
        };
        std::map<int, TensorSlice> clsByCells;
        std::map<int, TensorSlice> bboxByCells;

        for (OrtValue* val : outputs) {
            if (!val) continue;
            float* ptr = nullptr;
            if (OrtStatus* st = ort_->GetTensorMutableData(val, reinterpret_cast<void**>(&ptr))) {
                ort_->ReleaseStatus(st);
                continue;
            }
            OrtTensorTypeAndShapeInfo* info = nullptr;
            if (OrtStatus* st = ort_->GetTensorTypeAndShape(val, &info)) {
                ort_->ReleaseStatus(st);
                continue;
            }
            size_t dimCount = 0;
            if (OrtStatus* st = ort_->GetDimensionsCount(info, &dimCount)) {
                ort_->ReleaseStatus(st);
                ort_->ReleaseTensorTypeAndShapeInfo(info);
                continue;
            }
            std::vector<int64_t> dims(dimCount);
            if (dimCount > 0) {
                if (OrtStatus* st = ort_->GetDimensions(info, dims.data(), dimCount)) {
                    ort_->ReleaseStatus(st);
                    ort_->ReleaseTensorTypeAndShapeInfo(info);
                    continue;
                }
            }
            ort_->ReleaseTensorTypeAndShapeInfo(info);

            int cells = 0, channels = 0;
            if (dims.size() == 3) {
                cells = static_cast<int>(dims[1]);
                channels = static_cast<int>(dims[2]);
            } else if (dims.size() == 2) {
                cells = static_cast<int>(dims[0]);
                channels = static_cast<int>(dims[1]);
            }
            if (cells <= 0) continue;
            if (channels == 80) clsByCells[cells] = TensorSlice{ptr, cells};
            else if (channels == 32) bboxByCells[cells] = TensorSlice{ptr, cells};
        }

        constexpr int kStrides[4] = {8, 16, 32, 64};
        constexpr int kNumClasses = 80;
        constexpr int kRegBins = 8;
        constexpr float kMinPersonArea = 0.035f;

        for (int stride : kStrides) {
            int featW = dstW / stride;
            int featH = dstH / stride;
            int cells = featW * featH;

            if (clsByCells.find(cells) == clsByCells.end() || bboxByCells.find(cells) == bboxByCells.end()) {
                int ceilW = (dstW + stride - 1) / stride;
                int ceilH = (dstH + stride - 1) / stride;
                int ceilCells = ceilW * ceilH;
                if (clsByCells.find(ceilCells) != clsByCells.end() && bboxByCells.find(ceilCells) != bboxByCells.end()) {
                    featW = ceilW;
                    featH = ceilH;
                    cells = ceilCells;
                } else {
                    continue;
                }
            }

            const float* clsSpan = clsByCells[cells].ptr;
            const float* bboxSpan = bboxByCells[cells].ptr;

            for (int r = 0; r < featH; ++r) {
                float cy = r * stride + 0.5f * (stride - 1);
                int rowBase = r * featW;
                for (int c = 0; c < featW; ++c) {
                    int idx = rowBase + c;
                    int clsOff = idx * kNumClasses;
                    float personScore = clsSpan[clsOff];
                    if (personScore < settings.personConfidenceThreshold) continue;
                    if (clsSpan[clsOff + 56] >= 0.25f || clsSpan[clsOff + 57] >= 0.25f || clsSpan[clsOff + 59] >= 0.25f) continue;

                    bool dominated = false;
                    for (int k = 1; k < kNumClasses; ++k) {
                        if (clsSpan[clsOff + k] > personScore) {
                            dominated = true;
                            break;
                        }
                    }
                    if (dominated) continue;

                    float dist[4]{};
                    float probs[kRegBins]{};
                    int bOff = idx * 32;
                    for (int side = 0; side < 4; ++side) {
                        int sOff = bOff + side * kRegBins;
                        float maxLogit = bboxSpan[sOff];
                        for (int k = 1; k < kRegBins; ++k) {
                            if (bboxSpan[sOff + k] > maxLogit) maxLogit = bboxSpan[sOff + k];
                        }
                        float sumExp = 0.0f;
                        for (int k = 0; k < kRegBins; ++k) {
                            float e = std::exp(bboxSpan[sOff + k] - maxLogit);
                            probs[k] = e;
                            sumExp += e;
                        }
                        float expected = 0.0f;
                        if (sumExp > 0.0f) {
                            for (int k = 1; k < kRegBins; ++k) {
                                expected += (probs[k] / sumExp) * k;
                            }
                        }
                        dist[side] = expected * stride;
                    }

                    float cx = c * stride + 0.5f * (stride - 1);
                    NormalizedBox origBox = MapLetterboxRectToNormalized(
                        cx - dist[0], cy - dist[1], cx + dist[2], cy + dist[3], lb);
                    if (origBox.width <= 0.0f || origBox.height <= 0.0f) continue;
                    if (origBox.width * origBox.height < kMinPersonArea) continue;
                    if (!IsCenterInsideRoi(origBox, settings)) continue;

                    results.emplace_back(personScore, origBox);
                }
            }
        }

        for (OrtValue* v : outputs) if (v) ort_->ReleaseValue(v);

        std::sort(results.begin(), results.end(), [](const auto& a, const auto& b) {
            return a.first > b.first;
        });
        return results;
    }

    const OrtApi* ort_ = nullptr;
    OrtEnv* env_ = nullptr;
    OrtMemoryInfo* memInfo_ = nullptr;
    OrtAllocator* allocator_ = nullptr;

    std::wstring yunetPath_;
    std::wstring nanodetPath_;

    OrtSession* yunetSession_ = nullptr;
    std::string yunetInputName_ = "input";
    int yunetFixedW_ = 640;
    int yunetFixedH_ = 640;
    std::vector<std::string> yunetOutputNames_;
    std::vector<float> yunetInputBuf_;

    OrtSession* nanodetSession_ = nullptr;
    std::string nanodetInputName_ = "input.1";
    int nanodetInputW_ = 416;
    int nanodetInputH_ = 416;
    std::vector<std::string> nanodetOutputNames_;
    std::vector<float> nanodetInputBuf_;
};

// ==================== Media Foundation + IAMCameraControl ====================

struct CameraDevice {
    std::wstring id;
    std::wstring name;
};

struct GimbalInfo {
    bool supported = false;
    double panDeg = 0.0;
    double tiltDeg = 0.0;
    double panMinDeg = 0.0;
    double panMaxDeg = 0.0;
    double tiltMinDeg = 0.0;
    double tiltMaxDeg = 0.0;
    bool usesArcSeconds = false;
    bool withinMonitorRange = true;
};

struct CameraCheckOutcome {
    bool success = false;
    bool skippedBecauseBusy = false;
    DetectionResult result{};
    std::string formatDesc = "Unknown";
    GimbalInfo gimbal{};
    std::string errorMessage;
};

std::vector<CameraDevice> EnumerateCameras() {
    std::vector<CameraDevice> list;
    IMFAttributes* attrs = nullptr;
    if (FAILED(MFCreateAttributes(&attrs, 1)) || !attrs) return list;
    if (FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
        attrs->Release();
        return list;
    }

    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    if (SUCCEEDED(MFEnumDeviceSources(attrs, &devices, &count)) && devices) {
        for (UINT32 i = 0; i < count; ++i) {
            if (!devices[i]) continue;
            wchar_t* namePtr = nullptr;
            wchar_t* idPtr = nullptr;
            UINT32 nameLen = 0, idLen = 0;
            std::wstring name, id;
            if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &namePtr, &nameLen)) && namePtr) {
                name = namePtr;
                CoTaskMemFree(namePtr);
            }
            if (SUCCEEDED(devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &idPtr, &idLen)) && idPtr) {
                id = idPtr;
                CoTaskMemFree(idPtr);
            }
            if (!id.empty()) {
                list.push_back(CameraDevice{id, name.empty() ? id : name});
            }
            devices[i]->Release();
        }
        CoTaskMemFree(devices);
    }
    attrs->Release();
    return list;
}

int PickCameraIndex(const std::vector<CameraDevice>& cameras, const std::wstring& preferredId) {
    if (cameras.empty()) return -1;
    if (!preferredId.empty()) {
        std::wstring prefLower = ToLowerWide(preferredId);
        for (size_t i = 0; i < cameras.size(); ++i) {
            if (ToLowerWide(cameras[i].id) == prefLower) return static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < cameras.size(); ++i) {
        if (ToLowerWide(cameras[i].name).find(L"insta360 link 2") != std::wstring::npos) return static_cast<int>(i);
    }
    for (size_t i = 0; i < cameras.size(); ++i) {
        if (ToLowerWide(cameras[i].name).find(L"insta360") != std::wstring::npos) return static_cast<int>(i);
    }
    return 0;
}

IMFMediaSource* OpenMediaSourceById(const std::wstring& symLink) {
    IMFAttributes* attrs = nullptr;
    if (FAILED(MFCreateAttributes(&attrs, 2)) || !attrs) return nullptr;
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    attrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, symLink.c_str());

    IMFMediaSource* source = nullptr;
    HRESULT hr = MFCreateDeviceSource(attrs, &source);
    attrs->Release();
    return SUCCEEDED(hr) ? source : nullptr;
}

GimbalInfo ReadGimbal(IAMCameraControl* camCtrl, const AppSettings& settings) {
    GimbalInfo info{};
    if (!camCtrl) return info;

    long pMin = 0, pMax = 0, pStep = 0, pDef = 0, pFlags = 0, pCur = 0;
    long tMin = 0, tMax = 0, tStep = 0, tDef = 0, tFlags = 0, tCur = 0;

    if (FAILED(camCtrl->GetRange(CameraControl_Pan, &pMin, &pMax, &pStep, &pDef, &pFlags)) ||
        FAILED(camCtrl->GetRange(CameraControl_Tilt, &tMin, &tMax, &tStep, &tDef, &tFlags))) {
        return info;
    }

    long curFlags = 0;
    if (FAILED(camCtrl->Get(CameraControl_Pan, &pCur, &curFlags)) ||
        FAILED(camCtrl->Get(CameraControl_Tilt, &tCur, &curFlags))) {
        return info;
    }

    bool panArc = (std::max)(std::abs(pMin), std::abs(pMax)) > 1000;
    bool tiltArc = (std::max)(std::abs(tMin), std::abs(tMax)) > 1000;
    double pScale = panArc ? 3600.0 : 1.0;
    double tScale = tiltArc ? 3600.0 : 1.0;

    info.supported = true;
    info.usesArcSeconds = panArc || tiltArc;
    info.panDeg = pCur / pScale;
    info.tiltDeg = tCur / tScale;
    info.panMinDeg = pMin / pScale;
    info.panMaxDeg = pMax / pScale;
    info.tiltMinDeg = tMin / tScale;
    info.tiltMaxDeg = tMax / tScale;
    info.withinMonitorRange =
        std::fabs(info.panDeg - settings.deskCenterPanDeg) <= settings.maxPanDeviationDeg &&
        std::fabs(info.tiltDeg - settings.deskCenterTiltDeg) <= settings.maxTiltDeviationDeg;
    return info;
}

bool SetGimbalAxis(IAMCameraControl* camCtrl, long prop, double targetDeg) {
    long mn = 0, mx = 0, step = 0, def = 0, flags = 0;
    if (FAILED(camCtrl->GetRange(prop, &mn, &mx, &step, &def, &flags))) return false;

    bool usesArc = (std::max)(std::abs(mn), std::abs(mx)) > 1000;
    double raw = usesArc ? (targetDeg * 3600.0) : targetDeg;
    long val = static_cast<long>(std::llround(raw));
    val = std::clamp(val, mn, mx);
    if (step > 0) {
        val = ((val - mn + step / 2) / step) * step + mn;
        val = std::clamp(val, mn, mx);
    }
    return SUCCEEDED(camCtrl->Set(prop, val, CameraControl_Flags_Manual));
}

bool SetGimbal(IAMCameraControl* camCtrl, double panDeg, double tiltDeg) {
    if (!camCtrl) return false;
    bool okPan = SetGimbalAxis(camCtrl, CameraControl_Pan, panDeg);
    bool okTilt = SetGimbalAxis(camCtrl, CameraControl_Tilt, tiltDeg);
    return okPan || okTilt;
}

bool ReadZoom(IAMCameraControl* camCtrl, double& outZoom) {
    outZoom = 100.0;
    if (!camCtrl) return false;
    long zMin = 0, zMax = 0, zStep = 0, zDef = 0, zFlags = 0, zCur = 0;
    if (FAILED(camCtrl->GetRange(CameraControl_Zoom, &zMin, &zMax, &zStep, &zDef, &zFlags))) return false;
    long curFlags = 0;
    if (FAILED(camCtrl->Get(CameraControl_Zoom, &zCur, &curFlags))) return false;
    outZoom = static_cast<double>(zCur);
    return true;
}

bool SetZoom(IAMCameraControl* camCtrl, double targetZoom) {
    if (!camCtrl) return false;
    long mn = 0, mx = 0, step = 0, def = 0, flags = 0;
    if (FAILED(camCtrl->GetRange(CameraControl_Zoom, &mn, &mx, &step, &def, &flags))) return false;
    long val = std::clamp(static_cast<long>(std::llround(targetZoom)), mn, mx);
    if (step > 0) {
        val = ((val - mn + step / 2) / step) * step + mn;
        val = std::clamp(val, mn, mx);
    }
    return SUCCEEDED(camCtrl->Set(CameraControl_Zoom, val, CameraControl_Flags_Manual));
}

std::string FourccToString(const GUID& subtype) {
    if (subtype == MFVideoFormat_NV12) return "NV12";
    if (subtype == MFVideoFormat_YUY2) return "YUY2";
    if (subtype == MFVideoFormat_MJPG) return "MJPG";
    if (subtype == MFVideoFormat_RGB32) return "RGB32";
    if (subtype == MFVideoFormat_ARGB32) return "ARGB32";
    if (subtype == MFVideoFormat_RGB24) return "RGB24";
    if (subtype == MFVideoFormat_I420) return "I420";
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%08X", static_cast<unsigned int>(subtype.Data1));
    return buf;
}

bool ConfigureLowestValidFormat(IMFSourceReader* reader, UINT32& outW, UINT32& outH, std::string& outFormatDesc) {
    outW = 0;
    outH = 0;
    DWORD bestIdx = UINT32_MAX;
    UINT64 bestPixels = UINT64_MAX;
    double bestFps = 1e9;
    UINT32 bestW = 0, bestH = 0;
    GUID bestSubtype = GUID_NULL;

    for (DWORD i = 0; ; ++i) {
        IMFMediaType* mt = nullptr;
        HRESULT hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &mt);
        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr) || !mt) break;

        UINT32 w = 0, h = 0, num = 0, den = 1;
        GUID subtype = GUID_NULL;
        if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h)) &&
            SUCCEEDED(MFGetAttributeRatio(mt, MF_MT_FRAME_RATE, &num, &den)) &&
            SUCCEEDED(mt->GetGUID(MF_MT_SUBTYPE, &subtype)) &&
            den > 0) {
            double fps = static_cast<double>(num) / den;
            if (w >= 320 && h >= 180 && fps > 0.0 && fps <= 35.0) {
                UINT64 pixels = static_cast<UINT64>(w) * h;
                if (pixels < bestPixels || (pixels == bestPixels && fps < bestFps)) {
                    bestPixels = pixels;
                    bestFps = fps;
                    bestIdx = i;
                    bestW = w;
                    bestH = h;
                    bestSubtype = subtype;
                }
            }
        }
        mt->Release();
    }

    if (bestIdx != UINT32_MAX) {
        IMFMediaType* nativeType = nullptr;
        if (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, bestIdx, &nativeType)) && nativeType) {
            reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, nativeType);
            nativeType->Release();
        }
    }

    // Request RGB32 (B8G8R8X8) conversion at the selected frame size
    IMFMediaType* rgbType = nullptr;
    if (SUCCEEDED(MFCreateMediaType(&rgbType)) && rgbType) {
        rgbType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        rgbType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (bestW > 0 && bestH > 0) {
            MFSetAttributeSize(rgbType, MF_MT_FRAME_SIZE, bestW, bestH);
        }
        HRESULT hrSet = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, rgbType);
        rgbType->Release();
        if (FAILED(hrSet)) return false;
    }

    IMFMediaType* curType = nullptr;
    if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curType)) && curType) {
        MFGetAttributeSize(curType, MF_MT_FRAME_SIZE, &outW, &outH);
        UINT32 num = 0, den = 1;
        double fps = 0.0;
        if (SUCCEEDED(MFGetAttributeRatio(curType, MF_MT_FRAME_RATE, &num, &den)) && den > 0) {
            fps = static_cast<double>(num) / den;
        }
        std::string subStr = (bestIdx != UINT32_MAX) ? FourccToString(bestSubtype) : "RGB32";
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%ux%u@%.0ffps(%s)", outW, outH, fps, subStr.c_str());
        outFormatDesc = buf;
        curType->Release();
    }
    return outW > 0 && outH > 0;
}

bool ExtractRgb32Frame(IMFSample* sample, UINT32 w, UINT32 h, std::vector<uint8_t>& outBgra) {
    if (!sample) return false;
    IMFMediaBuffer* buf = nullptr;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return false;

    const size_t expectedRow = static_cast<size_t>(w) * 4;
    const size_t expectedTotal = expectedRow * h;
    if (outBgra.size() != expectedTotal) outBgra.resize(expectedTotal);

    bool ok = false;
    IMF2DBuffer* buf2d = nullptr;
    if (SUCCEEDED(buf->QueryInterface(__uuidof(IMF2DBuffer), reinterpret_cast<void**>(&buf2d))) && buf2d) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0) {
            for (UINT32 y = 0; y < h; ++y) {
                const BYTE* srcRow = (pitch >= 0)
                    ? (scan0 + static_cast<size_t>(y) * pitch)
                    : (scan0 + static_cast<size_t>(h - 1 - y) * (-pitch));
                std::memcpy(outBgra.data() + static_cast<size_t>(y) * expectedRow, srcRow, expectedRow);
            }
            buf2d->Unlock2D();
            ok = true;
        }
        buf2d->Release();
    }

    if (!ok) {
        BYTE* ptr = nullptr;
        DWORD curLen = 0;
        if (SUCCEEDED(buf->Lock(&ptr, nullptr, &curLen)) && ptr && curLen >= expectedTotal) {
            std::memcpy(outBgra.data(), ptr, expectedTotal);
            buf->Unlock();
            ok = true;
        }
    }

    buf->Release();
    return ok;
}

void PullAndDiscardSample(IMFSourceReader* reader) {
    if (!reader) return;
    DWORD streamIdx = 0, flags = 0;
    LONGLONG ts = 0;
    IMFSample* sample = nullptr;
    if (SUCCEEDED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &sample)) && sample) {
        sample->Release();
    }
}

void WarmupStream(IMFSourceReader* reader, int durationMs) {
    if (!reader || durationMs <= 0) return;
    ULONGLONG start = GetTickCount64();
    while ((GetTickCount64() - start) < static_cast<ULONGLONG>(durationMs)) {
        PullAndDiscardSample(reader);
        Sleep(50);
    }
}

bool EnsureNormalVideoMode(IMFMediaSource* source, IMFSourceReader* reader, IAMCameraControl* camCtrl, std::string* outDiag = nullptr) {
    if (!insta360::SwitchInsta360ToNormalMode(source, outDiag)) {
        return false;
    }
    ULONGLONG start = GetTickCount64();
    int consecutiveNormal = 0;
    bool confirmed = false;
    while ((GetTickCount64() - start) < 2200ULL) {
        PullAndDiscardSample(reader);
        Sleep(150);
        uint8_t checkMode = insta360::kVideoModeTransitioning;
        if (insta360::GetInsta360VideoMode(source, checkMode) && checkMode == insta360::kVideoModeNormal) {
            ++consecutiveNormal;
        } else {
            consecutiveNormal = 0;
        }
        if ((GetTickCount64() - start) >= 1100ULL && consecutiveNormal >= 3) {
            confirmed = true;
            break;
        }
    }
    SetZoom(camCtrl, 100.0);
    return confirmed;
}

GimbalInfo SettleGimbalToTarget(IAMCameraControl* camCtrl, IMFSourceReader* reader, const AppSettings& settings,
                                 double targetPanDeg, double targetTiltDeg, int maxWaitMs) {
    GimbalInfo gimbal = ReadGimbal(camCtrl, settings);
    if (!gimbal.supported) return gimbal;

    int consecutiveSettled = 0;
    bool initialIssued = false;

    for (int elapsed = 0; elapsed <= maxWaitMs; elapsed += 150) {
        gimbal = ReadGimbal(camCtrl, settings);
        bool settled = std::fabs(gimbal.panDeg - targetPanDeg) <= 4.0 &&
                       std::fabs(gimbal.tiltDeg - targetTiltDeg) <= 4.0;
        if (settled) {
            ++consecutiveSettled;
            if (consecutiveSettled >= 2) break;
        } else {
            consecutiveSettled = 0;
            if (!initialIssued || elapsed == 450 || elapsed == 900) {
                SetGimbal(camCtrl, targetPanDeg, targetTiltDeg);
                initialIssued = true;
            }
        }
        PullAndDiscardSample(reader);
        Sleep(150);
    }

    return ReadGimbal(camCtrl, settings);
}

void EvaluateFrames(IMFSourceReader* reader, UINT32 w, UINT32 h, NativeDetector& detector, const AppSettings& settings,
                    int maxWindowMs, int maxFrames, std::vector<uint8_t>& frameBuf, DetectionResult& outRes, bool& outGotFrame) {
    ULONGLONG startTick = GetTickCount64();
    ULONGLONG lastInferTick = 0;
    int framesEvaluated = 0;
    bool phaseGotFrame = false;
    DetectionResult phaseRes{};

    while ((GetTickCount64() - startTick) <= static_cast<ULONGLONG>(maxWindowMs)) {
        DWORD streamIdx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        HRESULT hrSample = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &sample);
        if (FAILED(hrSample)) break;
        if (!sample) {
            Sleep(20);
            continue;
        }

        ULONGLONG now = GetTickCount64();
        if (lastInferTick != 0 && (now - lastInferTick) < 180) {
            sample->Release();
            continue;
        }

        bool copied = ExtractRgb32Frame(sample, w, h, frameBuf);
        sample->Release();
        if (!copied) continue;

        double luma = ComputeMeanLuma(frameBuf.data(), static_cast<int>(w), static_cast<int>(h), static_cast<int>(w) * 4);
        if (luma < 5.0 && (now - startTick) < 1100) {
            continue;
        }

        lastInferTick = now;
        phaseRes = detector.DetectFromBgra32(frameBuf.data(), static_cast<int>(w), static_cast<int>(h), static_cast<int>(w) * 4, settings);
        phaseGotFrame = true;
        outGotFrame = true;
        outRes = phaseRes;
        ++framesEvaluated;

        if (phaseRes.present || framesEvaluated >= maxFrames) {
            break;
        }
    }
    (void)phaseGotFrame;
}

CameraCheckOutcome CheckPresenceOnce(const CameraDevice& cam, NativeDetector& detector, const AppSettings& settings) {
    CameraCheckOutcome outcome;
    if (settings.skipWhenOtherAppUsesCamera && IsWebcamInUseByOtherApp()) {
        outcome.success = true;
        outcome.skippedBecauseBusy = true;
        outcome.result.present = true;
        outcome.result.source = "BusySkipped";
        outcome.result.confidence = 1.0f;
        outcome.formatDesc = "Skipped(Busy)";
        return outcome;
    }

    IMFMediaSource* source = OpenMediaSourceById(cam.id);
    if (!source) {
        outcome.errorMessage = "Gagal membuka kamera via Media Foundation.";
        return outcome;
    }

    IAMCameraControl* camCtrl = nullptr;
    source->QueryInterface(__uuidof(IAMCameraControl), reinterpret_cast<void**>(&camCtrl));

    IMFAttributes* readerAttrs = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&readerAttrs, 1)) && readerAttrs) {
        readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    HRESULT hrReader = MFCreateSourceReaderFromMediaSource(source, readerAttrs, &reader);
    if (readerAttrs) readerAttrs->Release();

    if (FAILED(hrReader) || !reader) {
        if (camCtrl) camCtrl->Release();
        source->Shutdown();
        source->Release();
        outcome.errorMessage = "Gagal membuat IMFSourceReader.";
        return outcome;
    }

    UINT32 w = 0, h = 0;
    if (!ConfigureLowestValidFormat(reader, w, h, outcome.formatDesc)) {
        reader->Release();
        if (camCtrl) camCtrl->Release();
        source->Shutdown();
        source->Release();
        outcome.errorMessage = "Format RGB32 tidak didukung.";
        return outcome;
    }

    // Wake stream and let firmware restore complete before reading gimbal or XU mode
    PullAndDiscardSample(reader);
    Sleep(250);

    GimbalInfo gimbal = ReadGimbal(camCtrl, settings);
    uint8_t curMode = 0;
    bool hasXu = insta360::GetInsta360VideoMode(source, curMode);
    bool controllerOrOtherActive = IsAnyWhitelistedProcessRunning(L"Insta360 Link Controller") || IsWebcamInUseByOtherApp();

    double initialPanDeg = gimbal.panDeg;
    double initialTiltDeg = gimbal.tiltDeg;

    if ((hasXu && insta360::IsNonFaceVideoMode(curMode)) || (gimbal.supported && !gimbal.withinMonitorRange)) {
        if (settings.autoCenterGimbalOnCheck && !controllerOrOtherActive) {
            if (hasXu && insta360::IsNonFaceVideoMode(curMode)) {
                EnsureNormalVideoMode(source, reader, camCtrl);
            }
            SetZoom(camCtrl, 100.0);
            gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1350);

            // Re-check VideoMode after stream has warmed up (~1s) because firmware can restore DeskView late after wake
            uint8_t postWakeMode = 0;
            if (insta360::GetInsta360VideoMode(source, postWakeMode) && insta360::IsNonFaceVideoMode(postWakeMode)) {
                EnsureNormalVideoMode(source, reader, camCtrl);
                gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1350);
            }

            initialPanDeg = gimbal.panDeg;
            initialTiltDeg = gimbal.tiltDeg;
        }
        gimbal = ReadGimbal(camCtrl, settings);
    }

    outcome.gimbal = gimbal;
    if (gimbal.supported && settings.enableGimbalRangeGuard && !gimbal.withinMonitorRange) {
        reader->Release();
        if (camCtrl) camCtrl->Release();
        source->Shutdown();
        source->Release();
        outcome.success = true;
        outcome.result.present = false;
        outcome.result.source = "OutOfMonitorRange";
        return outcome;
    }

    std::vector<uint8_t> frameBuf;
    bool gotFrame = false;
    DetectionResult lastRes{};

    // Step 1: Evaluate where the gimbal is currently pointing inside monitor range (keeps relax/slouch tilt!)
    EvaluateFrames(reader, w, h, detector, settings, settings.captureWindowMs, 5, frameBuf, lastRes, gotFrame);

    // If absent, check if firmware restored a non-face VideoMode (e.g. DeskView) after stream warmup
    if (!lastRes.present && settings.autoCenterGimbalOnCheck && !controllerOrOtherActive) {
        uint8_t lateMode = 0;
        if (insta360::GetInsta360VideoMode(source, lateMode) && insta360::IsNonFaceVideoMode(lateMode)) {
            EnsureNormalVideoMode(source, reader, camCtrl);
            gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1200);
            initialPanDeg = gimbal.panDeg;
            initialTiltDeg = gimbal.tiltDeg;
            EvaluateFrames(reader, w, h, detector, settings, 1200, 3, frameBuf, lastRes, gotFrame);
        }
    }

    // Step 2: If no face found and we started off-center (>6 deg from deskCenter), check calibrated center
    if (!lastRes.present && gimbal.supported && settings.autoCenterGimbalOnCheck && !controllerOrOtherActive) {
        if (std::fabs(initialPanDeg - settings.deskCenterPanDeg) > 6.0 ||
            std::fabs(initialTiltDeg - settings.deskCenterTiltDeg) > 6.0) {
            gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1200);
            EvaluateFrames(reader, w, h, detector, settings, 1200, 3, frameBuf, lastRes, gotFrame);
        }
    }

    // Step 3: Relax / Lendotan downward peek if still absent and we didn't already scan near relaxTilt
    if (!lastRes.present && gimbal.supported && settings.autoCenterGimbalOnCheck && !controllerOrOtherActive) {
        double relaxTiltDeg = (std::max)(gimbal.tiltMinDeg, settings.deskCenterTiltDeg - 18.0);
        if (std::fabs(relaxTiltDeg - settings.deskCenterTiltDeg) <= settings.maxTiltDeviationDeg &&
            initialTiltDeg > relaxTiltDeg + 6.0) {
            gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, relaxTiltDeg, 750);
            EvaluateFrames(reader, w, h, detector, settings, 1200, 3, frameBuf, lastRes, gotFrame);
        }
    }

    gimbal = ReadGimbal(camCtrl, settings);
    outcome.gimbal = gimbal;

    reader->Release();
    if (camCtrl) camCtrl->Release();
    source->Shutdown();
    source->Release();

    if (!gotFrame) {
        outcome.errorMessage = "Kamera tidak mengirim frame dalam batas waktu warmup.";
        return outcome;
    }

    if (gimbal.supported && settings.enableGimbalRangeGuard && !gimbal.withinMonitorRange) {
        lastRes.present = false;
        lastRes.source = "OutOfMonitorRange";
        lastRes.confidence = 0.0f;
    }

    outcome.success = true;
    outcome.result = lastRes;
    return outcome;
}

bool SaveBgraToPngWic(const std::wstring& path, const uint8_t* bgra, int w, int h) {
    if (!bgra || w <= 0 || h <= 0) return false;
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                                reinterpret_cast<void**>(&factory))) || !factory) {
        return false;
    }

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;

    do {
        if (FAILED(factory->CreateStream(&stream)) || !stream) break;
        if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) break;
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder) break;
        if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) break;
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || !frame) break;
        if (FAILED(frame->Initialize(nullptr))) break;
        if (FAILED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) break;

        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&fmt))) break;

        std::vector<uint8_t> opaque(bgra, bgra + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        for (size_t i = 3; i < opaque.size(); i += 4) {
            opaque[i] = 255;
        }

        UINT stride = static_cast<UINT>(w) * 4;
        UINT bufSize = stride * static_cast<UINT>(h);
        if (FAILED(frame->WritePixels(static_cast<UINT>(h), stride, bufSize, opaque.data()))) break;
        if (FAILED(frame->Commit())) break;
        if (FAILED(encoder->Commit())) break;
        ok = true;
    } while (false);

    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    factory->Release();
    return ok;
}

bool LoadImageAsBgra32Wic(const std::wstring& path, bool cropPreview, int& outW, int& outH, std::vector<uint8_t>& outBgra) {
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                                reinterpret_cast<void**>(&factory))) || !factory) {
        return false;
    }

    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;

    do {
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) break;
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame) break;
        if (FAILED(factory->CreateFormatConverter(&conv)) || !conv) break;
        if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;

        UINT w = 0, h = 0;
        if (FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0) break;

        WICRect rect{0, 0, static_cast<INT>(w), static_cast<INT>(h)};
        if (cropPreview) {
            INT top = static_cast<INT>(std::lround(h * 0.18));
            INT bottom = static_cast<INT>(std::lround(h * 0.85));
            rect.Y = top;
            rect.Height = (std::max)(1, bottom - top);
        }

        outW = rect.Width;
        outH = rect.Height;
        UINT stride = static_cast<UINT>(outW) * 4;
        outBgra.resize(static_cast<size_t>(stride) * outH);
        if (SUCCEEDED(conv->CopyPixels(&rect, stride, static_cast<UINT>(outBgra.size()), outBgra.data()))) {
            ok = true;
        }
    } while (false);

    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    factory->Release();
    return ok;
}

std::vector<uint8_t> BuildSyntheticLampFrame(int w, int h) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 4);
    int cx = static_cast<int>(w * 0.88);
    int cy = static_cast<int>(h * 0.14);
    const int rGlowSq = 95 * 95;
    const int rBulbSq = 32 * 32;

    for (int y = 0; y < h; ++y) {
        size_t row = static_cast<size_t>(y) * w * 4;
        int dy = y - cy;
        for (int x = 0; x < w; ++x) {
            int dx = x - cx;
            int d2 = dx * dx + dy * dy;
            uint8_t b, g, r;
            if (d2 <= rBulbSq) {
                b = 255; g = 255; r = 255;
            } else if (d2 <= rGlowSq) {
                double t = 1.0 - std::sqrt(static_cast<double>(d2)) / 95.0;
                b = static_cast<uint8_t>(std::clamp(40.0 + t * 210.0, 0.0, 255.0));
                g = static_cast<uint8_t>(std::clamp(38.0 + t * 205.0, 0.0, 255.0));
                r = static_cast<uint8_t>(std::clamp(35.0 + t * 195.0, 0.0, 255.0));
            } else {
                b = 25; g = 28; r = 32;
            }
            size_t idx = row + static_cast<size_t>(x) * 4;
            buf[idx] = b;
            buf[idx + 1] = g;
            buf[idx + 2] = r;
            buf[idx + 3] = 255;
        }
    }
    return buf;
}

int RunSelfTest() {
    std::cout << "=== OledPresenceScanner Native Self-Test ===\n";
    NativeDetector detector;
    std::cout << detector.DescribeModels(true);

    AppSettings settings = AppSettings::Load();
    constexpr int w = 640, h = 360;
    std::vector<uint8_t> black(static_cast<size_t>(w) * h * 4, 0);
    DetectionResult blackRes = detector.DetectFromBgra32(black.data(), w, h, w * 4, settings);
    std::cout << "[Synthetic Black 640x360] Present=" << (blackRes.present ? "True" : "False")
              << ", Source=" << blackRes.source << ", InferMs=" << blackRes.inferenceMs
              << ", Luma=" << blackRes.meanLuma << "\n";
    if (blackRes.present) return 2;

    std::vector<uint8_t> lamp = BuildSyntheticLampFrame(w, h);
    DetectionResult lampRes = detector.DetectFromBgra32(lamp.data(), w, h, w * 4, settings);
    std::cout << "[Synthetic Bright Lamp 640x360] Present=" << (lampRes.present ? "True" : "False")
              << ", Source=" << lampRes.source << ", InferMs=" << lampRes.inferenceMs
              << ", Luma=" << lampRes.meanLuma << "\n";
    if (lampRes.present) return 4;

    std::vector<CameraDevice> cams = EnumerateCameras();
    std::cout << "[Cameras] Count=" << cams.size() << "\n";
    for (const auto& c : cams) {
        std::cout << "  - " << WideToUtf8(c.name) << " (" << WideToUtf8(c.id) << ")\n";
    }

    int idx = PickCameraIndex(cams, settings.preferredCameraId);
    if (idx < 0) {
        std::cout << "[Camera 1-Shot] Skipped: no video capture device.\n";
        return 0;
    }

    const CameraDevice& picked = cams[static_cast<size_t>(idx)];
    std::cout << "[Camera Picked] " << WideToUtf8(picked.name) << "\n";

    if (IsWebcamInUseByOtherApp()) {
        std::cout << "[Camera 1-Shot] Skipped: camera in use by another app.\n";
        return 0;
    }

    if (IMFMediaSource* src = OpenMediaSourceById(picked.id)) {
        IAMCameraControl* ctrl = nullptr;
        if (SUCCEEDED(src->QueryInterface(__uuidof(IAMCameraControl), reinterpret_cast<void**>(&ctrl))) && ctrl) {
            GimbalInfo g = ReadGimbal(ctrl, settings);
            std::cout << "[IAMCameraControl] Supported=" << (g.supported ? "True" : "False")
                      << ", UsesArcSeconds=" << (g.usesArcSeconds ? "True" : "False")
                      << ", Pan=" << g.panDeg << " deg (range " << g.panMinDeg << ".." << g.panMaxDeg << ")"
                      << ", Tilt=" << g.tiltDeg << " deg (range " << g.tiltMinDeg << ".." << g.tiltMaxDeg << ")\n";
            ctrl->Release();
        } else {
            std::cout << "[IAMCameraControl] Not supported\n";
        }
        src->Shutdown();
        src->Release();
    }

    CameraCheckOutcome out = CheckPresenceOnce(picked, detector, settings);
    std::cout << "[Camera 1-Shot] Success=" << (out.success ? "True" : "False")
              << ", BusySkip=" << (out.skippedBecauseBusy ? "True" : "False")
              << ", Format=" << out.formatDesc
              << ", Error=" << (out.errorMessage.empty() ? "None" : out.errorMessage) << "\n";
    std::cout << "[Camera 1-Shot Gimbal] Supported=" << (out.gimbal.supported ? "True" : "False")
              << ", Pan=" << out.gimbal.panDeg << " deg, Tilt=" << out.gimbal.tiltDeg
              << " deg, WithinRange=" << (out.gimbal.withinMonitorRange ? "True" : "False") << "\n";
    std::cout << "[Camera 1-Shot Result] Present=" << (out.result.present ? "True" : "False")
              << ", Source=" << out.result.source << ", Conf=" << out.result.confidence
              << ", InferMs=" << out.result.inferenceMs << ", Luma=" << out.result.meanLuma << "\n";
    std::cout << "=== Self-Test Finished ===\n";
    return out.success ? 0 : 3;
}

int RunProbeXu() {
    AppSettings settings = AppSettings::Load();
    std::vector<CameraDevice> cams = EnumerateCameras();
    int idx = PickCameraIndex(cams, settings.preferredCameraId);
    if (idx < 0) {
        std::cerr << "No camera found\n";
        return 1;
    }
    if (IsWebcamInUseByOtherApp()) {
        std::cerr << "Camera in use by another app\n";
        return 2;
    }

    IMFMediaSource* source = OpenMediaSourceById(cams[static_cast<size_t>(idx)].id);
    if (!source) {
        std::cerr << "Failed to open media source\n";
        return 3;
    }

    IAMCameraControl* camCtrl = nullptr;
    source->QueryInterface(__uuidof(IAMCameraControl), reinterpret_cast<void**>(&camCtrl));

    IMFAttributes* attrs = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    if (SUCCEEDED(MFCreateSourceReaderFromMediaSource(source, attrs, &reader)) && reader) {
        UINT32 w = 0, h = 0;
        std::string fmt;
        ConfigureLowestValidFormat(reader, w, h, fmt);
        WarmupStream(reader, 1100);
    }
    if (attrs) attrs->Release();

    uint8_t mode = 0;
    unsigned long modeSize = 0;
    std::string modeDiag;
    bool xuOk = insta360::GetInsta360VideoMode(source, mode, &modeSize, &modeDiag);

    uint16_t extBits = 0;
    std::string extDiag;
    bool extOk = insta360::GetInsta360ExtendFuncBits(source, extBits, &extDiag);

    std::string statusDiag;
    bool statusOk = insta360::GetInsta360DeviceStatus(source, &statusDiag);

    GimbalInfo gimbal = ReadGimbal(camCtrl, settings);
    double zoom = 100.0;
    ReadZoom(camCtrl, zoom);

    char hexBuf[8];
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%02X", static_cast<unsigned int>(mode));
    std::cout << "Cam=" << WideToUtf8(cams[static_cast<size_t>(idx)].name)
              << ", XuOk=" << (xuOk ? "True" : "False")
              << ", VideoMode=" << hexBuf << " (" << insta360::VideoModeName(mode) << ")"
              << ", VideoModeSize=" << modeSize
              << ", Pan=" << gimbal.panDeg
              << ", Tilt=" << gimbal.tiltDeg
              << ", Zoom=" << zoom
              << ", WithinRange=" << (gimbal.withinMonitorRange ? "True" : "False") << "\n"
              << "  ModeDiag=" << modeDiag << "\n"
              << "  ExtendFuncBits(0x1b)=" << (extOk ? extDiag : ("err: " + extDiag)) << "\n"
              << "  DevStatus(0x0b)=" << (statusOk ? statusDiag : ("err: " + statusDiag)) << "\n";

    if (reader) reader->Release();
    if (camCtrl) camCtrl->Release();
    source->Shutdown();
    source->Release();
    return xuOk ? 0 : 4;
}

int RunFixOrientation() {
    AppSettings settings = AppSettings::Load();
    std::vector<CameraDevice> cams = EnumerateCameras();
    int idx = PickCameraIndex(cams, settings.preferredCameraId);
    if (idx < 0) {
        std::cerr << "No camera found\n";
        return 1;
    }
    if (IsWebcamInUseByOtherApp()) {
        std::cerr << "Camera in use by another app\n";
        return 2;
    }

    IMFMediaSource* source = OpenMediaSourceById(cams[static_cast<size_t>(idx)].id);
    if (!source) {
        std::cerr << "Failed to open media source\n";
        return 3;
    }

    IAMCameraControl* camCtrl = nullptr;
    source->QueryInterface(__uuidof(IAMCameraControl), reinterpret_cast<void**>(&camCtrl));

    IMFAttributes* attrs = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    if (SUCCEEDED(MFCreateSourceReaderFromMediaSource(source, attrs, &reader)) && reader) {
        UINT32 w = 0, h = 0;
        std::string fmt;
        ConfigureLowestValidFormat(reader, w, h, fmt);
        WarmupStream(reader, 1100);
    }
    if (attrs) attrs->Release();

    uint16_t extBefore = 0;
    std::string extBeforeDiag;
    insta360::GetInsta360ExtendFuncBits(source, extBefore, &extBeforeDiag);
    uint8_t modeBefore = 0;
    std::string modeBeforeDiag;
    insta360::GetInsta360VideoMode(source, modeBefore, nullptr, &modeBeforeDiag);
    GimbalInfo gBefore = ReadGimbal(camCtrl, settings);
    double zoomBefore = 100.0;
    ReadZoom(camCtrl, zoomBefore);

    std::cout << "[Before Fix] VideoMode=" << static_cast<int>(modeBefore) << " (" << insta360::VideoModeName(modeBefore) << ")"
              << ", Pan=" << gBefore.panDeg << ", Tilt=" << gBefore.tiltDeg << ", Zoom=" << zoomBefore
              << ", ExtendFunc=" << extBeforeDiag << "\n  ModeDiag=" << modeBeforeDiag << "\n";

    if ((extBefore & (insta360::kExtendFuncVerticalMirror | insta360::kExtendFuncHorizontalMirror)) != 0) {
        std::string mirrorDiag;
        bool okMirror = insta360::SetInsta360MirrorFlags(source, false, false, &mirrorDiag);
        std::cout << "[Clear Mirror Flags] Ok=" << (okMirror ? "True" : "False") << " (" << mirrorDiag << ")\n";
        PullAndDiscardSample(reader);
        Sleep(200);
    }

    std::string modeSetDiag;
    bool confirmedNormal = EnsureNormalVideoMode(source, reader, camCtrl, &modeSetDiag);
    std::cout << "[Switch Normal Mode] SetDiag=" << modeSetDiag << ", ConfirmedNormal=" << (confirmedNormal ? "True" : "False") << "\n";

    SetZoom(camCtrl, 100.0);
    GimbalInfo gAfter = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1350);

    uint16_t extAfter = 0;
    std::string extAfterDiag;
    insta360::GetInsta360ExtendFuncBits(source, extAfter, &extAfterDiag);
    uint8_t modeAfter = 0;
    std::string modeAfterDiag;
    insta360::GetInsta360VideoMode(source, modeAfter, nullptr, &modeAfterDiag);
    double zoomAfter = 100.0;
    ReadZoom(camCtrl, zoomAfter);

    std::cout << "[After Fix] VideoMode=" << static_cast<int>(modeAfter) << " (" << insta360::VideoModeName(modeAfter) << ")"
              << ", Pan=" << gAfter.panDeg << ", Tilt=" << gAfter.tiltDeg << ", Zoom=" << zoomAfter
              << ", ExtendFunc=" << extAfterDiag << "\n  ModeDiag=" << modeAfterDiag << "\n";

    if (reader) reader->Release();
    if (camCtrl) camCtrl->Release();
    source->Shutdown();
    source->Release();
    return 0;
}

int RunCaptureVerify(const std::wstring& outPath) {
    AppSettings settings = AppSettings::Load();
    std::vector<CameraDevice> cams = EnumerateCameras();
    int idx = PickCameraIndex(cams, settings.preferredCameraId);
    if (idx < 0) {
        std::cerr << "No camera found\n";
        return 1;
    }
    if (IsWebcamInUseByOtherApp()) {
        std::cerr << "Camera in use by another app\n";
        return 2;
    }

    IMFMediaSource* source = OpenMediaSourceById(cams[static_cast<size_t>(idx)].id);
    if (!source) {
        std::cerr << "Failed to open media source\n";
        return 3;
    }

    IAMCameraControl* camCtrl = nullptr;
    source->QueryInterface(__uuidof(IAMCameraControl), reinterpret_cast<void**>(&camCtrl));

    IMFAttributes* attrs = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    HRESULT hr = MFCreateSourceReaderFromMediaSource(source, attrs, &reader);
    if (attrs) attrs->Release();
    if (FAILED(hr) || !reader) {
        if (camCtrl) camCtrl->Release();
        source->Shutdown();
        source->Release();
        return 4;
    }

    UINT32 w = 0, h = 0;
    std::string fmt;
    if (!ConfigureLowestValidFormat(reader, w, h, fmt)) {
        reader->Release();
        if (camCtrl) camCtrl->Release();
        source->Shutdown();
        source->Release();
        return 5;
    }

    // Wake and warm up for 1100ms so firmware completes any mode restore before capture
    WarmupStream(reader, 1100);
    GimbalInfo gimbal = ReadGimbal(camCtrl, settings);
    if (gimbal.supported && !gimbal.withinMonitorRange) {
        gimbal = SettleGimbalToTarget(camCtrl, reader, settings, settings.deskCenterPanDeg, settings.deskCenterTiltDeg, 1350);
    }

    std::vector<uint8_t> frameBuf;
    bool saved = false;
    double luma = 0.0;
    ULONGLONG start = GetTickCount64();
    while ((GetTickCount64() - start) < 3000) {
        DWORD streamIdx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &sample))) break;
        if (!sample) {
            Sleep(20);
            continue;
        }
        bool copied = ExtractRgb32Frame(sample, w, h, frameBuf);
        sample->Release();
        if (!copied) continue;

        luma = ComputeMeanLuma(frameBuf.data(), static_cast<int>(w), static_cast<int>(h), static_cast<int>(w) * 4);
        if (luma < 5.0 && (GetTickCount64() - start) < 1100) {
            continue;
        }
        saved = SaveBgraToPngWic(outPath, frameBuf.data(), static_cast<int>(w), static_cast<int>(h));
        if (saved) break;
    }

    gimbal = ReadGimbal(camCtrl, settings);
    std::cout << "[CaptureVerify] Saved=" << (saved ? "True" : "False")
              << ", Format=" << fmt << ", Luma=" << luma
              << ", Pan=" << gimbal.panDeg << ", Tilt=" << gimbal.tiltDeg << "\n";

    reader->Release();
    if (camCtrl) camCtrl->Release();
    source->Shutdown();
    source->Release();
    return saved ? 0 : 6;
}

int RunHoldCameraTest(int holdMs) {
    AppSettings settings = AppSettings::Load();
    std::vector<CameraDevice> cams = EnumerateCameras();
    int idx = PickCameraIndex(cams, settings.preferredCameraId);
    if (idx < 0) {
        std::cerr << "No camera found\n";
        return 1;
    }

    IMFMediaSource* source = OpenMediaSourceById(cams[static_cast<size_t>(idx)].id);
    if (!source) {
        std::cerr << "Failed to open media source\n";
        return 2;
    }

    IMFAttributes* attrs = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
        attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    HRESULT hr = MFCreateSourceReaderFromMediaSource(source, attrs, &reader);
    if (attrs) attrs->Release();
    if (FAILED(hr) || !reader) {
        source->Shutdown();
        source->Release();
        return 3;
    }

    UINT32 w = 0, h = 0;
    std::string fmt;
    ConfigureLowestValidFormat(reader, w, h, fmt);

    ULONGLONG start = GetTickCount64();
    while ((GetTickCount64() - start) < static_cast<ULONGLONG>(holdMs)) {
        DWORD streamIdx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample* sample = nullptr;
        if (SUCCEEDED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &streamIdx, &flags, &ts, &sample)) && sample) {
            sample->Release();
        }
        Sleep(30);
    }

    reader->Release();
    source->Shutdown();
    source->Release();
    return 0;
}

int RunDaemon() {
    AppSettings settings = AppSettings::Load();
    NativeDetector detector;

    std::string line;
    while (std::getline(std::cin, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line == "QUIT") {
            std::cout << "BYE\n" << std::flush;
            break;
        }
        if (line == "RELOAD") {
            settings = AppSettings::Load();
            std::cout << "OK\n" << std::flush;
            continue;
        }
        if (line == "SCAN") {
            settings = AppSettings::Load();
            std::vector<CameraDevice> cams = EnumerateCameras();
            int idx = PickCameraIndex(cams, settings.preferredCameraId);
            CameraCheckOutcome out;
            if (idx < 0) {
                out.errorMessage = "Kamera tidak ditemukan";
            } else {
                out = CheckPresenceOnce(cams[static_cast<size_t>(idx)], detector, settings);
            }

            char buf[512];
            std::snprintf(
                buf, sizeof(buf),
                "RESULT\tsuccess=%d\tbusy=%d\tpresent=%d\tsource=%s\tconf=%.3f\tinfer_ms=%.2f\tluma=%.1f\tpan=%.2f\ttilt=%.2f\twithin=%d\tcam=%s\tformat=%s\terror=%s",
                out.success ? 1 : 0,
                out.skippedBecauseBusy ? 1 : 0,
                out.result.present ? 1 : 0,
                SanitizeSingleLine(out.result.source).c_str(),
                out.result.confidence,
                out.result.inferenceMs,
                out.result.meanLuma,
                out.gimbal.panDeg,
                out.gimbal.tiltDeg,
                out.gimbal.withinMonitorRange ? 1 : 0,
                idx >= 0 ? SanitizeSingleLine(WideToUtf8(cams[static_cast<size_t>(idx)].name)).c_str() : "None",
                SanitizeSingleLine(out.formatDesc).c_str(),
                SanitizeSingleLine(out.errorMessage).c_str());
            std::cout << buf << "\n" << std::flush;
            continue;
        }
        std::cout << "ERR unknown_command\n" << std::flush;
    }

    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);

    int exitCode = 0;
    if (argc > 1 && _wcsicmp(argv[1], L"--daemon") == 0) {
        EnableEfficiencyMode();
        exitCode = RunDaemon();
    } else if (argc > 1 && _wcsicmp(argv[1], L"--self-test") == 0) {
        exitCode = RunSelfTest();
    } else if (argc > 1 && _wcsicmp(argv[1], L"--probe-xu") == 0) {
        exitCode = RunProbeXu();
    } else if (argc > 1 && _wcsicmp(argv[1], L"--fix-orientation") == 0) {
        exitCode = RunFixOrientation();
    } else if (argc > 2 && _wcsicmp(argv[1], L"--capture-verify") == 0) {
        exitCode = RunCaptureVerify(argv[2]);
    } else if (argc > 2 && _wcsicmp(argv[1], L"--hold-camera-test") == 0) {
        int holdMs = _wtoi(argv[2]);
        if (holdMs < 500) holdMs = 3000;
        exitCode = RunHoldCameraTest(holdMs);
    } else if (argc > 2 && _wcsicmp(argv[1], L"--test-image") == 0) {
        bool cropPreview = false;
        for (int i = 3; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--crop-preview") == 0) cropPreview = true;
        }
        int w = 0, h = 0;
        std::vector<uint8_t> bgra;
        if (!LoadImageAsBgra32Wic(argv[2], cropPreview, w, h, bgra)) {
            std::cerr << "Failed to load image\n";
            exitCode = 1;
        } else {
            AppSettings settings;
            NativeDetector detector;
            DetectionResult res = detector.DetectFromBgra32(bgra.data(), w, h, w * 4, settings);
            char buf[256];
            if (res.hasBox) {
                std::snprintf(buf, sizeof(buf), "(%.2f,%.2f,%.2fx%.2f)", res.box.x, res.box.y, res.box.width, res.box.height);
            } else {
                std::snprintf(buf, sizeof(buf), "None");
            }
            std::cout << "[" << WideToUtf8(argv[2]) << " " << w << "x" << h << "] Present="
                      << (res.present ? "True" : "False") << ", Source=" << res.source
                      << ", Conf=" << res.confidence << ", Box=" << buf
                      << ", InferMs=" << res.inferenceMs << ", Luma=" << res.meanLuma << "\n";
        }
    } else {
        std::cout << "Usage: OledPresenceScanner.exe [--daemon | --self-test | --test-image <path> [--crop-preview]]\n";
    }

    MFShutdown();
    CoUninitialize();
    return exitCode;
}
