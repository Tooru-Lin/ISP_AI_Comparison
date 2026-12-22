#include "CamController.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <vector>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

struct V4l2Buffer {
    void* start = nullptr;
    size_t length = 0;
};

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

bool setV4l2ExtCtrl(int fd, uint32_t id, int64_t value, const char* name) {
    v4l2_ext_control ctrl{};
    ctrl.id = id;
    ctrl.value64 = value;

    v4l2_ext_controls ctrls{};
    ctrls.ctrl_class = V4L2_CTRL_CLASS_CAMERA;
    ctrls.count = 1;
    ctrls.controls = &ctrl;

    if (xioctl(fd, VIDIOC_S_EXT_CTRLS, &ctrls) < 0) {
        std::cerr << "[Warn] " << name << " (0x" << std::hex << id << std::dec
                  << ")=" << value << " failed: " << std::strerror(errno) << std::endl;
        return false;
    }
    return true;
}

void logCameraCtrls(int fd, const char* tag) {
    const uint32_t ids[] = {
        0x009a2065u, // override_enable
        0x009a2008u, // sensor_mode
        0x009a200bu, // frame_rate
        0x009a200au, // exposure
        0x009a2009u  // gain
    };
    const char* names[] = {
        "override_enable", "sensor_mode", "frame_rate", "exposure", "gain"
    };

    std::cout << "[Ctrl " << tag << "] ";
    for (size_t i = 0; i < 5; ++i) {
        v4l2_ext_control ctrl{};
        ctrl.id = ids[i];
        v4l2_ext_controls ctrls{};
        ctrls.ctrl_class = V4L2_CTRL_CLASS_CAMERA;
        ctrls.count = 1;
        ctrls.controls = &ctrl;
        if (xioctl(fd, VIDIOC_G_EXT_CTRLS, &ctrls) == 0) {
            std::cout << names[i] << "=" << ctrl.value64 << (i < 4 ? ", " : "");
        } else {
            std::cout << names[i] << "=ERR(" << std::strerror(errno) << ")" << (i < 4 ? ", " : "");
        }
    }
    std::cout << std::endl;
}

bool applySensorModeOverride(
    int fd,
    int sensor_mode,
    int64_t frame_rate,
    int64_t exposure = 33333,
    int64_t gain = 128
) {
    bool ok = setV4l2ExtCtrl(fd, 0x009a2065u, 1, "override_enable");
    if (sensor_mode >= 0) {
        ok = setV4l2ExtCtrl(fd, 0x009a2008u, sensor_mode, "sensor_mode") && ok;
    }
    if (frame_rate > 0) {
        ok = setV4l2ExtCtrl(fd, 0x009a200bu, frame_rate, "frame_rate") && ok;
    }
    if (exposure > 0) {
        ok = setV4l2ExtCtrl(fd, 0x009a200au, exposure, "exposure") && ok;
    }
    if (gain > 0) {
        ok = setV4l2ExtCtrl(fd, 0x009a2009u, gain, "gain") && ok;
    }
    logCameraCtrls(fd, "after_override");
    return ok;
}

bool resetV4l2FullFrame(int fd, uint32_t req_w, uint32_t req_h, uint32_t pixfmt, v4l2_format& out_fmt) {
    std::memset(&out_fmt, 0, sizeof(out_fmt));
    out_fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    out_fmt.fmt.pix.width = req_w;
    out_fmt.fmt.pix.height = req_h;
    out_fmt.fmt.pix.pixelformat = pixfmt;
    out_fmt.fmt.pix.field = V4L2_FIELD_NONE;

    if (xioctl(fd, VIDIOC_S_FMT, &out_fmt) < 0) {
        std::cerr << "VIDIOC_S_FMT reset failed: " << std::strerror(errno) << std::endl;
        return false;
    }

    struct v4l2_selection sel {};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sel.target = V4L2_SEL_TGT_CROP;
    sel.flags = V4L2_SEL_FLAG_LE | V4L2_SEL_FLAG_GE;
    sel.r.left = 0;
    sel.r.top = 0;
    sel.r.width = out_fmt.fmt.pix.width;
    sel.r.height = out_fmt.fmt.pix.height;
    xioctl(fd, VIDIOC_S_SELECTION, &sel);

    return true;
}

