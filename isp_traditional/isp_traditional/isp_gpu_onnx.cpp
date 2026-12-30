#include "isp_gpu_onnx.h"
#include "isp_gpu_denoise.h"
#include <onnxruntime_cxx_api.h>
#include <cuda_runtime.h>
#include <opencv2/imgproc.hpp>
#include <fstream>
#include <iostream>
#include <vector>


struct OnnxDenoiseRunner::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
};

OnnxDenoiseRunner& get_shared_onnx_denoise_runner() {
    static OnnxDenoiseRunner runner;
    return runner;
}

OnnxDenoiseRunner::~OnnxDenoiseRunner() {
    reset();
}

void OnnxDenoiseRunner::reset() {
    std::lock_guard<std::mutex> lock(mtx_);
    impl_.reset();
    model_path_.clear();
    input_name_.clear();
    output_name_.clear();
}

bool OnnxDenoiseRunner::load(const std::string& modelPath) {
    std::lock_guard<std::mutex> lock(mtx_);
    try {
        if (modelPath.empty()) {
            return false;
        }

        if (impl_ && impl_->session && model_path_ == modelPath) {
            return true;
        }

        auto next_impl = std::make_unique<Impl>();

        // 1. Lazy-initialize Ort::Env only once.
        if (!next_impl->env) {
            next_impl->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "AIDemosaic");
        }

        // 2. Configure SessionOptions.
        Ort::SessionOptions session_options;
        session_options.SetIntraOpNumThreads(2);
        session_options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

        // 3. Try CUDA ExecutionProvider; fall back to CPU on failure.
        bool is_cuda_enabled = false;
        try {
            OrtCUDAProviderOptions cuda_options;
            cuda_options.device_id = 0;

            session_options.AppendExecutionProvider_CUDA(cuda_options);
            is_cuda_enabled = true;
            std::cout << "[ONNX Denoise] Appended CUDA ExecutionProvider." << std::endl;
        }
        catch (const Ort::Exception& e) {
            std::cerr << "[ONNX Denoise] CUDA provider failed (Ort::Exception): " << e.what() << std::endl;
            std::cerr << "[ONNX Denoise] Falling back to CPU execution." << std::endl;
            is_cuda_enabled = false;
        }

        std::ifstream model_file(modelPath, std::ios::binary | std::ios::ate);
        if (!model_file.is_open()) {
            std::cerr << "[AI Demosaic] Failed to open model file: " << modelPath << std::endl;
            return false;
        }

        std::streamsize model_size = model_file.tellg();
        if (model_size <= 0) {
            std::cerr << "[AI Demosaic] Invalid model file size: " << modelPath << std::endl;
            return false;
        }
        model_file.seekg(0, std::ios::beg);

        std::vector<char> model_buffer(static_cast<size_t>(model_size));
        if (!model_file.read(model_buffer.data(), model_size)) {
            std::cerr << "[AI Demosaic] Failed to read model content" << std::endl;
            return false;
        }
        model_file.close();

        // 5. Create session from memory buffer.
        next_impl->session = std::make_unique<Ort::Session>(
            *next_impl->env,
            model_buffer.data(),
            static_cast<size_t>(model_size),
            session_options
        );

        // 6. Resolve input/output node names.
        Ort::AllocatorWithDefaultOptions allocator;
        auto input_name_ptr = next_impl->session->GetInputNameAllocated(0, allocator);
        auto output_name_ptr = next_impl->session->GetOutputNameAllocated(0, allocator);

        input_name_ = input_name_ptr.get();
        output_name_ = output_name_ptr.get();
        model_path_ = modelPath;
        impl_ = std::move(next_impl);
        return true;
    }
    catch (const std::exception& e) {
        std::cerr << "[AI Demosaic] Model loading failed: " << e.what() << std::endl;
        return false;
    }
}

