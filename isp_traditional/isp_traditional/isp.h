#pragma once
#include <opencv2/opencv.hpp>
#include <unordered_map>
#include <string>
#include <vector>
#include <stdexcept>
#include <onnxruntime_cxx_api.h>
#include <memory>
#include "isp_types.h"

struct GpuIspContext;


class ISP
{
public:

    // Constructor
    ISP() {
        // ----------------- Bool 參數 map -----------------
        // map 直接存值，不用 reference
        bool_params_.fill(true);

        // ----------------- Enum 參數 map -----------------
        awb_method_ = ISP_AWB_Method::AWB_Default;
        denoise_method_ = ISP_Denoise_Method::Denoise_Default;
    }
    ISP(const ISP&) = delete;
    ISP& operator=(const ISP&) = delete;

    ~ISP();

    // ----------------- Bool 參數操作 -----------------
    ISP_ErrCode setParamBool(ISP_BoolParamKey key, bool value) noexcept {
        const std::size_t idx = static_cast<std::size_t>(key);
        if (idx >= kISP_BoolParamKeyCount) {
            return ISP_ErrCode::InvalidInput;
        }
        bool_params_[idx] = value;
        return ISP_ErrCode::OK;
    }

    bool getParamBool(ISP_BoolParamKey key) const {
        const std::size_t idx = static_cast<std::size_t>(key);
        if (idx >= kISP_BoolParamKeyCount) {
            throw std::invalid_argument("Invalid bool key");
        }
        return bool_params_[idx];
    }

    // ----------------- Enum 參數操作 -----------------
    ISP_ErrCode setParamAWB(ISP_AWB_Method value) noexcept {
        switch (value) {
        case ISP_AWB_Method::AWB_Default:
        case ISP_AWB_Method::GrayWorld:
        case ISP_AWB_Method::WhitePoint:
            awb_method_ = value;
            return ISP_ErrCode::OK;
        default:
            return ISP_ErrCode::InvalidInput;
        }
    }

    ISP_AWB_Method getParamAWB() const noexcept {
        return awb_method_;
    }

    ISP_ErrCode setParamDenoise(ISP_Denoise_Method value) noexcept {
        switch (value) {
        case ISP_Denoise_Method::Denoise_Default:
        case ISP_Denoise_Method::AI_ONNX:
#if defined(ENABLE_TENSORRT)
        case ISP_Denoise_Method::AI_TensorRT:
#endif
            denoise_method_ = value;
            return ISP_ErrCode::OK;
        default:
            return ISP_ErrCode::InvalidInput;
        }
    }

    ISP_Denoise_Method getParamDenoise() const noexcept {
        return denoise_method_;
    }

    // ----------------- 影像處理函數 -----------------
    // 從 RAW 檔案加載影像
    ISP_ErrCode loadRawWithLibRaw(
        const std::string& filename,
        int& Width,
        int& Height,
        int& black,        // 輸出黑階
        int& white,        // 輸出白階
        std::vector<float>& cam_mul,  // AWB before demosaic
        cv::Mat& cam_rgb,             // 輸出 3x3 相機 RGB→相機 RGB 矩陣
        cv::Mat& raw32);              // 輸出 raw 32F

    // 黑白電平校正（normalize）
    ISP_ErrCode blackAndWhiteLevelCorrection(cv::Mat& raw, float black_level, float white_level);

    // Denoise
    ISP_ErrCode Denoise_Bilateral(cv::Mat& raw, int d = 7, float sigmaColor = 0.15, float sigmaSpace = 4);

    // Bayer去馬賽克
    ISP_ErrCode demosaic(const cv::Mat& raw, cv::Mat& out_bgr32);

    // 色彩校正（CCM）
    ISP_ErrCode colorCorrection(cv::Mat& img, const cv::Mat& ccm);

    // 套用 pre_mul 白平衡係數
    ISP_ErrCode applyPreMul(cv::Mat& img, const std::vector<float> pre_mul);

    // 白平衡（依增益調整RGB通道）
    ISP_ErrCode calAWBGain_GrayWorld(const cv::Mat& img, double& gain_R, double& gain_G, double& gain_B);

