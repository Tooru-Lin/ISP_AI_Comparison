#include "CamController.hpp"
#include "isp_c.h"

#include <iostream>
#include <vector>
#include <opencv2/opencv.hpp>
#include <linux/videodev2.h>

static void free_isp_mat_data(ISP_Mat* mat) {
    if (mat == nullptr) {
        return;
    }
    if (mat->data != nullptr) {
        delete[] mat->data;
        mat->data = nullptr;
    }
    mat->rows = 0;
    mat->cols = 0;
    mat->channels = 0;
    mat->type = 0;
    mat->step = 0;
}

struct MinP99Stats {
    double min_val = 0.0;
    double p99_val = 0.0;
};

static MinP99Stats computeMinP99(const cv::Mat& src, int step = 2) {
    MinP99Stats st{};
    if (src.empty()) {
        return st;
    }

    cv::Mat single_ch;
    if (src.channels() == 1) {
        single_ch = src;
    } else {
        // 多通道時先抽第 0 通道；若想看其他通道可改 index
        cv::extractChannel(src, single_ch, 0);
    }

    cv::Mat f32;
    if (single_ch.type() == CV_32FC1) {
        f32 = single_ch;
    } else {
        single_ch.convertTo(f32, CV_32FC1);
    }

    double unused_max = 0.0;
    cv::minMaxLoc(f32, &st.min_val, &unused_max);

    int stride = std::max(1, step);
    std::vector<float> samples;
    samples.reserve(static_cast<size_t>((f32.rows / stride + 1) * (f32.cols / stride + 1)));

    for (int y = 0; y < f32.rows; y += stride) {
        const float* row = f32.ptr<float>(y);
        for (int x = 0; x < f32.cols; x += stride) {
            float v = row[x];
            if (std::isfinite(v)) {
                samples.push_back(v);
            }
        }
    }

    if (!samples.empty()) {
        size_t idx = static_cast<size_t>(0.99 * (samples.size() - 1));
        std::nth_element(samples.begin(), samples.begin() + idx, samples.end());
        st.p99_val = static_cast<double>(samples[idx]);
    }

    return st;
}

