#include "isp.h"
#include "isp_gpu_context.h"
#include <opencv2/opencv.hpp>
#include <opencv2/imgproc.hpp>
#include <libraw/libraw.h>
#include <iostream>
#include <algorithm>
#include <cstring>
#include <vector>
#include <functional>
#include <filesystem>
#include <onnxruntime_cxx_api.h>
#include <omp.h>
#include <cmath>
#include <mutex>
#include <fstream>
#include "isp_gpu_onnx.h"

#if defined(ENABLE_TENSORRT)
    #include <NvInfer.h>
    #include <cuda_runtime_api.h>
#endif

ISP::~ISP() {
    if (gpu_ctx_) {
        gpu_ctx_.reset();
    }
}

// 在 includes 之後加入（靠近檔案頂端）
static void CalLowHigh(const cv::Mat& img, double& lowVal, double& highVal);
// 取前幾大均值
static double getBiggestMean(const cv::Mat& channel, double ratio = 0.05);
static bool packBayerToNchw(const cv::Mat& raw, std::vector<float>& out_nchw, int& out_h2, int& out_w2);
static void unpackNchwToBayer(const float* src_nchw, int h2, int w2, cv::Mat& raw);
static void cropNchw2D(const float* src, int c, int src_h, int src_w, std::vector<float>& dst, int dst_h, int dst_w);

class GammaLUT {
private:
    // 用 std::vector<float> 儲存 256 個元素的查表快取
    std::unordered_map<int, std::vector<float>> lut_cache_;
    std::mutex mtx_;

    int get_key(double gamma) {
        return static_cast<int>(std::round(gamma * 1000.0));
    }

public:
    const std::vector<float>& get(double gamma_val) {
        int key = get_key(gamma_val);

        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = lut_cache_.find(key);
            if (it != lut_cache_.end()) {
                return it->second;
            }
        }

        // 建立 256 階的浮點數 LUT
        std::vector<float> temp_lut(256);
        for (int i = 0; i < 256; ++i) {
            float val = static_cast<float>(i) / 255.0f;
            temp_lut[i] = std::pow(val, static_cast<float>(1.0 / gamma_val));
        }

        {
            std::lock_guard<std::mutex> lock(mtx_);
            lut_cache_[key] = std::move(temp_lut);
            return lut_cache_[key];
        }
    }
};

static GammaLUT g_gamma_lut;

struct CpuStageTimer {
    using clock = std::chrono::steady_clock;
    clock::time_point start = clock::now();

    double elapsed_ms() const {
        return std::chrono::duration<double, std::milli>(clock::now() - start).count();
    }
};

#if defined(ENABLE_TENSORRT)
    #include <NvInfer.h>
    #include <cuda_runtime_api.h>

    class TrtLogger : public nvinfer1::ILogger {
    public:
        void log(Severity severity, const char* msg) noexcept override {
            if (severity <= Severity::kWARNING) {
                std::cerr << "[TRT] " << msg << std::endl;
            }
        }
    };
#endif

