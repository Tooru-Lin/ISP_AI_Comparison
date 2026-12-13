#include "isp.h"
#include <iostream>
#include <vector>
#include <string>
#include <fstream>
#include <opencv2/opencv.hpp>
#include <windows.h>
#include <iostream>

void printMat(const cv::Mat& m, const std::string& name);
void DiagnosticCheck();

int main() {

    //DiagnosticCheck();

    std::string path = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Sony/short/00001_00_0.1s.ARW";
    //std::string path = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Sony/short/00012_06_0.1s.ARW";
    
    //std::string path = "C:/Users/eevo1/OneDrive/Desktop/ISP_AI_Comparison/data/raw/Sony/Sony/long/00001_00_10s.ARW";

    // 模型所在資料夾 (請根據實際路徑調整)
    std::string modelPath = "./model_raw.onnx";


    ISP isp; // stack 上創建，呼叫建構子

    int black, white, width, height;
    std::vector<float> cam_mul;
    cv::Mat cam_rgb;
    cv::Mat raw32;

    // 使用 ErrCode 回傳
    ISP::ErrCode ec = isp.loadRawWithLibRaw(path,
        width,
        height,
        black,                      // 輸出黑階
        white,                      // 輸出白階
        cam_mul,                    // AWB before demosaic
        cam_rgb,                    // 輸出 3x3 相機 RGB→相機 RGB 矩陣
        raw32);

    if (ec != ISP::ErrCode::Ok || raw32.empty()) {
        std::cerr << "Failed to load raw file. ErrCode=" << static_cast<int>(ec) << std::endl;
        return -1;
    }


    // 1. 設定各階段開關（依需求調整 true / false）
    if (isp.setParamBool("DoWhiteBlackLevel", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoAWB", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoDenoise", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoDemosaic", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoCCM", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoGamma", true) != ISP::ErrCode::Ok ||
        isp.setParamBool("DoSharpen", true) != ISP::ErrCode::Ok) {
        std::cerr << "Failed to configure ISP bool parameters." << std::endl;
        return -1;
    }

    // 2. 設定 AWB 與 Denoise 方法
    if (isp.setParamAWB(ISP::AWB_Method::Default) != ISP::ErrCode::Ok ||
        isp.setParamDenoise(ISP::Denoise_Method::AI) != ISP::ErrCode::Ok) {
        std::cerr << "Failed to configure ISP method parameters." << std::endl;
        return -1;
    }

    cv::Mat test_bgr32;
    isp.measure(raw32, test_bgr32, height, width, black, white, cam_mul, cam_rgb, modelPath);

    isp.showPreview(test_bgr32, "White Level Normalization", 0.5);





    // raw32 已為 CV_32F
    // 原 raw
    double scale = 0.5;
    //isp.showPreview(raw32, "Origin", scale);
    //......................................................................................................//

    if (isp.getParamBool("DoWhiteBlackLevel"))
    {
        // 白電平校正
        ec = isp.blackAndWhiteLevelCorrection(raw32, black, white);
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "blackAndWhiteLevelCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
        }

        isp.showPreview(raw32, "White Level Normalization", scale);
    }
    

    //......................................................................................................//
    // 白平衡

    if (isp.getParamBool("DoAWB"))
    {
        double gain_R = 1;
        double gain_G = 1;
        double gain_B = 1;
        cv::Mat bgr32_tmp; // 在 switch 外初始化

        switch (isp.getParamAWB())
        {
            case ISP::AWB_Method::Default:
            {
                float g_ref = (cam_mul[1] > 0.0f) ? cam_mul[1] : 1.0f;

                std::vector<float> gains(4);
                gain_R = cam_mul[0] / g_ref; // R Gain
                gain_G = 1.0f;               // G1 Gain
                gain_B = cam_mul[2] / g_ref; // B Gain

                ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
                if (ec != ISP::ErrCode::Ok) {
                    std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                }

                isp.showPreview(raw32, "AWB (Default)", scale);
            }
            break;
            case ISP::AWB_Method::GrayWorld:
            {
                ec = isp.calAWBGain_GrayWorld(raw32, gain_R, gain_G, gain_B);
                if (ec == ISP::ErrCode::Ok) {
                    // 套用 RBG Gain 
                    ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
                    if (ec == ISP::ErrCode::Ok) {
                        //isp.showPreview(raw32, "AWB (Gray World)", scale);
                    }
                    else {
                        std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                    }
                }
                else {
                    std::cerr << "calAWBGain_GrayWorld failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                }
            }
            break;

            case ISP::AWB_Method::WhitePoint:
            {
                ec = isp.calAWBGain_WhitePatch(raw32, gain_R, gain_G, gain_B);
                if (ec == ISP::ErrCode::Ok) {
                    // 套用 RBG Gain 
                    ec = isp.applyAWBGain(raw32, height, width, gain_R, gain_G, gain_B);
                    if (ec == ISP::ErrCode::Ok) {
                        //isp.showPreview(raw32, "AWB (White Patch)", scale);
                    }
                    else {
                        std::cerr << "applyAWBGain failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                    }
                }
                else {
                    std::cerr << "calAWBGain_WhitePatch failed with ErrCode=" << static_cast<int>(ec) << std::endl;
                }
            }
            break;
        default:
            break;
        }
    }


    //......................................................................................................//
    ec = isp.normalizeExposureByP50_RGGB(raw32, 0.18);
    if (ec != ISP::ErrCode::Ok) {
        std::cerr << "calExposureGainByP50_RGGB failed with ErrCode=" << static_cast<int>(ec) << std::endl;
    }
    isp.showPreview(raw32, "Normalize P50", scale);
    //......................................................................................................//


    if (isp.getParamBool("DoDenoise") && isp.getParamDenoise() == ISP::Denoise_Method::Default)
    {
        ec = isp.Denoise_Bilateral(raw32);
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return -1;
        }
        //isp.showPreview(raw32, "Denoise", scale);
    }
    else if (isp.getParamBool("DoDenoise") && isp.getParamDenoise() == ISP::Denoise_Method::AI)
    {
        // 使用標準 C++ 字串拼接，並檢查檔案是否存在
        std::string modelPath = "./model_raw.onnx";
        std::ifstream mf(modelPath.c_str());
        if (!mf.good()) {
            std::cerr << "AI model not found: " << modelPath << std::endl;
            return -1;
        }
        mf.close();

        ec = isp.aiDenoiseWithModel(raw32, modelPath.c_str());
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "Denoise failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return -1;
        }

        isp.showPreview(raw32, "Denoise", scale);
    }


    //......................................................................................................//

    // 去馬賽克 (Demosaic)
    cv::Mat bgr32;
    if (isp.getParamBool("DoDemosaic"))
    {
        ec = isp.demosaic(raw32, bgr32);
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "Demosaic failed with ErrCode=" << static_cast<int>(ec) << std::endl;
            return -1;
        }

        isp.showPreview(bgr32, "Demosaic", scale);
    }
    
    //......................................................................................................//


    // 色彩校正
    if (isp.getParamBool("DoCCM"))
    {
        printMat(cam_rgb, "cam_rgb");

        cv::Mat bgr32_cc;
        ec = isp.colorCorrection(bgr32, cam_rgb);
        if (ec == ISP::ErrCode::Ok) {
            isp.showPreview(bgr32, "Color Correction", scale);
        }
        else {
            std::cerr << "Color correction failed with ErrCode=" << static_cast<int>(ec) << std::endl;
        }
    }


    //......................................................................................................//
    // 曝光正規化(P50)

    //isp.normalizeExposureByP50(bgr32, 0.5);
    //if (ec != ISP::ErrCode::Ok) {
    //    std::cerr << "normalizeExposureByP50 failed with ErrCode=" << static_cast<int>(ec) << std::endl;
    //}
    //cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
    //cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
    //isp.showPreview(bgr32, "Normalize Exposure By P50", scale);


    //......................................................................................................//


    // 色調映射
    if (isp.getParamBool("DoGamma"))
    {
        ec = isp.gammaCorrection(bgr32, 2.2f);
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "gammaCorrection failed with ErrCode=" << static_cast<int>(ec) << std::endl;
        }

        //cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        //cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
        isp.showPreview(bgr32, "Gamma Correction", scale);
    }

    //......................................................................................................//

    // 銳化

    if (isp.getParamBool("DoSharpen"))
    {
        ec = isp.sharpening(bgr32, 0.5);
        if (ec != ISP::ErrCode::Ok) {
            std::cerr << "sharpening failed with ErrCode=" << static_cast<int>(ec) << std::endl;
        }

        cv::threshold(bgr32, bgr32, 0.0, 0.0, cv::THRESH_TOZERO); // clip <0
        cv::threshold(bgr32, bgr32, 1.0, 1.0, cv::THRESH_TRUNC);  // clip >1
        isp.showPreview(bgr32, "Sharpening", scale);
    }


    //......................................................................................................//


    //cv::Mat rgb8bit;
    //bgr32.convertTo(rgb8bit, CV_8U, 255.0);
    //// 儲存輸出
    //cv::imwrite("output.png", rgb8bit);


    return 0;
}

