#pragma once
#include <opencv2/opencv.hpp>
#include <unordered_map>
#include <string>
#include <vector>
#include <stdexcept>
#include <onnxruntime_cxx_api.h>
#include <memory>

struct GpuIspContext;

struct IspStageTimingsMs {
    double h2d_or_pack = 0.0;   // GPU: H2D/Host memcpy；CPU: 若有前置搬移/打包
    double wbl = 0.0;
    double awb = 0.0;
    double normalize = 0.0;
    double denoise = 0.0;
    double demosaic = 0.0;
    double ccm = 0.0;
    double gamma = 0.0;
    double sharpen = 0.0;
    double d2h_or_convert = 0.0; // GPU: D2H/Host memcpy；CPU: 後處理/轉型
    double total_ms = 0.0;
};

class ISP
{
public:
    // 錯誤碼回傳
    enum class ErrCode {
        Ok = 0,
        FileOpenFailed,
        UnpackFailed,
        EmptyImage,
        InvalidInput,
        DenoiseFailed,
        DemosaicFailed,
        ColorCorrectionFailed,
        GammaFailed,
        SharpeningFailed,
        PreviewFailed,
        Exception,
        Unknown
    };

    // Enum 定義
    enum class AWB_Method { Default = 1, GrayWorld = 2, WhitePoint = 3 };
    enum class Denoise_Method { Default = 1, AI_ONNX = 2, AI_TensorRT = 3 };
    
    
    // Constructor
    ISP() {
        // ----------------- Bool 參數 map -----------------
        // map 直接存值，不用 reference
        bool_params["DoWhiteBlackLevel"] = true; // 是否執行黑白電平校正
        bool_params["DoAWB"] = true;             // 是否執行白平衡
        bool_params["DoNormalize"] = true;         // 是否執行 denoise
        bool_params["DoDenoise"] = true;         // 是否執行 denoise
        bool_params["DoDemosaic"] = true;        // 是否執行 demosaic
        bool_params["DoCCM"] = true;             // 是否執行色彩校正(CCM)
        bool_params["DoGamma"] = true;           // 是否執行 Gamma 校正
        bool_params["DoSharpen"] = true;         // 是否執行銳化

        // ----------------- Enum 參數 map -----------------
        enumAWB_params["AWB_Method"] = AWB_Method::Default;       // 預設 AWB 方法
        enumDenoise_params["Denoise_Method"] = Denoise_Method::Default; // 預設 denoise 方法
    }
    ISP(const ISP&) = delete;
    ISP& operator=(const ISP&) = delete;

    ~ISP();

    // ----------------- Bool 參數操作 -----------------
    ErrCode setParamBool(const std::string& key, bool value) {
        auto it = bool_params.find(key);
        if (it == bool_params.end()) {
            return ErrCode::InvalidInput;
        }
        it->second = value;
        return ErrCode::Ok;
    }

    bool getParamBool(const std::string& key) const {
        if (bool_params.count(key))
            return bool_params.at(key);
        else throw std::invalid_argument("Invalid bool key");
    }

    // ----------------- Enum 參數操作 -----------------
    ErrCode setParamAWB(AWB_Method value) {
        switch (value) {
        case AWB_Method::Default:
        case AWB_Method::GrayWorld:
        case AWB_Method::WhitePoint:
            enumAWB_params["AWB_Method"] = value;
            return ErrCode::Ok;
        default:
            return ErrCode::InvalidInput;
        }
    }
    ErrCode setParamDenoise(Denoise_Method value) {
        switch (value) {
            case Denoise_Method::Default:
            case Denoise_Method::AI_ONNX:
        #if defined(ENABLE_TENSORRT)
            case Denoise_Method::AI_TensorRT:
        #endif
            enumDenoise_params["Denoise_Method"] = value;
            return ErrCode::Ok;
        default:
            return ErrCode::InvalidInput;
        }
    }

    AWB_Method getParamAWB() const { return enumAWB_params.at("AWB_Method"); }
    Denoise_Method getParamDenoise() const { return enumDenoise_params.at("Denoise_Method"); }