int main() {
    constexpr uint32_t target_w = 1920;
    constexpr uint32_t target_h = 1080;

    V4l2CaptureHandle* cap = v4l2_capture_open("/dev/video0", target_w, target_h, V4L2_PIX_FMT_SRGGB10, 4);
    if (!cap) {
        return -1;
    }

    ISP_Context* ctx = ISP_Create();
    if (ctx == nullptr) {
        std::cerr << "ISP_Create returned nullptr" << std::endl;
        v4l2_capture_close(cap);
        return -1;
    }

    ISP_Denoise_Method denoiseModel = ISP_Denoise_Method::Denoise_Default;

    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_WBL, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_AWB, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_DENOISE, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_NORMALIZE, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_DEMOSAIC, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_CCM, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_GAMMA, true);
    ISP_SetParamBool(ctx, ISP_BoolParamKey::DO_SHARPEN, true);


    ISP_SetParamAWB(ctx, ISP_AWB_Method::AWB_Default);
    ISP_SetParamDenoise(ctx, denoiseModel);



    const int black = 63;
    const int white = 1023;
    
    const char* modelPath = nullptr;
    switch (denoiseModel)
    {
        case ISP_Denoise_Method::AI_TensorRT:
            modelPath = "../BuildEngine/model_fp16.engine";
            break;
        case ISP_Denoise_Method::AI_ONNX:
            modelPath = "../model_fp16.onnx";
            break;
        default:
            modelPath = "";
    }

    float cam_mul[3] = {1.0f, 1.0f, 1.0f};
    std::vector<float> ccm_buf = {
        1.4f, -0.2f, -0.2f,
        -0.2f, 1.4f, -0.2f,
        -0.2f, -0.2f,  1.4f
    };
    ISP_Mat ccm{};
    ccm.data = reinterpret_cast<unsigned char*>(ccm_buf.data());
    ccm.rows = 3;
    ccm.cols = 3;
    ccm.channels = 1;
    ccm.type = CV_32F;
    ccm.step = 3 * static_cast<int>(sizeof(float));



    using Clock = std::chrono::steady_clock;
    bool has_prev_time = false;
    Clock::time_point prev_time{};

    double smoothed_fps = 0.0;
    int frame_idx = 0;
    cv::Mat raw_roi_32f;
    while (true) {

        auto now = Clock::now();
        double dt = 0.0;
        if (has_prev_time) {
            dt = std::chrono::duration<double>(now - prev_time).count();
            if (dt > 1e-4) { // 擋掉微秒級抖動（視預期上限調整，例如 1000 FPS -> 1e-3）
                double inst_fps = 1.0 / dt;
                smoothed_fps = (smoothed_fps <= 0.0)
                    ? inst_fps
                    : (smoothed_fps * 0.9 + inst_fps * 0.1);
            }
        }
        prev_time = now;
        has_prev_time = true;

        auto t0 = Clock::now();
        if (!v4l2_capture_grab_roi_f32(cap, 768, 576, raw_roi_32f)) {
            break;
        }
        auto t1 = Clock::now();

        // MinP99Stats raw_pre_st = computeMinP99(raw_roi_32f);
        // std::cout << std::fixed << std::setprecision(2)
        //               << "[F" << frame_idx << "] FPS=" << smoothed_fps
        //               << " | RAW " << raw_roi_32f.cols << "x" << raw_roi_32f.rows
        //               << " [ min=" << raw_pre_st.min_val << ", p99=" << raw_pre_st.p99_val << "]\n";

        ISP_Mat raw{};
        raw.data     = raw_roi_32f.data;
        raw.rows     = raw_roi_32f.rows;
        raw.cols     = raw_roi_32f.cols;
        raw.channels = 1;
        raw.type     = CV_32F;
        raw.step     = static_cast<int>(raw_roi_32f.step);


        ISP_Mat out_bgr32{};
        ISP_StageTimingsMs out_timings;
        ISP_ErrCode err = ISP_Measure_GPU(
            ctx, &raw, &out_bgr32,
            raw_roi_32f.cols, raw_roi_32f.rows, black, white, 0.2,
            cam_mul, &ccm, modelPath, &out_timings
        );
        auto t2 = Clock::now();
        
        ++frame_idx;

        double ms_grab = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double ms_isp  = std::chrono::duration<double, std::milli>(t2 - t1).count();
        double ms_ui   = 0.0;
        int key = -1;

        if (err == 0 && out_bgr32.data != nullptr) {
            cv::Mat img(
                out_bgr32.rows, out_bgr32.cols, out_bgr32.type,
                out_bgr32.data, static_cast<size_t>(out_bgr32.step)
            );
            cv::imshow("ISP Live ROI", img);
            key = cv::waitKey(1);
            auto t3 = Clock::now();
            ms_ui = std::chrono::duration<double, std::milli>(t3 - t2).count();
        }
        free_isp_mat_data(&out_bgr32);
    
        if (frame_idx % 10 == 0) {
            std::cout << std::fixed << std::setprecision(2)
                      << "[F" << frame_idx << "] FPS=" << smoothed_fps
                      << " (dt=" << dt * 1000.0 << "ms)"
                      << " grab=" << ms_grab
                      << " isp=" << ms_isp
                      << " ui=" << ms_ui << "\n";
        }

        if (key == 'q' || key == 27) {
            break;
        }
    }

    ISP_Destroy(ctx);
    v4l2_capture_close(cap);
    return 0;
}







// bool check_err(const char* name, ISP_ErrCode code) {
//     if (code != ISP_ErrCode::ISP_OK) {
//         std::cerr << "[WARN] " << name << " failed, err = " << static_cast<int>(code) << std::endl;
//         return false;
//     }
//     return true;
// }

// cv::Mat makeSyntheticRGGB(int width = 128, int height = 128) {
//     cv::Mat rggb(height, width, CV_32FC1);
//     for (int y = 0; y < height; y += 2) {
//         for (int x = 0; x < width; x += 2) {
//         rggb.at<float>(y,     x    ) = 2000.0f; // R
//         rggb.at<float>(y,     x + 1) = 5000.0f; // G1
//         rggb.at<float>(y + 1, x    ) = 6000.0f; // G2
//         rggb.at<float>(y + 1, x + 1) = 8000.0f; // B
//         }
//     }
//     return rggb;
// }



// int main() {
//     const int width = 128;
//     const int height = 128;
//     const int black = 1;
//     const int white = 65535;
//     const float cam_mul[3] = {1.0f, 1.0f, 1.0f};
//     const char* modelPath = "../model_raw.onnx";

//     // 1. 建立 ISP 上下文
//     ISP_Context* ctx = ISP_Create();
//     if (ctx == nullptr) {
//         std::cerr << "ISP_Create returned nullptr" << std::endl;
//         return -1;
//     }

//     // 2. 逐一設定布林開關（全部設為 true）
//     const char* bool_keys[] = {
//         "DoWhiteBlackLevel",
//         "DoAWB",
//         "DoDenoise",
//         "DoDemosaic",
//         "DoCCM",
//         "DoGamma",
//         "DoSharpen"
//     };
//     for (const char* key : bool_keys) {
//         ISP_ErrCode ec = ISP_SetParamBool(ctx, key, true);
//         check_err(key, ec);
//     }

