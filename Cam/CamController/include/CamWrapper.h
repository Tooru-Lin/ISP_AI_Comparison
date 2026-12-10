#pragma once

#ifdef _WIN32
    #ifdef CAM_EXPORTS
        #define CAM_API __declspec(dllexport)
    #else
        #define CAM_API __declspec(dllimport)
    #endif
#else
    #define CAM_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

    CAM_API void* Cam_Create();
    CAM_API int Cam_Init(void* handle, int deviceID);
    CAM_API int Cam_StartStream(void* handle);
    CAM_API int Cam_GetLatestFrameData(void* handle, unsigned char* pBuffer, int* width, int* height);
    CAM_API void Cam_StopAndDestroy(void* handle);

#ifdef __cplusplus
}
#endif