// ========================================
// 功能：從 RAW 檔案加載影像並提取元數據
// 輸入參數：
//   - filename: RAW 檔案路徑
// 輸出參數：
//   - width, height: 影像尺寸
//   - black, white: 黑階、白階
//   - cam_mul, pre_mul: AWB 增益係數
//   - cam_xyz: 相機 RGB→XYZ 矩陣
//   - xyz2srgb: XYZ→sRGB 矩陣
//   - raw32: 轉換後的 32-bit float 原始影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::FileOpenFailed 檔案開啟失敗
//   - ISP_ErrCode::UnpackFailed 解包失敗
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::loadRawWithLibRaw(
    const std::string& filename,
    int& width,
    int& height,
    int& black,                      // 輸出黑階
    int& white,                      // 輸出白階
    std::vector<float>& cam_mul,     // 輸出 AWB gains
    cv::Mat& cam_rgb,                // 輸出 3x3 相機 RGB→相機 RGB 矩陣
    cv::Mat& raw32                   // 輸出 raw 32F
)
{
    try {
        // 1. 建立 LibRaw 處理器
        LibRaw RawProcessor;
        int ret = RawProcessor.open_file(filename.c_str());
        if (ret != LIBRAW_SUCCESS) {
            std::cerr << "Cannot open file: " << filename << " Error: " << libraw_strerror(ret) << std::endl;
            return ISP_ErrCode::FileOpenFailed;
        }

        // 2. 解包 RAW 數據
        ret = RawProcessor.unpack();
        if (ret != LIBRAW_SUCCESS) {
            std::cerr << "Cannot unpack raw data: " << libraw_strerror(ret) << std::endl;
            return ISP_ErrCode::UnpackFailed;
        }

        // 3. 讀取 LibRaw 官方標註的黑邊偏移量(取代手動除以 2)
        int left = RawProcessor.imgdata.sizes.left_margin;
        int top = RawProcessor.imgdata.sizes.top_margin;

        // 4. 讀取影像尺寸
        int raw_width = RawProcessor.imgdata.sizes.raw_width;
        int raw_height = RawProcessor.imgdata.sizes.raw_height;
        width = RawProcessor.imgdata.sizes.width;   // 有效寬度
        height = RawProcessor.imgdata.sizes.height;  // 有效高度

        std::cout << "Active Area 2x2 pattern:" << std::endl;
        libraw_data_t* data = &RawProcessor.imgdata;
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < 2; x++) {
                // 關鍵：必須加上 (top, left) 才能取得 Active Area 起點的真正顏色
                int idx = libraw_COLOR(data, y + top, x + left);
                std::cout << RawProcessor.imgdata.idata.cdesc[idx] << "("
                    << data->rawdata.raw_image[(y + top) * raw_width + (x + left)] << ") ";
            }
            std::cout << std::endl;
        }

        // 5. 創建 16-bit Mat 並拷貝有效區域
        cv::Mat raw16(height, width, CV_16U);
        for (int y = 0; y < height; y++) {
            memcpy(raw16.ptr<ushort>(y),
                RawProcessor.imgdata.rawdata.raw_image + (y + top) * raw_width + left,
                width * sizeof(ushort));
        }

        // 6. 讀取 metadata (黑階、白階、WB係數...)
        libraw_data_t* raw = &RawProcessor.imgdata;
        black = raw->color.black;
        white = raw->color.maximum;

        // 7. 提取白平衡係數
        cam_mul.resize(4);
        for (int i = 0; i < 4; i++) {
            cam_mul[i] = raw->color.cam_mul[i];
        }

        // 10. 提取相機 RGB → 相機 RGB 矩陣 (3x3)
        cam_rgb = cv::Mat(3, 3, CV_32F);
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) {
                cam_rgb.at<float>(i, j) = raw->color.rgb_cam[i][j];
            }
        }

        // 11. 防呆檢查
        if (raw16.empty()) {
            std::cerr << "Failed to load image!" << std::endl;
            return ISP_ErrCode::EmptyImage;
        }

        // 12. 轉換為 CV_32F 格式並立即釋放 raw16 暫存
        raw16.convertTo(raw32, CV_32F);
        raw16.release();

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in loadRawWithLibRaw: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in loadRawWithLibRaw" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：套用 pre_mul 白平衡係數到影像
// 輸入參數：
//   - img: 輸入影像 (CV_32FC3)
//   - pre_mul: 白平衡係數向量 [B, G, R]
// 輸出參數：
//   - img: 修改後的影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::InvalidInput 輸入格式不支援
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::applyPreMul(cv::Mat& img, const std::vector<float> pre_mul) {
    try {
        // 防呆：檢查輸入格式
        if (img.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        if (img.type() != CV_32FC3) {
            return ISP_ErrCode::InvalidInput;
        }
        if (pre_mul.size() != 3) {
            return ISP_ErrCode::InvalidInput;
        }

        // 拆成通道
        std::vector<cv::Mat> channels(3);
        cv::split(img, channels);

        // 套用係數
        channels[0] *= pre_mul[0]; // B
        channels[1] *= pre_mul[1]; // G
        channels[2] *= pre_mul[2]; // R

        cv::merge(channels, img);
        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in applyPreMul: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in applyPreMul" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：黑白電平校正，將影像正規化到 [0, 1] 範圍
// 輸入參數：
//   - raw: 原始影像（會被修改）
//   - black_level: 黑電平
//   - white_level: 白電平
// 輸出參數：
//   - raw: 修改後的正規化影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::blackAndWhiteLevelCorrection(cv::Mat& raw, float black_level, float white_level) {
    try {
        if (raw.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        if (white_level <= black_level) {
            return ISP_ErrCode::InvalidInput;
        }

        // 1. 轉 float 以進行除法
        raw.convertTo(raw, CV_32F);

        // 2. 再除以 (white_level - black_level) 以 normalize 到 0~1
        raw = (raw - black_level) / (white_level - black_level);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in blackAndWhiteLevelCorrection: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in blackAndWhiteLevelCorrection" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：白平衡增益計算 - Gray World 方法 (RAW BGGR 專用)
// 說明：根據 BGGR 2x2 陣列分別統計 B, G, R 像素平均值
// 輸入參數：
//    - rawImg: 單通道 RAW 影像 (CV_32F, 格式預設為 BGGR)
// 輸出參數：
//    - gain_R, gain_G, gain_B: 計算出的 RGB 增益
// ========================================
ISP_ErrCode ISP::calAWBGain_GrayWorld(const cv::Mat& rawImg, double& gain_R, double& gain_G, double& gain_B) {
    try {
        // 防呆：檢查輸入 (RAW 應為單通道 CV_32F)
        if (rawImg.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        if (rawImg.depth() != CV_32F || rawImg.channels() != 1) {
            return ISP_ErrCode::InvalidInput;
        }

        double sumB = 0.0, sumG = 0.0, sumR = 0.0;
        int countB = 0, countG = 0, countR = 0;

        int height = rawImg.rows;
        int width = rawImg.cols;

        // 走訪像素並根據 BGGR 位置分類統計
        for (int y = 0; y < height; y++) {
            const float* row = rawImg.ptr<float>(y);
            bool isEvenRow = (y % 2 == 0);

            for (int x = 0; x < width; x++) {
                bool isEvenCol = (x % 2 == 0);
                float val = row[x];

                if (isEvenRow && isEvenCol) {
                    // (y:偶, x:偶) -> B
                    sumB += val;
                    countB++;
                }
                else if (isEvenRow && !isEvenCol) {
                    // (y:偶, x:奇) -> Gb
                    sumG += val;
                    countG++;
                }
                else if (!isEvenRow && isEvenCol) {
                    // (y:奇, x:偶) -> Gr
                    sumG += val;
                    countG++;
                }
                else {
                    // (y:奇, x:奇) -> R
                    sumR += val;
                    countR++;
                }
            }
        }

        // 計算各通道平均值
        double eps = 1e-6;
        double meanB = sumB / (countB + eps);
        double meanG = sumG / (countG + eps);
        double meanR = sumR / (countR + eps);

        // 灰度世界假設：Target = (R + G + B) / 3
        double meanGray = (meanR + meanG + meanB) / 3.0;

        // 計算增益
        gain_R = meanGray / (meanR + eps);
        gain_G = meanGray / (meanG + eps);
        gain_B = meanGray / (meanB + eps);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in calAWBGain_GrayWorld: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in calAWBGain_GrayWorld" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：白平衡增益計算 - White Patch 方法 (RAW BGGR 專用)
// 說明：抽取 BGGR 獨立通道後，分別取前 5% 最亮像素的平均值作為參考
// 輸入參數：
//    - rawImg: 單通道 RAW 影像 (CV_32F, 格式預設為 BGGR)
// 輸出參數：
//    - gain_R, gain_G, gain_B: 計算出的 RGB 增益
// ========================================
ISP_ErrCode ISP::calAWBGain_WhitePatch(const cv::Mat& rawImg, double& gain_R, double& gain_G, double& gain_B) {
    try {
        // 防呆：檢查輸入 (RAW 應為單通道 CV_32F)
        if (rawImg.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        if (rawImg.depth() != CV_32F || rawImg.channels() != 1) {
            return ISP_ErrCode::InvalidInput;
        }

        int height = rawImg.rows;
        int width = rawImg.cols;

        // 建立單通道圖來存放拆解出的 B, G, R 像素
        // G 通道像素數量為 B/R 的兩倍
        cv::Mat matB(height / 2, width / 2, CV_32F);
        cv::Mat matR(height / 2, width / 2, CV_32F);
        cv::Mat matG(height, width / 2, CV_32F); // 包含 Gb 與 Gr

        int gRowIdx = 0;
        for (int y = 0; y < height; y++) {
            const float* srcRow = rawImg.ptr<float>(y);
            int halfY = y / 2;

            if (y % 2 == 0) {
                // 偶數列：B, Gb
                float* bRow = matB.ptr<float>(halfY);
                float* gRow = matG.ptr<float>(gRowIdx++);
                for (int x = 0; x < width; x += 2) {
                    bRow[x / 2] = srcRow[x];     // B
                    gRow[x / 2] = srcRow[x + 1]; // Gb
                }
            }
            else {
                // 奇數列：Gr, R
                float* gRow = matG.ptr<float>(gRowIdx++);
                float* rRow = matR.ptr<float>(halfY);
                for (int x = 0; x < width; x += 2) {
                    gRow[x / 2] = srcRow[x];     // Gr
                    rRow[x / 2] = srcRow[x + 1]; // R
                }
            }
        }

        // 使用原本的 getBiggestMean 取各通道前 5% 最亮像素平均值
        double B_mean = getBiggestMean(matB);
        double G_mean = getBiggestMean(matG);
        double R_mean = getBiggestMean(matR);

        // 以 G 為基準 1.0 計算 Gain
        double eps = 1e-6;
        gain_R = G_mean / (R_mean + eps);
        gain_G = 1.0;
        gain_B = G_mean / (B_mean + eps);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in calAWBGain_WhitePatch: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in calAWBGain_WhitePatch" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：套用白平衡增益到原始 Bayer 影像
// 說明：根據 Bayer 排列模式 (RGGB) 在對應位置施加增益
// 輸入參數：
//   - raw32: 原始 Bayer 影像 (CV_32F single-channel)
//   - height, width: 影像尺寸
//   - gainR, gainG, gainB: RGB 增益值
// 輸出參數：
//   - raw32: 修改後的影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::applyAWBGain(cv::Mat& raw32, int height, int width, double gainR, double gainG, double gainB) {
    try {
        // 防呆：檢查影像
        if (raw32.empty() || height <= 0 || width <= 0) {
            return ISP_ErrCode::InvalidInput;
        }

        // 建立增益對應表 (Bayer RGGB 模式)
        std::vector<float> cam_mul_normalized(4);
        cam_mul_normalized[0] = gainR; // R (y=0, x=0)
        cam_mul_normalized[1] = gainG; // G (y=0, x=1)
        cam_mul_normalized[2] = gainG; // G (y=1, x=0)
        cam_mul_normalized[3] = gainB; // B (y=1, x=1)

        // 套用 AWB 增益：根據像素位置在 2x2 Bayer 模式中的位置選擇增益
        for (int y = 0; y < height; y++) {
            float* row = raw32.ptr<float>(y);
            for (int x = 0; x < width; x++) {
                int idx = ((y & 1) << 1) | (x & 1);
                row[x] *= cam_mul_normalized[idx];
            }
        }

        // 4. clip 到 0~1 範圍
        //cv::threshold(raw32, raw32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        //cv::threshold(raw32, raw32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in applyAWBGain: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in applyAWBGain" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}


// 改用 Bilateral Filter（雙邊濾波） 能將處理時間從數秒直接降至 數毫秒（ms） 等級，同時有效避免高斯模糊帶來的邊緣破壞。
// 在 Bayer RAW 的 4 子通道架構下，結合 OpenMP 對 4 個 Channel 併行處理，可以直接套用以下重構程式碼：
ISP_ErrCode ISP::Denoise_Bilateral(cv::Mat& raw, int d, float sigmaColor, float sigmaSpace) {
    try {
        if (raw.empty()) return ISP_ErrCode::EmptyImage;
        if (raw.depth() != CV_32F || raw.channels() != 1) return ISP_ErrCode::InvalidInput;

        int h = raw.rows;
        int w = raw.cols;
        if (w % 2 != 0 || h % 2 != 0) return ISP_ErrCode::InvalidInput;

        int halfH = h / 2;
        int halfW = w / 2;

        // Step 1: 拆解 RGGB Bayer RAW 為 4 個子通道 (0: R, 1: Gr, 2: Gb, 3: B)
        std::vector<cv::Mat> channels(4);
        for (int i = 0; i < 4; ++i) {
            channels[i] = cv::Mat(halfH, halfW, CV_32F);
        }

        for (int y = 0; y < h; ++y) {
            const float* srcRow = raw.ptr<float>(y);
            int halfY = y / 2;

            if (y % 2 == 0) { // 偶數列: R (0), Gr (1)
                float* rRow = channels[0].ptr<float>(halfY);
                float* grRow = channels[1].ptr<float>(halfY);
                for (int x = 0; x < w; x += 2) {
                    rRow[x / 2] = srcRow[x];     // x 偶數 -> R
                    grRow[x / 2] = srcRow[x + 1]; // x 奇數 -> Gr
                }
            }
            else {          // 奇數列: Gb (2), B (3)
                float* gbRow = channels[2].ptr<float>(halfY);
                float* bRow = channels[3].ptr<float>(halfY);
                for (int x = 0; x < w; x += 2) {
                    gbRow[x / 2] = srcRow[x];     // x 偶數 -> Gb
                    bRow[x / 2] = srcRow[x + 1]; // x 奇數 -> B
                }
            }
        }

        // Step 2: 多執行緒對 4 個子通道同步執行 Bilateral Filter
#pragma omp parallel for
        for (int c = 0; c < 4; ++c) {
            cv::Mat denoised;
            // d = 5 (5x5 視窗)，速度與邊緣保持最佳平衡
            cv::bilateralFilter(channels[c], denoised, d, sigmaColor, sigmaSpace);
            channels[c] = denoised;
        }

        // Step 3: 將 4 通道覆寫回原 Bayer RAW 記憶體 (RGGB 排列)
        for (int y = 0; y < h; ++y) {
            float* dstRow = raw.ptr<float>(y);
            int halfY = y / 2;

            if (y % 2 == 0) { // 偶數列: R, Gr
                const float* rRow = channels[0].ptr<float>(halfY);
                const float* grRow = channels[1].ptr<float>(halfY);
                for (int x = 0; x < w; x += 2) {
                    dstRow[x] = rRow[x / 2];
                    dstRow[x + 1] = grRow[x / 2];
                }
            }
            else {          // 奇數列: Gb, B
                const float* gbRow = channels[2].ptr<float>(halfY);
                const float* bRow = channels[3].ptr<float>(halfY);
                for (int x = 0; x < w; x += 2) {
                    dstRow[x] = gbRow[x / 2];
                    dstRow[x + 1] = bRow[x / 2];
                }
            }
        }
        //cv::threshold(raw, raw, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        //cv::threshold(raw, raw, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
            
        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in Denoise_Bilateral: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}


// ========================================
// 功能：Bayer 去馬賽克 (Demosaic)
// 說明：將 Bayer CFA 影像轉換為 BGR 彩色影像
// 步驟：
//   1. 轉換輸入為 float 0~1 範圍
//   2. 轉 16-bit (OpenCV cvtColor 不支援 float Bayer)
//   3. 執行 demosaic 操作 (COLOR_BayerRG2BGR)
//   4. 轉回 float 並 clip 到 0~1
// 輸入參數：
//   - raw: Bayer 原始影像 (CV_16U 或 CV_32F single-channel)
// 輸出參數：
//   - out_bgr32: 輸出 BGR 影像 (CV_32F 3-channel)
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::InvalidInput 輸入格式不支援
//   - ISP_ErrCode::DemosaicFailed demosaic 過程失敗
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::demosaic(const cv::Mat& rawIn, cv::Mat& out_bgr32) {
    try {
        // 防呆：檢查輸入
        if (rawIn.empty()) {
            return ISP_ErrCode::EmptyImage;
        }

        cv::Mat raw32;

        // 1. 轉 float 0~1
        if (rawIn.type() == CV_16U) {
            rawIn.convertTo(raw32, CV_32F, 1.0 / 65535.0);
        }
        else if (rawIn.type() == CV_32F) {
            raw32 = rawIn.clone();
        }
        else {
            // 不支援的輸入格式
            return ISP_ErrCode::InvalidInput;
        }

        // 2. clip <0 (防止負值)
        //cv::threshold(raw32, raw32, 0.0, 0.0, cv::THRESH_TOZERO);

        // 3. clip >1 (防止過大)
        //cv::threshold(raw32, raw32, 1.0, 1.0, cv::THRESH_TRUNC);

        // 4. 先轉成 CV_16U 避免 cvtColor float crash
        cv::Mat raw16;
        raw32.convertTo(raw16, CV_16U, 65535.0);

        // 5. 執行 demosaic
        cv::Mat bgr16;
        cv::cvtColor(raw16, bgr16, cv::COLOR_BayerBG2BGR); // Bayer pattern 視 sensor 而定

        if (bgr16.empty()) {
            return ISP_ErrCode::DemosaicFailed;
        }

        // 6. 轉回 float 0~1
        cv::Mat bgr32;
        bgr16.convertTo(bgr32, CV_32F, 1.0 / 65535.0);

        // 7. clip 到 0~1 範圍 (確保輸出數值正常)
        //cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        //cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1

        out_bgr32 = bgr32;
        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in demosaic: " << ex.what() << std::endl;
        return ISP_ErrCode::DemosaicFailed;
    }
    catch (...) {
        std::cerr << "Unknown exception in demosaic" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}


// 設定 / 載入 ONNX 模型
ISP_ErrCode ISP::setAiDenoiseModel(const char* modelPath)
{
    try {
        if (!modelPath || modelPath[0] == '\0') {
            return ISP_ErrCode::InvalidInput;
        }
        return get_shared_onnx_denoise_runner().load(modelPath) ? ISP_ErrCode::OK : ISP_ErrCode::DemosaicFailed;
    }
    catch (const std::exception& e) {
        std::cerr << "[AI AiDenoise] Model loading failed: " << e.what() << std::endl;
        return ISP_ErrCode::DenoiseFailed;
    }
    //try {

    //    if (!modelPath || modelPath[0] == '\0') {
    //        return ISP_ErrCode::InvalidInput;
    //    }

    //    const std::string path_str(modelPath);
    //    if (ort_session && ai_model_path == path_str) {
    //        return ISP_ErrCode::OK;
    //    }

    //    // 1. 只有在尚未建立 Env 時才初始化 (Lazy Init)
    //    if (!ort_env) {
    //        ort_env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "AIDemosaic");
    //    }

    //    // 2. 設定 SessionOptions
    //    Ort::SessionOptions session_options;
    //    session_options.SetIntraOpNumThreads(2);
    //    session_options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

    //    // 3. 嘗試掛載 CUDA 加速 (若無 GPU 或失敗會自動 fallback 到 CPU)
    //    bool is_cuda_enabled = false;
    //    try {
    //        OrtCUDAProviderOptions cuda_options;
    //        cuda_options.device_id = 0;

    //        session_options.AppendExecutionProvider_CUDA(cuda_options);
    //        is_cuda_enabled = true;
    //        std::cout << "⚡ 已嘗試掛載 CUDA Provider..." << std::endl;
    //    }
    //    catch (const Ort::Exception& e) {
    //        std::cerr << "⚠️ CUDA 掛載失敗 (Ort::Exception): " << e.what() << std::endl;
    //        std::cerr << "👉 將自動退回純 CPU 模式執行。" << std::endl;
    //        is_cuda_enabled = false;
    //    }

    //    std::ifstream model_file(modelPath, std::ios::binary | std::ios::ate);
    //    if (!model_file.is_open()) {
    //        std::cerr << "[AI Demosaic] 無法開啟模型檔案: " << modelPath << std::endl;
    //        return ISP_ErrCode::DemosaicFailed;
    //    }

    //    std::streamsize model_size = model_file.tellg();
    //    model_file.seekg(0, std::ios::beg);

    //    std::vector<char> model_buffer(model_size);
    //    if (!model_file.read(model_buffer.data(), model_size)) {
    //        std::cerr << "[AI Demosaic] 讀取模型內容失敗" << std::endl;
    //        return ISP_ErrCode::DemosaicFailed;
    //    }
    //    model_file.close(); // 讀取完成後立刻關閉檔案，不留鎖定

    //    // 5. 建立 Session (使用 Memory Buffer 多載版本)
    //    ort_session = std::make_unique<Ort::Session>(
    //        *ort_env,
    //        model_buffer.data(),
    //        model_size,
    //        session_options
    //    );

    //    // 6. 解析 Input/Output Node 名稱
    //    Ort::AllocatorWithDefaultOptions allocator;
    //    auto input_name_ptr = ort_session->GetInputNameAllocated(0, allocator);
    //    auto output_name_ptr = ort_session->GetOutputNameAllocated(0, allocator);

    //    ort_input_name = input_name_ptr.get();
    //    ort_output_name = output_name_ptr.get();

    //    ai_model_path = path_str;
    //    return ISP_ErrCode::OK;
    //}
    //catch (const std::exception& e) {
    //    std::cerr << "[AI Demosaic] Model loading failed: " << e.what() << std::endl;
    //    return ISP_ErrCode::DemosaicFailed;
    //}
}

// 使用已載入模型進行推論
ISP_ErrCode ISP::aiDenoise(cv::Mat& raw)
{
    try {
        if (raw.empty()) return ISP_ErrCode::EmptyImage;
        return get_shared_onnx_denoise_runner().run(raw) ? ISP_ErrCode::OK : ISP_ErrCode::DenoiseFailed;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in aiDenoise: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in aiDenoise" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
    //try {
    //    if (raw.empty()) return ISP_ErrCode::EmptyImage;
    //    if (!ort_session) {
    //        std::cerr << "aiDenoise: ONNX Session not initialized! Please call setAiDenoiseModel first." << std::endl;
    //        return ISP_ErrCode::InvalidInput;
    //    }

    //    gammaCorrection(raw, 2.2f);

    //    // 確保 raw 為 single-channel 或多通道 float (0..1)
    //    cv::Mat inputMat;
    //    if (raw.type() == CV_32F) {
    //        inputMat = raw;
    //    }
    //    else if (raw.type() == CV_16U) {
    //        raw.convertTo(inputMat, CV_32F, 1.0 / 65535.0);
    //    }
    //    else if (raw.type() == CV_8U) {
    //        raw.convertTo(inputMat, CV_32F, 1.0 / 255.0);
    //    }
    //    else {
    //        return ISP_ErrCode::InvalidInput;
    //    }

    //    std::cerr << "aiDenoise: inputMat size = " << inputMat.cols << "x" << inputMat.rows
    //        << ", channels = " << inputMat.channels() << ", type = " << inputMat.type() << std::endl;

    //    // 若輸入為 single-channel (Bayer Raw)，拆成 4 通道 (H/2, W/2, 4)
    //    cv::Mat modelInput;
    //    if (inputMat.channels() == 1) {
    //        int H = inputMat.rows;
    //        int W = inputMat.cols;

    //        if ((H % 2) != 0 || (W % 2) != 0) {
    //            std::cerr << "aiDenoise: Bayer raw dimensions must be even. H=" << H << " W=" << W << std::endl;
    //            return ISP_ErrCode::InvalidInput;
    //        }

    //        int h2 = H / 2;
    //        int w2 = W / 2;

    //        cv::Mat chR(h2, w2, CV_32F);
    //        cv::Mat chG1(h2, w2, CV_32F);
    //        cv::Mat chG2(h2, w2, CV_32F);
    //        cv::Mat chB(h2, w2, CV_32F);

    //        for (int y = 0; y < h2; ++y) {
    //            const float* row0 = inputMat.ptr<float>(y * 2);
    //            const float* row1 = inputMat.ptr<float>(y * 2 + 1);
    //            float* pR = chR.ptr<float>(y);
    //            float* pG1 = chG1.ptr<float>(y);
    //            float* pG2 = chG2.ptr<float>(y);
    //            float* pB = chB.ptr<float>(y);
    //            for (int x = 0; x < w2; ++x) {
    //                pR[x] = row0[x * 2];       // (0,0)
    //                pG1[x] = row0[x * 2 + 1];   // (0,1)
    //                pG2[x] = row1[x * 2];       // (1,0)
    //                pB[x] = row1[x * 2 + 1];   // (1,1)
    //            }
    //        }

    //        //// Clip 到 0..1
    //        //cv::threshold(chR, chR, 0.0, 0.0, cv::THRESH_TOZERO);
    //        //cv::threshold(chR, chR, 1.0, 1.0, cv::THRESH_TRUNC);

    //        //cv::threshold(chG1, chG1, 0.0, 0.0, cv::THRESH_TOZERO);
    //        //cv::threshold(chG1, chG1, 1.0, 1.0, cv::THRESH_TRUNC);

    //        //cv::threshold(chG2, chG2, 0.0, 0.0, cv::THRESH_TOZERO);
    //        //cv::threshold(chG2, chG2, 1.0, 1.0, cv::THRESH_TRUNC);

    //        //cv::threshold(chB, chB, 0.0, 0.0, cv::THRESH_TOZERO);
    //        //cv::threshold(chB, chB, 1.0, 1.0, cv::THRESH_TRUNC);

    //        std::vector<cv::Mat> raw4ch_vec = { chR, chG1, chG2, chB };
    //        cv::Mat raw4ch;
    //        cv::merge(raw4ch_vec, raw4ch); // (H/2, W/2, 4)

    //        std::cerr << "aiDenoise: assembled raw4ch size = " << raw4ch.cols << "x" << raw4ch.rows
    //            << ", channels = " << raw4ch.channels() << std::endl;

    //        modelInput = raw4ch;
    //    }
    //    else {
    //        modelInput = inputMat;
    //    }

    //    // =========================================================================
    //    // 💡 ONNX Runtime 前處理：將 HWC cv::Mat 轉為 NCHW 記憶體佈局的 float 向量
    //    // =========================================================================
    //    int inH = modelInput.rows;
    //    int inW = modelInput.cols;
    //    int inC = modelInput.channels();

    //    std::vector<float> inputTensorValues(1 * inC * inH * inW);

    //    // 分離通道填入 NCHW 佈局 (Planar layout)
    //    std::vector<cv::Mat> inputChannels(inC);
    //    for (int c = 0; c < inC; ++c) {
    //        // 指向 inputTensorValues 對應通道的起始記憶體區塊
    //        inputChannels[c] = cv::Mat(inH, inW, CV_32F, inputTensorValues.data() + c * (inH * inW));
    //    }
    //    // cv::split 會直接將 HWC Mat 自動解開並複製到 inputTensorValues 連續記憶體中
    //    cv::split(modelInput, inputChannels);

    //    // 建立 ONNX Input Tensor
    //    std::vector<int64_t> inputDims = { 1, inC, inH, inW };
    //    Ort::MemoryInfo memoryInfo = Ort::MemoryInfo::CreateCpu(OrtAllocatorType::OrtArenaAllocator, OrtMemType::OrtMemTypeDefault);

    //    Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
    //        memoryInfo, inputTensorValues.data(), inputTensorValues.size(),
    //        inputDims.data(), inputDims.size()
    //    );

    //    // =========================================================================
    //    // 💡 執行 ONNX Runtime 推論
    //    // =========================================================================
    //    const char* inputNames[] = { ort_input_name.c_str() };
    //    const char* outputNames[] = { ort_output_name.c_str() };

    //    std::vector<Ort::Value> outputTensors;
    //    try {
    //        outputTensors = ort_session->Run(
    //            Ort::RunOptions{ nullptr },
    //            inputNames, &inputTensor, 1,
    //            outputNames, 1
    //        );
    //    }
    //    catch (const Ort::Exception& e) {
    //        std::cerr << "ONNX Runtime inference failed: " << e.what() << std::endl;
    //        return ISP_ErrCode::DenoiseFailed;
    //    }

    //    if (outputTensors.empty() || !outputTensors[0].IsTensor()) {
    //        std::cerr << "Invalid output tensor from ONNX Runtime" << std::endl;
    //        return ISP_ErrCode::DenoiseFailed;
    //    }

    //    // =========================================================================
    //    // 💡 解析輸出 Tensor (NCHW -> cv::Mat)
    //    // =========================================================================
    //    auto tensorInfo = outputTensors[0].GetTensorTypeAndShapeInfo();
    //    std::vector<int64_t> outDims = tensorInfo.GetShape();

    //    if (outDims.size() != 4) {
    //        std::cerr << "Unexpected output dimensions from model: " << outDims.size() << std::endl;
    //        return ISP_ErrCode::DenoiseFailed;
    //    }

    //    int outN = static_cast<int>(outDims[0]);
    //    int outC = static_cast<int>(outDims[1]);
    //    int outH = static_cast<int>(outDims[2]);
    //    int outW = static_cast<int>(outDims[3]);

    //    if (outN < 1 || outC != 4) {
    //        std::cerr << "Model output channels not 4: " << outC << std::endl;
    //        return ISP_ErrCode::DenoiseFailed;
    //    }

    //    // 取得輸出 float 陣列指標
    //    // float* floatResults = outputTensors[0].GetTensorMutableData<float>();

    //    // 將 NCHW 轉回 OpenCV 通道列表
    //    // std::vector<cv::Mat> outChannels;
    //    // outChannels.reserve(outC);
    //    // for (int i = 0; i < outC; ++i) {
    //    //     // 指向 Channel i 的起點並 clone 以擁有獨占記憶體
    //    //     cv::Mat ch(outH, outW, CV_32F, floatResults + i * (outH * outW));
    //    //     outChannels.push_back(ch.clone());
    //    // }


    //    // // 1. 確保分離或取得 4 個通道的 Mat (假設順序為 R, G1, G2, B)
    //    // cv::Mat chR = outChannels[0];
    //    // cv::Mat chG1 = outChannels[1];
    //    // cv::Mat chG2 = outChannels[2];
    //    // cv::Mat chB = outChannels[3];

    //    // int h2 = chR.rows;
    //    // int w2 = chR.cols;

    //    // // 2. 建立目標完整 Bayer 影像 (高度與寬度加倍)
    //    // //cv::Mat raw(h2 * 2, w2 * 2, CV_32F);

    //    // // 3. 將 4 個通道填回對應的 Bayer 網格位置
    //    // for (int y = 0; y < h2; ++y) {
    //    //     float* row0 = raw.ptr<float>(y * 2);
    //    //     float* row1 = raw.ptr<float>(y * 2 + 1);

    //    //     const float* pR = chR.ptr<float>(y);
    //    //     const float* pG1 = chG1.ptr<float>(y);
    //    //     const float* pG2 = chG2.ptr<float>(y);
    //    //     const float* pB = chB.ptr<float>(y);

    //    //     for (int x = 0; x < w2; ++x) {
    //    //         row0[x * 2] = pR[x];   // (0,0) R
    //    //         row0[x * 2 + 1] = pG1[x];  // (0,1) G1
    //    //         row1[x * 2] = pG2[x];  // (1,0) G2
    //    //         row1[x * 2 + 1] = pB[x];   // (1,1) B
    //    //     }
    //    // }
    //    if (outN != 1 || outC != 4) {
    //        std::cerr << "Unexpected model output shape: N=" << outN << ", C=" << outC << std::endl;
    //        return ISP_ErrCode::DenoiseFailed;
    //    }

    //    float* floatResults = outputTensors[0].GetTensorMutableData<float>();

    //    unpackNchwToBayer(floatResults, outH, outW, raw);
    //    gammaCorrection(raw, 1.0f / 2.2f);

    //    return ISP_ErrCode::OK;
    //}
    //catch (const std::exception& ex) {
    //    std::cerr << "Exception in aiDenoise: " << ex.what() << std::endl;
    //    return ISP_ErrCode::Exception;
    //}
    //catch (...) {
    //    std::cerr << "Unknown exception in aiDenoise" << std::endl;
    //    return ISP_ErrCode::ISP_Unknown;
    //}
}

// 用指定 modelPath 直接推論（單次）
ISP_ErrCode ISP::aiDenoiseWithModel(cv::Mat& raw, const char* modelPath)
{
    try {
        if (!modelPath || modelPath[0] == '\0') {
            return ISP_ErrCode::InvalidInput;
        }
        return get_shared_onnx_denoise_runner().runWithModel(raw, modelPath) ? ISP_ErrCode::OK : ISP_ErrCode::DenoiseFailed;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in aiDenoiseWithModel: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
    catch (...) {
        std::cerr << "Unknown exception in aiDenoiseWithModel" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
    //try {
    //    // 1. 載入模型（若失敗會回傳錯誤）
    //    ErrCode ec = setAiDenoiseModel(modelPath);
    //    if (ec != ISP_ErrCode::OK) return ec;

    //    // 2. 執行 denoise
    //    return aiDenoise(raw);
    //}
    //catch (const std::exception& ex) {
    //    std::cerr << "Exception in aiDenoiseWithModel: " << ex.what() << std::endl;
    //    return ISP_ErrCode::Exception;
    //}
    //catch (...) {
    //    std::cerr << "Unknown exception in aiDenoiseWithModel" << std::endl;
    //    return ISP_ErrCode::ISP_Unknown;
    //}
}

#if defined(ENABLE_TENSORRT)

    struct ISP::TrtDenoiseImpl {
        TrtLogger logger;
        std::unique_ptr<nvinfer1::IRuntime> runtime;
        std::unique_ptr<nvinfer1::ICudaEngine> engine;
        std::unique_ptr<nvinfer1::IExecutionContext> context;
        cudaStream_t stream = nullptr;

        std::string input_name;
        std::string output_name;

        void* d_input = nullptr;
        size_t cap_input_bytes = 0;
        void* d_output = nullptr;
        size_t cap_output_bytes = 0;

        ~TrtDenoiseImpl() {
            if (d_input) cudaFree(d_input);
            if (d_output) cudaFree(d_output);
            if (stream) cudaStreamDestroy(stream);
        }
    };

    
    ISP_ErrCode ISP::setAiDenoiseEngine(const char* enginePath) {
        try {
            if (!enginePath || enginePath[0] == '\0') {
                return ISP_ErrCode::InvalidInput;
            }

            const std::string path_str(enginePath);
            if (trt_impl_ && trt_impl_->context && trt_engine_path == path_str) {
                return ISP_ErrCode::OK;
            }

            std::ifstream file(enginePath, std::ios::binary | std::ios::ate);
            if (!file.is_open()) {
                std::cerr << "[AI Denoise TRT] 無法開啟 engine: " << enginePath << std::endl;
                return ISP_ErrCode::DemosaicFailed;
            }

            const std::streamsize size = file.tellg();
            file.seekg(0, std::ios::beg);
            std::vector<char> blob(static_cast<size_t>(size));
            if (!file.read(blob.data(), size)) {
                std::cerr << "[AI Denoise TRT] 讀取 engine 失敗" << std::endl;
                return ISP_ErrCode::DemosaicFailed;
            }

            auto impl = std::make_unique<TrtDenoiseImpl>();
            impl->runtime.reset(nvinfer1::createInferRuntime(impl->logger));
            if (!impl->runtime) return ISP_ErrCode::DemosaicFailed;

            impl->engine.reset(impl->runtime->deserializeCudaEngine(blob.data(), blob.size()));
            if (!impl->engine) return ISP_ErrCode::DemosaicFailed;

            impl->context.reset(impl->engine->createExecutionContext());
            if (!impl->context) return ISP_ErrCode::DemosaicFailed;

            if (cudaStreamCreateWithFlags(&impl->stream, cudaStreamNonBlocking) != cudaSuccess) {
                return ISP_ErrCode::DemosaicFailed;
            }

            // 假設單入單出（可依 IO tensor 數量改用名字查找）
            for (int i = 0; i < impl->engine->getNbIOTensors(); ++i) {
                const char* name = impl->engine->getIOTensorName(i);
                auto mode = impl->engine->getTensorIOMode(name);
                if (mode == nvinfer1::TensorIOMode::kINPUT && impl->input_name.empty()) {
                    impl->input_name = name;
                }
                else if (mode == nvinfer1::TensorIOMode::kOUTPUT && impl->output_name.empty()) {
                    impl->output_name = name;
                }
            }
            if (impl->input_name.empty() || impl->output_name.empty()) {
                std::cerr << "[AI Denoise TRT] 找不到 input/output tensor 名稱" << std::endl;
                return ISP_ErrCode::DemosaicFailed;
            }

            delete trt_impl_;
            trt_impl_ = impl.release();
            trt_engine_path = path_str;
            return ISP_ErrCode::OK;
        }
        catch (const std::exception& e) {
            std::cerr << "[AI Denoise TRT] Exception: " << e.what() << std::endl;
            return ISP_ErrCode::Exception;
        }
    }

    ISP_ErrCode ISP::aiDenoiseTrt(cv::Mat& raw) {
        if (raw.empty()) return ISP_ErrCode::EmptyImage;
        if (!trt_impl_ || !trt_impl_->context) {
            std::cerr << "aiDenoiseTrt: Engine not initialized! Call setAiDenoiseEngine first." << std::endl;
            return ISP_ErrCode::InvalidInput;
        }

        gammaCorrection(raw, 2.2f);

        std::vector<float> host_in;
        
        int h2 = 0, w2 = 0;
        if (!packBayerToNchw(raw, host_in, h2, w2)) {
            gammaCorrection(raw, 1.0f / 2.2f);
            return ISP_ErrCode::InvalidInput;
        }

        auto* ctx = trt_impl_->context.get();
        nvinfer1::Dims in_dims{ 4, {1, 4, h2, w2} };
        if (!ctx->setInputShape(trt_impl_->input_name.c_str(), in_dims)) {
            std::cerr << "[AI Denoise TRT] setInputShape 失敗 (" << h2 << "x" << w2 << ")" << std::endl;
            return ISP_ErrCode::DenoiseFailed;
        }

        const size_t in_bytes = host_in.size() * sizeof(float);
        if (trt_impl_->cap_input_bytes < in_bytes) {
            if (trt_impl_->d_input) cudaFree(trt_impl_->d_input);
            if (cudaMalloc(&trt_impl_->d_input, in_bytes) != cudaSuccess) return ISP_ErrCode::DenoiseFailed;
            trt_impl_->cap_input_bytes = in_bytes;
        }

        nvinfer1::Dims out_dims = ctx->getTensorShape(trt_impl_->output_name.c_str());
        if (out_dims.nbDims != 4 || out_dims.d[1] != 4) {
            std::cerr << "[AI Denoise TRT] 非預期的輸出維度" << std::endl;
            return ISP_ErrCode::DenoiseFailed;
        }
        const int out_h2 = static_cast<int>(out_dims.d[2]);
        const int out_w2 = static_cast<int>(out_dims.d[3]);
        const size_t out_elems = static_cast<size_t>(out_dims.d[0]) * 4 * out_h2 * out_w2;
        const size_t out_bytes = out_elems * sizeof(float);

        if (trt_impl_->cap_output_bytes < out_bytes) {
            if (trt_impl_->d_output) cudaFree(trt_impl_->d_output);
            if (cudaMalloc(&trt_impl_->d_output, out_bytes) != cudaSuccess) return ISP_ErrCode::DenoiseFailed;
            trt_impl_->cap_output_bytes = out_bytes;
        }

        cudaMemcpyAsync(trt_impl_->d_input, host_in.data(), in_bytes, cudaMemcpyHostToDevice, trt_impl_->stream);
        ctx->setTensorAddress(trt_impl_->input_name.c_str(), trt_impl_->d_input);
        ctx->setTensorAddress(trt_impl_->output_name.c_str(), trt_impl_->d_output);

        if (!ctx->enqueueV3(trt_impl_->stream)) {
            std::cerr << "[AI Denoise TRT] enqueueV3 失敗" << std::endl;
            return ISP_ErrCode::DenoiseFailed;
        }

        std::vector<float> host_out(out_elems);
        cudaMemcpyAsync(host_out.data(), trt_impl_->d_output, out_bytes, cudaMemcpyDeviceToHost, trt_impl_->stream);
        cudaStreamSynchronize(trt_impl_->stream);

        unpackNchwToBayer(host_out.data(), out_h2, out_w2, raw);
        gammaCorrection(raw, 1.0f / 2.2f);
        return ISP_ErrCode::OK;
    }

    ISP_ErrCode ISP::aiDenoiseWithEngine(cv::Mat& raw, const char* enginePath) {
        ISP_ErrCode ec = setAiDenoiseEngine(enginePath);
        if (ec != ISP_ErrCode::OK) return ec;
        return aiDenoiseTrt(raw);
}
#endif

// ========================================
// 功能：色彩校正 (Color Correction Matrix)
// 說明：使用 CCM 矩陣將相機 RGB 色彩空間轉換到標準 sRGB 色彩空間
// 步驟：
//   1. BGR -> RGB 轉換
//   2. 套用 CCM 矩陣
//   3. RGB -> BGR 轉換 (回到 OpenCV BGR 格式)
//   4. Clip 到 0~1 範圍
// 輸入參數：
//   - img: BGR 彩色影像 (CV_32F 3-channel)
//   - ccm: 色彩校正矩陣 (3x3 float)
// 輸出參數：
//   - out: 色彩校正後的影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像或 CCM 為空
//   - ISP_ErrCode::InvalidInput 輸入格式不支援
//   - ISP_ErrCode::ColorCorrectionFailed 色彩校正失敗
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::colorCorrection(cv::Mat& img, const cv::Mat& ccm) {
    try {
        if (img.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        if (ccm.empty() || ccm.rows != 3 || ccm.cols != 3) {
            return ISP_ErrCode::InvalidInput;
        }
        if (img.channels() != 3) {
            return ISP_ErrCode::InvalidInput;
        }

        // 1. 直接轉為 32F 並原地覆蓋 img（若原本就是 CV_32F，OpenCV 會直接共用資料）
        img.convertTo(img, CV_32F);

        // 2. 矩陣重排公式（將 RGB CCM 轉為 BGR 專用 CCM）
        auto get_val = [&](int r, int c) {
            if (ccm.type() == CV_64F) return static_cast<float>(ccm.at<double>(r, c));
            return ccm.at<float>(r, c);
            };

        float m00 = get_val(0, 0), m01 = get_val(0, 1), m02 = get_val(0, 2);
        float m10 = get_val(1, 0), m11 = get_val(1, 1), m12 = get_val(1, 2);
        float m20 = get_val(2, 0), m21 = get_val(2, 1), m22 = get_val(2, 2);

        cv::Matx33f adjusted_ccm(
            m22, m21, m20,  // 對應 B 通道
            m12, m11, m10,  // 對應 G 通道
            m02, m01, m00   // 對應 R 通道
        );

        // 3. 直接對 img 做 transform，原地覆蓋
        cv::transform(img, img, adjusted_ccm);

        // 4. 夾取範圍 [0.0, 1.0]（若需要可打開）
        // cv::threshold(img, img, 0.0, 0.0, cv::THRESH_TOZERO);
        // cv::threshold(img, img, 1.0, 1.0, cv::THRESH_TRUNC);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in colorCorrection: " << ex.what() << std::endl;
        return ISP_ErrCode::ColorCorrectionFailed;
    }
    catch (...) {
        std::cerr << "Unknown exception in colorCorrection" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}




// =========================================================================
// 功能：RGGB 原始資料的亮度對齊與強健歸一化 (支援 CV_32FC4 或 1 通道)
// =========================================================================
ISP_ErrCode ISP::normalizeExposureByP50_RGGB(cv::Mat& img_float, float Target_P50) {
    try {
        if (img_float.empty()) {
            return ISP_ErrCode::EmptyImage;
        }
        int channels = img_float.channels();
        // 支援 4 通道 Bayer (RGGB) 或單通道解包後的 Bayer
        if (img_float.depth() != CV_32F || (channels != 4 && channels != 1)) {
            return ISP_ErrCode::InvalidInput;
        }
        if (Target_P50 <= 0.0f) {
            return ISP_ErrCode::InvalidInput;
        }

        // =================================================================
        // STAGE 1: 計算統計用單通道 Luma 並求出 P50 Base Gain
        // =================================================================
        cv::Mat luma_img;
        if (channels == 4) {
            // 針對 RGGB 4 通道 [R, G1, G2, B]，利用 G1 與 G2 的平均作為亮度統計依據
            std::vector<cv::Mat> planes;
            cv::split(img_float, planes); // planes[0]:R, planes[1]:G1, planes[2]:G2, planes[3]:B

            luma_img.create(img_float.size(), CV_32FC1);
            luma_img = (planes[1] + planes[2]) * 0.5f; // G 通道平均作為 Luma
        }
        else {
            // 若為單通道交錯的 Bayer，直接視為整張圖做統計
            luma_img = img_float;
        }

        // 確保抽樣時記憶體連續
        cv::Mat continuous_luma = luma_img.isContinuous() ? luma_img : luma_img.clone();
        const float* flat_ptr = continuous_luma.ptr<float>(0);
        const int total_pixels = continuous_luma.cols * continuous_luma.rows;

        std::vector<float> sample_pixels;
        const int sample_step = std::max<float>(1, total_pixels / 50000);
        sample_pixels.reserve((total_pixels + sample_step - 1) / sample_step);

        for (int i = 0; i < total_pixels; i += sample_step) {
            sample_pixels.push_back(flat_ptr[i]);
        }

        if (sample_pixels.empty()) {
            return ISP_ErrCode::OK;
        }

        // 1. 定義 ISP 相機系統的黑階/噪點底限
        const float NOISE_FLOOR = 1e-4f;
        const float MIN_VALID_DYNAMIC_RANGE = 1e-3f;

        // 自適應估算當前影像 [P5, P95] 動態範圍
        size_t p5_idx = static_cast<size_t>(sample_pixels.size() * 0.05);
        size_t p95_idx = static_cast<size_t>(sample_pixels.size() * 0.95);

        std::nth_element(sample_pixels.begin(), sample_pixels.begin() + p5_idx, sample_pixels.end());
        float p5_val = sample_pixels[p5_idx];

        std::nth_element(sample_pixels.begin() + p5_idx, sample_pixels.begin() + p95_idx, sample_pixels.end());
        float p95_val = sample_pixels[p95_idx];

        float dynamic_range = p95_val - p5_val;

        std::vector<float> valid_pixels;
        valid_pixels.reserve(sample_pixels.size());

        // 2. 判斷是否為「正常曝光」還是「極低曝光/平坦場景」
        if (dynamic_range >= MIN_VALID_DYNAMIC_RANGE) {
            float relative_dark_thresh = p5_val + 0.05f * dynamic_range;
            float relative_bright_thresh = p5_val + 0.90f * dynamic_range;

            for (float val : sample_pixels) {
                if (val >= relative_dark_thresh && val <= relative_bright_thresh) {
                    valid_pixels.push_back(val);
                }
            }
        }
        else {
            // 極低曝光場景：過濾低於 Noise Floor 的純黑雜訊
            for (float val : sample_pixels) {
                if (val > NOISE_FLOOR) {
                    valid_pixels.push_back(val);
                }
            }
        }

        // 3. 計算 P50 (Median)
        float p50_val = 0.0f;
        if (!valid_pixels.empty()) {
            size_t mid_idx = valid_pixels.size() / 2;
            std::nth_element(valid_pixels.begin(), valid_pixels.begin() + mid_idx, valid_pixels.end());
            p50_val = valid_pixels[mid_idx];
        }
        else {
            size_t p50_idx = static_cast<size_t>(sample_pixels.size() * 0.50);
            std::nth_element(sample_pixels.begin(), sample_pixels.begin() + p50_idx, sample_pixels.end());
            p50_val = sample_pixels[p50_idx];
        }

        // 避免除以零防護
        float safe_p50 = std::max<float>(p50_val, NOISE_FLOOR);

        // 算出提亮 Gain
        float gain = Target_P50 / safe_p50;


        // 💡 4. 關鍵：對整張圖（無論是 4 通道 Bayer 還是單通道）全面等比例放大
        // OpenCV 的 * 運算子會自動將 gain 廣播（Broadcast）到所有 4 個通道，確保 R, G1, G2, B 同步放大
        img_float = img_float * gain;

        // 最終邊界安全裁切 [0.0, 1.0]
        //cv::threshold(img_float, img_float, 0.0, 0.0, cv::THRESH_TOZERO);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in normalizeExposureByP50_RGGB: " << ex.what() << std::endl;
        return ISP_ErrCode::GammaFailed;
    }
    catch (...) {
        std::cerr << "Unknown exception in normalizeExposureByP50_RGGB" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}



ISP_ErrCode ISP::gammaCorrection(cv::Mat& img, float gamma_val) {
    try {
        if (img.empty()) return ISP_ErrCode::EmptyImage;
        if (gamma_val <= 0.0) gamma_val = 2.2;

        // 1. 安全夾取範圍 [0.0, 1.0]
        cv::threshold(img, img, 0.0, 0.0, cv::THRESH_TOZERO);
        cv::threshold(img, img, 1.0, 1.0, cv::THRESH_TRUNC);

        // 取得對應的 LUT 參考
        const auto& lut = g_gamma_lut.get(gamma_val);

        // 2. 直接用指標走訪全圖（支援單通道與多通道，全程保持 CV_32F 浮點數）
        int rows = img.rows;
        int cols = img.cols * img.channels();

        if (img.isContinuous()) {
            cols *= rows;
            rows = 1;
        }

        for (int i = 0; i < rows; ++i) {
            float* ptr = img.ptr<float>(i);
            for (int j = 0; j < cols; ++j) {
                // 將 0.0~1.0 映射到 0~255 的整數索引
                int idx = static_cast<int>(ptr[j] * 255.0f + 0.5f);
                if (idx < 0) idx = 0;
                if (idx > 255) idx = 255;

                // 直接查表賦值
                ptr[j] = lut[idx];
            }
        }

        return ISP_ErrCode::OK;
    }
    catch (const cv::Exception& ex) {
        std::cerr << "OpenCV Exception in gamma: " << ex.what() << std::endl;
        return ISP_ErrCode::GammaFailed;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in gamma: " << ex.what() << std::endl;
        return ISP_ErrCode::GammaFailed;
    }
}

// ========================================
// 功能：影像銳化
// 說明：使用 Unsharp Mask 技術進行銳化
// 公式：output = img + (img - blurred) * level
// 輸入參數：
//   - img: 輸入影像 (會被修改)
//   - Sharpening_Level: 銳化強度 (預設 0)
// 輸出參數：
//   - img: 修改後的影像
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::SharpeningFailed 銳化失敗
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::sharpening(cv::Mat& img, double sharpening_level) {
    try {
        if (img.empty()) {
            return ISP_ErrCode::EmptyImage;
        }

        // 1. 對應 GPU 的 3x3 二項式模糊 ([1, 2, 1] / 4 ⊗ [1, 2, 1] / 4) + 邊緣複製
        cv::Mat kernel_1d = (cv::Mat_<float>(1, 3) << 0.25f, 0.5f, 0.25f);
        cv::Mat blurred;
        cv::sepFilter2D(img, blurred, img.depth(), kernel_1d, kernel_1d,
                        cv::Point(-1, -1), 0.0, cv::BORDER_REPLICATE);

        // 2. Unsharp Mask: img + level * (img - blurred)
        cv::addWeighted(img, 1.0 + sharpening_level, blurred, -sharpening_level, 0.0, img);

        // 3. Clip 到 [0, 1]
        cv::threshold(img, img, 0.0, 0.0, cv::THRESH_TOZERO);
        cv::threshold(img, img, 1.0, 1.0, cv::THRESH_TRUNC);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in sharpening: " << ex.what() << std::endl;
        return ISP_ErrCode::SharpeningFailed;
    }
    catch (...) {
        std::cerr << "Unknown exception in sharpening" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}

// ========================================
// 功能：預覽與輸出影像
// 說明：將影像轉為 8-bit 並顯示和儲存
// 支援的輸入格式：CV_8U, CV_16U, CV_32F, CV_32S
// 輸入參數：
//   - img: 輸入影像
//   - title: 視窗標題與檔案名稱前綴
//   - scale: 縮放比例 (預設 1.0)
//   - autoContrast: 是否自動對比度調整 (預設 true)
// 回傳：
//   - ISP_ErrCode::OK 成功
//   - ISP_ErrCode::EmptyImage 影像為空
//   - ISP_ErrCode::InvalidInput 不支援的影像深度
//   - ISP_ErrCode::PreviewFailed 預覽失敗
//   - ISP_ErrCode::Exception 例外發生
//   - ISP_ErrCode::ISP_Unknown 未知錯誤
// ========================================
ISP_ErrCode ISP::showPreview(const cv::Mat& img, const std::string& title, double scale, bool autoContrast) {
    try {
        // 防呆：檢查輸入
        if (img.empty()) {
            return ISP_ErrCode::EmptyImage;
        }

        cv::Mat preview8;

        // 1. 根據輸入深度進行轉換
        if (img.depth() == CV_8U) {
            // 8-bit 直接使用
            preview8 = img.clone();
        }
        else if (img.depth() == CV_16U) {
            // 16-bit → 8-bit
            if (autoContrast) {
                cv::normalize(img, preview8, 0, 255, cv::NORM_MINMAX, CV_8U);
            }
            else {
                img.convertTo(preview8, CV_8U, 1.0 / 256.0);
            }
        }
        else if (img.depth() == CV_32F || img.depth() == CV_32S) {
            // 32-bit → 8-bit
            if (autoContrast) {
                cv::Mat tmp = img.clone();

                //// 計算 1% 到 99% 的範圍用於對比度調整
                //double minVal, maxVal;
                //CalLowHigh(tmp, minVal, maxVal);

                //tmp = (tmp - minVal) / (maxVal - minVal);  // 正規化到 0~1
                tmp.convertTo(preview8, CV_8U, 255.0);
            }
            else {
                img.convertTo(preview8, CV_8U, 255.0); // 假設輸入在 [0,1] 範圍
            }
        }
        else {
            // 不支援的深度
            return ISP_ErrCode::InvalidInput;
        }

        // 2. 根據 scale 進行縮放
        if (scale != 1.0) {
            cv::Mat temp;
            cv::resize(preview8, temp, cv::Size(), scale, scale, cv::INTER_AREA);
            preview8 = temp;
        }

        // 3. 儲存為檔案
        //cv::imwrite(std::to_string(ImgCount++) + "_" + title + ".tiff", preview8);

        // 4. 顯示影像
        cv::imshow(title, preview8);
        cv::waitKey(0);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in showPreview: " << ex.what() << std::endl;
        return ISP_ErrCode::PreviewFailed;
    }
    catch (...) {
        std::cerr << "Unknown exception in showPreview" << std::endl;
        return ISP_ErrCode::ISP_Unknown;
    }
}



// ========================================
// 輔助函數：計算影像的低值和高值（1% 和 99% 分位點）
// ========================================
static void CalLowHigh(const cv::Mat& img, double& lowVal, double& highVal)
{
    lowVal = 0.0;
    highVal = 0.0;

    if (img.empty()) return;

    // 1. 安全轉為單通道進行統計
    cv::Mat single;
    if (img.channels() == 3) {
        // BGR -> Luminance (BT.709)
        static const cv::Matx13f bgr_to_luma(0.0722f, 0.7152f, 0.2126f);
        cv::transform(img, single, bgr_to_luma);
    }
    else if (img.channels() == 1) {
        single = img;
    }
    else {
        return; // 不支援的通道數
    }

    // 2. 記憶體連續性防禦 (防止 ROI 裁切導致 reshape/calcHist 讀到垃圾記憶體)
    if (!single.isContinuous()) {
        single = single.clone();
    }

    // 3. 取得極值
    double minValD = 0.0, maxValD = 0.0;
    cv::minMaxLoc(single, &minValD, &maxValD);

    float minF = static_cast<float>(minValD);
    float maxF = static_cast<float>(maxValD);

    if (maxF <= minF + 1e-7f) {
        lowVal = minF;
        highVal = maxF;
        return;
    }

    // 4. 強制使用高解析度 4096 bins (避免 maxF > 1.0 時 bin 數掉到剩幾十個)
    const int histSize = 4096;
    float rangeArr[2] = { minF, maxF };
    const float* histRange[] = { rangeArr };
    int channels[] = { 0 };

    cv::Mat hist;
    cv::calcHist(&single, 1, channels, cv::Mat(), hist, 1, &histSize, histRange);

    double total = static_cast<double>(single.total());
    if (total <= 0.0) {
        lowVal = minF;
        highVal = maxF;
        return;
    }

    // 5. 累積直方圖找 1% / 99%
    double acc = 0.0;
    bool foundLow = false;
    double bin_width = static_cast<double>(maxF - minF) / histSize;

    for (int i = 0; i < histSize; ++i) {
        acc += hist.at<float>(i);
        double frac = acc / total;
        if (!foundLow && frac >= 0.01) {
            lowVal = minF + (static_cast<double>(i) + 0.5) * bin_width;
            foundLow = true;
        }
        if (frac >= 0.99) {
            highVal = minF + (static_cast<double>(i) + 0.5) * bin_width;
            break;
        }
    }

    if (!foundLow) lowVal = minF;
    if (highVal == 0.0) highVal = maxF;
}

// ========================================
// 輔助函數：計算通道中前 N% 最亮像素的平均值
// ========================================
static double getBiggestMean(const cv::Mat& channel, double ratio)
{
    if (channel.empty()) return 0.0;

    cv::Mat continuous_ch = channel.isContinuous() ? channel : channel.clone();
    const float* ptr = continuous_ch.ptr<float>(0);
    size_t total = static_cast<size_t>(continuous_ch.total());
    if (total == 0) return 0.0;

    std::vector<float> vals(ptr, ptr + total);

    size_t count = static_cast<size_t>(vals.size() * ratio);
    if (count < 1) count = 1;
    if (count > vals.size()) count = vals.size();

    // 只需把前 count 大的元素放到 vals[0 .. count - 1]
    auto nth_it = vals.begin() + static_cast<std::ptrdiff_t>(count - 1);
    std::nth_element(vals.begin(), nth_it, vals.end(), std::greater<float>());

    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        sum += vals[i];
    }

    return sum / static_cast<double>(count);
}


ISP_ErrCode ISP::measure(cv::Mat& raw32, cv::Mat& bgr32, const int height, const int width, const float black, const float white, 
    const float Norm_Target, const std::vector<float> cam_mul, cv::Mat& cam_rgb, const std::string modelPath, ISP_StageTimingsMs* out_timings)
{
    ISP_ErrCode ec = ISP_ErrCode::OK;
    CpuStageTimer t_total;
    ISP_StageTimingsMs timings{};
    TimingCommitGuard timing_guard{ out_timings, timings };
    //......................................................................................................//

    // 白電平校正
    if (getParamBool(ISP_BoolParamKey::DO_WBL) && !raw32.empty())
    {
        CpuStageTimer t;
        ec = ISP::blackAndWhiteLevelCorrection(raw32, black, white);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "blackAndWhiteLevelCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.wbl = t.elapsed_ms();
    }
    //......................................................................................................//
    // 白平衡

    if (getParamBool(ISP_BoolParamKey::DO_AWB) && !raw32.empty())
    {
        CpuStageTimer t;
        double gain_R = 1;
        double gain_G = 1;
        double gain_B = 1;

        ISP_AWB_Method Method = getParamAWB();
        switch (Method)
        {
        case ISP_AWB_Method::AWB_Default:
        {
            float g_ref = (cam_mul[1] > 0.0f) ? cam_mul[1] : 1.0f;

            std::vector<float> gains(4);
            gain_R = cam_mul[0] / g_ref; // R Gain
            gain_G = 1.0f;               // G1 Gain
            gain_B = cam_mul[2] / g_ref; // B Gain

            ec = applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
            if (ec != ISP_ErrCode::OK) {
                std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                return ec;
            }

        }
        break;
        case ISP_AWB_Method::GrayWorld:
        {
            ec = calAWBGain_GrayWorld(raw32, gain_R, gain_G, gain_B);
            if (ec == ISP_ErrCode::OK) {
                // 套用 RBG Gain 
                ec = ISP::applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
                if (ec != ISP_ErrCode::OK) {
                    std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                    return ec;
                }
            }
            else {
                std::cerr << "calAWBGain_GrayWorld failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                return ec;
            }
        }
        break;

        case ISP_AWB_Method::WhitePoint:
        {
            ec = ISP::calAWBGain_WhitePatch(raw32, gain_R, gain_G, gain_B);
            if (ec == ISP_ErrCode::OK) {
                // 套用 RBG Gain 
                ec = ISP::applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
                if (ec != ISP_ErrCode::OK)
                {
                    std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                    return ec;
                }
            }
            else {
                std::cerr << "calAWBGain_WhitePatch failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                return ec;
            }
        }
        break;
        default:
            break;
        }
        timings.awb = t.elapsed_ms();
    }
    

    //......................................................................................................//
    if (getParamBool(ISP_BoolParamKey::DO_NORMALIZE) && !raw32.empty())
    {
        CpuStageTimer t;
        ec = ISP::normalizeExposureByP50_RGGB(raw32, Norm_Target);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "calExposureGainByP50_RGGB failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.normalize = t.elapsed_ms();
    }
    
    //......................................................................................................//

    if (getParamBool(ISP_BoolParamKey::DO_DENOISE) && !raw32.empty())
    {
        CpuStageTimer t;
        ISP_Denoise_Method Method = getParamDenoise();
        switch (Method)
        {
        case ISP_Denoise_Method::Denoise_Default:
        {
            ec = ISP::Denoise_Bilateral(raw32);
            if (ec != ISP_ErrCode::OK) {
                std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                return ec;
            }
        }
        break;
        case ISP_Denoise_Method::AI_ONNX:
        {
            // 使用標準 C++ 字串拼接，並檢查檔案是否存在
            std::ifstream mf(modelPath.c_str());
            if (!mf.good()) {
                std::cerr << "AI model not found: " << modelPath << std::endl;
                return ISP_ErrCode::InvalidInput;
            }
            mf.close();

            ec = ISP::aiDenoiseWithModel(raw32, modelPath.c_str());
            if (ec != ISP_ErrCode::OK) {
                std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                return ec;
            }
        }
        break;
        #if defined(ENABLE_TENSORRT)
        case ISP_Denoise_Method::AI_TensorRT:
            ec = ISP::aiDenoiseWithEngine(raw32, modelPath.c_str()); // 若已先呼叫 setAiDenoiseEngine；若傳入的是 .engine 路徑則改用 aiDenoiseWithEngine
            break;
        #endif
        }
        timings.denoise = t.elapsed_ms();
    }

    //......................................................................................................//

    // 去馬賽克 (Demosaic)
    if (getParamBool(ISP_BoolParamKey::DO_DEMOSAIC) && !raw32.empty())
    {
        CpuStageTimer t;
        ec = ISP::demosaic(raw32, bgr32);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "Demosaic failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.demosaic = t.elapsed_ms();
    }
    else
    {
        cv::threshold(raw32, raw32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        cv::threshold(raw32, raw32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
        // 關掉 demosaic：保留 raw32（Bayer），不產出 bgr32
        bgr32.release(); // 若外層綁定固定指標／緩衝區，改用旗標標記無效而不 release
        timings.demosaic = 0.0;
        return ISP_ErrCode::OK;
    }

    //......................................................................................................//


    // 色彩校正
    if (getParamBool(ISP_BoolParamKey::DO_CCM) && !bgr32.empty())
    {
        CpuStageTimer t;
        ec = ISP::colorCorrection(bgr32, cam_rgb);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "Color correction failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.ccm = t.elapsed_ms();
    }

    //......................................................................................................//


    // 色調映射
    if (getParamBool(ISP_BoolParamKey::DO_GAMMA) && !bgr32.empty())
    {
        CpuStageTimer t;
        ec = ISP::gammaCorrection(bgr32, 2.2f);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "gammaCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.gamma = t.elapsed_ms();
    }

    //......................................................................................................//

    // 銳化
    if (getParamBool(ISP_BoolParamKey::DO_SHARPEN) && !bgr32.empty())
    {
        CpuStageTimer t;
        ec = ISP::sharpening(bgr32, 0.5);
        if (ec != ISP_ErrCode::OK) {
            std::cerr << "sharpening failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return ec;
        }
        timings.sharpen = t.elapsed_ms();
    }
    cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
    cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1

    timings.total_ms = t_total.elapsed_ms();
    return ISP_ErrCode::OK;
}


static bool packBayerToNchw(const cv::Mat& raw, std::vector<float>& out_nchw, int& out_h2, int& out_w2) {
    cv::Mat inputMat;
    if (raw.type() == CV_32F) {
        inputMat = raw;
    }
    else if (raw.type() == CV_16U) {
        raw.convertTo(inputMat, CV_32F, 1.0 / 65535.0);
    }
    else if (raw.type() == CV_8U) {
        raw.convertTo(inputMat, CV_32F, 1.0 / 255.0);
    }
    else {
        return false;
    }

    if (inputMat.channels() != 1) return false;
    const int H = inputMat.rows;
    const int W = inputMat.cols;
    if ((H % 2) != 0 || (W % 2) != 0) return false;

    out_h2 = H / 2;
    out_w2 = W / 2;
    const size_t plane = static_cast<size_t>(out_h2) * out_w2;
    out_nchw.resize(4 * plane);

    float* pR = out_nchw.data();
    float* pG1 = pR + plane;
    float* pG2 = pG1 + plane;
    float* pB = pG2 + plane;

    for (int y = 0; y < out_h2; ++y) {
        const float* row0 = inputMat.ptr<float>(y * 2);
        const float* row1 = inputMat.ptr<float>(y * 2 + 1);
        for (int x = 0; x < out_w2; ++x) {
            const size_t idx = static_cast<size_t>(y) * out_w2 + x;
            pR[idx] = row0[x * 2];
            pG1[idx] = row0[x * 2 + 1];
            pG2[idx] = row1[x * 2];
            pB[idx] = row1[x * 2 + 1];
        }
    }
    return true;
}

static void unpackNchwToBayer(const float* src_nchw, int h2, int w2, cv::Mat& raw) {
    const size_t plane = static_cast<size_t>(h2) * w2;
    const float* pR = src_nchw;
    const float* pG1 = pR + plane;
    const float* pG2 = pG1 + plane;
    const float* pB = pG2 + plane;

    for (int y = 0; y < h2; ++y) {
        float* row0 = raw.ptr<float>(y * 2);
        float* row1 = raw.ptr<float>(y * 2 + 1);
        for (int x = 0; x < w2; ++x) {
            const size_t idx = static_cast<size_t>(y) * w2 + x;
            row0[x * 2] = pR[idx];
            row0[x * 2 + 1] = pG1[idx];
            row1[x * 2] = pG2[idx];
            row1[x * 2 + 1] = pB[idx];
        }
    }
}

static void padNchwReflect2D(
    const std::vector<float>& src, int c, int h, int w,
    std::vector<float>& dst, int pad_h, int pad_w)
{
    if (h == pad_h && w == pad_w) {
        dst = src;
        return;
    }
    dst.resize(static_cast<size_t>(c) * pad_h * pad_w);
    const size_t src_plane = static_cast<size_t>(h) * w;
    const size_t dst_plane = static_cast<size_t>(pad_h) * pad_w;

    auto reflect_idx = [](int idx, int len) -> int {
        if (len <= 1) return 0;
        while (idx < 0 || idx >= len) {
            if (idx < 0) idx = -idx;
            if (idx >= len) idx = 2 * len - 2 - idx;
        }
        return idx;
    };

    for (int ch = 0; ch < c; ++ch) {
        const float* s_plane = src.data() + ch * src_plane;
        float* d_plane = dst.data() + ch * dst_plane;
        for (int y = 0; y < pad_h; ++y) {
            const int sy = (y < h) ? y : reflect_idx(y, h);
            const float* s_row = s_plane + static_cast<size_t>(sy) * w;
            float* d_row = d_plane + static_cast<size_t>(y) * pad_w;
            for (int x = 0; x < pad_w; ++x) {
                const int sx = (x < w) ? x : reflect_idx(x, w);
                d_row[x] = s_row[sx];
            }
        }
    }
}

static void cropNchw2D(
    const float* src, int c, int src_h, int src_w,
    std::vector<float>& dst, int dst_h, int dst_w)
{
    dst.resize(static_cast<size_t>(c) * dst_h * dst_w);
    const size_t src_plane = static_cast<size_t>(src_h) * src_w;
    const size_t dst_plane = static_cast<size_t>(dst_h) * dst_w;

    for (int ch = 0; ch < c; ++ch) {
        const float* s_plane = src + ch * src_plane;
        float* d_plane = dst.data() + ch * dst_plane;
        for (int y = 0; y < dst_h; ++y) {
            std::memcpy(
                d_plane + static_cast<size_t>(y) * dst_w,
                s_plane + static_cast<size_t>(y) * src_w,
                static_cast<size_t>(dst_w) * sizeof(float)
            );
        }
    }
}