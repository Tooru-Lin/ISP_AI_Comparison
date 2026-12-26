// ========================================
// ISP C �y���]�˼h��{ (extern "C" DLL)
// ========================================

#define ISP_DLL_EXPORT
#include "isp_c.h"
#include "isp.h"
#include "isp_gpu_context.h"
#include <opencv2/opencv.hpp>
#include <iostream>
#include <cstring>
#include "isp_types.h"
// ========================================
// ���� ISP ��� (²�檺��ҼҦ�)
// ========================================
static ISP* g_isp_instance = nullptr;

// ========================================
// ���U��ơGcv::Mat �ഫ�� ISP_Mat
// ========================================
static void free_isp_mat_data(ISP_Mat* mat) {
    if (mat != nullptr && mat->data != nullptr) {
        delete[] mat->data;
        mat->data = nullptr;
    }
    if (mat != nullptr) {
        mat->rows = 0;
        mat->cols = 0;
        mat->channels = 0;
        mat->type = 0;
        mat->step = 0;
    }
}

static void set_isp_mat_metadata(ISP_Mat* out, const cv::Mat& mat) {
    if (!out) return;

    if (mat.empty()) {
        out->rows = 0;
        out->cols = 0;
        out->channels = 0;
        out->type = 0;
        out->step = 0;
        return;
    }

    out->rows = mat.rows;
    out->cols = mat.cols;
    out->channels = mat.channels();
    out->type = mat.type();
    out->step = static_cast<int>(mat.elemSize() * static_cast<size_t>(mat.cols));
}

static bool fill_isp_mat_from_cvmat(const cv::Mat& mat, ISP_Mat* out) {
    if (!out) return false;

    out->data = nullptr;
    set_isp_mat_metadata(out, cv::Mat()); // ���k�s metadata

    if (mat.empty()) {
        return true; // �ůx�}�w���^�ǡAdata �� nullptr
    }

    cv::Mat src = mat.isContinuous() ? mat : mat.clone();
    set_isp_mat_metadata(out, src);

    const size_t data_size = static_cast<size_t>(out->step) * static_cast<size_t>(out->rows);
    if (data_size == 0) {
        return true;
    }

    out->data = new unsigned char[data_size];
    std::memcpy(out->data, src.data, data_size);
    return true;
}


// ========================================
// ���U��ơGISP_Mat �ഫ�� cv::Mat
// ========================================
static cv::Mat isp_mat_to_cvmat(ISP_Mat* isp_mat) {
    if (isp_mat == nullptr || isp_mat->data == nullptr) {
        return cv::Mat();
    }

    // �إ� Mat�]�@�ɸ�ơA���ƻs�^
    cv::Mat result(isp_mat->rows, isp_mat->cols, isp_mat->type, isp_mat->data, isp_mat->step);
    return result;
}

