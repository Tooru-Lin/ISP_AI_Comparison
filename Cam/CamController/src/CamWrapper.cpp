#ifdef _WIN32
    #define EXPORT __declspec(dllexport)
#else
    #define EXPORT __attribute__((visibility("default")))
#endif

#include "CamController.hpp" // 上述的類別

extern "C" {
    // 建立控制器實例，回傳指標作為 Handle
    EXPORT void* Cam_Create() {
        return new CamController();
    }

    EXPORT int Cam_Init(void* handle, int deviceID) {
        if (!handle) return 0;
        return static_cast<CamController*>(handle)->init(deviceID) ? 1 : 0;
    }

    EXPORT int Cam_StartStream(void* handle) {
        if (!handle) return 0;
        return static_cast<CamController*>(handle)->startStream() ? 1 : 0;
    }

    // 取得最新一幀影像（將指標指向外部傳入的記憶體緩衝區）
    EXPORT int Cam_GetLatestFrameData(void* handle, unsigned char* pBuffer, int* width, int* height) {
        if (!handle) return 0;
        CamController* cam = static_cast<CamController*>(handle);
        cv::Mat frame;
        if (cam->getLatestFrame(frame)) {
            *width = frame.cols;
            *height = frame.rows;
            // 複製像素資料到 C# / 外部傳入的 unmanaged memory
            int size = frame.total() * frame.elemSize();
            std::memcpy(pBuffer, frame.data, size);
            return 1;
        }
        return 0;
    }

    EXPORT void Cam_StopAndDestroy(void* handle) {
        if (handle) {
            CamController* cam = static_cast<CamController*>(handle);
            cam->stopStream();
            delete cam;
        }
    }
}