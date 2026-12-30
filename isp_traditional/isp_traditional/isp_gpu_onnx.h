#pragma once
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

    // �� pimpl �� void* �קK�� onnxruntime_cxx_api.h ���|��Ҧ����Y��
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ��Ҳզ@�Ϊ���Ҧs���I�]ISP.cpp �P isp_gpu_onnx.cpp �����o���^
OnnxDenoiseRunner& get_shared_onnx_denoise_runner();

void release_onnx_denoise_cuda_cache();

void apply_gamma_cv(cv::Mat& img, float gamma_val);

void unpack_nchw_to_bayer(const float* nchw, int h2, int w2, cv::Mat& raw);