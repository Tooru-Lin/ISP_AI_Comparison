#include "isp.h"
#if defined(ENABLE_CUDA)

#include "isp_gpu_context.h"
#include <cuda_runtime.h>
#include <cstring>
#include <iostream>
#include <opencv2/opencv.hpp>
#include "isp_gpu_kernels.cuh"
#include "isp_gpu_denoise.h"
#include "isp_types.h"



namespace {

    struct GpuTimingGuard {
        enum Stage : int {
            H2D = 0, WBL, AWB, NORM, DENOISE, DEMOSAIC, CCM_GAMMA, SHARPEN, D2H, COUNT
        };
        using Clock = std::chrono::steady_clock;

        ISP_StageTimingsMs* dst = nullptr;
        ISP_StageTimingsMs* timings = nullptr;
        GpuPipelineEvents* events = nullptr;
        cudaStream_t stream = nullptr;
        Clock::time_point t_start{};
        bool commit = true;
        bool finalized = false;
        bool done[COUNT]{};

        GpuTimingGuard(ISP_StageTimingsMs* out_dst,
            ISP_StageTimingsMs* out_timings,
            GpuPipelineEvents* ev,
            cudaStream_t s,
            Clock::time_point start_tp)
            : dst(out_dst), timings(out_timings), events(ev), stream(s), t_start(start_tp) {
        }

        GpuTimingGuard(const GpuTimingGuard&) = delete;
        GpuTimingGuard& operator=(const GpuTimingGuard&) = delete;

        void mark_done(Stage s) { done[s] = true; }

        // 讓 return 前也能先拿到算好的 timings；若沒手動呼叫，解構子會自動補做
        void finalize() {
            if (finalized) return;
            finalized = true;

            if (timings == nullptr) return;

            if (events != nullptr && events->ok && stream != nullptr) {
                if (cudaStreamSynchronize(stream) == cudaSuccess) {
                    timings->h2d_or_pack += elapsed(events->h2d, done[H2D]);
                    timings->wbl += elapsed(events->wbl, done[WBL]);
                    timings->awb += elapsed(events->awb, done[AWB]);
                    timings->normalize += elapsed(events->normalize, done[NORM]);
                    timings->denoise += elapsed(events->denoise, done[DENOISE]);
                    timings->demosaic += elapsed(events->demosaic, done[DEMOSAIC]);
                    timings->ccm += elapsed(events->ccm_gamma, done[CCM_GAMMA]);
                    timings->sharpen += elapsed(events->sharpen, done[SHARPEN]);
                    timings->d2h_or_convert += elapsed(events->d2h, done[D2H]);
                }
            }

            timings->total_ms =
                std::chrono::duration<double, std::milli>(Clock::now() - t_start).count();

            if (commit && dst != nullptr) {
                *dst = *timings;
            }
        }

        ~GpuTimingGuard() {
            finalize();
        }

    private:
        static float elapsed(const GpuEventPair& p, bool ok_to_read) {
            if (!ok_to_read || !p.start || !p.stop) return 0.0f;
            float ms = 0.0f;
            return (cudaEventElapsedTime(&ms, p.start, p.stop) == cudaSuccess) ? ms : 0.0f;
        }
    };

    void destroy_gpu_context_impl(GpuIspContext& ctx) {
        if (ctx.stream) {
            cudaStreamSynchronize(ctx.stream);
        }

        if (ctx.d_bgr_b) { cudaFree(ctx.d_bgr_b);     ctx.d_bgr_b = nullptr; }
        if (ctx.d_bgr_a) { cudaFree(ctx.d_bgr_a);     ctx.d_bgr_a = nullptr; }
        if (ctx.d_raw_out) { cudaFree(ctx.d_raw_out);   ctx.d_raw_out = nullptr; }
        if (ctx.d_raw_in) { cudaFree(ctx.d_raw_in);    ctx.d_raw_in = nullptr; }

        if (ctx.h_bgr) { cudaFreeHost(ctx.h_bgr);   ctx.h_bgr = nullptr; }
        if (ctx.h_raw) { cudaFreeHost(ctx.h_raw);   ctx.h_raw = nullptr; }

        if (ctx.stream) { cudaStreamDestroy(ctx.stream); ctx.stream = nullptr; }

        ctx.width = 0;
        ctx.height = 0;
        ctx.initialized = false;
    }

