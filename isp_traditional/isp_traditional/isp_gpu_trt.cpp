#include "isp_gpu_kernels.cuh"
#include "isp_gpu_denoise.h"
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#if defined(ENABLE_TENSORRT)
#include <NvInfer.h>
#include <cuda_runtime_api.h>
#endif
namespace {
#if defined(ENABLE_TENSORRT)

    class TrtGpuLogger : public nvinfer1::ILogger {
    public:
        void log(Severity severity, const char* msg) noexcept override {
            if (severity <= Severity::kWARNING) {
                std::cerr << "[TRT] " << msg << std::endl;
            }
        }
    };
        
    struct TrtGpuCache {
        std::mutex mtx;
        std::string loaded_path;
        TrtGpuLogger logger; // �u�β{�� TrtLogger

        std::unique_ptr<nvinfer1::IRuntime> runtime;
        std::unique_ptr<nvinfer1::ICudaEngine> engine;
        std::unique_ptr<nvinfer1::IExecutionContext> exec_ctx;

        std::string input_name;
        std::string output_name;

        float* d_in_nchw = nullptr;
        float* d_out_nchw = nullptr;
        size_t cap_elems = 0;

        ~TrtGpuCache() {
            if (d_in_nchw) cudaFree(d_in_nchw);
            if (d_out_nchw) cudaFree(d_out_nchw);
        }
    };

    bool ensure_trt_loaded(TrtGpuCache& cache, const std::string& modelPath) {
        if (cache.exec_ctx && cache.loaded_path == modelPath) {
            return true;
        }

        std::ifstream ifs(modelPath, std::ios::binary | std::ios::ate);
        if (!ifs.is_open()) {
            std::cerr << "[AI Denoise TRT GPU] �L�k�}�� engine: " << modelPath << std::endl;
            return false;
        }

        const std::streamsize sz = ifs.tellg();
        if (sz <= 0) return false;
        ifs.seekg(0, std::ios::beg);

        std::vector<char> blob(static_cast<size_t>(sz));
        if (!ifs.read(blob.data(), sz)) {
            std::cerr << "[AI Denoise TRT GPU] Ū�� engine ����" << std::endl;
            return false;
        }

        auto runtime = std::unique_ptr<nvinfer1::IRuntime>(nvinfer1::createInferRuntime(cache.logger));
        if (!runtime) return false;

        auto engine = std::unique_ptr<nvinfer1::ICudaEngine>(
            runtime->deserializeCudaEngine(blob.data(), blob.size()));
        if (!engine) return false;

        auto exec_ctx = std::unique_ptr<nvinfer1::IExecutionContext>(engine->createExecutionContext());
        if (!exec_ctx) return false;

        std::string in_name, out_name;
        for (int i = 0; i < engine->getNbIOTensors(); ++i) {
            const char* name = engine->getIOTensorName(i);
            const auto mode = engine->getTensorIOMode(name);
            if (mode == nvinfer1::TensorIOMode::kINPUT && in_name.empty()) in_name = name;
            else if (mode == nvinfer1::TensorIOMode::kOUTPUT && out_name.empty()) out_name = name;
        }
        if (in_name.empty() || out_name.empty()) return false;

        cache.runtime = std::move(runtime);
        cache.engine = std::move(engine);
        cache.exec_ctx = std::move(exec_ctx);
        cache.input_name = std::move(in_name);
        cache.output_name = std::move(out_name);
        cache.loaded_path = modelPath;
        return true;
    }
#endif
} // namespace