    // 白平衡 (亮點做白平衡)
    ISP_ErrCode calAWBGain_WhitePatch(const cv::Mat& img, double& gain_R, double& gain_G, double& gain_B);

    // 套用白平衡增益
    ISP_ErrCode applyAWBGain(cv::Mat& img, int height, int width, double gainR, double gainG, double gainB);

    // 依照 P50 亮度做曝光校正 (RGGB)
    ISP_ErrCode normalizeExposureByP50_RGGB(cv::Mat& img, float Target_P50);
    
    // 色調映射與Gamma校正
    //ISP_ErrCode applyToneMapping(cv::Mat& img, float gamma = 1);

    ISP_ErrCode gammaCorrection(cv::Mat& img, float gamma = 1);

    // 銳化
    ISP_ErrCode sharpening(cv::Mat& img, double sharpening_level = 0.5);

    // 壓縮與輸出
    ISP_ErrCode showPreview(const cv::Mat& img, const std::string& title, double scale = 1.0, bool autoContrast = true);

    // ISP_native_api.h
    ISP_ErrCode setAiDenoiseModel(const char* modelPath);
    ISP_ErrCode aiDenoiseWithModel(cv::Mat& raw, const char* modelPath);
    ISP_ErrCode setAiDenoiseEngine(const char* enginePath);
    ISP_ErrCode aiDenoiseWithEngine(cv::Mat& raw, const char* enginePath);
    ISP_ErrCode aiDenoiseTrt(cv::Mat& raw);
    // 若想先設定再呼叫：
    ISP_ErrCode aiDenoise(cv::Mat& raw);

    ISP_ErrCode measure(cv::Mat& raw32, cv::Mat& bgr32, const int height, const int width, 
        const float black, const float white, const float Norm_Target, std::vector<float> cam_mul,
        cv::Mat& ccm, const std::string modelPath, ISP_StageTimingsMs* out_timings);

    // 對外 / DLL 呼叫用（不需要外部傳 GpuIspContext）
    ISP_ErrCode measure_gpu_path(
        cv::Mat& raw32, cv::Mat& bgr32,
        int height, int width, float black, float white,
        float Norm_Target, const std::vector<float>& cam_mul,
        cv::Mat& cam_rgb, const std::string& modelPath, ISP_StageTimingsMs* out_timings);

private:
    int ImgCount = 1;
    std::unique_ptr<GpuIspContext> gpu_ctx_;

    // ----------------- Bool 參數 -----------------
    static constexpr std::size_t kISP_BoolParamKeyCount = static_cast<std::size_t>(ISP_BoolParamKey::COUNT);
    std::array<bool, kISP_BoolParamKeyCount> bool_params_{};


    // ----------------- Enum 參數 -----------------
    ISP_AWB_Method awb_method_ = ISP_AWB_Method::AWB_Default;
    ISP_Denoise_Method denoise_method_ = ISP_Denoise_Method::Denoise_Default;

    // ============================
    // AI Demosaic
    // ============================
    std::string ai_model_path;     // 目前載入的模型路徑
    std::string trt_engine_path;  // 目前載入的 TensorRT engine 路徑

    // ONNX Runtime 核心成員
    // 使用 unique_ptr 延遲初始化，避免全域/建構時未準備好 API 的崩潰問題
    std::unique_ptr<Ort::Env> ort_env;
    std::unique_ptr<Ort::Session> ort_session;

    std::string ort_input_name;
    std::string ort_output_name;

    ISP_ErrCode measure_gpu_path(cv::Mat& raw32, cv::Mat& bgr32,
        int height, int width, float black, float white,
        float Norm_Target, const std::vector<float>& cam_mul,
        cv::Mat& cam_rgb, const std::string& ModelDir,
        ISP_StageTimingsMs* out_timings, GpuIspContext& ctx);

    

#if defined(ENABLE_TENSORRT)
    struct TrtDenoiseImpl;
    TrtDenoiseImpl* trt_impl_ = nullptr;
#endif
};