void printMat(const cv::Mat& m, const std::string& name) {
    std::cout << name << " (" << m.rows << "x" << m.cols << "):" << std::endl;
    for (int i = 0; i < m.rows; i++) {
        for (int j = 0; j < m.cols; j++) {
            std::cout << m.at<float>(i, j) << "  ";
        }
        std::cout << std::endl;
    }
}

void DiagnosticCheck() {
    std::cout << "=== ONNX Runtime Dynamic Load Diagnostic ===" << std::endl;

    // 1. 檢查核心 ONNX DLL
    HMODULE hOrt = LoadLibraryA("onnxruntime.dll");
    if (!hOrt) {
        std::cout << "❌ 失敗: 找不到 onnxruntime.dll (錯誤碼: " << GetLastError() << ")" << std::endl;
        return;
    }
    std::cout << "✅ onnxruntime.dll 載入成功！" << std::endl;

    // 2. 測試 CUDA Provider 載入 (這一步是 Ort::GetApi 崩潰的根源)
    HMODULE hCuda = LoadLibraryA("onnxruntime_providers_cuda.dll");
    if (!hCuda) {
        DWORD err = GetLastError();
        std::cout << "❌ 失敗: onnxruntime_providers_cuda.dll 載入失敗！" << std::endl;
        std::cout << "❌ 錯誤碼 (Windows Error Code): " << err << std::endl;

        if (err == 126) {
            std::cout << "👉 [錯誤分析 126]: 系統找不到必要的 CUDA / cuDNN / Visual C++ 相依 DLL！" << std::endl;
        }
        else if (err == 193) {
            std::cout << "👉 [錯誤分析 193]: DLL 架構不匹配 (例如 32 位元 vs 64 位元，或 x64 vs ARM64)！" << std::endl;
        }
    }
    else {
        std::cout << "✅ CUDA Provider 載入成功！CUDA 環境完全正常！" << std::endl;
        FreeLibrary(hCuda);
    }
    FreeLibrary(hOrt);
    std::cout << "============================================" << std::endl;
}