    // ----------------- 影像處理函數 -----------------
    // 從 RAW 檔案加載影像
    ErrCode loadRawWithLibRaw(
        const std::string& filename,
        int& Width,
        int& Height,
        int& black,        // 輸出黑階
        int& white,        // 輸出白階
        std::vector<float>& cam_mul,  // AWB before demosaic
        cv::Mat& cam_rgb,             // 輸出 3x3 相機 RGB→相機 RGB 矩陣
        cv::Mat& raw32);              // 輸出 raw 32F

    // 黑白電平校正（normalize）
    ErrCode blackAndWhiteLevelCorrection(cv::Mat& raw, float black_level, float white_level);

    // Denoise
    ErrCode Denoise_Bilateral(cv::Mat& raw, float sigmaColor = 0.05, float sigmaSpace = 6);

    // Bayer去馬賽克
    ErrCode demosaic(const cv::Mat& raw, cv::Mat& out_bgr32);

    // 色彩校正（CCM）
    ErrCode colorCorrection(cv::Mat& img, const cv::Mat& ccm);

    // 套用 pre_mul 白平衡係數
    ErrCode applyPreMul(cv::Mat& img, const std::vector<float> pre_mul);

    // 白平衡（依增益調整RGB通道）
    ErrCode calAWBGain_GrayWorld(const cv::Mat& img, double& gain_R, double& gain_G, double& gain_B);

    // 白平衡 (亮點做白平衡)
    ErrCode calAWBGain_WhitePatch(const cv::Mat& img, double& gain_R, double& gain_G, double& gain_B);

    // 套用白平衡增益
    ErrCode applyAWBGain(cv::Mat& img, int height, int width, double gainR, double gainG, double gainB);

    // 依照 P50 亮度做曝光校正 (RGGB)
    ErrCode normalizeExposureByP50_RGGB(cv::Mat& img, float Target_P50);
    
    // 色調映射與Gamma校正
    //ErrCode applyToneMapping(cv::Mat& img, float gamma = 1);

    ErrCode gammaCorrection(cv::Mat& img, float gamma = 1);

    // 銳化
    ErrCode sharpening(cv::Mat& img, double Sharpening_Level = 0);

    // 壓縮與輸出
    ErrCode showPreview(const cv::Mat& img, const std::string& title, double scale = 1.0, bool autoContrast = true);

    // ISP_native_api.h
    ErrCode setAiDenoiseModel(const char* modelPath);
    ErrCode aiDenoiseWithModel(cv::Mat& raw, const char* modelPath);
    ErrCode setAiDenoiseEngine(const char* enginePath);
    ErrCode aiDenoiseWithEngine(cv::Mat& raw, const char* enginePath);
    ErrCode aiDenoiseTrt(cv::Mat& raw);
    // 若想先設定再呼叫：
    ErrCode aiDenoise(cv::Mat& raw);

    ErrCode measure(cv::Mat& raw32, cv::Mat& bgr32, const int height, const int width, 
        const float black, const float white, const float Norm_Target, std::vector<float> cam_mul,
        cv::Mat& ccm, const std::string modelPath, IspStageTimingsMs* out_timings);

    // 對外 / DLL 呼叫用（不需要外部傳 GpuIspContext）
    ErrCode measure_gpu_path(
        cv::Mat& raw32, cv::Mat& bgr32,
        int height, int width, float black, float white,
        float Norm_Target, const std::vector<float>& cam_mul,
        cv::Mat& cam_rgb, const std::string& modelPath, IspStageTimingsMs* out_timings);

private:
    int ImgCount = 1;
    std::unique_ptr<GpuIspContext> gpu_ctx_;

    // ----------------- Bool 參數 -----------------
    std::unordered_map<std::string, bool> bool_params;

    // ----------------- Enum 參數 -----------------
    std::unordered_map<std::string, AWB_Method> enumAWB_params;
    std::unordered_map<std::string, Denoise_Method> enumDenoise_params;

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

    ErrCode measure_gpu_path(cv::Mat& raw32, cv::Mat& bgr32,
        int height, int width, float black, float white,
        float Norm_Target, const std::vector<float>& cam_mul,
        cv::Mat& cam_rgb, const std::string& ModelDir,
        IspStageTimingsMs* out_timings, GpuIspContext& ctx);

    

#if defined(ENABLE_TENSORRT)
    struct TrtDenoiseImpl;
    TrtDenoiseImpl* trt_impl_ = nullptr;
#endif
};