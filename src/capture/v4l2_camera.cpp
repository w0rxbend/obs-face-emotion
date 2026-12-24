#include "v4l2_camera.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <turbojpeg.h>
#include <unistd.h>

namespace ofe {

namespace {

constexpr int kMaxImageDim = 8192;
constexpr std::streamoff kMaxJpegFileBytes = 64 * 1024 * 1024; // 64 MiB

struct TjDecompressGuard {
    tjhandle handle = nullptr;
    explicit TjDecompressGuard(tjhandle h) : handle(h) {}
    ~TjDecompressGuard() {
        if (handle) {
            tjDestroy(handle);
        }
    }
    TjDecompressGuard(const TjDecompressGuard&) = delete;
    TjDecompressGuard& operator=(const TjDecompressGuard&) = delete;
};

int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ::ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

std::string fourcc_to_string(uint32_t fmt) {
    char s[5] = {
        static_cast<char>(fmt & 0xFF),
        static_cast<char>((fmt >> 8) & 0xFF),
        static_cast<char>((fmt >> 16) & 0xFF),
        static_cast<char>((fmt >> 24) & 0xFF),
        '\0',
    };
    return std::string(s);
}

template <size_t N>
std::string bounded_v4l2_string(const uint8_t (&arr)[N]) {
    const char* p = reinterpret_cast<const char*>(arr);
    return std::string(p, ::strnlen(p, N));
}

inline bool is_disconnect_errno(int e) {
    return e == ENODEV || e == ENXIO;
}

inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

} // namespace

std::vector<VideoDeviceInfo> list_video_devices() {
    std::vector<std::string> paths;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/dev", ec)) {
        const auto name = entry.path().filename().string();
        if (name.rfind("video", 0) == 0) {
            paths.push_back(entry.path().string());
        }
    }
    std::sort(paths.begin(), paths.end(), [](const std::string& a, const std::string& b) {
        auto num = [](const std::string& p) {
            try {
                return std::stoi(p.substr(p.find("video") + 5));
            } catch (...) {
                return 9999;
            }
        };
        return num(a) < num(b);
    });

    std::vector<VideoDeviceInfo> result;
    for (const auto& dev_path : paths) {
        int fd = ::open(dev_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            fd = ::open(dev_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
        }

        v4l2_capability cap{};
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                                      ? cap.device_caps
                                      : cap.capabilities;
            const bool is_capture = (caps & V4L2_CAP_VIDEO_CAPTURE) != 0;
            const bool has_streaming = (caps & V4L2_CAP_STREAMING) != 0;

            if (is_capture && has_streaming) {
                VideoDeviceInfo info;
                info.index = static_cast<int>(result.size());
                info.path = dev_path;
                info.name = bounded_v4l2_string(cap.card);
                info.driver = bounded_v4l2_string(cap.driver);
                info.bus_info = bounded_v4l2_string(cap.bus_info);

                v4l2_fmtdesc fmtdesc{};
                fmtdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                for (fmtdesc.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fmtdesc) == 0; ++fmtdesc.index) {
                    info.formats.push_back(fourcc_to_string(fmtdesc.pixelformat));
                }

                if (!info.formats.empty()) {
                    result.push_back(std::move(info));
                }
            }
        }
        ::close(fd);
    }
    return result;
}

bool load_jpeg_file(const std::string& path, FrameRGB& out, std::string& err) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        err = "Failed to open JPEG file: " + path;
        return false;
    }
    const std::streampos end_pos = ifs.tellg();
    if (end_pos <= 0) {
        err = "Empty or unreadable JPEG file: " + path;
        return false;
    }
    const std::streamoff sz = static_cast<std::streamoff>(end_pos);
    if (sz > kMaxJpegFileBytes) {
        err = "JPEG file exceeds 64 MiB limit: " + path;
        return false;
    }

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    ifs.read(reinterpret_cast<char*>(buf.data()), sz);
    if (!ifs.good() || ifs.gcount() != sz) {
        err = "Failed to read complete JPEG file: " + path;
        return false;
    }

    TjDecompressGuard tj(tjInitDecompress());
    if (!tj.handle) {
        err = "tjInitDecompress failed";
        return false;
    }
    int w = 0, h = 0, subsamp = 0, colorspace = 0;
    if (tjDecompressHeader3(tj.handle, buf.data(), static_cast<unsigned long>(buf.size()),
                            &w, &h, &subsamp, &colorspace) != 0) {
        err = std::string("JPEG header error: ") + tjGetErrorStr2(tj.handle);
        return false;
    }
    if (w <= 0 || h <= 0 || w > kMaxImageDim || h > kMaxImageDim) {
        err = "JPEG dimensions out of supported range (1..8192)";
        return false;
    }

    FrameRGB decoded;
    decoded.width = w;
    decoded.height = h;
    decoded.data.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    if (tjDecompress2(tj.handle, buf.data(), static_cast<unsigned long>(buf.size()),
                      decoded.data.data(), w, 0, h, TJPF_RGB, TJFLAG_FASTDCT) != 0) {
        err = std::string("JPEG decode error: ") + tjGetErrorStr2(tj.handle);
        return false;
    }
    out = std::move(decoded);
    return true;
}

