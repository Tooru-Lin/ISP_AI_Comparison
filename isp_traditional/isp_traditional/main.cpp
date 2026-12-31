#include "isp.h"
#include "isp_gpu_context.h"
#include <iostream>
#include <vector>
#include <string>
#include <fstream>
#include <opencv2/opencv.hpp>
#include <algorithm>
#if defined(_WIN32)
#include <windows.h>
#endif



cv::Mat makeTestRGGB32F(int width, int height) {
    cv::Mat rggb(height, width, CV_32FC1);
    for (int y = 0; y < height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            // 加上空間梯度避免平坦影像造成統計或濾波退化
            float grad = 0.05f * static_cast<float>(x + y) /
                static_cast<float>((std::max)(1, width + height));
            rggb.at<float>(y, x) = 0.25f + grad; // R
            rggb.at<float>(y, x + 1) = 0.45f + grad; // G1
            rggb.at<float>(y + 1, x) = 0.45f + grad; // G2
            rggb.at<float>(y + 1, x + 1) = 0.35f + grad; // B
        }
    }
    return rggb;
}

void printFloatMatStats(const char* name, const cv::Mat& mat) {
    if (mat.empty()) {
        std::cout << name << ": EMPTY" << std::endl;
        return;
    }
    double min_v = 0.0, max_v = 0.0;
    cv::minMaxLoc(mat.reshape(1, 0), &min_v, &max_v);
    cv::Scalar mean_v = cv::mean(mat);
    std::cout << name
        << " size=" << mat.cols << "x" << mat.rows
        << " ch=" << mat.channels()
        << " type=" << mat.type()
        << " min=" << min_v
        << " max=" << max_v
        << " mean0=" << mean_v[0]
        << std::endl;
}
//
//struct LoadedRawDump {
//    cv::Mat raw32;              // CV_32FC1, size: height x width
//    int width = 0;
//    int height = 0;
//    int exposure = 0;
//    int gain = 0;
//    float black = 0.0f;
//    float white = 1023.0f;
//    float norm_target = 0.18f;
//    std::vector<float> cam_mul = { 1.0f, 1.0f, 1.0f };
//};
//
//static bool loadRawDumpWithMeta(const std::string& bin_path,
//    const std::string& meta_path,
//    LoadedRawDump& out) {
//    std::ifstream mfs(meta_path);
//    if (!mfs.is_open()) {
//        std::cerr << "[loadRawDumpWithMeta] failed to open meta: " << meta_path << "\n";
//        return false;
//    }
//
//    std::string line;
//    while (std::getline(mfs, line)) {
//        auto pos = line.find('=');
//        if (pos == std::string::npos) continue;
//        std::string key = line.substr(0, pos);
//        std::string val = line.substr(pos + 1);
//
//        if (key == "width") out.width = std::stoi(val);
//        else if (key == "height") out.height = std::stoi(val);
//        else if (key == "exposure") out.exposure = std::stoi(val);
//        else if (key == "gain") out.gain = std::stoi(val);
//        else if (key == "black") out.black = std::stof(val);
//        else if (key == "white") out.white = std::stof(val);
//        else if (key == "target_luma") out.norm_target = std::stof(val);
//        else if (key == "cam_mul") {
//            out.cam_mul.clear();
//            std::stringstream ss(val);
//            std::string item;
//            while (std::getline(ss, item, ',')) {
//                if (!item.empty()) {
//                    out.cam_mul.push_back(std::stof(item));
//                }
//            }
//        }
//    }
//
//    if (out.width <= 0 || out.height <= 0) {
//        std::cerr << "[loadRawDumpWithMeta] invalid width/height in meta\n";
//        return false;
//    }
//
//    std::ifstream ifs(bin_path, std::ios::binary | std::ios::ate);
//    if (!ifs.is_open()) {
//        std::cerr << "[loadRawDumpWithMeta] failed to open bin: " << bin_path << "\n";
//        return false;
//    }
//
//    const size_t expected_bytes = static_cast<size_t>(out.width) *
//        static_cast<size_t>(out.height) * sizeof(float);
//    const size_t file_bytes = static_cast<size_t>(ifs.tellg());
//    if (file_bytes != expected_bytes) {
//        std::cerr << "[loadRawDumpWithMeta] byte size mismatch: got " << file_bytes
//            << ", expected " << expected_bytes << "\n";
//        return false;
//    }
//
//    ifs.seekg(0, std::ios::beg);
//    out.raw32.create(out.height, out.width, CV_32FC1);
//    ifs.read(reinterpret_cast<char*>(out.raw32.data),
//        static_cast<std::streamsize>(expected_bytes));
//
//    if (!ifs) {
//        std::cerr << "[loadRawDumpWithMeta] failed while reading bin data\n";
//        return false;
//    }
//
//    // 若 meta 裡的 cam_mul 多於 3 個（例如 4 個），視需要保留前 3 個或依 ISP::measure 需求調整
//    if (out.cam_mul.size() > 3) {
//        out.cam_mul.resize(3);
//    }
//    else if (out.cam_mul.empty()) {
//        out.cam_mul = { 1.0f, 1.0f, 1.0f };
//    }
//
//    return true;
//}