//     // 3. 設定 AWB 與 Denoise 為 Default（1）
//     check_err("ISP_SetParamAWB(Default)",
//               ISP_SetParamAWB(ctx, static_cast<ISP_AWB_Method>(1)));
//     check_err("ISP_SetParamDenoise(Default)",
//               ISP_SetParamDenoise(ctx, static_cast<ISP_Denoise_Method>(2)));

//     // 4. Dummy RAW 緩衝區（CV_32F, 1 channel）
//     cv::Mat rggb = makeSyntheticRGGB(width, height);
//     ISP_Mat raw{};
//     raw.data = rggb.data;
//     raw.rows = height;
//     raw.cols = width;
//     raw.channels = 1;
//     raw.type = CV_32F;
//     raw.step = static_cast<int>(rggb.step);

//     // 5. 輸出結構體（由 ISP_Measure -> fill_isp_mat_from_cvmat 配置緩衝區）
//     ISP_Mat out_bgr32{};

//     // 6. Dummy CCM 矩陣（3x3 單位矩陣，CV_32F）
//     std::vector<float> ccm_buf = {
//         1.0f, 0.0f, 0.0f,
//         0.0f, 1.0f, 0.0f,
//         0.0f, 0.0f, 1.0f
//     };
//     ISP_Mat ccm{};
//     ccm.data = reinterpret_cast<unsigned char*>(ccm_buf.data());
//     ccm.rows = 3;
//     ccm.cols = 3;
//     ccm.channels = 1;
//     ccm.type = CV_32F;
//     ccm.step = 3 * static_cast<int>(sizeof(float));

//     // 7. 呼叫 ISP_Measure
//     auto t0 = std::chrono::steady_clock::now();

//     ISP_ErrCode err = ISP_Measure(
//         ctx,
//         &raw,
//         &out_bgr32,
//         width,
//         height,
//         black,
//         white,
//         cam_mul,
//         &ccm,
//         modelPath
//     );

//     auto t1 = std::chrono::steady_clock::now();
//     double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

//     std::cout << "[DUMMY] ISP_Measure err = " << static_cast<int>(err)
//               << ", elapsed = " << elapsed_ms << " ms" << std::endl;

//     if (err == ISP_OK && out_bgr32.data != nullptr && out_bgr32.rows > 0 && out_bgr32.cols > 0) {
//         const size_t total_bytes = static_cast<size_t>(out_bgr32.step) * static_cast<size_t>(out_bgr32.rows);
//         int min_v = 255;
//         int max_v = 0;
//         long long sum_v = 0;

//         for (size_t i = 0; i < total_bytes; ++i) {
//             const int v = static_cast<int>(out_bgr32.data[i]);
//             min_v = std::min(min_v, v);
//             max_v = std::max(max_v, v);
//             sum_v += v;
//         }

//         const int px0_0 = static_cast<int>(out_bgr32.data[0]);
//         const int px0_1 = (out_bgr32.channels >= 2 && out_bgr32.step >= 2) ? static_cast<int>(out_bgr32.data[1]) : 0;
//         const int px0_2 = (out_bgr32.channels >= 3 && out_bgr32.step >= 3) ? static_cast<int>(out_bgr32.data[2]) : 0;

//         std::cout << "ch=" << out_bgr32.channels
//                   << ", step=" << out_bgr32.step
//                   << ", px0=[" << px0_0 << ", " << px0_1 << ", " << px0_2 << "], "
//                   << "min=" << min_v
//                   << ", max=" << max_v
//                   << ", mean=" << (static_cast<double>(sum_v) / static_cast<double>(total_bytes))
//                   << std::endl;
//     }

//     // 8. 釋放輸出緩衝區並銷毀 ISP 上下文
//     free_isp_mat_data(&out_bgr32);
//     ISP_Destroy(ctx);

//     return 0;
// }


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
//             cv::imshow("Camera Stream Test", frame);
//         } else {
//             // 緩衝區尚無新畫面時稍作等待，避免 CPU 100% 滿載
//             std::this_thread::sleep_for(std::chrono::milliseconds(5));
//         }

//         // 統一由這裡控制視窗更新與 ESC 離開（參數設 1 ms）
//         char key = static_cast<char>(cv::waitKey(1));
//         if (key == 27) { // 27 代表 ESC 鍵
//             std::cout << "[Info] ESC pressed. Stopping stream..." << std::endl;
//             break;
//         }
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
