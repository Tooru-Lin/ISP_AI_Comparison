#pragma once

#ifdef _WIN32
#ifdef ISP_DLL_EXPORT
#define ISP_API __declspec(dllexport)
#else
#define ISP_API __declspec(dllimport)
#endif
#else
#define ISP_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

    // ========================================
    // ���~�X�w�q (ErrCode �ର int)
    // ========================================
    typedef enum {
        ISP_OK = 0,
        ISP_FileOpenFailed = 1,
        ISP_UnpackFailed = 2,
        ISP_EmptyImage = 3,
        ISP_InvalidInput = 4,
        ISP_DemosaicFailed = 5,
        ISP_ColorCorrectionFailed = 6,
        ISP_ToneMappingFailed = 7,
        ISP_SharpeningFailed = 8,
        ISP_PreviewFailed = 9,
        ISP_Exception = 10,
        ISP_Unknown = 11
    } ISP_ErrCode;

    // AWB ��k�T�|
    typedef enum ISP_AWB_Method {
        ISP_AWB_Default = 1,
        ISP_AWB_GrayWorld = 2,
        ISP_AWB_WhitePoint = 3
    } ISP_AWB_Method;

    typedef enum ISP_Denoise_Method {
        ISP_Denoise_Default = 1,
        ISP_Denoise_AI = 2
#if defined(ENABLE_TENSORRT)
        , ISP_Denoise_AI_TensorRT = 3
#endif
    } ISP_Denoise_Method;

    // ========================================
    // ISP �v���B�z�W�U�嵲�c��
    // �Ω�O�s C++ ISP ������w
    // ========================================
    typedef struct ISP_Context {
        void* isp_instance;  // ���V C++ ISP ���󪺫��w
    } ISP_Context;

    // ========================================
    // Mat ��Ƶ��c (²�ƪ����A�Ω�� DLL ���)
    // ========================================
    typedef struct {
        unsigned char* data;
        int rows;
        int cols;
        int channels;
        int type;  // OpenCV type (CV_8U, CV_32F, etc.)
        int step;  // ��B�� (bytes)
    } ISP_Mat;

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

    extern "C" ISP_API void FreeISPMat(ISP_Mat* mat) {
        if (!mat) return;
        if (mat->data) {
            delete[] mat->data;
            mat->data = nullptr;
        }
        mat->rows = 0;
        mat->cols = 0;
        mat->channels = 0;
        mat->type = 0;
        mat->step = 0;
    }
    // ========================================
    // �ͩR�g���޲z���
    // ========================================

    // �Ы� ISP �W�U��
    ISP_API ISP_Context* ISP_Create(void);

    // �P�� ISP �W�U��
    ISP_API void ISP_Destroy(ISP_Context* ctx);

    // ========================================
    // �Ѽƾާ@���
    // ========================================

    /* �]�w Bool �Ѽơ]�Ҧp "DoAWB", "DoDenoise", "DoCCM" ���^ */
    ISP_ErrCode ISP_SetParamBool(ISP_Context* ctx, const char* key, bool value);

    /* �]�w AWB ��k */
    ISP_ErrCode ISP_SetParamAWB(ISP_Context* ctx, ISP_AWB_Method method);

    /* �]�w Denoise ��k */
    ISP_ErrCode ISP_SetParamDenoise(ISP_Context* ctx, ISP_Denoise_Method method);
    // ========================================
    // �v���B�z���
    // ========================================

    // �q RAW �ɮץ[���v��
    ISP_API ISP_ErrCode ISP_LoadRawWithLibRaw(
        ISP_Context* ctx,
        const char* filename,
        int* width,
        int* height,
        int* black,
        int* white,
        float* cam_mul,      // ��X�G4 �� float ���}�C
        ISP_Mat* cam_rgb,   // ��X�G3x3 �x�}
        ISP_Mat* raw32);     // ��X�G��l�v��

    // �¥չq���ե�
    ISP_API ISP_ErrCode ISP_BlackAndWhiteLevelCorrection(
        ISP_Context* ctx,
        ISP_Mat* raw,
        float black_level,
        float white_level);

    // Denoise_Bilateral
    ISP_API ISP_ErrCode ISP_Denoise_Bilateral(
        ISP_Context* ctx,
        ISP_Mat* raw,
        float sigmaColor, 
        float sigmaSpace);
    

    // Demosaic
    ISP_API ISP_ErrCode ISP_Demosaic(
        ISP_Context* ctx,
        ISP_Mat* raw,
        ISP_Mat* out_bgr32);

    // �p���m�ե��x�} (CCM)�A�����Gccm = xyz_srgb * cam_xyz
    ISP_API ISP_ErrCode ISP_CalculateCCM(
        ISP_Mat* xyz_srgb,    // ��J�GXYZ��sRGB �x�} (3x3)
        ISP_Mat* cam_xyz,     // ��J�G�۾� RGB��XYZ �x�} (3x3)
        ISP_Mat* out_ccm);    // ��X�G�p�⵲�G�� CCM �x�} (3x3)

    // ��m�ե�
    ISP_API ISP_ErrCode ISP_ColorCorrection(
        ISP_Context* ctx,
        ISP_Mat* img,
        ISP_Mat* ccm);

    // �M�� pre_mul
    ISP_API ISP_ErrCode ISP_ApplyPreMul(
        ISP_Context* ctx,
        ISP_Mat* img,
        const float* pre_mul);

    // �p�� AWB Gain - Gray World
    ISP_API ISP_ErrCode ISP_CalAWBGain_GrayWorld(
        ISP_Context* ctx,
        ISP_Mat* img,
        double* gain_R,
        double* gain_G,
        double* gain_B);

    // �p�� AWB Gain - White Patch
    ISP_API ISP_ErrCode ISP_CalAWBGain_WhitePatch(
        ISP_Context* ctx,
        ISP_Mat* img,
        double* gain_R,
        double* gain_G,
        double* gain_B);

    // �M�� AWB Gain
    ISP_API ISP_ErrCode ISP_ApplyAWBGain(
        ISP_Context* ctx,
        ISP_Mat* raw,
        int height,
        int width,
        double gainR,
        double gainG,
        double gainB);

    // �ϥ� P50 �G�װ��n���ե�
    //ISP_API ISP_ErrCode ISP_NormalizeExposureByP50(
    //    ISP_Context* ctx,
    //    ISP_Mat* img,
    //    float Target_P50);

    //// �ϥ� P50 �G�װ��n���ե�
    ISP_API ISP_ErrCode ISP_NormalizeExposureByP50_RGGB(
        ISP_Context* ctx,
        ISP_Mat* img,
        float Target_P50);

    // ��լM�g
    ISP_API ISP_ErrCode ISP_GammaCorrection(
        ISP_Context* ctx,
        ISP_Mat* img,
        float gamma);

    // �U��
    ISP_API ISP_ErrCode ISP_Sharpening(
        ISP_Context* ctx,
        ISP_Mat* img,
        double sharpening_level);

    // �w��
    ISP_API ISP_ErrCode ISP_ShowPreview(
        ISP_Context* ctx,
        ISP_Mat* img,
        const char* title,
        double scale,
        int auto_contrast);

    // ========================================
    // Mat �޲z���
    // ========================================

    // �Ы� Mat
    ISP_API ISP_Mat* ISP_Mat_Create(int rows, int cols, int type);

    // ���� Mat
    ISP_API void ISP_Mat_Release(ISP_Mat* mat);

    // �ƻs Mat
    ISP_API ISP_Mat* ISP_Mat_Clone(ISP_Mat* mat);

    // ���o Mat ��T
    ISP_API void ISP_Mat_GetInfo(ISP_Mat* mat, int* rows, int* cols, int* channels, int* type);

    // �]�w/���J ONNX �ҫ��]�s�b�� ISP ���󤺡^
    // ctx: ISP �W�U��
    // modelPath: NULL ���������|�r�� (ANSI)
    // �^�� ISP_ErrCode
    ISP_API ISP_ErrCode ISP_SetAiDenoiseModel(ISP_Context* ctx, const char* modelPath);

    // �ϥΫ��w modelPath ���@���ʱ��ס]���ק� ctx ���w���J�ҫ��^
    // raw: ��J Bayer �� raw Mat�]�ѩI�s�ݫO�Ү榡�^
    // out_bgr32: ��X 3-channel CV_32F BGR�]�Ѩ禡�t�m�A�I�s�ݭt�d ISP_Mat_Release�^
    // modelPath: �Y�� NULL�A�欰���P ISP_AiDenoise�]�ϥΤw���J�ҫ��^
    // �^�� ISP_ErrCode
    ISP_API ISP_ErrCode ISP_AiDenoiseWithModel(
        ISP_Context* ctx,
        ISP_Mat* raw,
        const char* modelPath);

    // �ϥΥ��e�z�L ISP_SetAiDenoiseModel ���J���ҫ��i�����
    ISP_API ISP_ErrCode ISP_AiDenoise(
        ISP_Context* ctx,
        ISP_Mat* raw);

    ISP_API ISP_ErrCode ISP_Measure(
        ISP_Context* ctx,
        ISP_Mat* raw,
        ISP_Mat* out_bgr32,
        const int width,
        const int height,
        const int black,
        const int white,
        const float Norm_Target,
        const float* cam_mul,
        ISP_Mat* ccm,
        const char* modelPath,
        ISP_StageTimingsMs* out_timings
    );

    ISP_API ISP_ErrCode ISP_Measure_GPU(
        ISP_Context* ctx,
        ISP_Mat* raw,
        ISP_Mat* out_bgr32,
        const int width,
        const int height,
        const int black,
        const int white,
        const float Norm_Target,
        const float* cam_mul,
        ISP_Mat* ccm,
        const char* modelPath,
        ISP_StageTimingsMs* out_timings
    );
#ifdef __cplusplus
}
#endif