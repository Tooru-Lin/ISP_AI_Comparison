#pragma once
#include <cstdint>
#include <string>
#include <opencv2/opencv.hpp>

struct V4l2CaptureHandle;

V4l2CaptureHandle* v4l2_capture_open(
    const std::string& dev_name,
    uint32_t req_w,
    uint32_t req_h,
    uint32_t pixfmt,
    int buffer_count = 4
);

// 擷取一幀並裁切中心 ROI 轉成 CV_32FC1；成功回傳 true
bool v4l2_capture_grab_roi_f32(
    V4l2CaptureHandle* cap,
    int roi_w,
    int roi_h,
    cv::Mat& out_roi_32f
);

void v4l2_capture_close(V4l2CaptureHandle* cap);



// #pragma once
// #include <opencv2/opencv.hpp>
// #include <thread>
// #include <mutex>
// #include <atomic>

// class CamController {
// private:
//     cv::VideoCapture cap;
//     std::thread streamThread;
//     std::atomic<bool> isStreaming{false};
    
//     cv::Mat latestFrame;
//     std::mutex frameMutex;

//     void streamLoop(); // 內部執行緒函數宣告

// public:
//     CamController();
//     ~CamController();

//     bool init(int deviceID = 0);
//     bool startStream();
//     void stopStream();
//     bool getLatestFrame(cv::Mat& outputFrame);
// };