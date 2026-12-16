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

int main() {
    V4l2CaptureHandle* cap = v4l2_capture_open("/dev/video0", 1280, 960, V4L2_PIX_FMT_SRGGB10, 4);
    if (!cap) {
        return -1;
    }

    ISP_Context* ctx = ISP_Create();
    if (ctx == nullptr) {
        std::cerr << "ISP_Create returned nullptr" << std::endl;
        v4l2_capture_close(cap);
        return -1;
    }

    ISP_SetParamBool(ctx, "DoWhiteBlackLevel", true);
    ISP_SetParamBool(ctx, "DoAWB", false);
    ISP_SetParamBool(ctx, "DoDenoise", false);
    ISP_SetParamBool(ctx, "DoNormalize", true);
    ISP_SetParamBool(ctx, "DoDemosaic", true);
    ISP_SetParamBool(ctx, "DoCCM", false);
    ISP_SetParamBool(ctx, "DoGamma", false);
    ISP_SetParamBool(ctx, "DoSharpen", false);

    ISP_SetParamAWB(ctx, static_cast<ISP_AWB_Method>(1));
    ISP_SetParamDenoise(ctx, static_cast<ISP_Denoise_Method>(1));

    const int black = 57;
    const int white = 1023;
    const char* modelPath = "/opt/models/model_raw.onnx"; // 建議改用明確路徑，避免依賴執行目錄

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

    while (true) {
        cv::Mat raw_roi_32f;
        if (!v4l2_capture_grab_roi_f32(cap, 640, 480, raw_roi_32f)) {
            break;
        }

        ISP_Mat raw{};
        raw.data     = raw_roi_32f.data;
        raw.rows     = raw_roi_32f.rows;
        raw.cols     = raw_roi_32f.cols;
        raw.channels = 1;
        raw.type     = CV_32F;
        raw.step     = static_cast<int>(raw_roi_32f.step);

        ISP_Mat out_bgr32{};
        ISP_ErrCode err = ISP_Measure(
            ctx, &raw, &out_bgr32,
            raw_roi_32f.cols, raw_roi_32f.rows, black, white, 0.6,
            cam_mul, &ccm, modelPath
        );

        if (err == 0 && out_bgr32.data != nullptr) {
            cv::Mat img(
                out_bgr32.rows,
                out_bgr32.cols,
                out_bgr32.type,
                out_bgr32.data,
                static_cast<size_t>(out_bgr32.step)
            );

            cv::imshow("ISP Live ROI", img);
            int key = cv::waitKey(1);
            free_isp_mat_data(&out_bgr32);

            if (key == 'q' || key == 27) {
                break;
            }
        } else {
            free_isp_mat_data(&out_bgr32);
        }
    }

    ISP_Destroy(ctx);
    v4l2_capture_close(cap);
    return 0;
}






















// #include <iostream>
// #include <chrono>
// #include <thread>
// #include <opencv2/opencv.hpp>
// #include "CamController.hpp" // 假設你的 C++ 類別標頭檔在此

// #include <fstream>
// #include <algorithm>
// #include <cerrno>
// #include <cstdint>
// #include <cstring>
// #include <fcntl.h>
// #include <linux/videodev2.h>
// #include <sys/ioctl.h>
// #include <sys/mman.h>
// #include <unistd.h>
// #include <vector>
// #include "isp_c.h"


// static void free_isp_mat_data(ISP_Mat* mat) {
//     if (mat == nullptr) {
//         return;
//     }

//     if (mat->data != nullptr) {
//         delete[] mat->data;
//         mat->data = nullptr;
//     }

//     mat->rows = 0;
//     mat->cols = 0;
//     mat->channels = 0;
//     mat->type = 0;
//     mat->step = 0;
// }

// struct V4l2Buffer {
//     void* start = nullptr;
//     size_t length = 0;
// };

// static int xioctl(int fd, unsigned long req, void* arg) {
//     int r;
//     do {
//         r = ioctl(fd, req, arg);
//     } while (r == -1 && errno == EINTR);
//     return r;
// }


// cv::Mat rg10CropCenterToFloat32(
//     const uint8_t* src,
//     int src_w,
//     int src_h,
//     int bytesperline,
//     int roi_w,
//     int roi_h
// ) {
//     // 1. 限制 ROI 不超過原圖，且寬高為偶數（保持 RGGB Bayer 相位）
//     roi_w = std::min(roi_w, src_w);
//     roi_h = std::min(roi_h, src_h);
//     roi_w -= (roi_w % 2);
//     roi_h -= (roi_h % 2);

//     // 2. 計算中心起點並強制對齊到偶數
//     int x0 = ((src_w - roi_w) / 2) & ~1;
//     int y0 = ((src_h - roi_h) / 2) & ~1;

//     cv::Mat dst(roi_h, roi_w, CV_32FC1);

//     for (int y = 0; y < roi_h; ++y) {
//         const auto* row_ptr = reinterpret_cast<const uint16_t*>(
//             src + static_cast<size_t>(y0 + y) * bytesperline
//         );
//         float* dst_row = dst.ptr<float>(y);

