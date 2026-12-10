#include "CamController.hpp"
#include <chrono>

// 建構子
CamController::CamController() = default;

// 解構子
CamController::~CamController() {
    stopStream();
}

// 內部執行緒迴圈實作（注意前面的 CamController::）
void CamController::streamLoop() {
    cv::Mat tempFrame;
    while (isStreaming) {
        if (cap.isOpened() && cap.read(tempFrame)) {
            
            std::lock_guard<std::mutex> lock(frameMutex);
            tempFrame.clone().copyTo(latestFrame);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

bool CamController::init(int deviceID) {
    // 結合 sensor-mode=2、NV12 硬體格式與防阻塞 appsink 的最終版管線
    std::string pipeline = 
        "nvarguscamerasrc sensor-id=" + std::to_string(deviceID) + " sensor-mode=2 ! "
        "video/x-raw(memory:NVMM), width=(int)1920, height=(int)1080, framerate= (fraction)30/1, format=NV12 ! "
        "nvvidconv ! "
        "video/x-raw, format=(string)BGRx ! "
        "videoconvert ! "
        "video/x-raw, format=(string)BGR ! "
        "appsink drop=true sync=false";

    if (!cap.open(pipeline, cv::CAP_GSTREAMER)) {
        std::cerr << "[Error] Failed to open Jetson CSI camera via GStreamer!" << std::endl;
        return false;
    }

    std::cout << "[Info] Successfully opened Jetson CSI camera with final pipeline!" << std::endl;
    return true;
}

bool CamController::startStream() {
    if (isStreaming) return true;
    if (!cap.isOpened()) return false;

    isStreaming = true;
    streamThread = std::thread(&CamController::streamLoop, this);
    return true;
}

void CamController::stopStream() {
    if (!isStreaming) return;
    isStreaming = false;
    if (streamThread.joinable()) {
        streamThread.join();
    }
    if (cap.isOpened()) {
        cap.release();
    }
}

bool CamController::getLatestFrame(cv::Mat& outputFrame) {
    std::lock_guard<std::mutex> lock(frameMutex);
    if (latestFrame.empty()) return false;
    latestFrame.copyTo(outputFrame);
    return true;
}