#include "isp_gpu_denoise.h"
#include <cuda_runtime.h>
#include <math.h>

namespace {

    __device__ __forceinline__ int reflect101_idx(int i, int n) {
        if (n <= 1) return 0;
        while (i < 0 || i >= n) {
            if (i < 0) i = -i;
            if (i >= n) i = 2 * (n - 1) - i;
        }
        return i;
    }

    // �� RGGB �|�Ӥl�q�D�U�۰� 5x5 bilateral filter�]���� d = 5 ���l���˺���^
    __global__ void bilateral_rggb_kernel(
    const float* __restrict__ d_in,
    float* __restrict__ d_out,
    int width,
    int height,
    int radius,
    float inv_color,
    float inv_space)
{
    const int x2 = blockIdx.x * blockDim.x + threadIdx.x;
    const int y2 = blockIdx.y * blockDim.y + threadIdx.y;
    const int w2 = width / 2;
    const int h2 = height / 2;
    if (x2 >= w2 || y2 >= h2) return;

    const int base_x = x2 * 2;
    const int base_y = y2 * 2;

    // RGGB 4 個子像素：(0,0)=R, (1,0)=Gr, (0,1)=Gb, (1,1)=B
    const int ox[4] = { 0, 1, 0, 1 };
    const int oy[4] = { 0, 0, 1, 1 };

    for (int c = 0; c < 4; ++c) {
        const int sx = x2;
        const int sy = y2;
        const int center_idx = (sy * 2 + oy[c]) * width + (sx * 2 + ox[c]);
        const float center = d_in[center_idx];

        float sum_w = 0.0f;
        float sum_val = 0.0f;

        for (int dy = -radius; dy <= radius; ++dy) {
            const int nsy = reflect101_idx(sy + dy, h2);
            for (int dx = -radius; dx <= radius; ++dx) {
                const int nsx = reflect101_idx(sx + dx, w2);
                const float val = d_in[(nsy * 2 + oy[c]) * width + (nsx * 2 + ox[c])];

                const float d_space = static_cast<float>(dx * dx + dy * dy);
                const float d_color = val - center;

                const float w = expf(-d_space * inv_space) * expf(-(d_color * d_color) * inv_color);
                sum_val += w * val;
                sum_w += w;
            }
        }

        d_out[center_idx] = (sum_w > 1e-8f) ? (sum_val / sum_w) : center;
    }
}

} // namespace

bool run_bilateral_denoise_cuda(
    const float* d_raw_in,
    float* d_raw_out,
    int width,
    int height,
    cudaStream_t stream,
    int d,
    float sigma_color,
    float sigma_space)
{
    if (!d_raw_in || !d_raw_out || width <= 0 || height <= 0) return false;
    if ((width % 2) != 0 || (height % 2) != 0) return false;
    if (!(sigma_color > 0.0f) || !(sigma_space > 0.0f) ||
        !std::isfinite(sigma_color) || !std::isfinite(sigma_space)) return false;

    const int radius = (d > 0) ? (d / 2) : 3;
    const float inv_color = 1.0f / (2.0f * sigma_color * sigma_color);
    const float inv_space = 1.0f / (2.0f * sigma_space * sigma_space);

    const int w2 = width / 2;
    const int h2 = height / 2;

    dim3 block(16, 16);
    dim3 grid((w2 + block.x - 1) / block.x, (h2 + block.y - 1) / block.y);

    cudaGetLastError();
    bilateral_rggb_kernel << <grid, block, 0, stream >> > (
        d_raw_in, d_raw_out, width, height, radius, inv_color, inv_space);

    return (cudaGetLastError() == cudaSuccess);
}