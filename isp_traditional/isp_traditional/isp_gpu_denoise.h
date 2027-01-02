#pragma once
#include "isp_gpu_onnx.h"
#include <cuda_runtime.h>
#include <string>

#ifdef __cplusplus
extern "C" {
#endif

    // TensorRT GPU ���ס]�����֨� engine �P NCHW �w�İϡA�s H2D/D2H�^
    bool run_trt_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        const std::string& modelPath,
        cudaStream_t stream);

    // ONNX Runtime GPU ���ס]�Y�|�L�¸˸m�� IO Binding�A��@���i���� host �A�g�^ d_raw_out�^
    bool run_onnx_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        const std::string& modelPath,
        cudaStream_t stream);

    // Bilateral GPU �h���T�]�i�� CUDA bilateral kernel�F�Y����@�h�ѹ�@�ɨM�w�O�_�h�^ host�^
    bool run_bilateral_denoise_cuda(
        const float* d_raw_in,
        float* d_raw_out,
        int width,
        int height,
        cudaStream_t stream,
        int radius = 3,
        float sigma_color = 0.15f,
        float sigma_space = 4.0f);

#ifdef __cplusplus
} // extern "C"
#endif