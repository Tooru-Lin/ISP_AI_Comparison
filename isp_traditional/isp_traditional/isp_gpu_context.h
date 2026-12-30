#pragma once
#include <cuda_runtime.h>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>

struct GpuEventPair {
    cudaEvent_t start = nullptr;
    cudaEvent_t stop = nullptr;
};

struct GpuPipelineEvents {
    GpuEventPair h2d;
    GpuEventPair wbl;
    GpuEventPair awb;
    GpuEventPair normalize;
    GpuEventPair denoise;
    GpuEventPair demosaic;
    GpuEventPair ccm_gamma; // �Y��}�N�令 ccm / gamma �U�@��
    GpuEventPair sharpen;
    GpuEventPair d2h;
    bool ok = false;

    explicit GpuPipelineEvents(cudaStream_t) {
        auto create_pair = [](GpuEventPair& p) {
            return cudaEventCreate(&p.start) == cudaSuccess &&
                cudaEventCreate(&p.stop) == cudaSuccess;
            };
        ok = create_pair(h2d) && create_pair(wbl) && create_pair(awb) &&
            create_pair(normalize) && create_pair(denoise) &&
            create_pair(demosaic) && create_pair(ccm_gamma) &&
            create_pair(sharpen) && create_pair(d2h);
    }

    ~GpuPipelineEvents() {
        auto destroy_pair = [](GpuEventPair& p) {
            if (p.stop)  cudaEventDestroy(p.stop);
            if (p.start) cudaEventDestroy(p.start);
            };
        destroy_pair(h2d); destroy_pair(wbl); destroy_pair(awb);
        destroy_pair(normalize); destroy_pair(denoise); destroy_pair(demosaic);
        destroy_pair(ccm_gamma); destroy_pair(sharpen); destroy_pair(d2h);
    }
};

inline void record_start(const GpuEventPair& p, cudaStream_t s, bool enabled) {
    if (!enabled || !p.start) return;
    cudaError_t err = cudaEventRecord(p.start, s);
    if (err != cudaSuccess) {
        static bool logged = false;
        if (!logged) {
            std::cerr << "[Event][record_start] " << cudaGetErrorString(err)
                      << " start=" << static_cast<const void*>(p.start)
                      << " stream=" << static_cast<const void*>(s) << "\n";
            logged = true;
        }
    }
}

inline void record_stop(const GpuEventPair& p, cudaStream_t s, bool enabled) {
    if (!enabled || !p.stop) return;
    cudaError_t err = cudaEventRecord(p.stop, s);
    if (err != cudaSuccess) {
        static bool logged = false;
        if (!logged) {
            std::cerr << "[Event][record_stop] " << cudaGetErrorString(err)
                      << " stop=" << static_cast<const void*>(p.stop)
                      << " stream=" << static_cast<const void*>(s) << "\n";
            logged = true;
        }
    }
}

inline double elapsed_ms(const GpuEventPair& p, bool enabled) {
    if (!enabled || !p.start || !p.stop) return 0.0;
    float ms = 0.0f;
    cudaError_t err = cudaEventElapsedTime(&ms, p.start, p.stop);
    if (err != cudaSuccess) {
        return 0.0;
    }
    return static_cast<double>(ms);
}

struct GpuIspContext {
    int width = 0;
    int height = 0;
    bool initialized = false;

    cudaStream_t stream = nullptr;

    // Pinned Host�]�[�t H2D / D2H�^
    float* h_raw = nullptr;
    float* h_bgr = nullptr;

    // Device Buffers�]Bayer �� + BGR ��U�d ping-pong�A�קK�D��a�мg�^
    float* d_raw_in  = nullptr;
    float* d_raw_out = nullptr;
    float* d_bgr_a   = nullptr;
    float* d_bgr_b   = nullptr;

    std::unique_ptr<GpuPipelineEvents> events;

    size_t raw_bytes() const { return static_cast<size_t>(width) * height * sizeof(float); }
    size_t bgr_bytes() const { return raw_bytes() * 3; }
};