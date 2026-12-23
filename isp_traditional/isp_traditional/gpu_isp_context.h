#pragma once
#include "ISP.h"        // 必須有，否則 ISP:: 不成立
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>

struct ISP::GpuIspContext {
    int width = 0;
    int height = 0;
    bool initialized = false;

    cudaStream_t stream = nullptr;

    // Pinned Host（加速 H2D / D2H）
    float* h_raw = nullptr;
    float* h_bgr = nullptr;

    // Device Buffers（Bayer 域 + BGR 域各留 ping-pong，避免非原地覆寫）
    float* d_raw_in  = nullptr;
    float* d_raw_out = nullptr;
    float* d_bgr_a   = nullptr;
    float* d_bgr_b   = nullptr;

    size_t raw_bytes() const { return static_cast<size_t>(width) * height * sizeof(float); }
    size_t bgr_bytes() const { return raw_bytes() * 3; }
};