bool decode_yuyv_frame(const uint8_t* src, size_t len, int width, int height,
                       size_t bytesperline, FrameRGB& out) {
    if (!src || width <= 0 || height <= 0 || width > kMaxImageDim || height > kMaxImageDim) {
        return false;
    }
    const size_t min_row_bytes = static_cast<size_t>(width) * 2;
    const size_t stride = std::max(bytesperline, min_row_bytes);
    const size_t uh = static_cast<size_t>(height);
    if (uh > std::numeric_limits<size_t>::max() / stride) {
        return false;
    }
    const size_t required = uh * stride;
    if (len < required) {
        return false;
    }

    out.width = width;
    out.height = height;
    out.data.resize(static_cast<size_t>(width) * uh * 3);

    const size_t pairs_per_row = static_cast<size_t>(width) / 2;
    const size_t dst_row_bytes = static_cast<size_t>(width) * 3;
    for (int y = 0; y < height; ++y) {
        const uint8_t* row_src = src + static_cast<size_t>(y) * stride;
        uint8_t* row_dst = out.data.data() + static_cast<size_t>(y) * dst_row_bytes;
        for (size_t i = 0; i < pairs_per_row; ++i) {
            const int y0 = row_src[4 * i + 0];
            const int u = row_src[4 * i + 1] - 128;
            const int y1 = row_src[4 * i + 2];
            const int v = row_src[4 * i + 3] - 128;

            const int r_off = (359 * v) >> 8;
            const int g_off = (88 * u + 183 * v) >> 8;
            const int b_off = (454 * u) >> 8;

            row_dst[6 * i + 0] = clamp_u8(y0 + r_off);
            row_dst[6 * i + 1] = clamp_u8(y0 - g_off);
            row_dst[6 * i + 2] = clamp_u8(y0 + b_off);
            row_dst[6 * i + 3] = clamp_u8(y1 + r_off);
            row_dst[6 * i + 4] = clamp_u8(y1 - g_off);
            row_dst[6 * i + 5] = clamp_u8(y1 + b_off);
        }
        if ((width & 1) != 0) {
            const size_t x = pairs_per_row * 2;
            const int y0 = row_src[2 * x];
            const int u = row_src[2 * x + 1] - 128;
            const int g_off = (88 * u) >> 8;
            const int b_off = (454 * u) >> 8;
            row_dst[3 * x + 0] = clamp_u8(y0);
            row_dst[3 * x + 1] = clamp_u8(y0 - g_off);
            row_dst[3 * x + 2] = clamp_u8(y0 + b_off);
        }
    }
    return true;
}

V4L2Camera::~V4L2Camera() {
    close();
}