    bool ensure_gpu_context_impl(GpuIspContext& ctx, int width, int height) {
        if (width <= 0 || height <= 0) return false;

        if (ctx.initialized && ctx.width == width && ctx.height == height) {
            return true;
        }

        // �ؤo�ܧ�έ�����l�ơG���M�ª��A���t
        destroy_gpu_context_impl(ctx);

        ctx.width = width;
        ctx.height = height;

        const size_t r_bytes = ctx.raw_bytes();
        const size_t b_bytes = ctx.bgr_bytes();

        if (cudaStreamCreateWithFlags(&ctx.stream, cudaStreamNonBlocking) != cudaSuccess) {
            goto fail;
        }
        if (cudaMallocHost(reinterpret_cast<void**>(&ctx.h_raw), r_bytes) != cudaSuccess) goto fail;
        if (cudaMallocHost(reinterpret_cast<void**>(&ctx.h_bgr), b_bytes) != cudaSuccess) goto fail;

        if (cudaMalloc(reinterpret_cast<void**>(&ctx.d_raw_in), r_bytes) != cudaSuccess) goto fail;
        if (cudaMalloc(reinterpret_cast<void**>(&ctx.d_raw_out), r_bytes) != cudaSuccess) goto fail;
        if (cudaMalloc(reinterpret_cast<void**>(&ctx.d_bgr_a), b_bytes) != cudaSuccess) goto fail;
        if (cudaMalloc(reinterpret_cast<void**>(&ctx.d_bgr_b), b_bytes) != cudaSuccess) goto fail;

        ctx.events = std::make_unique<GpuPipelineEvents>(ctx.stream);
        if (!ctx.events || !ctx.events->ok) {
            goto fail;
        }

        ctx.initialized = true;
        return true;

    fail:
        std::cerr << "[ISP] GPU context init failed: "
            << cudaGetErrorString(cudaGetLastError()) << std::endl;
        destroy_gpu_context_impl(ctx);
        return false;
    }

    bool copy_mat_to_pinned_f32(const cv::Mat& src, float* dst_pinned, int width, int height) {
        if (!dst_pinned || src.empty() || src.type() != CV_32FC1 ||
            src.rows != height || src.cols != width) {
            return false;
        }
        const size_t row_bytes = static_cast<size_t>(width) * sizeof(float);
        for (int y = 0; y < height; ++y) {
            std::memcpy(
                reinterpret_cast<uint8_t*>(dst_pinned) + y * row_bytes,
                src.ptr<const float>(y),
                row_bytes);
        }
        return true;
    }

    bool copy_pinned_to_mat_f32(const float* src_pinned, cv::Mat& dst, int width, int height) {
        if (!src_pinned || width <= 0 || height <= 0) return false;
        if (dst.empty() || dst.rows != height || dst.cols != width || dst.type() != CV_32FC3) {
            dst.create(height, width, CV_32FC3);
        }
        const size_t row_bytes = static_cast<size_t>(width) * 3 * sizeof(float);
        for (int y = 0; y < height; ++y) {
            std::memcpy(
                dst.ptr<float>(y),
                reinterpret_cast<const uint8_t*>(src_pinned) + y * row_bytes,
                row_bytes);
        }
        return true;
    }

    float estimate_p50_from_hist(const uint32_t hist[256], size_t total_pixels, float max_val) {
        if (total_pixels == 0 || max_val <= 0.0f) return 0.0f;
        const uint64_t target = (static_cast<uint64_t>(total_pixels) + 1) / 2;
        uint64_t acc = 0;
        int bin = 0;
        for (; bin < 256; ++bin) {
            acc += hist[bin];
            if (acc >= target) break;
        }
        const float bin_width = max_val / 256.0f;
        return (static_cast<float>(bin) + 0.5f) * bin_width;
    }

