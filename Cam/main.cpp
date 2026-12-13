#include <iostream>
#include <chrono>
#include <thread>
#include <opencv2/opencv.hpp>
#include "CamController.hpp" // 假設你的 C++ 類別標頭檔在此


#include <stdio.h>
#include <stdlib.h>
#include "isp_c.h"


bool check_err(const char* name, ISP_ErrCode code) {
    if (code != ISP_ErrCode::ISP_OK) {
        std::cerr << "[WARN] " << name << " failed, err = " << static_cast<int>(code) << std::endl;
        return false;
    }
    return true;
}


int main() {
    const int width = 128;
    const int height = 128;
    const int black = 0;
    const int white = 65535;
    const float cam_mul[3] = {1.0f, 1.0f, 1.0f};
    const char* modelPath = "../model_raw.onnx";

    // 1. 建立 ISP 上下文
    ISP_Context* ctx = ISP_Create();
    if (ctx == nullptr) {
        std::cerr << "ISP_Create returned nullptr" << std::endl;
        return -1;
    }

    // 2. 逐一設定布林開關（全部設為 true）
    const char* bool_keys[] = {
        "DoWhiteBlackLevel",
        "DoAWB",
        "DoDenoise",
        "DoDemosaic",
        "DoCCM",
        "DoGamma",
        "DoSharpen"
    };
    for (const char* key : bool_keys) {
        ISP_ErrCode ec = ISP_SetParamBool(ctx, key, true);
        int a =  static_cast<int>(ec);
        check_err(key, ec);
    }

    // 3. 設定 AWB 與 Denoise 為 Default（1）
    check_err("ISP_SetParamAWB(Default)",
              ISP_SetParamAWB(ctx, static_cast<ISP_AWB_Method>(1)));
    check_err("ISP_SetParamDenoise(Default)",
              ISP_SetParamDenoise(ctx, static_cast<ISP_Denoise_Method>(2)));

    // 4. Dummy RAW 緩衝區（CV_16U, 1 channel）
    std::vector<uint16_t> raw_buf(static_cast<size_t>(width) * height, 512);
    ISP_Mat raw{};
    raw.data = reinterpret_cast<unsigned char*>(raw_buf.data());
    raw.rows = height;
    raw.cols = width;
    raw.channels = 1;
    raw.type = CV_16U;
    raw.step = width * static_cast<int>(sizeof(uint16_t));

    // 5. Dummy 輸出緩衝區（CV_8U, 4 channels / 32-bit per pixel）
    std::vector<uint8_t> out_buf(static_cast<size_t>(width) * height * 4, 0);
    ISP_Mat out_bgr32{};
    out_bgr32.data = out_buf.data();
    out_bgr32.rows = height;
    out_bgr32.cols = width;
    out_bgr32.channels = 4;
    out_bgr32.type = CV_8UC4;
    out_bgr32.step = width * 4 * static_cast<int>(sizeof(uint8_t));

    // 6. Dummy CCM 矩陣（3x3 單位矩陣，CV_32F）
    std::vector<float> ccm_buf = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };
    ISP_Mat ccm{};
    ccm.data = reinterpret_cast<unsigned char*>(ccm_buf.data());
    ccm.rows = 3;
    ccm.cols = 3;
    ccm.channels = 1;
    ccm.type = CV_32F;
    ccm.step = 3 * static_cast<int>(sizeof(float));

    // 7. 呼叫 ISP_Measure
    auto t0 = std::chrono::steady_clock::now();

    ISP_ErrCode err = ISP_Measure(
        ctx,
        &raw,
        &out_bgr32,
        width,
        height,
        black,
        white,
        cam_mul,
        &ccm,
        modelPath
    );

    auto t1 = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::cout << "[DUMMY] ISP_Measure err = " << static_cast<int>(err)
              << ", elapsed = " << elapsed_ms << " ms" << std::endl;

    // 8. 銷毀 ISP 上下文
    ISP_Destroy(ctx);

    return 0;
}


// int main() {
//     std::cout << "[Info] Initializing CamController..." << std::endl;
    
//     CamController cam;

//     // 初始化相機（這裡以預設裝置 0 或 GStreamer 管線為例）
//     // 若在 Jetson 上測試 nvarguscamerasrc，可在 CamController 內部實作對應的 pipeline 字串
//     if (!cam.init(0)) {
//         std::cerr << "[Error] Failed to initialize camera!" << std::endl;
//         return -1;
//     }

//     std::cout << "[Info] Starting camera stream..." << std::endl;
//     if (!cam.startStream()) {
//         std::cerr << "[Error] Failed to start stream thread!" << std::endl;
//         return -1;
//     }

//     cv::Mat frame;
//     int frameCount = 0;
//     auto startTime = std::chrono::steady_clock::now();

//     // 連續抓取
//     while (true) {
//         if (cam.getLatestFrame(frame)) {
//             frameCount++;
//             std::cout << "[Success] Captured frame #" << frameCount 
//                     << " | Resolution: " << frame.cols << "x" << frame.rows 
//                     << " | Channels: " << frame.channels() << std::endl;

//             // 若要在有桌面環境的電腦上預覽：
//             // cv::imshow("Camera Stream Test", frame);
//         } else {
//             // 緩衝區尚無新畫面時稍作等待，避免 CPU 100% 滿載
//             std::this_thread::sleep_for(std::chrono::milliseconds(5));
//         }

//         // 統一由這裡控制視窗更新與 ESC 離開（參數設 1 ms）
//         // char key = static_cast<char>(cv::waitKey(1));
//         // if (key == 27) { // 27 代表 ESC 鍵
//         //     std::cout << "[Info] ESC pressed. Stopping stream..." << std::endl;
//         //     break;
//         // }
//     }

//     auto endTime = std::chrono::steady_clock::now();
//     std::chrono::duration<double> elapsed = endTime - startTime;
//     std::cout << "[Info] Test finished. Captured " << frameCount 
//               << " frames in " << elapsed.count() << " seconds (" 
//               << frameCount / elapsed.count() << " FPS)." << std::endl;

//     std::cout << "[Info] Stopping stream and cleaning up..." << std::endl;
//     cam.stopStream();

//     return 0;
// }
