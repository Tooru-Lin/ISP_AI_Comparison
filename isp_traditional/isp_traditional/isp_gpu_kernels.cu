#include "isp_gpu_kernels.cuh"
#include <cmath>
#include <cstddef>
#include <device_launch_parameters.h>
#include <algorithm>
#include <cstdint>

namespace isp_gpu {
    namespace {

        __device__ __forceinline__ int clamp_int(int v, int lo, int hi) {
            return (v < lo) ? lo : ((v > hi) ? hi : v);
        }

        __device__ __forceinline__ float clamp01(float v) {
            return fminf(fmaxf(v, 0.0f), 1.0f);
        }

        __global__ void wbl_kernel(float* d_raw, size_t n, float black, float inv_range) {
            size_t idx = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (idx >= n) return;
            float v = (d_raw[idx] - black) * inv_range;
            d_raw[idx] = fmaxf(v, 0.0f);
        }

        __global__ void bayer_gain_kernel(
            float* d_raw, int width, int height, BayerGain2x2 g) {
            int x = blockIdx.x * blockDim.x + threadIdx.x;
            int y = blockIdx.y * blockDim.y + threadIdx.y;
            if (x >= width || y >= height) return;

            float gain = 1.0f;
            if ((y & 1) == 0) gain = ((x & 1) == 0) ? g.g00 : g.g01;
            else              gain = ((x & 1) == 0) ? g.g10 : g.g11;

            d_raw[static_cast<size_t>(y) * width + x] *= gain;
        }

