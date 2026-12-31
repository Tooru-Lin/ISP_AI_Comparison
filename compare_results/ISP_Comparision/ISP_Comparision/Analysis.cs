using ISP_CSharp;
using Microsoft.ML.OnnxRuntime;
using Microsoft.ML.OnnxRuntime.Tensors;
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;

namespace ISP_Comparison
{
    public struct VisualSimilarityResult
    {
        public readonly double DeltaE2000Mean;
        public readonly double DeltaE2000P95;
        public readonly double? Lpips;   // 越低越接近 GT
        public readonly double? Dists;   // 越低越接近 GT

        public VisualSimilarityResult(double deltaE2000Mean, double deltaE2000P95, double? lpips, double? dists)
        {
            DeltaE2000Mean = deltaE2000Mean;
            DeltaE2000P95 = deltaE2000P95;
            Lpips = lpips;
            Dists = dists;
        }
    }

    public static class Analysis
    {
        private static readonly object _metricLock = new object();
        private static SessionOptions _lpipsOptions;
        private static SessionOptions _distsOptions;
        private static InferenceSession _lpipsSession;
        private static InferenceSession _distsSession;
        private static string _lpipsInputA;
        private static string _lpipsInputB;
        private static string _distsInputA;
        private static string _distsInputB;
        private static int _metricWidth = 512;
        private static int _metricHeight = 512;

        private static SessionOptions CreateSessionOptions(bool useCuda, int gpuDeviceId)
        {
            var opts = new SessionOptions();
            if (useCuda)
            {
                try { opts.AppendExecutionProvider_CUDA(gpuDeviceId); }
                catch { /* 退回 CPU */ }
            }
            return opts;
        }

        /// <summary>
        /// 初始化 LPIPS / DISTS 的 ONNX Runtime Session（可只傳其中一個，或皆為 null 只算 ΔE2000）。
        /// </summary>
        public static void InitializeVisualMetrics(
            string lpipsOnnxPath = null,
            string distsOnnxPath = null,
            int targetWidth = 512,
            int targetHeight = 512,
            bool useCuda = true,
            int gpuDeviceId = 0)
        {
            lock (_metricLock)
            {
                DisposeVisualMetricsLocked();

                _metricWidth = Math.Max(32, targetWidth);
                _metricHeight = Math.Max(32, targetHeight);

                try
                {
                    if (!string.IsNullOrWhiteSpace(lpipsOnnxPath))
                    {
                        _lpipsOptions = CreateSessionOptions(useCuda, gpuDeviceId);
                        _lpipsSession = new InferenceSession(lpipsOnnxPath, _lpipsOptions);
                        var names = _lpipsSession.InputNames;
                        _lpipsInputA = names[0];
                        _lpipsInputB = names.Count > 1 ? names[1] : names[0];
                    }

                    if (!string.IsNullOrWhiteSpace(distsOnnxPath))
                    {
                        _distsOptions = CreateSessionOptions(useCuda, gpuDeviceId);
                        _distsSession = new InferenceSession(distsOnnxPath, _distsOptions);
                        var names = _distsSession.InputNames;
                        _distsInputA = names[0];
                        _distsInputB = names.Count > 1 ? names[1] : names[0];
                    }
                }
                catch
                {
                    DisposeVisualMetricsLocked();
                    throw;
                }
            }
        }

        public static void DisposeVisualMetrics()
        {
            lock (_metricLock)
            {
                DisposeVisualMetricsLocked();
            }
        }

        private static void DisposeVisualMetricsLocked()
        {
            SafeDispose(ref _lpipsSession);
            SafeDispose(ref _distsSession);
            SafeDispose(ref _lpipsOptions);
            SafeDispose(ref _distsOptions);

            _lpipsInputA = null;
            _lpipsInputB = null;
            _distsInputA = null;
            _distsInputB = null;
        }

        private static void SafeDispose<T>(ref T obj) where T : class, IDisposable
        {
            if (obj == null) return;
            try { obj.Dispose(); }
            catch { /* 避免卸載階段例外打斷關窗 */ }
            finally { obj = null; }
        }