bool OnnxDenoiseRunner::run(cv::Mat& raw) {
    std::lock_guard<std::mutex> lock(mtx_);
    try {
        if (raw.empty()) return false;
        if (!impl_ || !impl_->session) {
            std::cerr << "aiDenoise: ONNX Session not initialized! Please call load/setAiDenoiseModel first." << std::endl;
            return false;
        }

        // 1. ���Τ@�ন [0, 1] �� CV_32F�A�A�� forward gamma �Զ}�t��
        cv::Mat inputMat;
        double restore_scale = 1.0;
        int orig_type = raw.type();

        if (orig_type == CV_32F) {
            inputMat = raw.clone();
        }
        else if (orig_type == CV_16U) {
            raw.convertTo(inputMat, CV_32F, 1.0 / 65535.0);
            restore_scale = 65535.0;
        }
        else if (orig_type == CV_8U) {
            raw.convertTo(inputMat, CV_32F, 1.0 / 255.0);
            restore_scale = 255.0;
        }
        else {
            return false;
        }

        const float kGamma = 2.2f;
        apply_gamma_cv(inputMat, 1.0f / kGamma);

        // std::cerr << "aiDenoise: inputMat size = " << inputMat.cols << "x" << inputMat.rows
        //     << ", channels = " << inputMat.channels() << ", type = " << inputMat.type() << std::endl;

        cv::Mat modelInput;
        if (inputMat.channels() == 1) {
            int H = inputMat.rows;
            int W = inputMat.cols;

            if ((H % 2) != 0 || (W % 2) != 0) {
                std::cerr << "aiDenoise: Bayer raw dimensions must be even. H=" << H << " W=" << W << std::endl;
                return false;
            }

            int h2 = H / 2;
            int w2 = W / 2;

            cv::Mat chR(h2, w2, CV_32F);
            cv::Mat chG1(h2, w2, CV_32F);
            cv::Mat chG2(h2, w2, CV_32F);
            cv::Mat chB(h2, w2, CV_32F);

            for (int y = 0; y < h2; ++y) {
                const float* row0 = inputMat.ptr<float>(y * 2);
                const float* row1 = inputMat.ptr<float>(y * 2 + 1);
                float* pR = chR.ptr<float>(y);
                float* pG1 = chG1.ptr<float>(y);
                float* pG2 = chG2.ptr<float>(y);
                float* pB = chB.ptr<float>(y);
                for (int x = 0; x < w2; ++x) {
                    pR[x] = row0[x * 2];
                    pG1[x] = row0[x * 2 + 1];
                    pG2[x] = row1[x * 2];
                    pB[x] = row1[x * 2 + 1];
                }
            }

            std::vector<cv::Mat> raw4ch_vec = { chR, chG1, chG2, chB };
            cv::merge(raw4ch_vec, modelInput);

            // std::cerr << "aiDenoise: assembled raw4ch size = " << modelInput.cols << "x" << modelInput.rows
            //     << ", channels = " << modelInput.channels() << std::endl;
        }
        else {
            modelInput = inputMat;
        }

        int inH = modelInput.rows;
        int inW = modelInput.cols;
        int inC = modelInput.channels();

        std::vector<float> inputTensorValues(static_cast<size_t>(1) * inC * inH * inW);

        std::vector<cv::Mat> inputChannels(inC);
        for (int c = 0; c < inC; ++c) {
            inputChannels[c] = cv::Mat(inH, inW, CV_32F, inputTensorValues.data() + static_cast<size_t>(c) * inH * inW);
        }
        cv::split(modelInput, inputChannels);

        std::vector<int64_t> inputDims = { 1, inC, inH, inW };
        Ort::MemoryInfo memoryInfo = Ort::MemoryInfo::CreateCpu(
            OrtAllocatorType::OrtArenaAllocator, OrtMemType::OrtMemTypeDefault);

        Ort::Value inputTensor = Ort::Value::CreateTensor<float>(
            memoryInfo, inputTensorValues.data(), inputTensorValues.size(),
            inputDims.data(), inputDims.size()
        );

        const char* inputNames[] = { input_name_.c_str() };
        const char* outputNames[] = { output_name_.c_str() };

        std::vector<Ort::Value> outputTensors;
        try {
            outputTensors = impl_->session->Run(
                Ort::RunOptions{ nullptr },
                inputNames, &inputTensor, 1,
                outputNames, 1
            );
        }
        catch (const Ort::Exception& e) {
            std::cerr << "ONNX Runtime inference failed: " << e.what() << std::endl;
            return false;
        }

        if (outputTensors.empty() || !outputTensors[0].IsTensor()) {
            std::cerr << "Invalid output tensor from ONNX Runtime" << std::endl;
            return false;
        }

        auto tensorInfo = outputTensors[0].GetTensorTypeAndShapeInfo();
        std::vector<int64_t> outDims = tensorInfo.GetShape();

        if (outDims.size() != 4) {
            std::cerr << "Unexpected output dimensions from model: " << outDims.size() << std::endl;
            return false;
        }

        int outN = static_cast<int>(outDims[0]);
        int outC = static_cast<int>(outDims[1]);
        int outH = static_cast<int>(outDims[2]);
        int outW = static_cast<int>(outDims[3]);

        if (outN != 1 || outC != 4) {
            std::cerr << "Unexpected model output shape: N=" << outN << ", C=" << outC << std::endl;
            return false;
        }

        float* floatResults = outputTensors[0].GetTensorMutableData<float>();

        cv::Mat unpacked;
        unpack_nchw_to_bayer(floatResults, outH, outW, unpacked);
        // 2. ���ק����� gamma �^�u�ʰ�A�A�̭쥻���O�٭�ث�
        apply_gamma_cv(unpacked, kGamma);

        if (orig_type == CV_32F) {
            raw = unpacked;
        }
        else {
            unpacked.convertTo(raw, orig_type, restore_scale);
        }

        return true;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in OnnxDenoiseRunner::run: " << ex.what() << std::endl;
        return false;
    }
    catch (...) {
        std::cerr << "Unknown exception in OnnxDenoiseRunner::run" << std::endl;
        return false;
    }
}

