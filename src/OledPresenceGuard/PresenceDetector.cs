using System.Diagnostics;
using System.Text;
using Microsoft.ML.OnnxRuntime;
using Microsoft.ML.OnnxRuntime.Tensors;

namespace OledPresenceGuard;

public readonly record struct NormalizedBox(float X, float Y, float Width, float Height);

public readonly record struct DetectionOptions(
    float FaceThreshold,
    float PersonThreshold,
    bool EnablePersonFallback,
    float RoiLeft,
    float RoiRight,
    float RoiTop,
    float RoiBottom)
{
    public static DetectionOptions FromSettings(AppSettings s) => new(
        s.FaceConfidenceThreshold,
        s.PersonConfidenceThreshold,
        s.EnablePersonFallback,
        Math.Clamp(s.RoiLeftPercent / 100f, 0f, 1f),
        Math.Clamp(s.RoiRightPercent / 100f, 0f, 1f),
        Math.Clamp(s.RoiTopPercent / 100f, 0f, 1f),
        Math.Clamp(s.RoiBottomPercent / 100f, 0f, 1f));
}

public sealed record DetectionResult(
    bool Present,
    string Source,
    float Confidence,
    NormalizedBox? Box,
    double InferenceMs,
    double MeanLuma)
{
    public static DetectionResult Absent(double inferenceMs, double meanLuma, string source = "None") =>
        new(false, source, 0f, null, inferenceMs, meanLuma);
}

public sealed class PresenceDetector : IDisposable
{
    private const string YuNetFileName = "face_detection_yunet_2023mar.onnx";
    private const string NanoDetFileName = "object_detection_nanodet_2022nov.onnx";

    private static readonly float[] NanoDetMean = [103.53f, 116.28f, 123.675f];
    private static readonly float[] NanoDetStd = [57.375f, 57.12f, 58.395f];
    private static readonly int[] YuNetStrides = [8, 16, 32];
    private static readonly int[] NanoDetStrides = [8, 16, 32, 64];

    private readonly string _yunetModelPath;
    private readonly string _nanodetModelPath;
    private readonly object _sessionLock = new();

    private InferenceSession? _yunetSession;
    private string _yunetInputName = "input";
    private int _yunetFixedW;
    private int _yunetFixedH;

    private InferenceSession? _nanodetSession;
    private string? _nanodetInputName;
    private int _nanodetInputW = 416;
    private int _nanodetInputH = 416;

    // Reusable buffers allocated only when models are loaded
    private float[] _yunetInputBuffer = [];
    private float[] _nanodetInputBuffer = [];

    private bool _disposed;

    public PresenceDetector(string? modelsDirectory = null)
    {
        string baseDir = modelsDirectory ?? Path.Combine(AppContext.BaseDirectory, "models");
        _yunetModelPath = Path.Combine(baseDir, YuNetFileName);
        _nanodetModelPath = Path.Combine(baseDir, NanoDetFileName);

        if (!File.Exists(_yunetModelPath))
        {
            throw new FileNotFoundException($"Model YuNet tidak ditemukan: {_yunetModelPath}", _yunetModelPath);
        }
    }

    public bool IsLoaded
    {
        get
        {
            lock (_sessionLock)
            {
                return _yunetSession != null || _nanodetSession != null;
            }
        }
    }

    public bool HasPersonFallback => File.Exists(_nanodetModelPath);

    public string DescribeModels(bool ensureYuNetLoaded = false)
    {
        lock (_sessionLock)
        {
            if (ensureYuNetLoaded)
            {
                EnsureYuNetLoadedLocked();
            }

            var sb = new StringBuilder();
            if (_yunetSession != null)
            {
                AppendSessionMetadata(sb, "YuNet", _yunetSession);
            }
            else
            {
                sb.AppendLine($"[YuNet] Lazy/Available ({_yunetModelPath})");
            }

            if (_nanodetSession != null)
            {
                AppendSessionMetadata(sb, "NanoDet (Loaded)", _nanodetSession);
            }
            else if (File.Exists(_nanodetModelPath))
            {
                sb.AppendLine($"[NanoDet] Lazy/Available ({_nanodetModelPath})");
            }
            else
            {
                sb.AppendLine("[NanoDet] Not present");
            }

            return sb.ToString();
        }
    }

