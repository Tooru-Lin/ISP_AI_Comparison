#include <iostream>
#include <chrono>
#include <thread>
#include <opencv2/opencv.hpp>
#include "CamController.hpp" // 假設你的 C++ 類別標頭檔在此

int main() {
    std::cout << "[Info] Initializing CamController..." << std::endl;
    
    CamController cam;

    // 初始化相機（這裡以預設裝置 0 或 GStreamer 管線為例）
    // 若在 Jetson 上測試 nvarguscamerasrc，可在 CamController 內部實作對應的 pipeline 字串
    if (!cam.init(0)) {
        std::cerr << "[Error] Failed to initialize camera!" << std::endl;
        return -1;
    }

    std::cout << "[Info] Starting camera stream..." << std::endl;
    if (!cam.startStream()) {
        std::cerr << "[Error] Failed to start stream thread!" << std::endl;
        return -1;
    }

    cv::Mat frame;
    int frameCount = 0;
    auto startTime = std::chrono::steady_clock::now();

    // 連續抓取
    while (true) {
        if (cam.getLatestFrame(frame)) {
            frameCount++;
            std::cout << "[Success] Captured frame #" << frameCount 
                    << " | Resolution: " << frame.cols << "x" << frame.rows 
                    << " | Channels: " << frame.channels() << std::endl;

            // 若要在有桌面環境的電腦上預覽：
            // cv::imshow("Camera Stream Test", frame);
        } else {
            // 緩衝區尚無新畫面時稍作等待，避免 CPU 100% 滿載
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        // 統一由這裡控制視窗更新與 ESC 離開（參數設 1 ms）
        // char key = static_cast<char>(cv::waitKey(1));
        // if (key == 27) { // 27 代表 ESC 鍵
        //     std::cout << "[Info] ESC pressed. Stopping stream..." << std::endl;
        //     break;
        // }
    }

    auto endTime = std::chrono::steady_clock::now();
    std::chrono::duration<double> elapsed = endTime - startTime;
    std::cout << "[Info] Test finished. Captured " << frameCount 
              << " frames in " << elapsed.count() << " seconds (" 
              << frameCount / elapsed.count() << " FPS)." << std::endl;

    std::cout << "[Info] Stopping stream and cleaning up..." << std::endl;
    cam.stopStream();

    return 0;
}