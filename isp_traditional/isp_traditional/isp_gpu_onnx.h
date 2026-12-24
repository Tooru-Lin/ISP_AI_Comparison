#pragma once

#include <cuda_runtime.h>
#include <opencv2/core.hpp>
#include <memory>
#include <mutex>
#include <string>

#if defined(ENABLE_ONNXRUNTIME) || defined(ORT_API_MANUAL_INIT) || 1
namespace Ort {
    struct Env;
    struct Session;
}
#endif

class OnnxDenoiseRunner {
public:
    OnnxDenoiseRunner() = default;
    ~OnnxDenoiseRunner();

    OnnxDenoiseRunner(const OnnxDenoiseRunner&) = delete;
    OnnxDenoiseRunner& operator=(const OnnxDenoiseRunner&) = delete;

    bool load(const std::string& modelPath);
    bool run(cv::Mat& raw);
    bool runWithModel(cv::Mat& raw, const std::string& modelPath);
    void reset();

private:
    std::mutex mtx_;
    std::string model_path_;
    std::string input_name_;
    std::string output_name_;

    // 用 pimpl 或 void* 避免把 onnxruntime_cxx_api.h 洩漏到所有標頭檔
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 跨模組共用的單例存取點（ISP.cpp 與 isp_gpu_onnx.cpp 都走這顆）
OnnxDenoiseRunner& get_shared_onnx_denoise_runner();

void release_onnx_denoise_cuda_cache();

void apply_gamma_cv(cv::Mat& img, float gamma_val);

void unpack_nchw_to_bayer(const float* nchw, int h2, int w2, cv::Mat& raw);