//         for (int x = 0; x < roi_w; ++x) {
//             uint16_t raw10 = static_cast<uint16_t>((row_ptr[x0 + x] >> 6) & 0x03FFu);
//             dst_row[x] = static_cast<float>(raw10);
//         }
//     }
//     return dst;
// }


// static bool resetV4l2FullFrame(int fd, uint32_t req_w, uint32_t req_h, uint32_t pixfmt, v4l2_format& out_fmt) {
//     std::memset(&out_fmt, 0, sizeof(out_fmt));
//     out_fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//     out_fmt.fmt.pix.width = req_w;
//     out_fmt.fmt.pix.height = req_h;
//     out_fmt.fmt.pix.pixelformat = pixfmt;
//     out_fmt.fmt.pix.field = V4L2_FIELD_NONE;

//     if (xioctl(fd, VIDIOC_S_FMT, &out_fmt) < 0) {
//         std::cerr << "VIDIOC_S_FMT reset failed: " << std::strerror(errno) << std::endl;
//         return false;
//     }

//     struct v4l2_selection sel {};
//     sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//     sel.target = V4L2_SEL_TGT_CROP;
//     sel.flags = V4L2_SEL_FLAG_LE | V4L2_SEL_FLAG_GE;
//     sel.r.left = 0;
//     sel.r.top = 0;
//     sel.r.width = out_fmt.fmt.pix.width;
//     sel.r.height = out_fmt.fmt.pix.height;
//     xioctl(fd, VIDIOC_S_SELECTION, &sel); // 不支援時可忽略

//     return true;
// }



// int main() {
//     const char* dev_name = "/dev/video0";
//     const int frame_count = 10;

//     const int roi_w = 640;
//     const int roi_h = 480;

//     // 1. 開啟 V4L2 裝置
//     int fd = open(dev_name, O_RDWR);
//     if (fd < 0) {
//         std::cerr << "Failed to open " << dev_name << ": " << std::strerror(errno) << std::endl;
//         return -1;
//     }

//     // 2. 設定 RG10 格式
//     v4l2_format fmt{};
//     if (!resetV4l2FullFrame(fd, 1280, 960, V4L2_PIX_FMT_SRGGB10, fmt)) {
//         close(fd);
//         return -1;
//     }

//     const int width = static_cast<int>(fmt.fmt.pix.width);
//     const int height = static_cast<int>(fmt.fmt.pix.height);
//     const int bytesperline = static_cast<int>(fmt.fmt.pix.bytesperline);
//     std::cout << "V4L2 fmt: " << width << "x" << height
//             << ", bytesperline=" << bytesperline << std::endl;

//     // 若 roi_w / roi_h 原本設得比 1280x960 大或等大，務必限制在 width / height 內
//     int safe_roi_w = (std::min)(roi_w, width) & ~1;
//     int safe_roi_h = (std::min)(roi_h, height) & ~1;


//     // 3. 申請 MMAP 緩衝區
//     v4l2_requestbuffers req{};
//     req.count = 4;
//     req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//     req.memory = V4L2_MEMORY_MMAP;
//     if (xioctl(fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
//         std::cerr << "VIDIOC_REQBUFS failed: " << std::strerror(errno) << std::endl;
//         close(fd);
//         return -1;
//     }

//     std::vector<V4l2Buffer> buffers(req.count);
//     for (unsigned int i = 0; i < req.count; ++i) {
//         v4l2_buffer buf{};
//         buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//         buf.memory = V4L2_MEMORY_MMAP;
//         buf.index = i;
//         if (xioctl(fd, VIDIOC_QUERYBUF, &buf) < 0) {
//             std::cerr << "VIDIOC_QUERYBUF failed: " << std::strerror(errno) << std::endl;
//             return -1;
//         }
//         buffers[i].length = buf.length;
//         buffers[i].start = mmap(
//             nullptr,
//             buf.length,
//             PROT_READ | PROT_WRITE,
//             MAP_SHARED,
//             fd,
//             buf.m.offset
//         );
//         if (buffers[i].start == MAP_FAILED) {
//             std::cerr << "mmap failed: " << std::strerror(errno) << std::endl;
//             return -1;
//         }
//     }

//     // 4. 排入緩衝區並啟動串流
//     for (unsigned int i = 0; i < buffers.size(); ++i) {
//         v4l2_buffer buf{};
//         buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//         buf.memory = V4L2_MEMORY_MMAP;
//         buf.index = i;
//         if (xioctl(fd, VIDIOC_QBUF, &buf) < 0) {
//             std::cerr << "Initial VIDIOC_QBUF failed: " << std::strerror(errno) << std::endl;
//             return -1;
//         }
//     }

//     v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//     if (xioctl(fd, VIDIOC_STREAMON, &type) < 0) {
//         std::cerr << "VIDIOC_STREAMON failed: " << std::strerror(errno) << std::endl;
//         return -1;
//     }

//     // 5. 建立 ISP Context 與參數（先關閉耗時的 DoDenoise 測純串流，穩定後再打開比對耗時）
//     ISP_Context* ctx = ISP_Create();
//     if (ctx == nullptr) {
//         std::cerr << "ISP_Create returned nullptr" << std::endl;
//         return -1;
//     }