    public bool UnloadSessions()
    {
        lock (_sessionLock)
        {
            bool anyLoaded = _yunetSession != null || _nanodetSession != null
                || _yunetInputBuffer.Length > 0 || _nanodetInputBuffer.Length > 0;

            _yunetSession?.Dispose();
            _yunetSession = null;

            _nanodetSession?.Dispose();
            _nanodetSession = null;
            _nanodetInputName = null;

            _yunetInputBuffer = [];
            _nanodetInputBuffer = [];
            return anyLoaded;
        }
    }

    private bool EnsureYuNetLoadedLocked()
    {
        if (_disposed) return false;
        if (_yunetSession != null) return true;
        if (!File.Exists(_yunetModelPath)) return false;

        using var sessionOptions = CreateSessionOptions();
        var session = new InferenceSession(_yunetModelPath, sessionOptions);
        var yunetInputMeta = session.InputMetadata.First();
        _yunetInputName = yunetInputMeta.Key;
        int[] yunetDims = yunetInputMeta.Value.Dimensions;
        if (yunetDims.Length == 4 && yunetDims[2] > 0 && yunetDims[3] > 0)
        {
            _yunetFixedH = yunetDims[2];
            _yunetFixedW = yunetDims[3];
        }

        _yunetSession = session;
        return true;
    }

    private bool EnsureNanoDetLoadedLocked()
    {
        if (_disposed) return false;
        if (_nanodetSession != null && _nanodetInputName != null) return true;
        if (!File.Exists(_nanodetModelPath)) return false;

        using var sessionOptions = CreateSessionOptions();
        var session = new InferenceSession(_nanodetModelPath, sessionOptions);
        var nanoInputMeta = session.InputMetadata.First();
        _nanodetInputName = nanoInputMeta.Key;
        int[] nanoDims = nanoInputMeta.Value.Dimensions;
        if (nanoDims.Length == 4 && nanoDims[2] > 0 && nanoDims[3] > 0)
        {
            _nanodetInputH = nanoDims[2];
            _nanodetInputW = nanoDims[3];
        }

        _nanodetSession = session;
        return true;
    }

    private static void AppendSessionMetadata(StringBuilder sb, string label, InferenceSession session)
    {
        sb.AppendLine($"[{label}] Inputs:");
        foreach (var kv in session.InputMetadata)
        {
            sb.AppendLine($"  - {kv.Key}: [{string.Join(", ", kv.Value.Dimensions)}] ({kv.Value.ElementType})");
        }
        sb.AppendLine($"[{label}] Outputs:");
        foreach (var kv in session.OutputMetadata)
        {
            sb.AppendLine($"  - {kv.Key}: [{string.Join(", ", kv.Value.Dimensions)}] ({kv.Value.ElementType})");
        }
    }

    private static SessionOptions CreateSessionOptions()
    {
        var opts = new SessionOptions
        {
            IntraOpNumThreads = 1,
            InterOpNumThreads = 1,
            ExecutionMode = ExecutionMode.ORT_SEQUENTIAL,
            GraphOptimizationLevel = GraphOptimizationLevel.ORT_ENABLE_ALL,
            EnableCpuMemArena = false,
            EnableMemoryPattern = false
        };
        opts.AddSessionConfigEntry("session.intra_op.allow_spinning", "0");
        opts.AddSessionConfigEntry("session.inter_op.allow_spinning", "0");
        return opts;
    }