bool OnnxDenoiseRunner::runWithModel(cv::Mat& raw, const std::string& modelPath) {
    if (!load(modelPath)) return false;
    return run(raw);
}

bool run_onnx_denoise_cuda(
    const float* d_raw_in,
    float* d_raw_out,
    int width,
    int height,
    const std::string& modelPath,
    cudaStream_t stream)
{
    if (!d_raw_in || !d_raw_out || width <= 0 || height <= 0 || modelPath.empty()) {
        return false;
    }
    if ((width % 2) != 0 || (height % 2) != 0) {
        return false;
    }

    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(float);
    cv::Mat host_raw(height, width, CV_32F);

    if (cudaMemcpyAsync(host_raw.data, d_raw_in, bytes, cudaMemcpyDeviceToHost, stream) != cudaSuccess) {
        return false;
    }
    if (cudaStreamSynchronize(stream) != cudaSuccess) {
        return false;
    }

    if (!get_shared_onnx_denoise_runner().runWithModel(host_raw, modelPath)) {
        return false;
    }

    if (!host_raw.isContinuous() || host_raw.rows != height || host_raw.cols != width || host_raw.type() != CV_32F) {
        return false;
    }

    if (cudaMemcpyAsync(d_raw_out, host_raw.data, bytes, cudaMemcpyHostToDevice, stream) != cudaSuccess) {
        return false;
    }

    return cudaGetLastError() == cudaSuccess;
}

void release_onnx_denoise_cuda_cache() {
    get_shared_onnx_denoise_runner().reset();
}

void apply_gamma_cv(cv::Mat& img, float gamma_val) {
    if (img.empty() || gamma_val <= 0.0f) return;

    if (img.depth() == CV_32F) {
        cv::Mat clamped;
        cv::threshold(img, clamped, 0.0, 0.0, cv::THRESH_TOZERO);
        cv::threshold(clamped, clamped, 1.0, 1.0, cv::THRESH_TRUNC);
        cv::pow(clamped, static_cast<double>(gamma_val), img);
    }
    else if (img.depth() == CV_8U) {
        cv::Mat lut(1, 256, CV_8U);
        uchar* p = lut.ptr<uchar>();
        const float inv = 1.0f / 255.0f;
        for (int i = 0; i < 256; ++i) {
            float v = std::pow(i * inv, gamma_val) * 255.0f;
            v = std::clamp(v, 0.0f, 255.0f);
            p[i] = static_cast<uchar>(v + 0.5f);
        }
        cv::LUT(img, lut, img);
    }
    else if (img.depth() == CV_16U) {
        cv::Mat norm32;
        img.convertTo(norm32, CV_32F, 1.0 / 65535.0);
        apply_gamma_cv(norm32, gamma_val);
        norm32.convertTo(img, CV_16U, 65535.0);
    }
}

void unpack_nchw_to_bayer(const float* nchw, int h2, int w2, cv::Mat& raw) {
    if (!nchw || h2 <= 0 || w2 <= 0) return;

    const int H = h2 * 2;
    const int W = w2 * 2;
    const size_t plane = static_cast<size_t>(h2) * static_cast<size_t>(w2);

    const float* chR = nchw;
    const float* chG1 = nchw + plane;
    const float* chG2 = nchw + plane * 2;
    const float* chB = nchw + plane * 3;

    if (raw.rows != H || raw.cols != W || raw.type() != CV_32F) {
        raw.create(H, W, CV_32F);
    }

    for (int y = 0; y < h2; ++y) {
        float* row0 = raw.ptr<float>(y * 2);
        float* row1 = raw.ptr<float>(y * 2 + 1);
        const float* pR = chR + static_cast<size_t>(y) * w2;
        const float* pG1 = chG1 + static_cast<size_t>(y) * w2;
        const float* pG2 = chG2 + static_cast<size_t>(y) * w2;
        const float* pB = chB + static_cast<size_t>(y) * w2;

        for (int x = 0; x < w2; ++x) {
            row0[x * 2] = pR[x];   // (0,0) R
            row0[x * 2 + 1] = pG1[x];  // (0,1) G1
            row1[x * 2] = pG2[x];  // (1,0) G2
            row1[x * 2 + 1] = pB[x];   // (1,1) B
        }
    }
}