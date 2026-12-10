#pragma once
#include <opencv2/opencv.hpp>
#include <thread>
#include <mutex>
#include <atomic>

class CamController {
private:
    cv::VideoCapture cap;
    std::thread streamThread;
    std::atomic<bool> isStreaming{false};
    
    cv::Mat latestFrame;
    std::mutex frameMutex;

    void streamLoop(); // 內部執行緒函數宣告

public:
    CamController();
    ~CamController();

    bool init(int deviceID = 0);
    bool startStream();
    void stopStream();
    bool getLatestFrame(cv::Mat& outputFrame);
};