int main() {


    std::string path = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Sony/short/00001_00_0.1s.ARW";

    // 模型所在資料夾 (請根據實際路徑調整)
    std::string modelPath = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/model_raw.onnx";


    ISP isp; // stack 上創建，呼叫建構子

    int black, white, width, height;
    std::vector<float> cam_mul;
    cv::Mat cam_rgb;
    cv::Mat raw32;

    //// 使用 ErrCode 回傳
    ISP_ErrCode ec = isp.loadRawWithLibRaw(path,
        width,
        height,
        black,                      // 輸出黑階
        white,                      // 輸出白階
        cam_mul,                    // AWB before demosaic
        cam_rgb,                    // 輸出 3x3 相機 RGB→相機 RGB 矩陣
        raw32);

    if (ec != ISP_ErrCode::OK || raw32.empty()) {
        std::cerr << "Failed to load raw file. ErrCode=" << static_cast<int>(ec) << std::endl;
        return -1;
    }

    //LoadedRawDump dump;
    //const std::string bin_path =
    //    "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/isp_traditional/capture_01_raw32f_640x480.bin";
    //const std::string meta_path =
    //    "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/isp_traditional/capture_01_raw32f.meta";

    //if (!loadRawDumpWithMeta(bin_path, meta_path, dump)) {
    //    return -1;
    //}

    

    // 1. 設定各階段開關（依需求調整 true / false）
    if (isp.setParamBool(ISP_BoolParamKey::DO_WBL, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_AWB, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_DENOISE, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_NORMALIZE, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_DEMOSAIC, false) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_CCM, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_GAMMA, true) != ISP_ErrCode::OK ||
        isp.setParamBool(ISP_BoolParamKey::DO_SHARPEN, true) != ISP_ErrCode::OK) {
        std::cerr << "Failed to configure ISP bool parameters." << std::endl;
        return -1;
    }

    // 2. 設定 AWB 與 Denoise 方法
    if (isp.setParamAWB(ISP_AWB_Method::AWB_Default) != ISP_ErrCode::OK ||
        isp.setParamDenoise(ISP_Denoise_Method::AI_ONNX) != ISP_ErrCode::OK) {
        std::cerr << "Failed to configure ISP method parameters." << std::endl;
        return -1;
    }

    cv::Mat bgr32;
    ISP_StageTimingsMs out_timings;
    //ec = isp.measure(raw32, bgr32, height, width, black, white, 0.18, cam_mul, cam_rgb, modelPath, &out_timings);
    ISP_ErrCode err = isp.measure_gpu_path(
        raw32,
        bgr32,
        height,
        width,
        black,
        white,
        0.18,
        cam_mul,
        cam_rgb,
        modelPath,
        &out_timings
    );

    if (!bgr32.empty())
    {
        isp.showPreview(bgr32, "White Level Normalization", 0.5);
    }
    else
    {
        isp.showPreview(raw32, "White Level Normalization", 0.5);
    }
    


    //printFloatMatStats("raw32_after", raw32);
    //printFloatMatStats("bgr32_after", bgr32);


    // *****************************************************
    //ISP isp; // stack 上創建，呼叫建構子

    //// 1. 設定各階段開關（依需求調整 true / false）
    //if (isp.setParamBool("DoWhiteBlackLevel", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoAWB", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoDenoise", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoDemosaic", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoCCM", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoGamma", true) != ISP_ErrCode::OK ||
    //    isp.setParamBool("DoSharpen", true) != ISP_ErrCode::OK) {
    //    std::cerr << "Failed to configure ISP bool parameters." << std::endl;
    //    return -1;
    //}

    //// 2. 設定 AWB 與 Denoise 方法
    //if (isp.setParamAWB(ISP_AWB_Method::AWB_Default) != ISP_ErrCode::OK ||
    //    isp.setParamDenoise(ISP_Denoise_Method::AI) != ISP_ErrCode::OK) {
    //    std::cerr << "Failed to configure ISP method parameters." << std::endl;
    //    return -1;
    //}

    //const int width = 128;
    //const int height = 128;

    //// 1. 產出測試 RGGB (CV_32FC1)
    //cv::Mat raw32 = makeTestRGGB32F(width, height);
    //cv::Mat bgr32;

    //// 2. 先用 [0.0, 1.0] 正規化數值搭配 white = 1.0f 測試
    //const float black = 0.0f;
    //const float white = 1.0f;
    //const std::vector<float> cam_mul = { 1.0f, 1.0f, 1.0f };

    //// 3x3 CCM (CV_32FC1)
    //cv::Mat cam_rgb = (cv::Mat_<float>(3, 3) <<
    //    1.0f, 0.0f, 0.0f,
    //    0.0f, 1.0f, 0.0f,
    //    0.0f, 0.0f, 1.0f);

    //const std::string modelPath = "./model_raw.onnx";

    //// 若 ISP::measure 為非 static 成員函式，改為建立 ISP isp; 並呼叫 isp.measure(...)
    //auto t0 = std::chrono::steady_clock::now();
    //ISP_ErrCode ec = isp.measure(
    //    raw32, bgr32, height, width,
    //    black, white, cam_mul, cam_rgb, modelPath
    //);
    //auto t1 = std::chrono::steady_clock::now();

    //double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    //std::cout << "[DIRECT] ISP::measure ec = " << static_cast<int>(ec)
    //    << ", elapsed = " << elapsed_ms << " ms" << std::endl;

    //printFloatMatStats("raw32_after", raw32);
    //printFloatMatStats("bgr32_after", bgr32);









    