    public DetectionResult DetectFromBgra32(
        ReadOnlySpan<byte> bgraBytes,
        int width,
        int height,
        int stride,
        DetectionOptions options)
    {
        if (_disposed || width <= 0 || height <= 0 || bgraBytes.Length < (height - 1) * stride + width * 4)
        {
            return DetectionResult.Absent(0, 0);
        }

        double meanLuma = ComputeMeanLuma(bgraBytes, width, height, stride);
        var sw = Stopwatch.StartNew();

        lock (_sessionLock)
        {
            if (_disposed || !EnsureYuNetLoadedLocked())
            {
                return DetectionResult.Absent(0, meanLuma);
            }

            // Stage A: YuNet face detection with letterbox, ROI filter, 5-landmark check, and highlight rejection
            var faceHit = RunYuNetLocked(bgraBytes, width, height, stride, options);
            List<(float Confidence, NormalizedBox Box)>? cachedPersons = null;

            if (faceHit.HasValue)
            {
                float strongFaceThreshold = Math.Max(0.84f, options.FaceThreshold);
                if (!options.EnablePersonFallback || faceHit.Value.Confidence >= strongFaceThreshold)
                {
                    sw.Stop();
                    return new DetectionResult(
                        Present: true,
                        Source: "Face",
                        Confidence: faceHit.Value.Confidence,
                        Box: faceHit.Value.Box,
                        InferenceMs: sw.Elapsed.TotalMilliseconds,
                        MeanLuma: meanLuma);
                }

                if (EnsureNanoDetLoadedLocked())
                {
                    cachedPersons = RunNanoDetPersonsLocked(bgraBytes, width, height, stride, options);
                    if (cachedPersons.Any(p => BoxesOverlapOrNear(faceHit.Value.Box, p.Box)))
                    {
                        sw.Stop();
                        return new DetectionResult(
                            Present: true,
                            Source: "Face+Person",
                            Confidence: faceHit.Value.Confidence,
                            Box: faceHit.Value.Box,
                            InferenceMs: sw.Elapsed.TotalMilliseconds,
                            MeanLuma: meanLuma);
                    }
                }
            }

            // Stage B (Optional): NanoDet person detector fallback only when explicitly enabled
            if (options.EnablePersonFallback && EnsureNanoDetLoadedLocked())
            {
                cachedPersons ??= RunNanoDetPersonsLocked(bgraBytes, width, height, stride, options);
                if (cachedPersons.Count > 0)
                {
                    var bestPerson = cachedPersons[0];
                    sw.Stop();
                    return new DetectionResult(
                        Present: true,
                        Source: "Person",
                        Confidence: bestPerson.Confidence,
                        Box: bestPerson.Box,
                        InferenceMs: sw.Elapsed.TotalMilliseconds,
                        MeanLuma: meanLuma);
                }
            }
        }

        sw.Stop();
        return DetectionResult.Absent(sw.Elapsed.TotalMilliseconds, meanLuma);
    }

    public static double ComputeMeanLuma(ReadOnlySpan<byte> bgraBytes, int width, int height, int stride)
    {
        long sum = 0;
        long count = 0;
        for (int y = 0; y < height; y += 4)
        {
            int rowOffset = y * stride;
            for (int x = 0; x < width; x += 4)
            {
                int idx = rowOffset + x * 4;
                byte b = bgraBytes[idx];
                byte g = bgraBytes[idx + 1];
                byte r = bgraBytes[idx + 2];
                sum += (29 * b + 150 * g + 77 * r) >> 8;
                count++;
            }
        }

        return count > 0 ? (double)sum / count : 0.0;
    }