    // �� d_raw �� P50 ����� norm_target�A�æ^�ǮM�Ϊ� gain�]���ѩεL���Y��^�� 1.0f�^
    float apply_p50_normalize_cuda(
        float* d_raw, int width, int height,
        float norm_target, cudaStream_t stream,
        float max_val = 1.0f, float min_gain = 0.1f, float max_gain = 500.0f) {
        if (!d_raw || width <= 0 || height <= 0 || norm_target <= 0.0f) return 1.0f;

        uint32_t hist[256]{};
        if (!isp_gpu::compute_raw_histogram_cuda(d_raw, width, height, max_val, hist, stream)) {
            return 1.0f;
        }

        const size_t total = static_cast<size_t>(width) * height;
        const float p50 = estimate_p50_from_hist(hist, total, max_val);
        if (p50 <= 1e-6f) return 1.0f;

        float gain = norm_target / p50;
        if (gain < min_gain) gain = min_gain;
        if (gain > max_gain) gain = max_gain;

        if (std::fabs(gain - 1.0f) > 1e-4f) {
            isp_gpu::BayerGain2x2 g{ gain, gain, gain, gain };
            isp_gpu::launch_bayer_gain_cuda(d_raw, width, height, g, stream);
        }
        return gain;
    }

} // namespace


