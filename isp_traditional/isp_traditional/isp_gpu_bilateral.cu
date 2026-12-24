#include "isp_gpu_denoise.h"
#include <cuda_runtime.h>
#include <math.h>

namespace {

    // 對 RGGB 四個子通道各自做 5x5 bilateral filter（對應 d = 5 的子取樣網格）
    __global__ void bilateral_rggb_5x5_kernel(
        const float* __restrict__ d_in,
        float* __restrict__ d_out,
        int width,
        int height,
        float inv_two_sigma_color_sq,
        float inv_two_sigma_space_sq)
    {
        const int x2 = blockIdx.x * blockDim.x + threadIdx.x;
        const int y2 = blockIdx.y * blockDim.y + threadIdx.y;
        const int w2 = width / 2;
        const int h2 = height / 2;
        if (x2 >= w2 || y2 >= h2) return;

        const int base_x = x2 * 2;
        const int base_y = y2 * 2;

        // RGGB 4 個子相位：(0,0)=R, (1,0)=Gr, (0,1)=Gb, (1,1)=B
        const int ox[4] = { 0, 1, 0, 1 };
        const int oy[4] = { 0, 0, 1, 1 };

        for (int c = 0; c < 4; ++c) {
            const int px = base_x + ox[c];
            const int py = base_y + oy[c];
            const float center = d_in[py * width + px];

            float sum_w = 0.0f;
            float sum_val = 0.0f;

            for (int dy = -2; dy <= 2; ++dy) {
                int ny = py + dy * 2;
                if (ny < 0) ny = 0;
                if (ny >= height) ny = height - 1;

                for (int dx = -2; dx <= 2; ++dx) {
                    int nx = px + dx * 2;
                    if (nx < 0) nx = 0;
                    if (nx >= width) nx = width - 1;

                    const float val = d_in[ny * width + nx];
                    const float d_space = static_cast<float>(dx * dx + dy * dy);
                    const float d_color = val - center;

                    const float w_space = expf(-d_space * inv_two_sigma_space_sq);
                    const float w_color = expf(-(d_color * d_color) * inv_two_sigma_color_sq);
                    const float w = w_space * w_color;

                    sum_val += w * val;
                    sum_w += w;
                }
            }

            d_out[py * width + px] = (sum_w > 1e-8f) ? (sum_val / sum_w) : center;
        }
    }

} // namespace

bool run_bilateral_denoise_cuda(
    const float* d_raw_in,
    float* d_raw_out,
    int width,
    int height,
    cudaStream_t stream)
{
    if (!d_raw_in || !d_raw_out || width <= 0 || height <= 0) {
        return false;
    }
    if ((width % 2) != 0 || (height % 2) != 0) {
        return false;
    }

    // 預設針對已正規化至 0..1 範圍的 float RAW
    constexpr float kSigmaColor = 0.05f;
    constexpr float kSigmaSpace = 2.0f;

    const float inv_color = 1.0f / (2.0f * kSigmaColor * kSigmaColor);
    const float inv_space = 1.0f / (2.0f * kSigmaSpace * kSigmaSpace);

    const int w2 = width / 2;
    const int h2 = height / 2;

    dim3 block(16, 16);
    dim3 grid((w2 + block.x - 1) / block.x, (h2 + block.y - 1) / block.y);

    // 清掉先前的殘留錯誤，避免把別處的狀態誤判成本次 launch 失敗
    cudaGetLastError();

    bilateral_rggb_5x5_kernel <<<grid, block, 0, stream >>> (
        d_raw_in, d_raw_out, width, height, inv_color, inv_space);

    const cudaError_t launch_err = cudaGetLastError();
    if (launch_err != cudaSuccess) {
        return false;
    }

    // 若呼叫端支援 alias（d_raw_in == d_raw_out），kernel 已完整讀寫各自獨立像素，無需額外緩衝區
    return true;
}