    private static (double MeanLuma, double ClippedWhiteRatio) ComputeBoxLumaStats(
        ReadOnlySpan<byte> bgraBytes,
        int width,
        int height,
        int stride,
        NormalizedBox box)
    {
        int x0 = Math.Clamp((int)(box.X * width), 0, width - 1);
        int y0 = Math.Clamp((int)(box.Y * height), 0, height - 1);
        int x1 = Math.Clamp((int)((box.X + box.Width) * width), x0 + 1, width);
        int y1 = Math.Clamp((int)((box.Y + box.Height) * height), y0 + 1, height);

        long lumaSum = 0;
        long clippedCount = 0;
        long total = 0;

        for (int y = y0; y < y1; y += 2)
        {
            int rowOffset = y * stride;
            for (int x = x0; x < x1; x += 2)
            {
                int idx = rowOffset + x * 4;
                byte b = bgraBytes[idx];
                byte g = bgraBytes[idx + 1];
                byte r = bgraBytes[idx + 2];
                int luma = (29 * b + 150 * g + 77 * r) >> 8;
                lumaSum += luma;
                if (luma >= 235 || (r >= 245 && g >= 245 && b >= 245))
                {
                    clippedCount++;
                }
                total++;
            }
        }

        if (total == 0)
        {
            return (0.0, 0.0);
        }

        return ((double)lumaSum / total, (double)clippedCount / total);
    }

    private static bool IsCenterInsideRoi(NormalizedBox box, DetectionOptions options)
    {
        float cx = box.X + box.Width * 0.5f;
        float cy = box.Y + box.Height * 0.5f;
        return cx >= options.RoiLeft
            && cx <= options.RoiRight
            && cy >= options.RoiTop
            && cy <= options.RoiBottom;
    }

    private static bool BoxesOverlapOrNear(NormalizedBox face, NormalizedBox person)
    {
        float expandW = person.Width * 0.15f;
        float expandH = person.Height * 0.15f;
        float px1 = person.X - expandW;
        float py1 = person.Y - expandH;
        float px2 = person.X + person.Width + expandW;
        float py2 = person.Y + person.Height + expandH;

        float fx1 = face.X;
        float fy1 = face.Y;
        float fx2 = face.X + face.Width;
        float fy2 = face.Y + face.Height;

        return fx1 <= px2 && fx2 >= px1 && fy1 <= py2 && fy2 >= py1;
    }