        /// <summary>
        /// 計算輸出 ISP_Mat（如 Output_Color）相對於正常曝光 GT 的 ΔE2000、LPIPS、DISTS。
        /// 支援 CV_8U / CV_32F 與 1 / 3 channels（BGR 排列）。
        /// </summary>
        public static VisualSimilarityResult ComputeVisualSimilarity(
            in ISP_Mat outputMat,
            in ISP_Mat gtMat,
            bool alignGain = true)
        {
            ValidateMat(in outputMat, nameof(outputMat));
            ValidateMat(in gtMat, nameof(gtMat));

            int w = Math.Min(outputMat.cols, gtMat.cols);
            int h = Math.Min(outputMat.rows, gtMat.rows);

            float[] outRgb = ToInterleavedRgb01(in outputMat, w, h);
            float[] gtRgb = ToInterleavedRgb01(in gtMat, w, h);

            if (alignGain)
                AlignLuminanceGainInPlace(outRgb, gtRgb);

            double deMean;
            double deP95;
            ComputeDeltaE2000(outRgb, gtRgb, w, h, out deMean, out deP95);

            double? lpips = null;
            double? dists = null;

            lock (_metricLock)
            {
                if (_lpipsSession != null && _lpipsInputA != null && _lpipsInputB != null)
                    lpips = RunPairMetric(_lpipsSession, _lpipsInputA, _lpipsInputB, outRgb, gtRgb, w, h, true);

                if (_distsSession != null && _distsInputA != null && _distsInputB != null)
                    dists = RunPairMetric(_distsSession, _distsInputA, _distsInputB, outRgb, gtRgb, w, h, false);
            }

            return new VisualSimilarityResult(deMean, deP95, lpips, dists);
        }

        public static void ComputeDeltaE2000(
            float[] rgbA,
            float[] rgbB,
            int width,
            int height,
            out double mean,
            out double p95)
        {
            int pixelCount = width * height;
            double[] errors = new double[pixelCount];
            double sum = 0;

            for (int i = 0; i < pixelCount; i++)
            {
                int idx = i * 3;
                double l1, a1, b1, l2, a2, b2;
                Rgb01ToLab(rgbA[idx], rgbA[idx + 1], rgbA[idx + 2], out l1, out a1, out b1);
                Rgb01ToLab(rgbB[idx], rgbB[idx + 1], rgbB[idx + 2], out l2, out a2, out b2);
                double de = Ciede2000(l1, a1, b1, l2, a2, b2);
                errors[i] = de;
                sum += de;
            }

            Array.Sort(errors);
            int p95Idx = ClampInt((int)Math.Floor(pixelCount * 0.95), 0, pixelCount - 1);
            mean = sum / pixelCount;
            p95 = errors[p95Idx];
        }

        private static float[] ToInterleavedRgb01(in ISP_Mat mat, int width, int height)
        {
            int channels = mat.channels;
            int step = mat.step;
            int depth = mat.type & 0x7;

            bool is8u = (depth == 0);
            bool is32f = (depth == 5);

            if (!(is8u || is32f))
                throw new NotSupportedException("Only CV_8U or CV_32F supported");
            if (!(channels == 1 || channels == 3))
                throw new NotSupportedException("Only 1 or 3 channels supported");

            float[] dst = new float[width * height * 3];

            if (is8u)
            {
                int srcRowBytes = width * channels;
                byte[] srcRow = new byte[srcRowBytes];

                for (int y = 0; y < height; y++)
                {
                    IntPtr srcPtr = IntPtr.Add(mat.data, y * step);
                    Marshal.Copy(srcPtr, srcRow, 0, srcRowBytes);

                    int dstRow = y * width * 3;
                    if (channels == 1)
                    {
                        for (int x = 0; x < width; x++)
                        {
                            float v = srcRow[x] / 255f;
                            int p = dstRow + x * 3;
                            dst[p] = dst[p + 1] = dst[p + 2] = v;
                        }
                    }
                    else
                    {
                        for (int x = 0; x < width; x++)
                        {
                            int s = x * 3;
                            int p = dstRow + x * 3;
                            // BGR -> RGB
                            dst[p + 0] = srcRow[s + 2] / 255f;
                            dst[p + 1] = srcRow[s + 1] / 255f;
                            dst[p + 2] = srcRow[s + 0] / 255f;
                        }
                    }
                }
            }
            else // is32f
            {
                int srcCount = width * channels;
                float[] srcRow = new float[srcCount];

                for (int y = 0; y < height; y++)
                {
                    IntPtr srcPtr = IntPtr.Add(mat.data, y * step);
                    Marshal.Copy(srcPtr, srcRow, 0, srcCount);

                    int dstRow = y * width * 3;
                    if (channels == 1)
                    {
                        for (int x = 0; x < width; x++)
                        {
                            float v = float.IsNaN(srcRow[x]) ? 0f : ClampFloat(srcRow[x], 0f, 1f);
                            int p = dstRow + x * 3;
                            dst[p] = dst[p + 1] = dst[p + 2] = v;
                        }
                    }
                    else
                    {
                        for (int x = 0; x < width; x++)
                        {
                            int s = x * 3;
                            int p = dstRow + x * 3;
                            float b = float.IsNaN(srcRow[s + 0]) ? 0f : ClampFloat(srcRow[s + 0], 0f, 1f);
                            float g = float.IsNaN(srcRow[s + 1]) ? 0f : ClampFloat(srcRow[s + 1], 0f, 1f);
                            float r = float.IsNaN(srcRow[s + 2]) ? 0f : ClampFloat(srcRow[s + 2], 0f, 1f);
                            // BGR -> RGB
                            dst[p + 0] = r;
                            dst[p + 1] = g;
                            dst[p + 2] = b;
                        }
                    }
                }
            }

            return dst;
        }