bool V4L2Camera::open(const std::string& device_path, int req_width, int req_height, int req_fps, std::string& err) {
    close();

    if (req_width <= 0 || req_height <= 0 || req_fps <= 0) {
        err = "Invalid requested camera parameters (width, height, and fps must be > 0)";
        return false;
    }

    fd_ = ::open(device_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        err = "Cannot open " + device_path + ": " + std::strerror(errno);
        return false;
    }

    // Prefer MJPEG for high-FPS USB webcams, fallback to YUYV.
    const uint32_t candidates[] = {V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_YUYV};
    v4l2_format active_fmt{};
    bool fmt_ok = false;
    for (uint32_t cand : candidates) {
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = static_cast<uint32_t>(req_width);
        fmt.fmt.pix.height = static_cast<uint32_t>(req_height);
        fmt.fmt.pix.pixelformat = cand;
        fmt.fmt.pix.field = V4L2_FIELD_ANY;
        if (xioctl(fd_, VIDIOC_S_FMT, &fmt) == 0 && fmt.fmt.pix.pixelformat == cand) {
            active_fmt = fmt;
            fmt_ok = true;
            break;
        }
    }
    if (!fmt_ok) {
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd_, VIDIOC_G_FMT, &fmt) != 0) {
            err = "Failed to negotiate V4L2 format on " + device_path;
            close();
            return false;
        }
        active_fmt = fmt;
        if (active_fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG &&
            active_fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
            err = "Unsupported V4L2 pixel format: " + fourcc_to_string(active_fmt.fmt.pix.pixelformat);
            close();
            return false;
        }
    }

    if (active_fmt.fmt.pix.width == 0 || active_fmt.fmt.pix.height == 0 ||
        active_fmt.fmt.pix.width > static_cast<uint32_t>(kMaxImageDim) ||
        active_fmt.fmt.pix.height > static_cast<uint32_t>(kMaxImageDim)) {
        err = "Invalid negotiated V4L2 dimensions on " + device_path;
        close();
        return false;
    }

    width_ = static_cast<int>(active_fmt.fmt.pix.width);
    height_ = static_cast<int>(active_fmt.fmt.pix.height);
    pixfmt_ = active_fmt.fmt.pix.pixelformat;
    pixfmt_str_ = fourcc_to_string(pixfmt_);
    bytesperline_ = std::max<size_t>(active_fmt.fmt.pix.bytesperline, static_cast<size_t>(width_) * 2);

    v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    parm.parm.capture.timeperframe.numerator = 1;
    parm.parm.capture.timeperframe.denominator = static_cast<uint32_t>(req_fps);
    if (xioctl(fd_, VIDIOC_S_PARM, &parm) == 0 &&
        parm.parm.capture.timeperframe.numerator > 0 &&
        parm.parm.capture.timeperframe.denominator > 0) {
        const uint32_t negotiated_fps =
            parm.parm.capture.timeperframe.denominator / parm.parm.capture.timeperframe.numerator;
        fps_ = negotiated_fps > 0 ? static_cast<int>(negotiated_fps) : req_fps;
    } else {
        fps_ = req_fps;
    }

    v4l2_requestbuffers req{};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_REQBUFS, &req) != 0) {
        err = "VIDIOC_REQBUFS failed: " + std::string(std::strerror(errno));
        close();
        return false;
    }
    if (req.count < 2) {
        err = "VIDIOC_REQBUFS allocated insufficient buffers (" + std::to_string(req.count) + " < 2)";
        close();
        return false;
    }

    buffers_.resize(req.count);
    for (uint32_t i = 0; i < req.count; ++i) {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0) {
            err = "VIDIOC_QUERYBUF failed: " + std::string(std::strerror(errno));
            close();
            return false;
        }
        void* ptr = ::mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, buf.m.offset);
        if (ptr == MAP_FAILED) {
            err = "mmap failed: " + std::string(std::strerror(errno));
            close();
            return false;
        }
        buffers_[i] = {ptr, buf.length};
    }

    for (uint32_t i = 0; i < req.count; ++i) {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd_, VIDIOC_QBUF, &buf) != 0) {
            err = "VIDIOC_QBUF failed: " + std::string(std::strerror(errno));
            close();
            return false;
        }
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd_, VIDIOC_STREAMON, &type) != 0) {
        err = "VIDIOC_STREAMON failed: " + std::string(std::strerror(errno));
        close();
        return false;
    }
    streaming_ = true;

    if (pixfmt_ == V4L2_PIX_FMT_MJPEG) {
        tj_handle_ = tjInitDecompress();
        if (!tj_handle_) {
            err = "tjInitDecompress failed";
            close();
            return false;
        }
    }
    return true;
}

void V4L2Camera::close() {
    if (tj_handle_) {
        tjDestroy(tj_handle_);
        tj_handle_ = nullptr;
    }
    if (fd_ >= 0 && streaming_) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(fd_, VIDIOC_STREAMOFF, &type);
        streaming_ = false;
    }
    for (auto& b : buffers_) {
        if (b.start && b.start != MAP_FAILED) {
            ::munmap(b.start, b.length);
        }
    }
    buffers_.clear();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    width_ = 0;
    height_ = 0;
    fps_ = 30;
    pixfmt_ = 0;
    pixfmt_str_.clear();
    bytesperline_ = 0;
    disconnected_ = false;
}