void rg10CropCenterToFloat32(
    const uint8_t* src,
    int src_w,
    int src_h,
    int bytesperline,
    int roi_w,
    int roi_h,
    cv::Mat& dst
) {
    roi_w = std::min(roi_w, src_w);
    roi_h = std::min(roi_h, src_h);
    roi_w -= (roi_w % 2);
    roi_h -= (roi_h % 2);

    const int x0 = ((src_w - roi_w) / 2) & ~1;
    const int y0 = ((src_h - roi_h) / 2) & ~1;

    if (dst.rows != roi_h || dst.cols != roi_w || dst.type() != CV_32FC1) {
        dst.create(roi_h, roi_w, CV_32FC1);
    }

    // 10-bit RG10 只有 0..1023 共 1024 種值，直接建 LUT 省去每次 float 轉型與遮罩
    static const std::array<float, 1024> kRaw10ToFloat = []() {
        std::array<float, 1024> lut{};
        for (int i = 0; i < 1024; ++i) {
            lut[i] = static_cast<float>(i);
        }
        return lut;
    }();

    // 重用列快取：先將 uncached/WC 的 mmap 列整段 memcpy 到 cached RAM
    static thread_local std::vector<uint16_t> row_cache;
    if (static_cast<int>(row_cache.size()) < roi_w) {
        row_cache.resize(static_cast<size_t>(roi_w));
    }

    const size_t row_bytes = static_cast<size_t>(roi_w) * sizeof(uint16_t);
    const size_t stride = static_cast<size_t>(bytesperline);

    for (int y = 0; y < roi_h; ++y) {
        const auto* src_row = reinterpret_cast<const uint8_t*>(src) +
                              static_cast<size_t>(y0 + y) * stride +
                              static_cast<size_t>(x0) * sizeof(uint16_t);

        std::memcpy(row_cache.data(), src_row, row_bytes);

        float* dst_row = dst.ptr<float>(y);
        const uint16_t* cached = row_cache.data();

        for (int x = 0; x < roi_w; ++x) {
            const uint16_t raw10 = static_cast<uint16_t>((cached[x] >> 6) & 0x03FFu);
            dst_row[x] = kRaw10ToFloat[raw10];
        }
    }
}

} // namespace



struct V4l2CaptureHandle {
    int fd = -1;
    int width = 0;
    int height = 0;
    int bytesperline = 0;
    bool streaming = false;
    v4l2_buf_type buf_type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    std::vector<V4l2Buffer> buffers;
};

V4l2CaptureHandle* v4l2_capture_open(
    const std::string& dev_name,
    uint32_t req_w,
    uint32_t req_h,
    uint32_t pixfmt,
    int buffer_count
) {
    auto* cap = new V4l2CaptureHandle();
    cap->fd = open(dev_name.c_str(), O_RDWR);
    if (cap->fd < 0) {
        std::cerr << "Failed to open " << dev_name << ": " << std::strerror(errno) << std::endl;
        delete cap;
        return nullptr;
    }

    v4l2_format fmt{};
    if (!resetV4l2FullFrame(cap->fd, req_w, req_h, pixfmt, fmt)) {
        v4l2_capture_close(cap);
        return nullptr;
    }

    const int sensor_mode = (req_w == 1920 && req_h == 1080) ? 2 : -1;
    const int64_t frame_rate = (req_w == 1920 && req_h == 1080) ? 30000000LL : -1LL;
    applySensorModeOverride(cap->fd, sensor_mode, frame_rate, 33333, 128);

    // 切完 mode/fps 後再對齊一次格式與 stride，並回讀實際生效值
    if (!resetV4l2FullFrame(cap->fd, req_w, req_h, pixfmt, fmt)) {
        v4l2_capture_close(cap);
        return nullptr;
    }

    v4l2_format actual_fmt{};
    actual_fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(cap->fd, VIDIOC_G_FMT, &actual_fmt) == 0) {
        fmt = actual_fmt;
    }
    else {
        std::cerr << "[Warn] VIDIOC_G_FMT failed: " << std::strerror(errno) << std::endl;
    }

    cap->width = static_cast<int>(fmt.fmt.pix.width);
    cap->height = static_cast<int>(fmt.fmt.pix.height);
    cap->bytesperline = static_cast<int>(fmt.fmt.pix.bytesperline);
    std::cout << "V4L2 fmt: " << cap->width << "x" << cap->height
              << ", bytesperline=" << cap->bytesperline << std::endl;

    v4l2_requestbuffers req{};
    req.count = static_cast<uint32_t>(std::max(2, buffer_count));
    req.type = cap->buf_type;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(cap->fd, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
        std::cerr << "VIDIOC_REQBUFS failed: " << std::strerror(errno) << std::endl;
        v4l2_capture_close(cap);
        return nullptr;
    }

    cap->buffers.resize(req.count);
    for (unsigned int i = 0; i < req.count; ++i) {
        v4l2_buffer buf{};
        buf.type = cap->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(cap->fd, VIDIOC_QUERYBUF, &buf) < 0) {
            std::cerr << "VIDIOC_QUERYBUF failed: " << std::strerror(errno) << std::endl;
            v4l2_capture_close(cap);
            return nullptr;
        }
        cap->buffers[i].length = buf.length;
        cap->buffers[i].start = mmap(
            nullptr,
            buf.length,
            PROT_READ | PROT_WRITE,
            MAP_SHARED,
            cap->fd,
            buf.m.offset
        );
        if (cap->buffers[i].start == MAP_FAILED) {
            cap->buffers[i].start = nullptr;
            std::cerr << "mmap failed: " << std::strerror(errno) << std::endl;
            v4l2_capture_close(cap);
            return nullptr;
        }
    }

    for (size_t i = 0; i < cap->buffers.size(); ++i) {
        v4l2_buffer buf{};
        buf.type = cap->buf_type;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = static_cast<uint32_t>(i);
        if (xioctl(cap->fd, VIDIOC_QBUF, &buf) < 0) {
            std::cerr << "Initial VIDIOC_QBUF failed: " << std::strerror(errno) << std::endl;
            v4l2_capture_close(cap);
            return nullptr;
        }
    }

    if (xioctl(cap->fd, VIDIOC_STREAMON, &cap->buf_type) < 0) {
        std::cerr << "VIDIOC_STREAMON failed: " << std::strerror(errno) << std::endl;
        v4l2_capture_close(cap);
        return nullptr;
    }
    cap->streaming = true;
    return cap;
}