        private static double RunPairMetric(
            InferenceSession session,
            string inputNameA,
            string inputNameB,
            float[] rgbA,
            float[] rgbB,
            int srcW,
            int srcH,
            bool toMinusOneToOne)
        {
            float[] nchwA = ResizeToNchw(rgbA, srcW, srcH, _metricWidth, _metricHeight, toMinusOneToOne);
            float[] nchwB = ResizeToNchw(rgbB, srcW, srcH, _metricWidth, _metricHeight, toMinusOneToOne);

            int[] shape = new[] { 1, 3, _metricHeight, _metricWidth };
            var tensorA = new DenseTensor<float>(nchwA, shape);
            var tensorB = new DenseTensor<float>(nchwB, shape);

            NamedOnnxValue[] inputs = (inputNameA == inputNameB)
                ? new[] { NamedOnnxValue.CreateFromTensor(inputNameA, tensorA) }
                : new[]
                {
                    NamedOnnxValue.CreateFromTensor(inputNameA, tensorA),
                    NamedOnnxValue.CreateFromTensor(inputNameB, tensorB)
                };

            using (var results = session.Run(inputs))
            {
                var outputTensor = results[0].AsTensor<float>();
                double sum = 0;
                int count = 0;
                foreach (float v in outputTensor)
                {
                    sum += v;
                    count++;
                }
                return count > 0 ? sum / count : 0.0;
            }
        }

        private static void AlignLuminanceGainInPlace(float[] outRgb, float[] gtRgb)
        {
            double dot = 0, norm2 = 1e-8;
            for (int i = 0; i < outRgb.Length; i++)
            {
                dot += outRgb[i] * gtRgb[i];
                norm2 += outRgb[i] * outRgb[i];
            }
            float gain = (float)ClampDouble(dot / norm2, 0.25, 4.0);
            for (int i = 0; i < outRgb.Length; i++)
                outRgb[i] = ClampFloat(outRgb[i] * gain, 0f, 1f);
        }

        private static float[] ResizeToNchw(float[] rgb, int srcW, int srcH, int dstW, int dstH, bool toMinusOneToOne)
        {
            float[] nchw = new float[3 * dstH * dstW];
            int planeSize = dstH * dstW;
            float scale = toMinusOneToOne ? 2f : 1f;
            float offset = toMinusOneToOne ? -1f : 0f;

            for (int y = 0; y < dstH; y++)
            {
                float sy = (y + 0.5f) * srcH / dstH - 0.5f;
                int y0 = ClampInt((int)Math.Floor(sy), 0, srcH - 1);
                int y1 = ClampInt(y0 + 1, 0, srcH - 1);
                float wy = ClampFloat(sy - y0, 0f, 1f);

                for (int x = 0; x < dstW; x++)
                {
                    float sx = (x + 0.5f) * srcW / dstW - 0.5f;
                    int x0 = ClampInt((int)Math.Floor(sx), 0, srcW - 1);
                    int x1 = ClampInt(x0 + 1, 0, srcW - 1);
                    float wx = ClampFloat(sx - x0, 0f, 1f);

                    for (int c = 0; c < 3; c++)
                    {
                        float v00 = rgb[(y0 * srcW + x0) * 3 + c];
                        float v01 = rgb[(y0 * srcW + x1) * 3 + c];
                        float v10 = rgb[(y1 * srcW + x0) * 3 + c];
                        float v11 = rgb[(y1 * srcW + x1) * 3 + c];

                        float top = v00 + (v01 - v00) * wx;
                        float bot = v10 + (v11 - v10) * wx;
                        float val = top + (bot - top) * wy;

                        nchw[c * planeSize + y * dstW + x] = val * scale + offset;
                    }
                }
            }
            return nchw;
        }