//
//
//    // raw32 已為 CV_32F
//    // 原 raw
//    double scale = 0.5;
//    //isp.showPreview(raw32, "Origin", scale);
//    //......................................................................................................//
//
//    if (isp.getParamBool("DoWhiteBlackLevel"))
//    {
//        // 白電平校正
//        ec = isp.blackAndWhiteLevelCorrection(raw32, black, white);
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "blackAndWhiteLevelCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//        }
//
//        isp.showPreview(raw32, "White Level Normalization", scale);
//    }
//    
//
//    //......................................................................................................//
//    // 白平衡
//
//    if (isp.getParamBool("DoAWB"))
//    {
//        double gain_R = 1;
//        double gain_G = 1;
//        double gain_B = 1;
//        cv::Mat bgr32_tmp; // 在 switch 外初始化
//
//        switch (isp.getParamAWB())
//        {
//            case ISP_AWB_Method::AWB_Default:
//            {
//                float g_ref = (cam_mul[1] > 0.0f) ? cam_mul[1] : 1.0f;
//
//                std::vector<float> gains(4);
//                gain_R = cam_mul[0] / g_ref; // R Gain
//                gain_G = 1.0f;               // G1 Gain
//                gain_B = cam_mul[2] / g_ref; // B Gain
//
//                ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
//                if (ec != ISP_ErrCode::OK) {
//                    std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//                }
//
//                isp.showPreview(raw32, "AWB (Default)", scale);
//            }
//            break;
//            case ISP_AWB_Method::GrayWorld:
//            {
//                ec = isp.calAWBGain_GrayWorld(raw32, gain_R, gain_G, gain_B);
//                if (ec == ISP_ErrCode::OK) {
//                    // 套用 RBG Gain 
//                    ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
//                    if (ec == ISP_ErrCode::OK) {
//                        //isp.showPreview(raw32, "AWB (Gray World)", scale);
//                    }
//                    else {
//                        std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//                    }
//                }
//                else {
//                    std::cerr << "calAWBGain_GrayWorld failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//                }
//            }
//            break;
//
//            case ISP_AWB_Method::WhitePoint:
//            {
//                ec = isp.calAWBGain_WhitePatch(raw32, gain_R, gain_G, gain_B);
//                if (ec == ISP_ErrCode::OK) {
//                    // 套用 RBG Gain 
//                    ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
//                    if (ec == ISP_ErrCode::OK) {
//                        //isp.showPreview(raw32, "AWB (White Patch)", scale);
//                    }
//                    else {
//                        std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//                    }
//                }
//                else {
//                    std::cerr << "calAWBGain_WhitePatch failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//                }
//            }
//            break;
//        default:
//            break;
//        }
//    }
//
//
//    //......................................................................................................//
//    ec = isp.normalizeExposureByP50_RGGB(raw32, 0.18);
//    if (ec != ISP_ErrCode::OK) {
//        std::cerr << "calExposureGainByP50_RGGB failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//    }
//    isp.showPreview(raw32, "Normalize P50", scale);
//    //......................................................................................................//
//
//
//    if (isp.getParamBool("DoDenoise") && isp.getParamDenoise() == ISP_Denoise_Method::Denoise_Default)
//    {
//        ec = isp.Denoise_Bilateral(raw32);
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//            return -1;
//        }
//        //isp.showPreview(raw32, "Denoise", scale);
//    }
//    else if (isp.getParamBool("DoDenoise") && isp.getParamDenoise() == ISP_Denoise_Method::AI)
//    {
//        // 使用標準 C++ 字串拼接，並檢查檔案是否存在
//        std::string modelPath = "./model_raw.onnx";
//        std::ifstream mf(modelPath.c_str());
//        if (!mf.good()) {
//            std::cerr << "AI model not found: " << modelPath << std::endl;
//            return -1;
//        }
//        mf.close();
//
//        ec = isp.aiDenoiseWithModel(raw32, modelPath.c_str());
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//            return -1;
//        }
//
//        isp.showPreview(raw32, "Denoise", scale);
//    }
//
//
//    //......................................................................................................//
//
//    // 去馬賽克 (Demosaic)
//    cv::Mat bgr32;
//    if (isp.getParamBool("DoDemosaic"))
//    {
//        ec = isp.demosaic(raw32, bgr32);
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "Demosaic failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//            return -1;
//        }
//
//        isp.showPreview(bgr32, "Demosaic", scale);
//    }
//    
//    //......................................................................................................//
//
//
//    // 色彩校正
//    if (isp.getParamBool("DoCCM"))
//    {
//        printMat(cam_rgb, "cam_rgb");
//
//        cv::Mat bgr32_cc;
//        ec = isp.colorCorrection(bgr32, cam_rgb);
//        if (ec == ISP_ErrCode::OK) {
//            isp.showPreview(bgr32, "Color Correction", scale);
//        }
//        else {
//            std::cerr << "Color correction failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//        }
//    }
//
//
//    //......................................................................................................//
//    // 曝光正規化(P50)
//
//    //isp.normalizeExposureByP50(bgr32, 0.5);
//    //if (ec != ISP_ErrCode::OK) {
//    //    std::cerr << "normalizeExposureByP50 failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//    //}
//    //cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
//    //cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
//    //isp.showPreview(bgr32, "Normalize Exposure By P50", scale);
//
//
//    //......................................................................................................//
//
//
//    // 色調映射
//    if (isp.getParamBool("DoGamma"))
//    {
//        ec = isp.gammaCorrection(bgr32, 2.2f);
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "gammaCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//        }
//
//        //cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
//        //cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
//        isp.showPreview(bgr32, "Gamma Correction", scale);
//    }
//
//    //......................................................................................................//
//
//    // 銳化
//
//    if (isp.getParamBool("DoSharpen"))
//    {
//        ec = isp.sharpening(bgr32, 0.5);
//        if (ec != ISP_ErrCode::OK) {
//            std::cerr << "sharpening failed with ErrCode=" << static_cast<int>(ec) << std::endl;
//        }
//
//        cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
//        cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
//        isp.showPreview(bgr32, "Sharpening", scale);
//    }
//
//
//    //......................................................................................................//
//
//
//    //cv::Mat rgb8bit;
//    //bgr32.convertTo(rgb8bit, CV_8U, 255.0);
//    //// 儲存輸出
//    //cv::imwrite("output.png", rgb8bit);
//
//
//    return 0;
//}
//
//void printMat(const cv::Mat& m, const std::string& name) {
//    std::cout << name << " (" << m.rows << "x" << m.cols << "):" << std::endl;
//    for (int i = 0; i < m.rows; i++) {
//        for (int j = 0; j < m.cols; j++) {
//            std::cout << m.at<float>(i, j) << "  ";
//        }
//        std::cout << std::endl;
//    }
//}
//
//void DiagnosticCheck() {
//    std::cout << "=== ONNX Runtime Dynamic Load Diagnostic ===" << std::endl;
//
//    // 1. 檢查核心 ONNX DLL
//    HMODULE hOrt = LoadLibraryA("onnxruntime.dll");
//    if (!hOrt) {
//        std::cout << "❌ 失敗: 找不到 onnxruntime.dll (錯誤碼: " << GetLastError() << ")" << std::endl;
//        return;
//    }
//    std::cout << "✅ onnxruntime.dll 載入成功！" << std::endl;
//
//    // 2. 測試 CUDA Provider 載入 (這一步是 Ort::GetApi 崩潰的根源)
//    HMODULE hCuda = LoadLibraryA("onnxruntime_providers_cuda.dll");
//    if (!hCuda) {
//        DWORD err = GetLastError();
//        std::cout << "❌ 失敗: onnxruntime_providers_cuda.dll 載入失敗！" << std::endl;
//        std::cout << "❌ 錯誤碼 (Windows Error Code): " << err << std::endl;
//
//        if (err == 126) {
//            std::cout << "👉 [錯誤分析 126]: 系統找不到必要的 CUDA / cuDNN / Visual C++ 相依 DLL！" << std::endl;
//        }
//        else if (err == 193) {
//            std::cout << "👉 [錯誤分析 193]: DLL 架構不匹配 (例如 32 位元 vs 64 位元，或 x64 vs ARM64)！" << std::endl;
//        }
//    }
//    else {
//        std::cout << "✅ CUDA Provider 載入成功！CUDA 環境完全正常！" << std::endl;
//        FreeLibrary(hCuda);
//    }
//    FreeLibrary(hOrt);
//    std::cout << "============================================" << std::endl;
}