//     ISP_SetParamBool(ctx, "DoWhiteBlackLevel", true);
//     ISP_SetParamBool(ctx, "DoAWB", false);
//     ISP_SetParamBool(ctx, "DoDenoise", false);
//     ISP_SetParamBool(ctx, "DoNormalize", true);
//     ISP_SetParamBool(ctx, "DoDemosaic", true);
//     ISP_SetParamBool(ctx, "DoCCM", false);
//     ISP_SetParamBool(ctx, "DoGamma", false);
//     ISP_SetParamBool(ctx, "DoSharpen", false);

//     // 3. 設定 AWB 與 Denoise 為 Default（1）
//     ISP_SetParamAWB(ctx, static_cast<ISP_AWB_Method>(1));
//     ISP_SetParamDenoise(ctx, static_cast<ISP_Denoise_Method>(1));

//     const int black = 57;
//     const int white = 1023; // 因為 rg10ToFloat32 已歸一化到 [0.0, 1.0]；若改傳未歸一化數值則需同步調整
//     const char* modelPath = "../model_raw.onnx";

//     float cam_mul[3] = {1.0f, 1.0f, 1.0f};
//     std::vector<float> ccm_buf = {
//         1.4f, -0.2f, -0.2f,
//         -0.2f, 1.4f, -0.2f,
//         -0.2f, -0.2f,  1.4f
//     };
//     ISP_Mat ccm{};
//     ccm.data = reinterpret_cast<unsigned char*>(ccm_buf.data());
//     ccm.rows = 3;
//     ccm.cols = 3;
//     ccm.channels = 1;
//     ccm.type = CV_32F;
//     ccm.step = 3 * static_cast<int>(sizeof(float));



//     // 6. 串流擷取 + ISP_Measure 迴圈
//     while (true) {
//         v4l2_buffer buf{};
//         buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
//         buf.memory = V4L2_MEMORY_MMAP;

//         if (xioctl(fd, VIDIOC_DQBUF, &buf) < 0) {
//             std::cerr << "VIDIOC_DQBUF failed: " << std::strerror(errno) << std::endl;
//             break;
//         }


//         const auto* src = static_cast<const uint8_t*>(buffers[buf.index].start);
//         cv::Mat raw_roi_32f = rg10CropCenterToFloat32(
//             src,
//             width,
//             height,
//             bytesperline,
//             safe_roi_w,
//             safe_roi_h
//         );

//         if (xioctl(
//             fd, VIDIOC_QBUF, &buf) < 0) {
//             std::cerr << "VIDIOC_QBUF failed: " << std::strerror(errno) << std::endl;
//             break;
//         }

//         ISP_Mat raw{};
//         raw.data     = raw_roi_32f.data;
//         raw.rows     = raw_roi_32f.rows;
//         raw.cols     = raw_roi_32f.cols;
//         raw.channels = 1;
//         raw.type     = CV_32F;
//         raw.step     = static_cast<int>(raw_roi_32f.step);

//         ISP_Mat out_bgr32{};
//         ISP_ErrCode err = ISP_Measure(
//             ctx, &raw, &out_bgr32,
//             raw_roi_32f.cols, raw_roi_32f.rows, black, white, 0.6,
//             cam_mul, &ccm, modelPath
//         );


//         if (err == 0 && out_bgr32.data != nullptr) {
//             // 1. 先看送進 ISP 前的 RAW ROI 數值分佈（0..1023 尺度）
//             double r_min = 0.0, r_max = 0.0;
//             cv::minMaxLoc(raw_roi_32f, &r_min, &r_max);
//             cv::Scalar r_mean = cv::mean(raw_roi_32f);

//             cv::Mat img(
//                 out_bgr32.rows,
//                 out_bgr32.cols,
//                 out_bgr32.type,
//                 out_bgr32.data,
//                 static_cast<size_t>(out_bgr32.step)
//             );

//             // 2. 看 ISP 輸出畫面各通道均值（BGR 順序）
//             cv::Scalar out_mean = cv::mean(img);

//             // 3. 畫面偏灰/偏暗時，可先乘上倍率測試是不是曝光或 Gamma 偏低（正常時設 1.0f）
//             const float vis_gain = 1.0f;
//             cv::Mat show_img = (vis_gain != 1.0f) ? (img * vis_gain) : img;

//             cv::imshow("ISP Live ROI", show_img);
//             int key = cv::waitKey(1);

//             free_isp_mat_data(&out_bgr32);


//             // cv::imwrite("debug_out.png", img);


//             if (key == 'q' || key == 27) {
//                 break;
//             }
//         }

//         free_isp_mat_data(&out_bgr32);
//     }

//     // 7. 停止串流與釋放資源
//     xioctl(fd, VIDIOC_STREAMOFF, &type);
//     for (auto& b : buffers) {
//         if (b.start != nullptr && b.start != MAP_FAILED) {
//             munmap(b.start, b.length);
//         }
//     }
//     ISP_Destroy(ctx);
//     close(fd);
//     return 0;
// }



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