        private static double InvGamma(double c)
        {
            return c <= 0.04045 ? c / 12.92 : Math.Pow((c + 0.055) / 1.055, 2.4);
        }

        private static double LabCompand(double t)
        {
            return t > 0.008856 ? Math.Pow(t, 1.0 / 3.0) : (7.787 * t) + (16.0 / 116.0);
        }

        private static void Rgb01ToLab(float r, float g, float b, out double l, out double a, out double labB)
        {
            double rl = InvGamma(ClampDouble(r, 0.0, 1.0));
            double gl = InvGamma(ClampDouble(g, 0.0, 1.0));
            double bl = InvGamma(ClampDouble(b, 0.0, 1.0));

            double x = (rl * 0.4124564 + gl * 0.3575761 + bl * 0.1804375) / 0.95047;
            double y = (rl * 0.2126729 + gl * 0.7151522 + bl * 0.0721750) / 1.00000;
            double z = (rl * 0.0193339 + gl * 0.1191920 + bl * 0.9503041) / 1.08883;

            double fx = LabCompand(x);
            double fy = LabCompand(y);
            double fz = LabCompand(z);

            l = 116.0 * fy - 16.0;
            a = 500.0 * (fx - fy);
            labB = 200.0 * (fy - fz);
        }

        private static double Ciede2000(double L1, double a1, double b1, double L2, double a2, double b2)
        {
            const double deg2Rad = Math.PI / 180.0;
            const double rad2Deg = 180.0 / Math.PI;

            double C1 = Math.Sqrt(a1 * a1 + b1 * b1);
            double C2 = Math.Sqrt(a2 * a2 + b2 * b2);
            double Cbar = 0.5 * (C1 + C2);
            double Cbar7 = Math.Pow(Cbar, 7.0);
            double G = 0.5 * (1.0 - Math.Sqrt(Cbar7 / (Cbar7 + Math.Pow(25.0, 7.0))));

            double a1p = (1.0 + G) * a1;
            double a2p = (1.0 + G) * a2;
            double C1p = Math.Sqrt(a1p * a1p + b1 * b1);
            double C2p = Math.Sqrt(a2p * a2p + b2 * b2);

            double h1p = (b1 == 0 && a1p == 0) ? 0.0 : Math.Atan2(b1, a1p) * rad2Deg;
            if (h1p < 0) h1p += 360.0;
            double h2p = (b2 == 0 && a2p == 0) ? 0.0 : Math.Atan2(b2, a2p) * rad2Deg;
            if (h2p < 0) h2p += 360.0;

            double dLp = L2 - L1;
            double dCp = C2p - C1p;

            double dhp = 0.0;
            if (C1p * C2p != 0.0)
            {
                double diff = h2p - h1p;
                if (Math.Abs(diff) <= 180.0) dhp = diff;
                else if (diff > 180.0) dhp = diff - 360.0;
                else dhp = diff + 360.0;
            }
            double dHp = 2.0 * Math.Sqrt(C1p * C2p) * Math.Sin(0.5 * dhp * deg2Rad);

            double Lpm = 0.5 * (L1 + L2);
            double Cpm = 0.5 * (C1p + C2p);

            double hpm;
            if (C1p * C2p == 0.0) hpm = h1p + h2p;
            else if (Math.Abs(h1p - h2p) <= 180.0) hpm = 0.5 * (h1p + h2p);
            else hpm = (h1p + h2p < 360.0) ? 0.5 * (h1p + h2p + 360.0) : 0.5 * (h1p + h2p - 360.0);

            double T = 1.0
                - 0.17 * Math.Cos((hpm - 30.0) * deg2Rad)
                + 0.24 * Math.Cos((2.0 * hpm) * deg2Rad)
                + 0.32 * Math.Cos((3.0 * hpm + 6.0) * deg2Rad)
                - 0.20 * Math.Cos((4.0 * hpm - 63.0) * deg2Rad);

            double dTheta = 30.0 * Math.Exp(-Math.Pow((hpm - 275.0) / 25.0, 2.0));
            double Cpm7 = Math.Pow(Cpm, 7.0);
            double RC = 2.0 * Math.Sqrt(Cpm7 / (Cpm7 + Math.Pow(25.0, 7.0)));
            double SL = 1.0 + (0.015 * Math.Pow(Lpm - 50.0, 2.0)) / Math.Sqrt(20.0 + Math.Pow(Lpm - 50.0, 2.0));
            double SC = 1.0 + 0.045 * Cpm;
            double SH = 1.0 + 0.015 * Cpm * T;
            double RT = -Math.Sin(2.0 * dTheta * deg2Rad) * RC;

            return Math.Sqrt(
                Math.Pow(dLp / SL, 2.0) +
                Math.Pow(dCp / SC, 2.0) +
                Math.Pow(dHp / SH, 2.0) +
                RT * (dCp / SC) * (dHp / SH));
        }