        __global__ void demosaic_rggb_kernel(const float* __restrict__ raw,
            float* __restrict__ bgr,
            int width, int height) {
            int x = blockIdx.x * blockDim.x + threadIdx.x;
            int y = blockIdx.y * blockDim.y + threadIdx.y;
            if (x >= width || y >= height) return;

            auto at = [&](int px, int py) -> float {
                px = clamp_int(px, 0, width - 1);
                py = clamp_int(py, 0, height - 1);
                return raw[static_cast<size_t>(py) * width + px];
                };

            const int ey = y & 1;
            const int ex = x & 1;
            float b = 0.0f, g = 0.0f, r = 0.0f;

            if (ey == 0 && ex == 0) {
                // R 位置
                r = at(x, y);
                g = 0.25f * (at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1));
                b = 0.25f * (at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1));
            }
            else if (ey == 0 && ex == 1) {
                // Gr 位置（同列左右是 R，上下是 B）
                g = at(x, y);
                r = 0.5f * (at(x - 1, y) + at(x + 1, y));
                b = 0.5f * (at(x, y - 1) + at(x, y + 1));
            }
            else if (ey == 1 && ex == 0) {
                // Gb 位置（同列左右是 B，上下是 R）
                g = at(x, y);
                b = 0.5f * (at(x - 1, y) + at(x + 1, y));
                r = 0.5f * (at(x, y - 1) + at(x, y + 1));
            }
            else {
                // B 位置
                b = at(x, y);
                g = 0.25f * (at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1));
                r = 0.25f * (at(x - 1, y - 1) + at(x + 1, y - 1) + at(x - 1, y + 1) + at(x + 1, y + 1));
            }

            size_t out_idx = (static_cast<size_t>(y) * width + x) * 3;
            bgr[out_idx + 0] = b;
            bgr[out_idx + 1] = g;
            bgr[out_idx + 2] = r;
        }

        __global__ void clamp01_raw_kernel(float* __restrict__ raw, int width, int height) {
            int x = blockIdx.x * blockDim.x + threadIdx.x;
            int y = blockIdx.y * blockDim.y + threadIdx.y;
            if (x >= width || y >= height) return;

            size_t idx = static_cast<size_t>(y) * width + x;
            float v = raw[idx];
            v = fmaxf(0.0f, fminf(1.0f, v));
            raw[idx] = v;
        }

        __global__ void clamp01_bgr_kernel(const float* __restrict__ in,
            float* __restrict__ out,
            int width, int height) {
            int x = blockIdx.x * blockDim.x + threadIdx.x;
            int y = blockIdx.y * blockDim.y + threadIdx.y;
            if (x >= width || y >= height) return;

            size_t idx = (static_cast<size_t>(y) * width + x) * 3;
            out[idx + 0] = clamp01(in[idx + 0]);
            out[idx + 1] = clamp01(in[idx + 1]);
            out[idx + 2] = clamp01(in[idx + 2]);
        }

        __global__ void ccm_gamma_kernel(const float* __restrict__ in,
            float* __restrict__ out,
            size_t n_pixels,
            const float* __restrict__ ccm,
            bool do_ccm,
            float gamma,
            bool do_gamma) {
            size_t idx = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            if (idx >= n_pixels) return;

            float b = in[idx * 3 + 0];
            float g = in[idx * 3 + 1];
            float r = in[idx * 3 + 2];

            float ob = b, og = g, or_ = r;
            if (do_ccm && ccm) {
                or_ = ccm[0] * r + ccm[1] * g + ccm[2] * b;
                og = ccm[3] * r + ccm[4] * g + ccm[5] * b;
                ob = ccm[6] * r + ccm[7] * g + ccm[8] * b;
            }

            if (do_gamma && gamma > 0.0f) {
                float inv_g = 1.0f / gamma;
                ob = powf(fmaxf(ob, 0.0f), inv_g);
                og = powf(fmaxf(og, 0.0f), inv_g);
                or_ = powf(fmaxf(or_, 0.0f), inv_g);
            }

            out[idx * 3 + 0] = clamp01(ob);
            out[idx * 3 + 1] = clamp01(og);
            out[idx * 3 + 2] = clamp01(or_);
        }

        __global__ void sharpen_bgr_kernel(const float* __restrict__ in,
            float* __restrict__ out,
            int width, int height,
            float strength) {
            int x = blockIdx.x * blockDim.x + threadIdx.x;
            int y = blockIdx.y * blockDim.y + threadIdx.y;
            if (x >= width || y >= height) return;

            size_t idx = (static_cast<size_t>(y) * width + x) * 3;

            auto at_c = [&](int px, int py, int c) -> float {
                px = clamp_int(px, 0, width - 1);
                py = clamp_int(py, 0, height - 1);
                return in[(static_cast<size_t>(py) * width + px) * 3 + c];
                };

            for (int c = 0; c < 3; ++c) {
                float center = at_c(x, y, c);
                float blur =
                    0.25f * center +
                    0.125f * (at_c(x - 1, y, c) + at_c(x + 1, y, c) +
                        at_c(x, y - 1, c) + at_c(x, y + 1, c)) +
                    0.0625f * (at_c(x - 1, y - 1, c) + at_c(x + 1, y - 1, c) +
                        at_c(x - 1, y + 1, c) + at_c(x + 1, y + 1, c));
                out[idx + c] = center + strength * (center - blur);
            }
        }

        __global__ void rggb_g_hist256_kernel(
            const float* __restrict__ d_raw,
            int width,
            int height,
            float inv_max_val,
            uint32_t* __restrict__ d_hist)
        {
            const int half_w = width / 2;
            const int half_h = height / 2;
            const int total_pairs = half_w * half_h;

            const int tid = blockIdx.x * blockDim.x + threadIdx.x;
            const int stride = blockDim.x * gridDim.x;

            for (int idx = tid; idx < total_pairs; idx += stride) {
                const int gx = idx % half_w;
                const int gy = idx / half_w;

                const int x = gx * 2;
                const int y = gy * 2;

                // Gr=(x+1, y), Gb=(x, y+1) -> 對齊 CPU 的 (G1 + G2) * 0.5f
                const float gr = d_raw[static_cast<size_t>(y) * width + (x + 1)];
                const float gb = d_raw[static_cast<size_t>(y + 1) * width + x];
                float g_avg = 0.5f * (gr + gb);

                if (g_avg < 0.0f) g_avg = 0.0f;
                float norm = g_avg * inv_max_val;
                if (norm > 1.0f) norm = 1.0f;

                int bin = static_cast<int>(norm * 255.0f);
                if (bin < 0) bin = 0;
                if (bin > 255) bin = 255;

                atomicAdd(&d_hist[bin], 1u);
            }
        }

        __global__ void pack_bayer_rggb_to_nchw_gamma_kernel(
            const float* __restrict__ d_raw,
            float* __restrict__ d_nchw,
            int width, int height, float gamma)
        {
            int x2 = blockIdx.x * blockDim.x + threadIdx.x;
            int y2 = blockIdx.y * blockDim.y + threadIdx.y;
            int w2 = width / 2;
            int h2 = height / 2;
            if (x2 >= w2 || y2 >= h2) return;

            int x = x2 * 2;
            int y = y2 * 2;
            int plane = w2 * h2;

            float v00 = fmaxf(d_raw[y * width + x], 0.0f);
            float v01 = fmaxf(d_raw[y * width + (x + 1)], 0.0f);
            float v10 = fmaxf(d_raw[(y + 1) * width + x], 0.0f);
            float v11 = fmaxf(d_raw[(y + 1) * width + (x + 1)], 0.0f);

            if (gamma != 1.0f) {
                v00 = powf(v00, gamma);
                v01 = powf(v01, gamma);
                v10 = powf(v10, gamma);
                v11 = powf(v11, gamma);
            }

            int idx2 = y2 * w2 + x2;
            d_nchw[0 * plane + idx2] = v00;
            d_nchw[1 * plane + idx2] = v01;
            d_nchw[2 * plane + idx2] = v10;
            d_nchw[3 * plane + idx2] = v11;
        }

        __global__ void unpack_nchw_to_bayer_rggb_gamma_kernel(
            const float* __restrict__ d_nchw,
            float* __restrict__ d_raw,
            int width, int height, float inv_gamma)
        {
            int x2 = blockIdx.x * blockDim.x + threadIdx.x;
            int y2 = blockIdx.y * blockDim.y + threadIdx.y;
            int w2 = width / 2;
            int h2 = height / 2;
            if (x2 >= w2 || y2 >= h2) return;

            int x = x2 * 2;
            int y = y2 * 2;
            int plane = w2 * h2;
            int idx2 = y2 * w2 + x2;

            float v00 = fmaxf(d_nchw[0 * plane + idx2], 0.0f);
            float v01 = fmaxf(d_nchw[1 * plane + idx2], 0.0f);
            float v10 = fmaxf(d_nchw[2 * plane + idx2], 0.0f);
            float v11 = fmaxf(d_nchw[3 * plane + idx2], 0.0f);

            if (inv_gamma != 1.0f) {
                v00 = powf(v00, inv_gamma);
                v01 = powf(v01, inv_gamma);
                v10 = powf(v10, inv_gamma);
                v11 = powf(v11, inv_gamma);
            }

            d_raw[y * width + x] = v00;
            d_raw[y * width + (x + 1)] = v01;
            d_raw[(y + 1) * width + x] = v10;
            d_raw[(y + 1) * width + (x + 1)] = v11;
        }

        __global__ void undo_p50_normalize_kernel(
            float* __restrict__ d_raw,
            size_t num_pixels,
            float inv_gain)
        {
            const size_t idx = static_cast<size_t>(blockIdx.x) * blockDim.x + threadIdx.x;
            const size_t stride = static_cast<size_t>(blockDim.x) * gridDim.x;

            for (size_t i = idx; i < num_pixels; i += stride) {
                d_raw[i] *= inv_gain;
            }
        }

        inline bool is_valid_positive_gain(float v) {
            // 同時擋掉 <= 0、NaN、以及過大/Inf（NaN 做比較會是 false，因此會被擋掉）
            return (v > 1e-8f) && (v < 1e30f);
        }
    } // namespace

    void launch_wbl_cuda(float* d_raw, int width, int height,
        float black, float white, cudaStream_t stream) {
        size_t n = static_cast<size_t>(width) * height;
        float denom = white - black;
        float inv_range = (denom != 0.0f) ? (1.0f / denom) : 1.0f;
        const int block = 256;
        int grid = static_cast<int>((n + block - 1) / block);
        wbl_kernel<<<grid, block, 0, stream>>> (d_raw, n, black, inv_range);
    }

    void launch_bayer_gain_cuda(
        float* d_raw, int width, int height,
        const BayerGain2x2& gain, cudaStream_t stream) {
        dim3 block(16, 16);
        dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
        bayer_gain_kernel <<<grid, block, 0, stream >>> (d_raw, width, height, gain);
    }

    void launch_demosaic_rggb_cuda(const float* d_raw, float* d_bgr,
        int width, int height, cudaStream_t stream) {
        dim3 block(16, 16);
        dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
        demosaic_rggb_kernel<<<grid, block, 0, stream>>>(d_raw, d_bgr, width, height);
    }

    void launch_ccm_gamma_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height,
        const float ccm[9], bool do_ccm,
        float gamma, bool do_gamma,
        cudaStream_t stream) {
        // 9 個 float 很小，直接用 constant memory 或每幀 stack/預配緩衝區比 cudaMallocAsync 更穩
        float* d_ccm = nullptr;
        if (do_ccm && ccm) {
            cudaMallocAsync(&d_ccm, sizeof(float) * 9, stream);
            cudaMemcpyAsync(d_ccm, ccm, sizeof(float) * 9, cudaMemcpyHostToDevice, stream);
        }

        size_t n = static_cast<size_t>(width) * height;
        const int block = 256;
        int grid = static_cast<int>((n + block - 1) / block);
        ccm_gamma_kernel<<<grid, block, 0, stream>>> (
            d_bgr_in, d_bgr_out, n, d_ccm, do_ccm, gamma, do_gamma);

        if (d_ccm) {
            cudaFreeAsync(d_ccm, stream);
        }
    }

    void launch_sharpen_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height,
        float strength, bool do_sharpen,
        cudaStream_t stream) {
        dim3 block(16, 16);
        dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
        sharpen_bgr_kernel <<<grid, block, 0, stream>>> (
            d_bgr_in, d_bgr_out, width, height, strength);
    }

    void launch_clamp01_raw_cuda(float* d_raw, int width, int height, cudaStream_t stream) {
        if (d_raw == nullptr || width <= 0 || height <= 0) return;
        dim3 block(16, 16);
        dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
        clamp01_raw_kernel <<<grid, block, 0, stream>>> (d_raw, width, height);
    }

    void launch_clamp01_bgr_cuda(const float* d_bgr_in, float* d_bgr_out,
        int width, int height,
        cudaStream_t stream) {
        if (d_bgr_in == nullptr || d_bgr_out == nullptr || width <= 0 || height <= 0) {
            return;
        }
        dim3 block(16, 16);
        dim3 grid((width + block.x - 1) / block.x, (height + block.y - 1) / block.y);
        clamp01_bgr_kernel <<<grid, block, 0, stream>>> (
            d_bgr_in, d_bgr_out, width, height);
    }

    bool compute_rggb_g_histogram_cuda(
        const float* d_raw, int width, int height,
        float max_val, uint32_t h_hist[256], cudaStream_t stream)
    {
        if (!d_raw || width <= 0 || height <= 0 || max_val <= 0.0f) return false;
        if ((width % 2) != 0 || (height % 2) != 0) return false;

        uint32_t* d_hist = nullptr;
        if (cudaMallocAsync(&d_hist, sizeof(uint32_t) * 256, stream) != cudaSuccess) {
            return false;
        }
        if (cudaMemsetAsync(d_hist, 0, sizeof(uint32_t) * 256, stream) != cudaSuccess) {
            cudaFreeAsync(d_hist, stream);
            return false;
        }

        const size_t total_pairs = static_cast<size_t>(width / 2) * static_cast<size_t>(height / 2);
        const int block = 256;
        int grid = static_cast<int>((total_pairs + block - 1) / block);
        if (grid > 1024) grid = 1024;
        if (grid < 1) grid = 1;

        rggb_g_hist256_kernel << <grid, block, 0, stream >> > (
            d_raw, width, height, 1.0f / max_val, d_hist);

        cudaError_t err = cudaMemcpyAsync(
            h_hist, d_hist, sizeof(uint32_t) * 256, cudaMemcpyDeviceToHost, stream);
        cudaFreeAsync(d_hist, stream);
        if (err != cudaSuccess) return false;

        return cudaStreamSynchronize(stream) == cudaSuccess;
    }

    void launch_pack_bayer_rggb_to_nchw_gamma_cuda(
        const float* d_raw, float* d_nchw, int width, int height, float gamma, cudaStream_t stream)
    {
        int w2 = width / 2;
        int h2 = height / 2;
        dim3 block(16, 16);
        dim3 grid((w2 + block.x - 1) / block.x, (h2 + block.y - 1) / block.y);
        pack_bayer_rggb_to_nchw_gamma_kernel <<<grid, block, 0, stream >>> (
            d_raw, d_nchw, width, height, gamma);
    }

    void launch_unpack_nchw_to_bayer_rggb_gamma_cuda(
        const float* d_nchw, float* d_raw, int width, int height, float inv_gamma, cudaStream_t stream)
    {
        int w2 = width / 2;
        int h2 = height / 2;
        dim3 block(16, 16);
        dim3 grid((w2 + block.x - 1) / block.x, (h2 + block.y - 1) / block.y);
        unpack_nchw_to_bayer_rggb_gamma_kernel <<<grid, block, 0, stream >>> (
            d_nchw, d_raw, width, height, inv_gamma);
    }

    void undo_p50_normalize_cuda(
        float* d_raw,
        int width,
        int height,
        float norm_gain_applied,
        cudaStream_t stream)
    {
        if (!d_raw || width <= 0 || height <= 0) return;
        if (!is_valid_positive_gain(norm_gain_applied)) return;

        const size_t num_pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
        const float inv_gain = 1.0f / norm_gain_applied;

        constexpr int kBlockSize = 256;
        size_t needed_blocks = (num_pixels + kBlockSize - 1) / kBlockSize;
        if (needed_blocks == 0) return;

        constexpr size_t kMaxGrid = 1024;
        const int grid_size = static_cast<int>(needed_blocks < kMaxGrid ? needed_blocks : kMaxGrid);

        undo_p50_normalize_kernel << <grid_size, kBlockSize, 0, stream >>> (
            d_raw, num_pixels, inv_gain);
    }
} // namespace isp_gpu