bool run_trt_denoise_cuda(
    const float* d_raw_in,
    float* d_raw_out,
    int width,
    int height,
    const std::string& modelPath,
    cudaStream_t stream)
{
#if !defined(ENABLE_TENSORRT) && !defined(ENABLE_TRT)
    (void)d_raw_in; (void)d_raw_out; (void)width; (void)height; (void)modelPath; (void)stream;
    return false;
#else
    auto log_err = [&](const char* stage, const char* detail = "") {
        std::cerr << "[TRT Denoise][ERR] " << stage
                  << " | model=" << modelPath
                  << " | size=" << width << "x" << height
                  << " | stream=" << static_cast<const void*>(stream);
        if (detail && detail[0] != '\0') {
            std::cerr << " | " << detail;
        }
        std::cerr << std::endl;
    };

    if (!d_raw_in || !d_raw_out || width <= 0 || height <= 0 || modelPath.empty()) {
        log_err("Invalid args");
        return false;
    }
    if ((width % 2) != 0 || (height % 2) != 0) {
        log_err("Odd dimensions (Bayer 4ch requires even W/H)");
        return false;
    }

    static TrtGpuCache cache;
    std::lock_guard<std::mutex> lock(cache.mtx);

    if (!ensure_trt_loaded(cache, modelPath)) {
        log_err("ensure_trt_loaded failed");
        return false;
    }

    const int h2 = height / 2;
    const int w2 = width / 2;
    const size_t elems_4ch = static_cast<size_t>(4) * h2 * w2;

    if (cache.cap_elems < elems_4ch) {
        if (cache.d_in_nchw) { cudaFree(cache.d_in_nchw); cache.d_in_nchw = nullptr; }
        if (cache.d_out_nchw) { cudaFree(cache.d_out_nchw); cache.d_out_nchw = nullptr; }
        cache.cap_elems = 0;

        cudaError_t err_in = cudaMalloc(&cache.d_in_nchw, elems_4ch * sizeof(float));
        if (err_in != cudaSuccess) {
            log_err("cudaMalloc d_in_nchw failed", cudaGetErrorString(err_in));
            return false;
        }

        cudaError_t err_out = cudaMalloc(&cache.d_out_nchw, elems_4ch * sizeof(float));
        if (err_out != cudaSuccess) {
            log_err("cudaMalloc d_out_nchw failed", cudaGetErrorString(err_out));
            cudaFree(cache.d_in_nchw);
            cache.d_in_nchw = nullptr;
            return false;
        }
        cache.cap_elems = elems_4ch;
    }

    if (!cache.exec_ctx) {
        log_err("exec_ctx is null");
        return false;
    }

    nvinfer1::Dims in_dims{ 4, {1, 4, h2, w2} };
    if (!cache.exec_ctx->setInputShape(cache.input_name.c_str(), in_dims)) {
        std::string info = "input_name=" + cache.input_name + " dims=[1,4," + std::to_string(h2) + "," + std::to_string(w2) + "]";
        log_err("setInputShape failed", info.c_str());
        return false;
    }
    if (!cache.exec_ctx->setTensorAddress(cache.input_name.c_str(), cache.d_in_nchw)) {
        std::string info = "input_name=" + cache.input_name + " ptr=" + std::to_string(reinterpret_cast<uintptr_t>(cache.d_in_nchw));
        log_err("setTensorAddress(input) failed", info.c_str());
        return false;
    }
    if (!cache.exec_ctx->setTensorAddress(cache.output_name.c_str(), cache.d_out_nchw)) {
        std::string info = "output_name=" + cache.output_name + " ptr=" + std::to_string(reinterpret_cast<uintptr_t>(cache.d_out_nchw));
        log_err("setTensorAddress(output) failed", info.c_str());
        return false;
    }

    // 清掉先前殘留的 CUDA 錯誤狀態（避免干擾 enqueueV3 診斷）
    (void)cudaGetLastError();

    // 1. Pack: Bayer RGGB (1xHxW) -> NCHW 4ch (1x4xH/2xW/2)
    isp_gpu::launch_pack_bayer_rggb_to_nchw_gamma_cuda(d_raw_in, cache.d_in_nchw, width, height, 2.2f, stream);
    cudaError_t pack_err = cudaGetLastError();
    if (pack_err != cudaSuccess) {
        log_err("launch_pack_bayer_rggb_to_nchw_gamma_cuda failed", cudaGetErrorString(pack_err));
        return false;
    }

    // 2. TensorRT 推論
    if (!cache.exec_ctx->enqueueV3(stream)) {
        cudaError_t last_err = cudaGetLastError();
        const char* detail = (last_err != cudaSuccess)
            ? cudaGetErrorString(last_err)
            : "enqueueV3 returned false";
        log_err("enqueueV3 failed", detail);
        return false;
    }

    // 3. Unpack: NCHW 4ch (1x4xH/2xW/2) -> Bayer RGGB (1xHxW)
    isp_gpu::launch_unpack_nchw_to_bayer_rggb_gamma_cuda(cache.d_out_nchw, d_raw_out, width, height, 2.2f, stream);
    cudaError_t unpack_err = cudaGetLastError();
    if (unpack_err != cudaSuccess) {
        log_err("launch_unpack_nchw_to_bayer_rggb_gamma_cuda failed", cudaGetErrorString(unpack_err));
        return false;
    }

    cudaError_t post_err = cudaGetLastError();
    if (post_err != cudaSuccess) {
        log_err("post_enqueue cudaGetLastError", cudaGetErrorString(post_err));
        return false;
    }

    return true;
#endif
}