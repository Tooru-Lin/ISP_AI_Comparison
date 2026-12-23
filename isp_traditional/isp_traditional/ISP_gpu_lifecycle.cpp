#include "isp.h"

#if defined(ENABLE_CUDA)
#include <cuda_runtime.h>
#include "gpu_isp_context.h"
#include <cstring>
#include <iostream>
#include <opencv2/opencv.hpp>
#include "isp_gpu_kernels.h"


namespace {

    void destroy_gpu_context_impl(ISP::GpuIspContext& ctx) {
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

    bool ensure_gpu_context_impl(ISP::GpuIspContext& ctx, int width, int height) {
        if (width <= 0 || height <= 0) return false;

        if (ctx.initialized && ctx.width == width && ctx.height == height) {
            return true;
        }

        // 尺寸變更或首次初始化：先清舊的再重配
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

    // 把 d_raw 的 P50 對齊到 norm_target，並回傳套用的 gain（失敗或無需縮放回傳 1.0f）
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


ISP::ErrCode ISP::measure_gpu_path(
    cv::Mat& raw32, cv::Mat& bgr32,
    int height, int width, float black, float white,
    float Norm_Target, const std::vector<float>& cam_mul,
    cv::Mat& cam_rgb, const std::string& ModelDir,
    GpuIspContext& ctx)
{
    (void)black;
    (void)white;
    (void)Norm_Target;
    (void)cam_mul;
    (void)cam_rgb;
    (void)ModelDir;

    if (raw32.empty() || raw32.type() != CV_32FC1 || raw32.rows != height || raw32.cols != width) {
        return ErrCode::InvalidInput;
    }
    if (!ensure_gpu_context_impl(ctx, width, height)) {
        return ErrCode::Exception;
    }

    const size_t row_bytes = static_cast<size_t>(width) * sizeof(float);
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            reinterpret_cast<uint8_t*>(ctx.h_raw) + y * row_bytes,
            raw32.ptr<const float>(y),
            row_bytes);
    }

    if (cudaMemcpyAsync(ctx.d_raw_in, ctx.h_raw, ctx.raw_bytes(),
        cudaMemcpyHostToDevice, ctx.stream) != cudaSuccess) {
        return ErrCode::Exception;
    }

    float* d_raw_cur = ctx.d_raw_in;

    // 1. WBL（in-place on d_raw_cur）
    if (bool_params["DoWhiteBlackLevel"]) {
        isp_gpu::launch_wbl_cuda(d_raw_cur, width, height, black, white, ctx.stream);
    }

    // 2. Bayer Gain / AWB（依實際 CFA 排列填入 2x2 gain）
    if (bool_params["DoAWB"] && cam_mul.size() >= 3) {
        const float g_ref = (cam_mul[1] > 0.0f) ? cam_mul[1] : 1.0f;
        isp_gpu::BayerGain2x2 gain{
            cam_mul[0] / g_ref, 1.0f, 1.0f, cam_mul[2] / g_ref
        };
        isp_gpu::launch_bayer_gain_cuda(d_raw_cur, width, height, gain, ctx.stream);
    }

    // 3. Normalize（若 Norm_Target > 0，等價於用 gain = Norm_Target 做縮放）
    float norm_gain_applied = 1.0f;
    bool did_normalize = false;

    if (bool_params["DoNormalize"] && Norm_Target > 0.0f) {
        norm_gain_applied = apply_p50_normalize_cuda(
            d_raw_cur, width, height, Norm_Target, ctx.stream, /*max_val=*/1.0f);
        did_normalize = true;
    }

    
    // 4. TensorRT Denoise（先用安全防呆，引擎接好後輸出寫入 ctx.d_raw_out）
    //if (bool_params["DoDenoise"]) {
    //    const bool trt_ready = run_trt_denoise_cuda(
    //        d_raw_cur, ctx.d_raw_out, width, height, ModelDir, ctx.stream);
    //    if (trt_ready) {
    //        d_raw_cur = ctx.d_raw_out;
    //        // 若你的 TRT 模型訓練/匯出時保留 norm_target 尺度，才需要反縮放；
    //        // 若模型本身已輸出原始曝光尺度，把下面這行拿掉。
    //        if (did_normalize) {
    //            undo_p50_normalize_cuda(d_raw_cur, width, height, norm_gain_applied, ctx.stream);
    //        }
    //    }
    //}



    // 5. Demosaic（RAW -> BGR，寫入 d_bgr_a）
    float* d_bgr_cur = ctx.d_bgr_a;
    if (bool_params["DoDemosaic"]) {
        isp_gpu::launch_demosaic_rggb_cuda(d_raw_cur, d_bgr_cur, width, height, ctx.stream);
    }

    // 6. CCM + Gamma（ping-pong 切換，避免原地讀寫打架）
    const bool do_ccm = bool_params["DoCCM"] && !cam_rgb.empty() && cam_rgb.rows == 3 && cam_rgb.cols == 3;
    const bool do_gamma = bool_params["DoGamma"];
    cv::Mat ccm_f32;
    const float* ccm_ptr = nullptr;
    if (do_ccm) {
        cam_rgb.convertTo(ccm_f32, CV_32FC1);
        if (!ccm_f32.isContinuous()) ccm_f32 = ccm_f32.clone();
        ccm_ptr = ccm_f32.ptr<const float>();
    }
    if (do_ccm || do_gamma) {
        float* d_bgr_next = (d_bgr_cur == ctx.d_bgr_a) ? ctx.d_bgr_b : ctx.d_bgr_a;
        isp_gpu::launch_ccm_gamma_cuda(
            d_bgr_cur, d_bgr_next, width, height,
            ccm_ptr, do_ccm, 2.2f, do_gamma, ctx.stream);
        d_bgr_cur = d_bgr_next;
    }

    // 7. Sharpen + Clamp（再切一次 ping-pong）
    if (bool_params["DoSharpen"]) {
        float* d_bgr_next = (d_bgr_cur == ctx.d_bgr_a) ? ctx.d_bgr_b : ctx.d_bgr_a;
        isp_gpu::launch_sharpen_clamp_cuda(d_bgr_cur, d_bgr_next, width, height, 0.5f, true, ctx.stream);
        d_bgr_cur = d_bgr_next;
    }

    // D2H 改搬 d_bgr_cur（不是寫死 ctx.d_bgr_a）
    if (cudaMemcpyAsync(ctx.h_bgr, d_bgr_cur, ctx.bgr_bytes(),
        cudaMemcpyDeviceToHost, ctx.stream) != cudaSuccess) {
        return ErrCode::Exception;
    }
    if (cudaStreamSynchronize(ctx.stream) != cudaSuccess) {
        return ErrCode::Exception;
    }

    if (cudaMemcpyAsync(ctx.h_bgr, ctx.d_bgr_a, ctx.bgr_bytes(),
        cudaMemcpyDeviceToHost, ctx.stream) != cudaSuccess) {
        return ErrCode::Exception;
    }
    if (cudaStreamSynchronize(ctx.stream) != cudaSuccess) {
        return ErrCode::Exception;
    }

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

    return ErrCode::Ok;
}

#else // Windows 無 CUDA 或未開 ENABLE_CUDA

ISP::ErrCode ISP::measure_gpu_path(
    cv::Mat& raw32, cv::Mat& bgr32,
    int height, int width, float black, float white,
    float Norm_Target, const std::vector<float>& cam_mul,
    cv::Mat& cam_rgb, const std::string& ModelDir,
    GpuIspContext& ctx)
{
    (void)ctx;
    return measure(raw32, bgr32, height, width, black, white, Norm_Target, cam_mul, cam_rgb, ModelDir);
}

#endif