bool v4l2_capture_grab_roi_f32(
    V4l2CaptureHandle* cap,
    int roi_w,
    int roi_h,
    cv::Mat& out_roi_32f
) {
    if (!cap || cap->fd < 0 || !cap->streaming) {
        return false;
    }

    v4l2_buffer buf{};
    buf.type = cap->buf_type;
    buf.memory = V4L2_MEMORY_MMAP;

    if (xioctl(cap->fd, VIDIOC_DQBUF, &buf) < 0) {
        std::cerr << "VIDIOC_DQBUF failed: " << std::strerror(errno) << std::endl;
        return false;
    }

    const auto* src = static_cast<const uint8_t*>(cap->buffers[buf.index].start);
    rg10CropCenterToFloat32(
        src,
        cap->width,
        cap->height,
        cap->bytesperline,
        roi_w,
        roi_h,
        out_roi_32f
    );

    if (xioctl(cap->fd, VIDIOC_QBUF, &buf) < 0) {
        std::cerr << "VIDIOC_QBUF failed: " << std::strerror(errno) << std::endl;
        return false;
    }

    return !out_roi_32f.empty();
}

void v4l2_capture_close(V4l2CaptureHandle* cap) {
    if (!cap) {
        return;
    }
    if (cap->fd >= 0 && cap->streaming) {
        xioctl(cap->fd, VIDIOC_STREAMOFF, &cap->buf_type);
        cap->streaming = false;
    }
    for (auto& b : cap->buffers) {
        if (b.start != nullptr && b.start != MAP_FAILED) {
            munmap(b.start, b.length);
            b.start = nullptr;
        }
    }
    cap->buffers.clear();
    if (cap->fd >= 0) {
        close(cap->fd);
        cap->fd = -1;
    }
    delete cap;
}


#include "CamController.hpp"
#include <chrono>

// 建構子
CamController::CamController() = default;

// 解構子
CamController::~CamController() {
    stopStream();
}

// 內部執行緒迴圈實作（注意前面的 CamController::）
void CamController::streamLoop() {
    cv::Mat tempFrame;
    while (isStreaming) {
        if (cap.isOpened() && cap.read(tempFrame)) {
            
            std::lock_guard<std::mutex> lock(frameMutex);
            tempFrame.clone().copyTo(latestFrame);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
}

bool CamController::init(int deviceID) {
    // 結合 sensor-mode=2、NV12 硬體格式與防阻塞 appsink 的最終版管線
    std::string pipeline = 
        "nvarguscamerasrc sensor-id=" + std::to_string(deviceID) + " sensor-mode=2 ! "
        "video/x-raw(memory:NVMM), width=(int)1920, height=(int)1080, framerate= (fraction)30/1, format=NV12 ! "
        "nvvidconv ! "
        "video/x-raw, format=(string)BGRx ! "
        "videoconvert ! "
        "video/x-raw, format=(string)BGR ! "
        "appsink drop=true sync=false";

    if (!cap.open(pipeline, cv::CAP_GSTREAMER)) {
        std::cerr << "[Error] Failed to open Jetson CSI camera via GStreamer!" << std::endl;
        return false;
    }

    std::cout << "[Info] Successfully opened Jetson CSI camera with final pipeline!" << std::endl;
    return true;
}

bool CamController::startStream() {
    if (isStreaming) return true;
    if (!cap.isOpened()) return false;

    isStreaming = true;
    streamThread = std::thread(&CamController::streamLoop, this);
    return true;
}

void CamController::stopStream() {
    if (!isStreaming) return;
    isStreaming = false;
    if (streamThread.joinable()) {
        streamThread.join();
    }
    if (cap.isOpened()) {
        cap.release();
    }
}

bool CamController::getLatestFrame(cv::Mat& outputFrame) {
    std::lock_guard<std::mutex> lock(frameMutex);
    if (latestFrame.empty()) return false;
    latestFrame.copyTo(outputFrame);
    return true;
}