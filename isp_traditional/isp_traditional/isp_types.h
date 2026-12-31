#ifndef ISP_ABI_TYPES_H
#define ISP_ABI_TYPES_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

    typedef enum ISP_ErrCode {
        OK = 0,
        FileOpenFailed = 1,
        UnpackFailed = 2,
        EmptyImage = 3,
        InvalidInput = 4,
        DenoiseFailed = 5,
        DemosaicFailed = 6,
        ColorCorrectionFailed = 7,
        ToneMappingFailed = 8,
        GammaFailed = 9,
        SharpeningFailed = 10,
        PreviewFailed = 11,
        Exception = 12,
        ISP_Unknown = 13
    } ISP_ErrCode;

    typedef enum ISP_BoolParamKey {
        DO_WBL = 0,
        DO_AWB = 1,
        DO_NORMALIZE = 2,
        DO_DENOISE = 3,
        DO_DEMOSAIC = 4,
        DO_CCM = 5,
        DO_GAMMA = 6,
        DO_SHARPEN = 7,
        COUNT = 8
    } ISP_BoolParamKey;

    typedef enum ISP_AWB_Method {
        AWB_Default = 1,
        GrayWorld = 2,
        WhitePoint = 3
    } ISP_AWB_Method;

    /* 保留枚舉值編號固定，不隨 ENABLE_TENSORRT 改變 ABI 數值 */
    typedef enum ISP_Denoise_Method {
        Denoise_Default = 1,
        AI_ONNX = 2,
        AI_TensorRT = 3
    } ISP_Denoise_Method;

    typedef struct ISP_StageTimingsMs {
        double h2d_or_pack;
        double wbl;
        double awb;
        double normalize;
        double denoise;
        double demosaic;
        double ccm;
        double gamma;
        double sharpen;
        double d2h_or_convert;
        double total_ms;
    } ISP_StageTimingsMs;

    struct TimingCommitGuard {
        ISP_StageTimingsMs* dst = nullptr;
        const ISP_StageTimingsMs* src = nullptr;
        bool commit = true;

        TimingCommitGuard(ISP_StageTimingsMs* out_dst, const ISP_StageTimingsMs& in_src)
            : dst(out_dst), src(&in_src) {
        }

        ~TimingCommitGuard() {
            if (commit && dst != nullptr && src != nullptr) {
                *dst = *src;
            }
        }
    };

#ifdef __cplusplus
}
#endif

#endif /* ISP_ABI_TYPES_H */