bool V4L2Camera::decode_mjpeg(const uint8_t* src, size_t len, FrameRGB& out, std::string& err) {
    if (!tj_handle_ || !src || len == 0) {
        err = "Empty or invalid MJPEG buffer";
        return false;
    }
    int jw = 0, jh = 0, subsamp = 0, colorspace = 0;
    if (tjDecompressHeader3(tj_handle_, src, static_cast<unsigned long>(len),
                            &jw, &jh, &subsamp, &colorspace) != 0) {
        err = std::string("MJPEG header warning: ") + tjGetErrorStr2(tj_handle_);
        return false;
    }
    if (jw <= 0 || jh <= 0 || jw > kMaxImageDim || jh > kMaxImageDim ||
        jw != width_ || jh != height_) {
        err = "MJPEG frame dimensions mismatch or out of range";
        return false;
    }

    out.width = width_;
    out.height = height_;
    out.data.resize(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 3);
    if (tjDecompress2(tj_handle_, src, static_cast<unsigned long>(len),
                      out.data.data(), width_, 0, height_, TJPF_RGB, TJFLAG_FASTDCT) != 0) {
        err = std::string("MJPEG decode warning: ") + tjGetErrorStr2(tj_handle_);
        return false;
    }
    return true;
}

bool V4L2Camera::decode_yuyv(const uint8_t* src, size_t len, FrameRGB& out) const {
    return decode_yuyv_frame(src, len, width_, height_, bytesperline_, out);
}

bool V4L2Camera::grab_rgb(FrameRGB& out, int timeout_ms, std::string& err) {
    if (fd_ < 0 || !streaming_) {
        err = "Camera not open";
        return false;
    }

    pollfd pfd{};
    pfd.fd = fd_;
    pfd.events = POLLIN;
    const int pr = ::poll(&pfd, 1, timeout_ms);
    if (pr <= 0) {
        err = (pr == 0) ? "Camera poll timeout" : ("Camera poll error: " + std::string(std::strerror(errno)));
        return false;
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        disconnected_ = true;
        err = "Camera disconnected or poll error";
        return false;
    }
    if ((pfd.revents & POLLIN) == 0) {
        err = "Camera poll returned without POLLIN";
        return false;
    }

    // Drain queued buffers to always grab the freshest frame.
    v4l2_buffer latest{};
    bool got = false;
    while (true) {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
            const int dq_err = errno;
            if (dq_err == EAGAIN) break;
            if (is_disconnect_errno(dq_err)) {
                disconnected_ = true;
            }
            if (got) {
                if (xioctl(fd_, VIDIOC_QBUF, &latest) != 0 && is_disconnect_errno(errno)) {
                    disconnected_ = true;
                }
            }
            err = "VIDIOC_DQBUF failed: " + std::string(std::strerror(dq_err));
            return false;
        }
        if (got) {
            if (xioctl(fd_, VIDIOC_QBUF, &latest) != 0) {
                const int q_err = errno;
                if (is_disconnect_errno(q_err)) {
                    disconnected_ = true;
                }
                if (xioctl(fd_, VIDIOC_QBUF, &buf) != 0 && is_disconnect_errno(errno)) {
                    disconnected_ = true;
                }
                err = "VIDIOC_QBUF failed while draining: " + std::string(std::strerror(q_err));
                return false;
            }
        }
        latest = buf;
        got = true;
    }

    if (!got) {
        err = "No frame ready";
        return false;
    }

    if (latest.index >= buffers_.size()) {
        err = "V4L2 returned out-of-range buffer index";
        return false;
    }

    const auto& mbuf = buffers_[latest.index];
    if ((latest.flags & V4L2_BUF_FLAG_ERROR) != 0 ||
        latest.bytesused == 0 ||
        latest.bytesused > mbuf.length) {
        if ((latest.flags & V4L2_BUF_FLAG_ERROR) != 0) {
            err = "V4L2 buffer flagged with V4L2_BUF_FLAG_ERROR";
        } else if (latest.bytesused == 0) {
            err = "V4L2 buffer is empty (bytesused == 0)";
        } else {
            err = "V4L2 buffer bytesused exceeds mapped buffer length";
        }
        if (xioctl(fd_, VIDIOC_QBUF, &latest) != 0 && is_disconnect_errno(errno)) {
            disconnected_ = true;
        }
        return false;
    }

    const auto* src = static_cast<const uint8_t*>(mbuf.start);
    const size_t bytes = latest.bytesused;
    bool ok = false;
    if (pixfmt_ == V4L2_PIX_FMT_MJPEG) {
        ok = decode_mjpeg(src, bytes, out, err);
    } else {
        ok = decode_yuyv(src, bytes, out);
        if (!ok) {
            err = "Truncated or invalid YUYV frame";
        }
    }

    if (xioctl(fd_, VIDIOC_QBUF, &latest) != 0) {
        const int q_err = errno;
        if (is_disconnect_errno(q_err)) {
            disconnected_ = true;
        }
        err = "VIDIOC_QBUF failed: " + std::string(std::strerror(q_err));
        return false;
    }
    return ok;
}

} // namespace ofe
