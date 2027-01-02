#pragma once
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>

namespace isp_gpu {

    struct BayerGain2x2 {
        float g00, g01, g10, g11;
    };

    void launch_wbl_cuda(float* d_raw, int width, int height,
        float black, float white, cudaStream_t stream);

    void launch_bayer_gain_cuda(float* d_raw, int width, int height,
        const BayerGain2x2& gain, cudaStream_t stream);

    void launch_demosaic_rggb_cuda(const float* d_raw, float* d_bgr,
        int width, int height, cudaStream_t stream);

    void launch_ccm_gamma_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height,
        const float ccm[9], bool do_ccm,
        float gamma, bool do_gamma,
        cudaStream_t stream);

    void launch_sharpen_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height,
        float strength, bool do_sharpen,
        cudaStream_t stream);

    void launch_clamp01_raw_cuda(float* d_raw,
        int width, int height, cudaStream_t stream);
    
    void launch_clamp01_bgr_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height, cudaStream_t stream);

    // 計算 [0, max_val] 範圍的 256-bin 直方圖（h_hist 長度為 256，函式內會同步）
    bool compute_rggb_g_histogram_cuda(
        const float* d_raw, int width, int height,
        float max_val, uint32_t h_hist[256], cudaStream_t stream);

    void launch_bayer_gain_cuda(
        float* d_raw, int width, int height,
        const BayerGain2x2& gain, cudaStream_t stream);

    void launch_pack_bayer_rggb_to_nchw_gamma_cuda(
        const float* d_raw, float* d_nchw, int width, int height, float gamma, cudaStream_t stream);

    void launch_unpack_nchw_to_bayer_rggb_gamma_cuda(
        const float* d_nchw, float* d_raw, int width, int height, float inv_gamma, cudaStream_t stream);

    void undo_p50_normalize_cuda(
        float* d_raw,
        int width,
        int height,
        float norm_gain_applied,
        cudaStream_t stream);
} // namespace isp_gpu