ISP* get_isp_instance(ISP_Context* ctx) {
    if (ctx == nullptr || ctx->isp_instance == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<ISP*>(ctx->isp_instance);
}

// ========================================
// �ͩR�g���޲z��ƹ�{
// ========================================

ISP_Context* ISP_Create(void) {
    try {
        ISP_Context* ctx = new ISP_Context();
        ctx->isp_instance = new ISP();
        return ctx;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Create: " << ex.what() << std::endl;
        return nullptr;
    }
}

void ISP_Destroy(ISP_Context* ctx) {
    try {
        if (ctx != nullptr) {
            if (ctx->isp_instance != nullptr) {
                delete reinterpret_cast<ISP*>(ctx->isp_instance);
                ctx->isp_instance = nullptr;
            }
            delete ctx;
        }
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Destroy: " << ex.what() << std::endl;
    }
}

bool is_valid_bool_param_key(ISP_BoolParamKey key) noexcept {
    switch (key) {
    case DO_WBL:
    case DO_AWB:
    case DO_NORMALIZE:
    case DO_DENOISE:
    case DO_DEMOSAIC:
    case DO_CCM:
    case DO_GAMMA:
    case DO_SHARPEN:
        return true;
    case COUNT:
    default:
        return false;
    }
}

bool is_valid_awb_method(ISP_AWB_Method method) noexcept {
    switch (method) {
    case AWB_Default:
    case GrayWorld:
    case WhitePoint:
        return true;
    default:
        return false;
    }
}

bool is_valid_denoise_method(ISP_Denoise_Method method) noexcept {
    switch (method) {
    case Denoise_Default:
    case AI_ONNX:
        return true;
    case AI_TensorRT:
#if defined(ENABLE_TENSORRT)
        return true;
#else
        return false;
#endif
    default:
        return false;
    }
}

// ========================================
// �Ѽƾާ@��ƹ�{
// ========================================

ISP_ErrCode ISP_SetParamBool(ISP_Context* ctx, ISP_BoolParamKey key, bool value) {
    try {
        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        return static_cast<ISP_ErrCode>(isp->setParamBool(key, value));

        if (!is_valid_bool_param_key(key)) {
            std::cerr << "Invalid ISP_BoolParamKey in ISP_SetParamBool: "
                << static_cast<int>(key) << std::endl;
            return ISP_ErrCode::InvalidInput;
        }

        return isp->setParamBool(key, value);
    }
    catch (const std::invalid_argument& ex) {
        std::cerr << "Invalid argument in ISP_SetParamBoolByKey: " << ex.what() << std::endl;
        return ISP_ErrCode::InvalidInput;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_SetParamBoolByKey: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_SetParamAWB(ISP_Context* ctx, ISP_AWB_Method method) {
    try {
        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        if (!is_valid_awb_method(method)) {
            std::cerr << "Invalid ISP_AWB_Method in ISP_SetParamAWB: "
                << static_cast<int>(method) << std::endl;
            return ISP_ErrCode::InvalidInput;
        }

        return static_cast<ISP_ErrCode>(isp->setParamAWB(method));
    }
    catch (const std::invalid_argument& ex) {
        std::cerr << "Invalid argument in ISP_SetParamAWB: " << ex.what() << std::endl;
        return ISP_ErrCode::InvalidInput;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_SetParamAWB: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_SetParamDenoise(ISP_Context* ctx, ISP_Denoise_Method method) {
    try {
        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        if (!is_valid_denoise_method(method)) {
            std::cerr << "Invalid ISP_Denoise_Method in ISP_SetParamDenoise: "
                << static_cast<int>(method) << std::endl;
            return ISP_ErrCode::InvalidInput;
        }

        return static_cast<ISP_ErrCode>(isp->setParamDenoise(method));
    }
    catch (const std::invalid_argument& ex) {
        std::cerr << "Invalid argument in ISP_SetParamDenoise: " << ex.what() << std::endl;
        return ISP_ErrCode::InvalidInput;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_SetParamDenoise: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

// ========================================
// �v���B�z��ƹ�{
// ========================================

ISP_ErrCode ISP_LoadRawWithLibRaw(
    ISP_Context* ctx,
    const char* filename,
    int* width,
    int* height,
    int* black,
    int* white,
    float* cam_mul,
    ISP_Mat* cam_rgb,
    ISP_Mat* raw32) {
    try {
        if (ctx == nullptr || filename == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);

        int w, h, b, wh;
        std::vector<float> cam_mul_vec;
        cv::Mat cam_rgb_mat, raw32_mat;

        ISP_ErrCode ec = isp->loadRawWithLibRaw(
            filename,
            w, h, b, wh,
            cam_mul_vec,
            cam_rgb_mat, 
            raw32_mat);

        if (ec != ISP_ErrCode::OK) {
            return static_cast<ISP_ErrCode>(ec);
        }

        // �ƻs��X�Ѽ�
        *width = w;
        *height = h;
        *black = b;
        *white = wh;

        // �ƻs�}�C
        for (int i = 0; i < 4; i++) {
            cam_mul[i] = cam_mul_vec[i];
        }

        // �ഫ Mat
        fill_isp_mat_from_cvmat(cam_rgb_mat, cam_rgb);
        fill_isp_mat_from_cvmat(raw32_mat, raw32);

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_LoadRawWithLibRaw: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_BlackAndWhiteLevelCorrection(
    ISP_Context* ctx,
    ISP_Mat* raw,
    float black_level,
    float white_level) {
    try {
        if (ctx == nullptr || raw == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat raw_mat = isp_mat_to_cvmat(raw);

        ISP_ErrCode ec = isp->blackAndWhiteLevelCorrection(raw_mat, black_level, white_level);

        // �ƻs�ק�^ ISP_Mat
        memcpy(raw->data, raw_mat.data, raw->step * raw->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_BlackAndWhiteLevelCorrection: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}


ISP_ErrCode ISP_Denoise_Bilateral(
    ISP_Context* ctx,
    ISP_Mat* raw,
    float sigmaColor,
    float sigmaSpace) {
    try {
        if (ctx == nullptr || raw == nullptr || raw->data == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }
        if (raw->rows <= 0 || raw->cols <= 0 || raw->step <= 0) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        ISP_ErrCode ec = isp->Denoise_Bilateral(raw_mat, sigmaColor, sigmaSpace);

        if (ec == ISP_ErrCode::OK && raw_mat.data != nullptr && raw_mat.data != raw->data) {
            size_t copy_bytes = static_cast<size_t>(raw->step) * static_cast<size_t>(raw->rows);
            size_t mat_bytes = raw_mat.step * static_cast<size_t>(raw_mat.rows);
            if (mat_bytes >= copy_bytes) {
                std::memcpy(raw->data, raw_mat.data, copy_bytes);
            }
        }

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Denoise_Bilateral: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}


ISP_ErrCode ISP_Demosaic(
    ISP_Context* ctx,
    ISP_Mat* raw,
    ISP_Mat* out_bgr32) {
    try {
        if (ctx == nullptr || raw == nullptr || out_bgr32 == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        cv::Mat out_mat;

        ISP_ErrCode ec = isp->demosaic(raw_mat, out_mat);

        if (ec == ISP_ErrCode::OK) {
            if (!fill_isp_mat_from_cvmat(out_mat, out_bgr32)) {
                return ISP_ErrCode::Exception;
            }
        }

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Demosaic: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_ColorCorrection(
    ISP_Context* ctx,
    ISP_Mat* img,
    ISP_Mat* ccm) {
    try {
        if (ctx == nullptr || img == nullptr || ccm == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        cv::Mat img_mat = isp_mat_to_cvmat(img);
        cv::Mat ccm_mat = isp_mat_to_cvmat(ccm);
        if (img_mat.empty() || ccm_mat.empty()) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP_ErrCode ec = isp->colorCorrection(img_mat, ccm_mat);

        
        if (ec == ISP_ErrCode::OK) {
            // �Y colorCorrection �O��a�ק� img_mat�A�u�P�B metadata�A���мg img->data
            set_isp_mat_metadata(img, img_mat);
        }

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_ColorCorrection: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_ApplyPreMul(
    ISP_Context* ctx,
    ISP_Mat* img,
    const float* pre_mul) {
    try {
        if (ctx == nullptr || img == nullptr || pre_mul == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        std::vector<float> pre_mul_vec(pre_mul, pre_mul + 3);
        ISP_ErrCode ec = isp->applyPreMul(img_mat, pre_mul_vec);

        // �ƻs�ק�^ ISP_Mat
        memcpy(img->data, img_mat.data, img->step * img->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_ApplyPreMul: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_CalAWBGain_GrayWorld(
    ISP_Context* ctx,
    ISP_Mat* img,
    double* gain_R,
    double* gain_G,
    double* gain_B) {
    try {
        if (ctx == nullptr || img == nullptr || gain_R == nullptr || gain_G == nullptr || gain_B == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        ISP_ErrCode ec = isp->calAWBGain_GrayWorld(img_mat, *gain_R, *gain_G, *gain_B);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_CalAWBGain_GrayWorld: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_CalAWBGain_WhitePatch(
    ISP_Context* ctx,
    ISP_Mat* img,
    double* gain_R,
    double* gain_G,
    double* gain_B) {
    try {
        if (ctx == nullptr || img == nullptr || gain_R == nullptr || gain_G == nullptr || gain_B == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        ISP_ErrCode ec = isp->calAWBGain_WhitePatch(img_mat, *gain_R, *gain_G, *gain_B);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_CalAWBGain_WhitePatch: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_ApplyAWBGain(
    ISP_Context* ctx,
    ISP_Mat* raw,
    int height,
    int width,
    double gainR,
    double gainG,
    double gainB) {
    try {
        if (ctx == nullptr || raw == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat raw_mat = isp_mat_to_cvmat(raw);

        ISP_ErrCode ec = isp->applyAWBGain(raw_mat, height, width, gainR, gainG, gainB);

        // �ƻs�ק�^ ISP_Mat
        memcpy(raw->data, raw_mat.data, raw->step * raw->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_ApplyAWBGain: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_NormalizeExposureByP50_RGGB(
    ISP_Context* ctx,
    ISP_Mat* raw,
    float Target_P50) {
    try {
        if (ctx == nullptr || raw == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat raw_mat = isp_mat_to_cvmat(raw);

        ISP_ErrCode ec = isp->normalizeExposureByP50_RGGB(raw_mat, Target_P50);

        // �ƻs�ק�^ ISP_Mat
        memcpy(raw->data, raw_mat.data, raw->step * raw->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_NormalizeExposureByP50_RGGB: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}



ISP_ErrCode ISP_GammaCorrection(
    ISP_Context* ctx,
    ISP_Mat* img,
    float gamma) {
    try {
        if (ctx == nullptr || img == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        ISP_ErrCode ec = isp->gammaCorrection(img_mat, gamma);

        // �ƻs�ק�^ ISP_Mat
        memcpy(img->data, img_mat.data, img->step * img->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_ApplyToneMapping: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_Sharpening(
    ISP_Context* ctx,
    ISP_Mat* img,
    double sharpening_level) {
    try {
        if (ctx == nullptr || img == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        ISP_ErrCode ec = isp->sharpening(img_mat, sharpening_level);

        // �ƻs�ק�^ ISP_Mat
        memcpy(img->data, img_mat.data, img->step * img->rows);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Sharpening: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_ShowPreview(
    ISP_Context* ctx,
    ISP_Mat* img,
    const char* title,
    double scale,
    int auto_contrast) {
    try {
        if (ctx == nullptr || img == nullptr || title == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        cv::Mat img_mat = isp_mat_to_cvmat(img);

        ISP_ErrCode ec = isp->showPreview(img_mat, title, scale, auto_contrast != 0);

        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_ShowPreview: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

// ========================================
// Mat �޲z��ƹ�{
// ========================================

ISP_Mat* ISP_Mat_Create(int rows, int cols, int type) {
    try {
        ISP_Mat* result = new ISP_Mat();
        cv::Mat mat(rows, cols, type);

        result->rows = rows;
        result->cols = cols;
        result->channels = mat.channels();
        result->type = type;
        result->step = static_cast<int>(mat.step);

        // �ƻs���
        const size_t data_size = static_cast<size_t>(mat.step) * static_cast<size_t>(rows);
        result->data = new unsigned char[data_size];
        memcpy(result->data, mat.data, data_size);

        return result;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Mat_Create: " << ex.what() << std::endl;
        return nullptr;
    }
}

void ISP_Mat_Release(ISP_Mat* mat) {
    try {
        if (mat != nullptr) {
            if (mat->data != nullptr) {
                delete[] mat->data;
            }
            delete mat;
        }
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Mat_Release: " << ex.what() << std::endl;
    }
}

ISP_Mat* ISP_Mat_Clone(ISP_Mat* mat) {
    try {
        if (mat == nullptr) {
            return nullptr;
        }

        ISP_Mat* result = new ISP_Mat();
        result->rows = mat->rows;
        result->cols = mat->cols;
        result->channels = mat->channels;
        result->type = mat->type;
        result->step = mat->step;

        // �ƻs���
        size_t data_size = mat->step * mat->rows;
        result->data = new unsigned char[data_size];
        memcpy(result->data, mat->data, data_size);

        return result;
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Mat_Clone: " << ex.what() << std::endl;
        return nullptr;
    }
}

// ========================================
// �x�}���k���U���
// �p��Gresult = mat1 (3x3) * mat2 (3x3) = result (3x3)
// ========================================
static ISP_Mat MatrixMultiply(const ISP_Mat& mat1, const ISP_Mat& mat2)
{
    // ���b�ˬd
    if (mat1.data == nullptr || mat2.data == nullptr ||
        mat1.rows != 3 || mat1.cols != 3 ||
        mat2.rows != 3 || mat2.cols != 3)
    {
        ISP_Mat empty = { nullptr, 0, 0, 0, 0, 0 };
        return empty;
    }

    // �ഫ�� cv::Mat �i��p��
    cv::Mat m1 = isp_mat_to_cvmat((ISP_Mat*)&mat1);
    cv::Mat m2 = isp_mat_to_cvmat((ISP_Mat*)&mat2);

    // �T�O�� CV_32F ����
    if (m1.type() != CV_32F) m1.convertTo(m1, CV_32F);
    if (m2.type() != CV_32F) m2.convertTo(m2, CV_32F);

    // ����x�}���k�Gresult = m1 * m2
    cv::Mat result = m1 * m2;

    // �ഫ�^ ISP_Mat


    ISP_Mat isp_result;
    isp_result.rows = result.rows;
    isp_result.cols = result.cols;
    isp_result.channels = result.channels();
    isp_result.type = result.type();
    isp_result.step = result.step;

    // �ƻs���
    size_t data_size = result.step * result.rows;
    isp_result.data = new unsigned char[data_size];
    memcpy(isp_result.data, result.data, data_size);

    return isp_result;
}

// ========================================
// �K�[�� DLL �ɥX����ơG�p�� CCM �x�}
// �\��G�p���m�ե��x�} (Color Correction Matrix)
// �����Gccm = xyz_srgb * cam_xyz
// ��J�ѼơG
//   - xyz_srgb: XYZ��sRGB �x�} (3x3)
//   - cam_xyz: �۾� RGB��XYZ �x�} (3x3)
// ��X�ѼơG
//   - out_ccm: �p�⵲�G�� CCM �x�} (3x3)
// �^�ǡG
//   - ISP_ErrCode::OK ���\
//   - ISP_ErrCode::InvalidInput ��J�L��
//   - ISP_ErrCode::Exception �ҥ~�o��
// ========================================
ISP_ErrCode ISP_CalculateCCM(
    ISP_Mat* xyz_srgb,
    ISP_Mat* cam_xyz,
    ISP_Mat* out_ccm)
{
    try
    {
        // ���b�ˬd
        if (xyz_srgb == nullptr || cam_xyz == nullptr || out_ccm == nullptr)
        {
            return ISP_ErrCode::InvalidInput;
        }

        // �ˬd�x�}���ĩ�
        if (xyz_srgb->data == nullptr || cam_xyz->data == nullptr)
        {
            return ISP_ErrCode::InvalidInput;
        }

        if (xyz_srgb->rows != 3 || xyz_srgb->cols != 3 ||
            cam_xyz->rows != 3 || cam_xyz->cols != 3)
        {
            std::cerr << "Invalid matrix dimensions for CCM calculation" << std::endl;
            return ISP_ErrCode::InvalidInput;
        }

        // ����x�}���k
        ISP_Mat result = MatrixMultiply(*xyz_srgb, *cam_xyz);

        if (result.data == nullptr)
        {
            std::cerr << "CCM calculation failed" << std::endl;
            return ISP_ErrCode::Exception;
        }

        // �ƻs���G���X�Ѽ�
        *out_ccm = result;

        return ISP_ErrCode::OK;
    }
    catch (const std::exception& ex)
    {
        std::cerr << "Exception in ISP_CalculateCCM: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

void ISP_Mat_GetInfo(ISP_Mat* mat, int* rows, int* cols, int* channels, int* type) {
    try {
        if (mat != nullptr) {
            *rows = mat->rows;
            *cols = mat->cols;
            *channels = mat->channels;
            *type = mat->type;
        }
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Mat_GetInfo: " << ex.what() << std::endl;
    }
}
ISP_ErrCode ISP_AiDenoiseWithModel(
    ISP_Context* ctx,
    ISP_Mat* raw,
    const char* modelPath)
{
    if (!ctx || !raw || !modelPath) return ISP_ErrCode::InvalidInput;
    try {
        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        if (!isp) return ISP_ErrCode::InvalidInput;

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        if (raw_mat.empty()) return ISP_ErrCode::InvalidInput;

        const unsigned char* old_data = raw->data;

        auto ec = isp->aiDenoiseWithModel(raw_mat, modelPath);
        if (ec != ISP_ErrCode::OK) return static_cast<ISP_ErrCode>(ec);

        if (raw_mat.data == old_data) {
            // ��a�ק�G�O�d����СA�ȧ�s����T
            set_isp_mat_metadata(raw, raw_mat);
        }
        else {
            // �������s�t�m�F�s�w�İϡG�������ª��A��J�s���]�ݷf�t C++ ������禡�^���^
            if (raw->data != nullptr) {
                delete[] raw->data;
                raw->data = nullptr;
            }
            if (!fill_isp_mat_from_cvmat(raw_mat, raw)) {
                return ISP_ErrCode::Exception;
            }
        }

        return ISP_ErrCode::OK;
    }
    catch (...) { return ISP_ErrCode::Exception; }
}


ISP_ErrCode ISP_SetAiDenoiseModel(ISP_Context* ctx, const char* modelPath)
{
    if (!ctx || !modelPath) return ISP_ErrCode::InvalidInput;
    try {
        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        if (!isp) return ISP_ErrCode::InvalidInput;
        return static_cast<ISP_ErrCode>(isp->setAiDenoiseModel(modelPath));
    }
    catch (...) { return ISP_ErrCode::Exception; }
}


ISP_ErrCode ISP_AiDenoise(ISP_Context* ctx, ISP_Mat* raw)
{
    if (!ctx || !raw) return ISP_ErrCode::InvalidInput;
    try {
        ISP* isp = reinterpret_cast<ISP*>(ctx->isp_instance);
        if (!isp) return ISP_ErrCode::InvalidInput;

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        if (raw_mat.empty()) return ISP_ErrCode::InvalidInput;

        const unsigned char* old_data = raw->data;

        auto ec = isp->aiDenoise(raw_mat);
        if (ec != ISP_ErrCode::OK) return static_cast<ISP_ErrCode>(ec);

        if (raw_mat.data == old_data) {
            set_isp_mat_metadata(raw, raw_mat);
        }
        else {
            if (raw->data != nullptr) {
                delete[] raw->data;
                raw->data = nullptr;
            }
            if (!fill_isp_mat_from_cvmat(raw_mat, raw)) {
                return ISP_ErrCode::Exception;
            }
        }

        return ISP_ErrCode::OK;
    }
    catch (...) { return ISP_ErrCode::Exception; }
}



ISP_ErrCode ISP_Measure(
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
    ) {
    try {
        if (ctx == nullptr || raw == nullptr || out_bgr32 == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }
        if (width <= 0 || height <= 0 || black < 0 || white <= black) {
            return ISP_ErrCode::InvalidInput;
        }
        if (cam_mul == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }
        std::vector<float> cam_mul_vec(cam_mul, cam_mul + 3);
        
        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        if (raw_mat.empty()) {
            return ISP_ErrCode::InvalidInput;
        }


        cv::Mat out_u8;
        cv::Mat out_mat;
        cv::Mat ccm_mat;
        if (ccm != nullptr) {
            ccm_mat = isp_mat_to_cvmat(ccm);
        }

        ISP_StageTimingsMs cpp_timings{};
        ISP_ErrCode ec = isp->measure(
            raw_mat, out_mat, height, width, black, white, Norm_Target,
            cam_mul_vec, ccm_mat, modelPath, &cpp_timings
        );

        if (ec != ISP_ErrCode::OK) {
            return static_cast<ISP_ErrCode>(ec);
        }
        if (ec == ISP_ErrCode::OK) {
            if (!out_mat.empty()) {
                // �� out_mat ��ڲ`�רM�w�O�_���W 255.0
                if (out_mat.depth() == CV_32F || out_mat.depth() == CV_64F) {
                    out_mat.convertTo(out_u8, CV_8UC3, 255.0);
                }
                else {
                    out_mat.convertTo(out_u8, CV_8UC3);
                }
            }
            if (!fill_isp_mat_from_cvmat(out_u8, out_bgr32)) {
                return ISP_ErrCode::Exception;
            }
        }
        if (ec == ISP_ErrCode::OK && out_timings != nullptr) {
            out_timings->h2d_or_pack = cpp_timings.h2d_or_pack;
            out_timings->wbl = cpp_timings.wbl;
            out_timings->awb = cpp_timings.awb;
            out_timings->normalize = cpp_timings.normalize;
            out_timings->denoise = cpp_timings.denoise;
            out_timings->demosaic = cpp_timings.demosaic;
            out_timings->ccm = cpp_timings.ccm;
            out_timings->gamma = cpp_timings.gamma;
            out_timings->sharpen = cpp_timings.sharpen;
            out_timings->d2h_or_convert = cpp_timings.d2h_or_convert;
            out_timings->total_ms = cpp_timings.total_ms;
        }
        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Measure: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}

ISP_ErrCode ISP_Measure_GPU(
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
    ) {
    try {
        if (ctx == nullptr || raw == nullptr || out_bgr32 == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }
        if (width <= 0 || height <= 0 || black < 0 || white <= black) {
            return ISP_ErrCode::InvalidInput;
        }
        if (cam_mul == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }
        std::vector<float> cam_mul_vec(cam_mul, cam_mul + 3);

        ISP* isp = get_isp_instance(ctx);
        if (isp == nullptr) {
            return ISP_ErrCode::InvalidInput;
        }

        cv::Mat raw_mat = isp_mat_to_cvmat(raw);
        if (raw_mat.empty()) {
            return ISP_ErrCode::InvalidInput;
        }


        cv::Mat out_u8;
        cv::Mat out_mat;
        cv::Mat ccm_mat;
        if (ccm != nullptr) {
            ccm_mat = isp_mat_to_cvmat(ccm);
        }

        ISP_StageTimingsMs cpp_timings{};
        ISP_ErrCode ec = isp->measure_gpu_path(
            raw_mat, out_mat, height, width, black, white, Norm_Target,
            cam_mul_vec, ccm_mat, modelPath, &cpp_timings
        );

        if (ec != ISP_ErrCode::OK) {
            return static_cast<ISP_ErrCode>(ec);
        }
        if (ec == ISP_ErrCode::OK) {
            if (!out_mat.empty()) {
                // �� out_mat ��ڲ`�רM�w�O�_���W 255.0
                if (out_mat.depth() == CV_32F || out_mat.depth() == CV_64F) {
                    out_mat.convertTo(out_u8, CV_8UC3, 255.0);
                }
                else {
                    out_mat.convertTo(out_u8, CV_8UC3);
                }
            }
            if (!fill_isp_mat_from_cvmat(out_u8, out_bgr32)) {
                return ISP_ErrCode::Exception;
            }
        }
        if (ec == ISP_ErrCode::OK && out_timings != nullptr) {
            out_timings->h2d_or_pack = cpp_timings.h2d_or_pack;
            out_timings->wbl = cpp_timings.wbl;
            out_timings->awb = cpp_timings.awb;
            out_timings->normalize = cpp_timings.normalize;
            out_timings->denoise = cpp_timings.denoise;
            out_timings->demosaic = cpp_timings.demosaic;
            out_timings->ccm = cpp_timings.ccm;
            out_timings->gamma = cpp_timings.gamma;
            out_timings->sharpen = cpp_timings.sharpen;
            out_timings->d2h_or_convert = cpp_timings.d2h_or_convert;
            out_timings->total_ms = cpp_timings.total_ms;
        }
        return static_cast<ISP_ErrCode>(ec);
    }
    catch (const std::exception& ex) {
        std::cerr << "Exception in ISP_Measure: " << ex.what() << std::endl;
        return ISP_ErrCode::Exception;
    }
}