    private (float Confidence, NormalizedBox Box)? RunYuNetLocked(
        ReadOnlySpan<byte> bgraBytes,
        int srcW,
        int srcH,
        int srcStride,
        DetectionOptions options)
    {
        if (_yunetSession == null) return null;

        int dstW = _yunetFixedW > 0 ? _yunetFixedW : 640;
        int dstH = _yunetFixedH > 0 ? _yunetFixedH : 640;

        int planeSize = dstW * dstH;
        int requiredLen = 3 * planeSize;
        if (_yunetInputBuffer.Length < requiredLen)
        {
            _yunetInputBuffer = new float[requiredLen];
        }

        LetterboxTransform lb = LetterboxBgraToBgrFloatPlanar(
            bgraBytes, srcW, srcH, srcStride,
            _yunetInputBuffer.AsSpan(0, requiredLen), dstW, dstH,
            normalize: false);

        var inputTensor = new DenseTensor<float>(_yunetInputBuffer.AsMemory(0, requiredLen), [1, 3, dstH, dstW]);
        var inputs = new List<NamedOnnxValue>(1)
        {
            NamedOnnxValue.CreateFromTensor(_yunetInputName, inputTensor)
        };

        using IDisposableReadOnlyCollection<DisposableNamedOnnxValue> outputs = _yunetSession.Run(inputs);
        var byName = new Dictionary<string, DisposableNamedOnnxValue>(StringComparer.OrdinalIgnoreCase);
        foreach (var item in outputs)
        {
            byName[item.Name] = item;
        }

        var candidates = new List<(float Score, NormalizedBox Box)>();

        foreach (int stride in YuNetStrides)
        {
            if (!byName.TryGetValue($"cls_{stride}", out var clsVal)
                || !byName.TryGetValue($"obj_{stride}", out var objVal)
                || !byName.TryGetValue($"bbox_{stride}", out var bboxVal))
            {
                continue;
            }

            int cols = dstW / stride;
            int rows = dstH / stride;
            int expectedCells = rows * cols;

            var clsTensor = clsVal.AsTensor<float>();
            var objTensor = objVal.AsTensor<float>();
            var bboxTensor = bboxVal.AsTensor<float>();

            ReadOnlySpan<float> clsSpan = GetSpan(clsTensor);
            ReadOnlySpan<float> objSpan = GetSpan(objTensor);
            ReadOnlySpan<float> bboxSpan = GetSpan(bboxTensor);

            if (clsSpan.Length < expectedCells || objSpan.Length < expectedCells || bboxSpan.Length < expectedCells * 4)
            {
                continue;
            }

            bool hasKps = byName.TryGetValue($"kps_{stride}", out var kpsVal);
            Tensor<float>? kpsTensor = hasKps ? kpsVal!.AsTensor<float>() : null;
            ReadOnlySpan<float> kpsSpan = kpsTensor != null ? GetSpan(kpsTensor) : default;
            if (kpsSpan.Length < expectedCells * 10)
            {
                hasKps = false;
            }

            bool bboxNchw = bboxTensor.Dimensions.Length == 4 && bboxTensor.Dimensions[1] == 4;
            bool kpsNchw = kpsTensor != null && kpsTensor.Dimensions.Length == 4 && kpsTensor.Dimensions[1] == 10;

            for (int r = 0; r < rows; r++)
            {
                int rowBase = r * cols;
                for (int c = 0; c < cols; c++)
                {
                    int idx = rowBase + c;
                    float clsScore = Math.Clamp(clsSpan[idx], 0f, 1f);
                    float objScore = Math.Clamp(objSpan[idx], 0f, 1f);
                    float score = MathF.Sqrt(clsScore * objScore);

                    if (score < options.FaceThreshold)
                    {
                        continue;
                    }

                    float bx, by, bw, bh;
                    if (bboxNchw)
                    {
                        bx = bboxSpan[idx];
                        by = bboxSpan[expectedCells + idx];
                        bw = bboxSpan[2 * expectedCells + idx];
                        bh = bboxSpan[3 * expectedCells + idx];
                    }
                    else
                    {
                        int bOffset = idx * 4;
                        bx = bboxSpan[bOffset];
                        by = bboxSpan[bOffset + 1];
                        bw = bboxSpan[bOffset + 2];
                        bh = bboxSpan[bOffset + 3];
                    }

                    float cx = (c + bx) * stride;
                    float cy = (r + by) * stride;
                    float w = MathF.Exp(bw) * stride;
                    float h = MathF.Exp(bh) * stride;

                    if (hasKps)
                    {
                        float reX, reY, leX, leY, noseY, rcmY, lcmY;
                        if (kpsNchw)
                        {
                            reX = (c + kpsSpan[0 * expectedCells + idx]) * stride;
                            reY = (r + kpsSpan[1 * expectedCells + idx]) * stride;
                            leX = (c + kpsSpan[2 * expectedCells + idx]) * stride;
                            leY = (r + kpsSpan[3 * expectedCells + idx]) * stride;
                            noseY = (r + kpsSpan[5 * expectedCells + idx]) * stride;
                            rcmY = (r + kpsSpan[7 * expectedCells + idx]) * stride;
                            lcmY = (r + kpsSpan[9 * expectedCells + idx]) * stride;
                        }
                        else
                        {
                            int kOffset = idx * 10;
                            reX = (c + kpsSpan[kOffset + 0]) * stride;
                            reY = (r + kpsSpan[kOffset + 1]) * stride;
                            leX = (c + kpsSpan[kOffset + 2]) * stride;
                            leY = (r + kpsSpan[kOffset + 3]) * stride;
                            noseY = (r + kpsSpan[kOffset + 5]) * stride;
                            rcmY = (r + kpsSpan[kOffset + 7]) * stride;
                            lcmY = (r + kpsSpan[kOffset + 9]) * stride;
                        }

                        float eyeY = (reY + leY) * 0.5f;
                        float mouthY = (rcmY + lcmY) * 0.5f;
                        if (mouthY <= eyeY)
                        {
                            continue;
                        }
                        if (noseY < eyeY - h * 0.25f || noseY > mouthY + h * 0.25f)
                        {
                            continue;
                        }
                        if (MathF.Abs(leX - reX) < w * 0.05f)
                        {
                            continue;
                        }
                    }

                    float pixelAspect = w / MathF.Max(h, 1f);
                    if (pixelAspect < 0.35f || pixelAspect > 2.2f)
                    {
                        continue;
                    }

                    NormalizedBox origBox = MapLetterboxRectToNormalized(
                        cx - w * 0.5f,
                        cy - h * 0.5f,
                        cx + w * 0.5f,
                        cy + h * 0.5f,
                        lb);

                    if (origBox.Width < 0.03f || origBox.Height < 0.04f)
                    {
                        continue;
                    }

                    if (!IsCenterInsideRoi(origBox, options))
                    {
                        continue;
                    }

                    candidates.Add((score, origBox));
                }
            }
        }

        if (candidates.Count == 0)
        {
            return null;
        }

        candidates.Sort((a, b) => b.Score.CompareTo(a.Score));
        int checkedCount = 0;
        foreach (var cand in candidates)
        {
            (double boxLuma, double clippedWhiteRatio) = ComputeBoxLumaStats(bgraBytes, srcW, srcH, srcStride, cand.Box);
            if (clippedWhiteRatio > 0.18 || boxLuma > 220.0)
            {
                checkedCount++;
                if (checkedCount >= 12) break;
                continue;
            }

            return cand;
        }

        return null;
    }