ISP_ErrCode ISP::measure_gpu_path(
    cv::Mat& raw32, cv::Mat& bgr32,
    int height, int width, float black, float white,
    float Norm_Target, const std::vector<float>& cam_mul,
    cv::Mat& cam_rgb, const std::string& modelPath,
    ISP_StageTimingsMs* out_timings, GpuIspContext& ctx)
{
    (void)black;
    (void)white;
    (void)Norm_Target;
    (void)cam_mul;
    (void)cam_rgb;
    (void)modelPath;

    if (raw32.empty() || raw32.type() != CV_32FC1 || raw32.rows != height || raw32.cols != width) {
        return ISP_ErrCode::InvalidInput;
    }
    if (!ensure_gpu_context_impl(ctx, width, height)) {
        return ISP_ErrCode::Exception;
    }
    if (ctx.h_raw == nullptr || ctx.d_raw_in == nullptr || ctx.h_bgr == nullptr || ctx.d_bgr_a == nullptr) {
        return ISP_ErrCode::Exception;
    }

    using clock = std::chrono::steady_clock;
    const auto t_total_start = clock::now();

    GpuPipelineEvents* ev = ctx.events.get();
    const bool ev_ready = (ev != nullptr && ev->ok && ctx.stream != nullptr);
    ISP_StageTimingsMs timings{};
    GpuTimingGuard timing_guard(out_timings, &timings, ev, ctx.stream, t_total_start);

    auto ev_start = [&](GpuEventPair GpuPipelineEvents::* field, bool enabled) {
        if (ev_ready && enabled) {
            record_start(ev->*field, ctx.stream, true);
        }
    };
    auto ev_stop = [&](GpuEventPair GpuPipelineEvents::* field, bool enabled) {
        if (ev_ready && enabled) {
            record_stop(ev->*field, ctx.stream, true);
        }
    };
    auto ev_elapsed = [&](GpuEventPair GpuPipelineEvents::* field, bool enabled) -> double {
        if (!ev_ready || !enabled) return 0.0;
        return elapsed_ms(ev->*field, true);
    };

    

    const size_t row_bytes = static_cast<size_t>(width) * sizeof(float);
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            reinterpret_cast<uint8_t*>(ctx.h_raw) + y * row_bytes,
            raw32.ptr<const float>(y),
            row_bytes);
    }
    ev_start(&GpuPipelineEvents::h2d, true);
    if (cudaMemcpyAsync(ctx.d_raw_in, ctx.h_raw, ctx.raw_bytes(),
        cudaMemcpyHostToDevice, ctx.stream) != cudaSuccess) {
        ev_stop(&GpuPipelineEvents::h2d, true);
        return ISP_ErrCode::Exception;
    }
    ev_stop(&GpuPipelineEvents::h2d, true);
    timing_guard.mark_done(GpuTimingGuard::H2D);

    float* d_raw_cur = ctx.d_raw_in;
    // 1. WBL（in-place on d_raw_cur）
    const bool run_wbl = getParamBool(ISP_BoolParamKey::DO_WBL);
    ev_start(&GpuPipelineEvents::wbl, run_wbl);
    if (run_wbl) {
        isp_gpu::launch_wbl_cuda(d_raw_cur, width, height, black, white, ctx.stream);
    }
    ev_stop(&GpuPipelineEvents::wbl, run_wbl);
    timing_guard.mark_done(GpuTimingGuard::WBL);

    // 2. Bayer Gain / AWB（依 CFA 排列套用 2x2 gain）
    const bool run_awb = getParamBool(ISP_BoolParamKey::DO_AWB) && cam_mul.size() >= 3;
    ev_start(&GpuPipelineEvents::awb, run_awb);
    if (run_awb) {
        const float g_ref = (cam_mul[1] > 0.0f) ? cam_mul[1] : 1.0f;
        isp_gpu::BayerGain2x2 gain{cam_mul[0] / g_ref, 1.0f, 1.0f, cam_mul[2] / g_ref};
        isp_gpu::launch_bayer_gain_cuda(d_raw_cur, width, height, gain, ctx.stream);
    }
    ev_stop(&GpuPipelineEvents::awb, run_awb);
    timing_guard.mark_done(GpuTimingGuard::AWB);

    // 3. Normalize（若 Norm_Target > 0，套用 gain = Norm_Target 縮放）
    float norm_gain_applied = 1.0f;
    bool did_normalize = false;

    const bool run_norm = getParamBool(ISP_BoolParamKey::DO_NORMALIZE) && Norm_Target > 0.0f;
    ev_start(&GpuPipelineEvents::normalize, run_norm);
    if (run_norm) {
        norm_gain_applied = apply_p50_normalize_cuda(
            d_raw_cur, width, height, Norm_Target, ctx.stream, /*max_val=*/1.0f);
        did_normalize = true;
    }
    ev_stop(&GpuPipelineEvents::normalize, run_norm);
    timing_guard.mark_done(GpuTimingGuard::NORM);
    (void)norm_gain_applied;
    (void)did_normalize;

    // 4. Denoise（輸出寫入 ctx.d_raw_out）
    bool denoise_used_fallback = false;
    const bool run_denoise = getParamBool(ISP_BoolParamKey::DO_DENOISE);
    ev_start(&GpuPipelineEvents::denoise, run_denoise);

    if (run_denoise) {
        const ISP_Denoise_Method method = getParamDenoise();
        bool denoised_on_gpu = false;
        const size_t raw_bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(float);

        switch (method) {
#if defined(ENABLE_TENSORRT)
        case ISP_Denoise_Method::AI_TensorRT: {
            if (ctx.d_raw_out != nullptr &&
                run_trt_denoise_cuda(d_raw_cur, ctx.d_raw_out, width, height, modelPath, ctx.stream)) {
                d_raw_cur = ctx.d_raw_out;
                denoised_on_gpu = true;
            }
            else {
                static bool logged_trt_fallback = false;
                if (!logged_trt_fallback) {
                    std::cerr << "[TRT Denoise] 失敗，降級執行 Bilateral 替換" << std::endl;
                    logged_trt_fallback = true;
                }
            }
            break;
        }
#endif
        case ISP_Denoise_Method::AI_ONNX: {
            if (ctx.d_raw_out != nullptr &&
                run_onnx_denoise_cuda(d_raw_cur, ctx.d_raw_out, width, height, modelPath, ctx.stream)) {
                d_raw_cur = ctx.d_raw_out;
                denoised_on_gpu = true;
            }
            else {
                static bool logged_onnx_fallback = false;
                if (!logged_onnx_fallback) {
                    std::cerr << "[ONNX Denoise] 無 GPU EP, 退回 CPU 執行" << std::endl;
                    logged_onnx_fallback = true;
                }
            }
            break;
        }
        case ISP_Denoise_Method::Denoise_Default:
        default: {
            if (ctx.d_raw_out != nullptr &&
                run_bilateral_denoise_cuda(d_raw_cur, ctx.d_raw_out, width, height, ctx.stream)) {
                d_raw_cur = ctx.d_raw_out;
                denoised_on_gpu = true;
            }
            break;
        }
        }

        if (!denoised_on_gpu && width > 0 && height > 0) {
            cv::Mat host_raw(height, width, CV_32F);
            cudaMemcpyAsync(
                host_raw.data, d_raw_cur, raw_bytes,
                cudaMemcpyDeviceToHost, ctx.stream);
            cudaStreamSynchronize(ctx.stream);

            ISP_ErrCode ec = ISP_ErrCode::OK;
            if (method == ISP_Denoise_Method::AI_ONNX) {
                ec = ISP::aiDenoiseWithModel(host_raw, modelPath.c_str());
            }
            else {
                ec = ISP::Denoise_Bilateral(host_raw);
            }

            if (ec == ISP_ErrCode::OK && ctx.d_raw_out != nullptr && host_raw.isContinuous()) {
                cudaMemcpyAsync(
                    ctx.d_raw_out, host_raw.data, raw_bytes,
                    cudaMemcpyHostToDevice, ctx.stream);
                cudaStreamSynchronize(ctx.stream);
                d_raw_cur = ctx.d_raw_out;
                denoised_on_gpu = true;
                denoise_used_fallback = true;
            }
        }
    }
    ev_stop(&GpuPipelineEvents::denoise, run_denoise);
    timing_guard.mark_done(GpuTimingGuard::DENOISE);
    (void)denoise_used_fallback;

    // 5. Demosaic（RAW -> BGR，寫入 d_bgr_a）
    float* d_bgr_cur = ctx.d_bgr_a;
    const bool run_demosaic = getParamBool(ISP_BoolParamKey::DO_DEMOSAIC);
    ev_start(&GpuPipelineEvents::demosaic, run_demosaic);
    if (run_demosaic) 
    {
        isp_gpu::launch_demosaic_rggb_cuda(d_raw_cur, d_bgr_cur, width, height, ctx.stream);
        ev_stop(&GpuPipelineEvents::demosaic, run_demosaic);
        timing_guard.mark_done(GpuTimingGuard::DEMOSAIC);
    }
    else
    {
        ev_stop(&GpuPipelineEvents::demosaic, false);
        timing_guard.mark_done(GpuTimingGuard::DEMOSAIC);

        // 1. 跳過 demosaic / ccm / gamma / sharpen / bgr D2H
        if (d_raw_cur == nullptr || ctx.h_raw == nullptr) {
            return ISP_ErrCode::Exception;
        }

        // 1.5. RAW 端 clamp（in-place 寫回 d_raw_cur；若上游還需要保留未 clamp 的 d_raw_cur，改寫到獨立 buffer）
        isp_gpu::launch_clamp01_raw_cuda(d_raw_cur, width, height, ctx.stream);

        // 2. 把目前最新的 RAW 緩衝區拷回 ctx.h_raw
        ev_start(&GpuPipelineEvents::d2h, true);
        if (cudaMemcpyAsync(ctx.h_raw, d_raw_cur, ctx.raw_bytes(),
            cudaMemcpyDeviceToHost, ctx.stream) != cudaSuccess) {
            ev_stop(&GpuPipelineEvents::d2h, true);
            timing_guard.mark_done(GpuTimingGuard::D2H);
            return ISP_ErrCode::Exception;
        }
        cudaStreamSynchronize(ctx.stream); // 確保 CPU 讀 ctx.h_raw 前已完成
        ev_stop(&GpuPipelineEvents::d2h, true);
        timing_guard.mark_done(GpuTimingGuard::D2H);

        // 3. 回寫 raw32（假設 raw32 已配置為 CV_32FC1, width x height）
        const size_t row_bytes = static_cast<size_t>(width) * sizeof(float);
        for (int y = 0; y < height; ++y) {
            std::memcpy(
                raw32.ptr<float>(y),
                reinterpret_cast<const uint8_t*>(ctx.h_raw) + y * row_bytes,
                row_bytes);
        }

        bgr32.release();
        return ISP_ErrCode::OK;
    }
    

    // 6. CCM + Gamma（ping-pong 緩衝，避免同區讀寫衝突）
    const bool run_ccm = getParamBool(ISP_BoolParamKey::DO_CCM) && !cam_rgb.empty() && cam_rgb.rows == 3 && cam_rgb.cols == 3;
    const bool run_gamma = getParamBool(ISP_BoolParamKey::DO_GAMMA);
    const bool run_ccm_gamma = run_ccm || run_gamma;
    cv::Mat ccm_f32;
    const float* ccm_ptr = nullptr;
    ev_start(&GpuPipelineEvents::ccm_gamma, run_ccm_gamma);
    if (run_ccm) {
        cam_rgb.convertTo(ccm_f32, CV_32FC1);
        if (!ccm_f32.isContinuous()) ccm_f32 = ccm_f32.clone();
        ccm_ptr = ccm_f32.ptr<const float>();
    }
    if (run_ccm_gamma && ctx.d_bgr_b != nullptr) {
        float* d_bgr_next = (d_bgr_cur == ctx.d_bgr_a) ? ctx.d_bgr_b : ctx.d_bgr_a;
        isp_gpu::launch_ccm_gamma_cuda(
            d_bgr_cur, d_bgr_next, width, height,
            ccm_ptr, run_ccm, 2.2f, run_gamma, ctx.stream);
        d_bgr_cur = d_bgr_next;
    }
    ev_stop(&GpuPipelineEvents::ccm_gamma, run_ccm_gamma);
    timing_guard.mark_done(GpuTimingGuard::CCM_GAMMA);

    // 7. Sharpen + Clamp（ping-pong）
    const bool run_sharpen = getParamBool(ISP_BoolParamKey::DO_SHARPEN);
    ev_start(&GpuPipelineEvents::sharpen, run_sharpen);
    if (run_sharpen && ctx.d_bgr_b != nullptr) {
        float* d_bgr_next = (d_bgr_cur == ctx.d_bgr_a) ? ctx.d_bgr_b : ctx.d_bgr_a;
        isp_gpu::launch_sharpen_cuda(d_bgr_cur, d_bgr_next, width, height, 0.5f, true, ctx.stream);
        d_bgr_cur = d_bgr_next;
    }
    ev_stop(&GpuPipelineEvents::sharpen, run_sharpen);
    timing_guard.mark_done(GpuTimingGuard::SHARPEN);

    // 8. Clamp
    isp_gpu::launch_clamp01_bgr_cuda(d_bgr_cur, d_bgr_cur, width, height, ctx.stream);

    // 9. D2H（拷回目前最新的 d_bgr_cur）
    ev_start(&GpuPipelineEvents::d2h, true);
    if (cudaMemcpyAsync(ctx.h_bgr, d_bgr_cur, ctx.bgr_bytes(),
        cudaMemcpyDeviceToHost, ctx.stream) != cudaSuccess) {
        ev_stop(&GpuPipelineEvents::d2h, true);
        timing_guard.mark_done(GpuTimingGuard::D2H);
        return ISP_ErrCode::Exception;
    }
    ev_stop(&GpuPipelineEvents::d2h, true);
    timing_guard.mark_done(GpuTimingGuard::D2H);

    if (cudaStreamSynchronize(ctx.stream) != cudaSuccess) {
        return ISP_ErrCode::Exception;
    }

    // Host 端將 h_bgr 拷回 bgr32
    const auto t_bgr0 = clock::now();

    if (bgr32.empty() || bgr32.rows != height || bgr32.cols != width || bgr32.type() != CV_32FC3) {
        bgr32.create(height, width, CV_32FC3);
    }
    const size_t bgr_row_bytes = static_cast<size_t>(width) * 3 * sizeof(float);
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            bgr32.ptr<float>(y),
            reinterpret_cast<const uint8_t*>(ctx.h_bgr) + y * bgr_row_bytes,
            bgr_row_bytes);
    }

    timings.d2h_or_convert += std::chrono::duration<double, std::milli>(clock::now() - t_bgr0).count();

    return ISP_ErrCode::OK;
}

ISP_ErrCode ISP::measure_gpu_path(
    cv::Mat& raw32, cv::Mat& bgr32,
    int height, int width, float black, float white,
    float Norm_Target, const std::vector<float>& cam_mul,
    cv::Mat& cam_rgb, const std::string& modelPath, ISP_StageTimingsMs* out_timings)
{
    if (!gpu_ctx_) {
        gpu_ctx_ = std::make_unique<GpuIspContext>();
    }

    return measure_gpu_path(
        raw32, bgr32, height, width, black, white,
        Norm_Target, cam_mul, cam_rgb, modelPath, out_timings , *gpu_ctx_);
}

#else // Windows �L CUDA �Υ��} ENABLE_CUDA

ISP_ErrCode ISP::measure_gpu_path(
    cv::Mat& raw32, cv::Mat& bgr32,
    int height, int width, float black, float white,
    float Norm_Target, const std::vector<float>& cam_mul,
    cv::Mat& cam_rgb, const std::string& modelPath, ISP_StageTimingsMs* out_timings)
{
    return measure(raw32, bgr32, height, width, black, white, Norm_Target, cam_mul, cam_rgb, modelPath, out_timings);
}

#endif