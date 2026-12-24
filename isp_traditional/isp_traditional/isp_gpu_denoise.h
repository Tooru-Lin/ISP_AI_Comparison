#pragma once
#include "isp_gpu_onnx.h"
#include <cuda_runtime.h>
#include <string>

#ifdef __cplusplus
extern "C" {
#endif

    // TensorRT GPU 推論（內部快取 engine 與 NCHW 緩衝區，零 H2D/D2H）
    bool run_trt_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        const std::string& modelPath,
        cudaStream_t stream);

    // ONNX Runtime GPU 推論（若尚無純裝置端 IO Binding，實作內可橋接 host 再寫回 d_raw_out）
    bool run_onnx_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        const std::string& modelPath,
        cudaStream_t stream);

    // Bilateral GPU 去雜訊（可接 CUDA bilateral kernel；若未實作則由實作檔決定是否退回 host）
    bool run_bilateral_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        cudaStream_t stream);

#ifdef __cplusplus
} // extern "C"
#endif