    private List<(float Confidence, NormalizedBox Box)> RunNanoDetPersonsLocked(
        ReadOnlySpan<byte> bgraBytes,
        int srcW,
        int srcH,
        int srcStride,
        DetectionOptions options)
    {
        var results = new List<(float Confidence, NormalizedBox Box)>();
        if (_nanodetSession == null || _nanodetInputName == null)
        {
            return results;
        }

        int dstW = _nanodetInputW;
        int dstH = _nanodetInputH;
        int requiredLen = 3 * dstW * dstH;
        if (_nanodetInputBuffer.Length < requiredLen)
        {
            _nanodetInputBuffer = new float[requiredLen];
        }

        LetterboxTransform lb = LetterboxBgraToBgrFloatPlanar(
            bgraBytes, srcW, srcH, srcStride,
            _nanodetInputBuffer.AsSpan(0, requiredLen), dstW, dstH,
            normalize: true);

        var inputTensor = new DenseTensor<float>(_nanodetInputBuffer.AsMemory(0, requiredLen), [1, 3, dstH, dstW]);
        var inputs = new List<NamedOnnxValue>(1)
        {
            NamedOnnxValue.CreateFromTensor(_nanodetInputName, inputTensor)
        };

        using IDisposableReadOnlyCollection<DisposableNamedOnnxValue> outputs = _nanodetSession.Run(inputs);
        var outputList = outputs.ToList();

        var clsByCells = new Dictionary<int, DenseTensor<float>>();
        var bboxByCells = new Dictionary<int, DenseTensor<float>>();

        foreach (var item in outputList)
        {
            var tensor = item.AsTensor<float>();
            var dense = tensor as DenseTensor<float> ?? tensor.ToDenseTensor();
            int[] dims = dense.Dimensions.ToArray();

            int cells = 0;
            int channels = 0;
            if (dims.Length == 3)
            {
                cells = dims[1];
                channels = dims[2];
            }
            else if (dims.Length == 2)
            {
                cells = dims[0];
                channels = dims[1];
            }

            if (cells <= 0) continue;

            if (channels == 80) clsByCells[cells] = dense;
            else if (channels == 32) bboxByCells[cells] = dense;
        }

        const int numClasses = 80;
        const int regBins = 8;
        const float minPersonAreaRatio = 0.035f;

        Span<float> dist = stackalloc float[4];
        Span<float> probs = stackalloc float[regBins];

        foreach (int stride in NanoDetStrides)
        {
            int featW = dstW / stride;
            int featH = dstH / stride;
            int cells = featW * featH;

            if (!clsByCells.ContainsKey(cells) || !bboxByCells.ContainsKey(cells))
            {
                int ceilW = (dstW + stride - 1) / stride;
                int ceilH = (dstH + stride - 1) / stride;
                int ceilCells = ceilW * ceilH;
                if (clsByCells.ContainsKey(ceilCells) && bboxByCells.ContainsKey(ceilCells))
                {
                    featW = ceilW;
                    featH = ceilH;
                    cells = ceilCells;
                }
                else
                {
                    continue;
                }
            }

            ReadOnlySpan<float> clsSpan = clsByCells[cells].Buffer.Span;
            ReadOnlySpan<float> bboxSpan = bboxByCells[cells].Buffer.Span;

            for (int r = 0; r < featH; r++)
            {
                float cy = r * stride + 0.5f * (stride - 1);
                int rowBase = r * featW;

                for (int c = 0; c < featW; c++)
                {
                    int idx = rowBase + c;
                    int clsOffset = idx * numClasses;
                    float personScore = clsSpan[clsOffset];
                    if (personScore < options.PersonThreshold)
                    {
                        continue;
                    }

                    if (clsSpan[clsOffset + 56] >= 0.25f || clsSpan[clsOffset + 57] >= 0.25f || clsSpan[clsOffset + 59] >= 0.25f)
                    {
                        continue;
                    }

                    bool dominatedByOtherClass = false;
                    for (int clsIdx = 1; clsIdx < numClasses; clsIdx++)
                    {
                        if (clsSpan[clsOffset + clsIdx] > personScore)
                        {
                            dominatedByOtherClass = true;
                            break;
                        }
                    }
                    if (dominatedByOtherClass)
                    {
                        continue;
                    }

                    int bOffset = idx * 32;
                    for (int side = 0; side < 4; side++)
                    {
                        int sideOffset = bOffset + side * regBins;
                        float maxLogit = bboxSpan[sideOffset];
                        for (int k = 1; k < regBins; k++)
                        {
                            float v = bboxSpan[sideOffset + k];
                            if (v > maxLogit) maxLogit = v;
                        }

                        float sumExp = 0f;
                        for (int k = 0; k < regBins; k++)
                        {
                            float e = MathF.Exp(bboxSpan[sideOffset + k] - maxLogit);
                            probs[k] = e;
                            sumExp += e;
                        }

                        float expected = 0f;
                        if (sumExp > 0f)
                        {
                            for (int k = 1; k < regBins; k++)
                            {
                                expected += (probs[k] / sumExp) * k;
                            }
                        }

                        dist[side] = expected * stride;
                    }

                    float cx = c * stride + 0.5f * (stride - 1);
                    NormalizedBox origBox = MapLetterboxRectToNormalized(
                        cx - dist[0],
                        cy - dist[1],
                        cx + dist[2],
                        cy + dist[3],
                        lb);

                    if (origBox.Width <= 0f || origBox.Height <= 0f)
                    {
                        continue;
                    }

                    if ((origBox.Width * origBox.Height) < minPersonAreaRatio)
                    {
                        continue;
                    }

                    if (!IsCenterInsideRoi(origBox, options))
                    {
                        continue;
                    }

                    results.Add((personScore, origBox));
                }
            }
        }

        results.Sort((a, b) => b.Confidence.CompareTo(a.Confidence));
        return results;
    }

