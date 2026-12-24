#include "isp_gpu_kernels.cuh"
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#if defined(ENABLE_TENSORRT)
#include <NvInfer.h>
#endif
namespace {
#if defined(ENABLE_TENSORRT)
    struct TrtGpuCache {
        std::mutex mtx;
        std::string loaded_path;

        TrtLogger logger; // 沿用現有 TrtLogger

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
            std::cerr << "[AI Denoise TRT GPU] 無法開啟 engine: " << modelPath << std::endl;
            return false;
        }

        const std::streamsize sz = ifs.tellg();
        if (sz <= 0) return false;
        ifs.seekg(0, std::ios::beg);

        std::vector<char> blob(static_cast<size_t>(sz));
        if (!ifs.read(blob.data(), sz)) {
            std::cerr << "[AI Denoise TRT GPU] 讀取 engine 失敗" << std::endl;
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
    if (!d_raw_in || !d_raw_out || width <= 0 || height <= 0 || modelPath.empty()) return false;
    if ((width % 2) != 0 || (height % 2) != 0) return false;

    static TrtGpuCache cache;
    std::lock_guard<std::mutex> lock(cache.mtx);

    if (!ensure_trt_loaded(cache, modelPath)) {
        return false;
    }

    const int h2 = height / 2;
    const int w2 = width / 2;
    const size_t elems_4ch = static_cast<size_t>(4) * h2 * w2;

    if (cache.cap_elems < elems_4ch) {
        if (cache.d_in_nchw) cudaFree(cache.d_in_nchw);
        if (cache.d_out_nchw) cudaFree(cache.d_out_nchw);
        cache.d_in_nchw = nullptr;
        cache.d_out_nchw = nullptr;
        cache.cap_elems = 0;

        if (cudaMalloc(&cache.d_in_nchw, elems_4ch * sizeof(float)) != cudaSuccess) return false;
        if (cudaMalloc(&cache.d_out_nchw, elems_4ch * sizeof(float)) != cudaSuccess) return false;
        cache.cap_elems = elems_4ch;
    }

    launch_pack_bayer_rggb_to_nchw_gamma_cuda(d_raw_in, cache.d_in_nchw, width, height, 2.2f, stream);

    nvinfer1::Dims in_dims{ 4, {1, 4, h2, w2} };
    if (!cache.exec_ctx->setInputShape(cache.input_name.c_str(), in_dims)) return false;
    if (!cache.exec_ctx->setTensorAddress(cache.input_name.c_str(), cache.d_in_nchw)) return false;
    if (!cache.exec_ctx->setTensorAddress(cache.output_name.c_str(), cache.d_out_nchw)) return false;

    if (!cache.exec_ctx->enqueueV3(stream)) return false;

    launch_unpack_nchw_to_bayer_rggb_gamma_cuda(cache.d_out_nchw, d_raw_out, width, height, 1.0f / 2.2f, stream);

    return cudaGetLastError() == cudaSuccess;
#endif
}