        private static int ClampInt(int v, int min, int max)
        {
            if (v < min) return min;
            if (v > max) return max;
            return v;
        }

        private static float ClampFloat(float v, float min, float max)
        {
            if (v < min) return min;
            if (v > max) return max;
            return v;
        }

        private static double ClampDouble(double v, double min, double max)
        {
            if (v < min) return min;
            if (v > max) return max;
            return v;
        }

        private static void ValidateMat(in ISP_Mat mat, string name)
        {
            if (mat.data == IntPtr.Zero) throw new ArgumentNullException(name);
            if (mat.rows <= 0 || mat.cols <= 0) throw new ArgumentException("Invalid dimensions", name);
            if (mat.step <= 0) throw new ArgumentException("Invalid step", name);
        }

        // 將 native ISP_Mat 轉成 System.Drawing.Bitmap (24bpp RGB)
        // 假設 ISP_Mat.data 在呼叫時仍有效，呼叫端在轉換後可釋放 ISP_Mat。
        // 支援格式：
        //  - CV_8U channels==3 -> 直接複製 (BGR)
        //  - CV_8U channels==1 -> 灰階複製成 BGR
        //  - CV_32F channels==3 -> float(0..1) -> byte(0..255) per channel (BGR)
        //  - CV_32F channels==1 -> float 灰階複製成 BGR
        // 若你的 float 範圍不是 [0,1]，請先在 native 或 C# 端正規化。
        public static Bitmap ToBitmap(in ISP_Mat mat)
        {
            if (mat.data == IntPtr.Zero) throw new ArgumentNullException(nameof(mat.data));
            if (mat.rows <= 0 || mat.cols <= 0) throw new ArgumentException("Invalid dimensions");
            if (mat.step <= 0) throw new ArgumentException("Invalid step");

            int width = mat.cols;
            int height = mat.rows;
            int channels = mat.channels;
            int step = mat.step;

            // 取得 depth: OpenCV macros: depth = type & 7
            int depth = mat.type & 0x7; // 0=CV_8U, 5=CV_32F, etc.

            bool is8u = (depth == 0);
            bool is32f = (depth == 5);

            if (!(is8u || is32f))
                throw new NotSupportedException("Only CV_8U or CV_32F supported");

            if (!(channels == 1 || channels == 3))
                throw new NotSupportedException("Only 1 or 3 channels supported");

            Bitmap bmp = new Bitmap(width, height, PixelFormat.Format24bppRgb);
            BitmapData bd = bmp.LockBits(new Rectangle(0, 0, width, height),
                                         ImageLockMode.WriteOnly, bmp.PixelFormat);
            try
            {
                int dstStride = Math.Abs(bd.Stride);
                int dstRowBytes = width * 3; // 24bpp
                byte[] tmpRow = new byte[dstRowBytes];

                if (is8u)
                {
                    int srcRowBytes = width * channels;
                    byte[] srcRow = new byte[srcRowBytes];

                    for (int y = 0; y < height; y++)
                    {
                        IntPtr srcPtr = IntPtr.Add(mat.data, y * step);
                        Marshal.Copy(srcPtr, srcRow, 0, srcRowBytes);

                        if (channels == 3)
                        {
                            IntPtr dstPtr = IntPtr.Add(bd.Scan0, y * dstStride);
                            Marshal.Copy(srcRow, 0, dstPtr, dstRowBytes);
                        }
                        else // channels == 1
                        {
                            for (int x = 0; x < width; x++)
                            {
                                byte v = srcRow[x];
                                int idx = x * 3;
                                tmpRow[idx + 0] = v; // B
                                tmpRow[idx + 1] = v; // G
                                tmpRow[idx + 2] = v; // R
                            }
                            IntPtr dstPtr = IntPtr.Add(bd.Scan0, y * dstStride);
                            Marshal.Copy(tmpRow, 0, dstPtr, dstRowBytes);
                        }
                    }
                }
                else // is32f
                {
                    int srcCount = width * channels;
                    float[] srcFloats = new float[srcCount];

                    for (int y = 0; y < height; y++)
                    {
                        IntPtr srcPtr = IntPtr.Add(mat.data, y * step);
                        Marshal.Copy(srcPtr, srcFloats, 0, srcCount);

                        if (channels == 3)
                        {
                            for (int x = 0; x < width; x++)
                            {
                                int sIdx = x * 3;
                                float fb = srcFloats[sIdx + 0];
                                float fg = srcFloats[sIdx + 1];
                                float fr = srcFloats[sIdx + 2];

                                int dIdx = x * 3;
                                tmpRow[dIdx + 0] = FloatToByteClamped(fb);
                                tmpRow[dIdx + 1] = FloatToByteClamped(fg);
                                tmpRow[dIdx + 2] = FloatToByteClamped(fr);
                            }
                        }
                        else // channels == 1
                        {
                            for (int x = 0; x < width; x++)
                            {
                                byte v = FloatToByteClamped(srcFloats[x]);
                                int dIdx = x * 3;
                                tmpRow[dIdx + 0] = v;
                                tmpRow[dIdx + 1] = v;
                                tmpRow[dIdx + 2] = v;
                            }
                        }

                        IntPtr dstPtr = IntPtr.Add(bd.Scan0, y * dstStride);
                        Marshal.Copy(tmpRow, 0, dstPtr, dstRowBytes);
                    }
                }

                return bmp;
            }
            finally
            {
                bmp.UnlockBits(bd);
            }
        }