    private readonly record struct LetterboxTransform(int PadX, int PadY, int ScaledW, int ScaledH);

    private static NormalizedBox MapLetterboxRectToNormalized(float px1, float py1, float px2, float py2, LetterboxTransform lb)
    {
        float x1 = Math.Clamp((px1 - lb.PadX) / lb.ScaledW, 0f, 1f);
        float y1 = Math.Clamp((py1 - lb.PadY) / lb.ScaledH, 0f, 1f);
        float x2 = Math.Clamp((px2 - lb.PadX) / lb.ScaledW, 0f, 1f);
        float y2 = Math.Clamp((py2 - lb.PadY) / lb.ScaledH, 0f, 1f);
        return new NormalizedBox(x1, y1, Math.Max(0f, x2 - x1), Math.Max(0f, y2 - y1));
    }

    private static ReadOnlySpan<float> GetSpan(Tensor<float> tensor)
    {
        if (tensor is DenseTensor<float> dense)
        {
            return dense.Buffer.Span;
        }
        return tensor.ToArray();
    }

    private static LetterboxTransform LetterboxBgraToBgrFloatPlanar(
        ReadOnlySpan<byte> src,
        int srcW,
        int srcH,
        int srcStride,
        Span<float> dstPlanarBgr,
        int dstW,
        int dstH,
        bool normalize)
    {
        int planeSize = dstW * dstH;
        Span<float> planeB = dstPlanarBgr.Slice(0, planeSize);
        Span<float> planeG = dstPlanarBgr.Slice(planeSize, planeSize);
        Span<float> planeR = dstPlanarBgr.Slice(2 * planeSize, planeSize);

        float meanB = NanoDetMean[0], meanG = NanoDetMean[1], meanR = NanoDetMean[2];
        float invStdB = 1f / NanoDetStd[0], invStdG = 1f / NanoDetStd[1], invStdR = 1f / NanoDetStd[2];

        float padValB = normalize ? -meanB * invStdB : 0f;
        float padValG = normalize ? -meanG * invStdG : 0f;
        float padValR = normalize ? -meanR * invStdR : 0f;

        planeB.Fill(padValB);
        planeG.Fill(padValG);
        planeR.Fill(padValR);

        float scale = Math.Min((float)dstW / srcW, (float)dstH / srcH);
        int scaledW = Math.Max(1, (int)MathF.Round(srcW * scale));
        int scaledH = Math.Max(1, (int)MathF.Round(srcH * scale));
        int padX = (dstW - scaledW) / 2;
        int padY = (dstH - scaledH) / 2;

        float scaleX = (float)srcW / scaledW;
        float scaleY = (float)srcH / scaledH;

        // Precompute source X byte offsets for fast integer-indexed nearest sampling
        Span<int> srcXOffsets = scaledW <= 1024 ? stackalloc int[scaledW] : new int[scaledW];
        for (int dx = 0; dx < scaledW; dx++)
        {
            int sx = Math.Clamp((int)((dx + 0.5f) * scaleX), 0, srcW - 1);
            srcXOffsets[dx] = sx * 4;
        }

        for (int dy = 0; dy < scaledH; dy++)
        {
            int sy = Math.Clamp((int)((dy + 0.5f) * scaleY), 0, srcH - 1);
            int rowOffset = sy * srcStride;
            int dstRow = (padY + dy) * dstW + padX;

            if (normalize)
            {
                for (int dx = 0; dx < scaledW; dx++)
                {
                    int idx = rowOffset + srcXOffsets[dx];
                    int outIdx = dstRow + dx;
                    planeB[outIdx] = (src[idx] - meanB) * invStdB;
                    planeG[outIdx] = (src[idx + 1] - meanG) * invStdG;
                    planeR[outIdx] = (src[idx + 2] - meanR) * invStdR;
                }
            }
            else
            {
                for (int dx = 0; dx < scaledW; dx++)
                {
                    int idx = rowOffset + srcXOffsets[dx];
                    int outIdx = dstRow + dx;
                    planeB[outIdx] = src[idx];
                    planeG[outIdx] = src[idx + 1];
                    planeR[outIdx] = src[idx + 2];
                }
            }
        }

        return new LetterboxTransform(padX, padY, scaledW, scaledH);
    }

    public void Dispose()
    {
        lock (_sessionLock)
        {
            if (_disposed) return;
            _disposed = true;
            _yunetSession?.Dispose();
            _yunetSession = null;
            _nanodetSession?.Dispose();
            _nanodetSession = null;
            _yunetInputBuffer = [];
            _nanodetInputBuffer = [];
        }
    }
}