        private static byte FloatToByteClamped(float v)
        {
            if (float.IsNaN(v)) v = 0f;
            // clamp to [0,1]
            if (v < 0f) v = 0f;
            else if (v > 1f) v = 1f;
            return (byte)(v * 255f + 0.5f);
        }

        // 加在 ISP_Comparison.Analysis 內
        public static string ResolveLongExposurePath(string originalImagePath)
        {
            if (string.IsNullOrWhiteSpace(originalImagePath))
                return null;

            string fileName = Path.GetFileName(originalImagePath);
            if (string.IsNullOrEmpty(fileName) || fileName.Length < 5)
                return null;

            string sceneId = fileName.Substring(0, 5); // 例如 "00001"
            string extension = Path.GetExtension(originalImagePath);

            string shortDir = Path.GetDirectoryName(originalImagePath);
            if (string.IsNullOrEmpty(shortDir))
                return null;

            string longDir = ReplacePathSegment(shortDir, "short", "long");
            if (!Directory.Exists(longDir))
            {
                DirectoryInfo parent = Directory.GetParent(shortDir);
                if (parent != null)
                {
                    string fallback = Path.Combine(parent.FullName, "long");
                    if (Directory.Exists(fallback))
                        longDir = fallback;
                }
            }

            if (!Directory.Exists(longDir))
                return null;

            string match = Directory
                .EnumerateFiles(longDir, sceneId + "*" + extension, SearchOption.TopDirectoryOnly)
                .OrderBy(p => p, StringComparer.OrdinalIgnoreCase)
                .FirstOrDefault();

            if (!string.IsNullOrEmpty(match))
                return match;

            return Directory
                .EnumerateFiles(longDir, sceneId + "*", SearchOption.TopDirectoryOnly)
                .OrderBy(p => p, StringComparer.OrdinalIgnoreCase)
                .FirstOrDefault();
        }

        private static string ReplacePathSegment(string path, string fromSegment, string toSegment)
        {
            char sep = Path.DirectorySeparatorChar;
            char altSep = Path.AltDirectorySeparatorChar;
            string normalized = path.Replace(altSep, sep);

            string middle = sep + fromSegment + sep;
            int idx = normalized.LastIndexOf(middle, StringComparison.OrdinalIgnoreCase);
            if (idx >= 0)
            {
                return normalized.Substring(0, idx)
                    + sep + toSegment + sep
                    + normalized.Substring(idx + middle.Length);
            }

            string tail = sep + fromSegment;
            if (normalized.EndsWith(tail, StringComparison.OrdinalIgnoreCase))
            {
                return normalized.Substring(0, normalized.Length - tail.Length) + sep + toSegment;
            }

            return path;
        }
    }
}
