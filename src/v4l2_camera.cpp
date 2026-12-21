#include "v4l2_camera.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <turbojpeg.h>
#include <unistd.h>

namespace ofe {

namespace {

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
        int fd = ::open(dev_path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd < 0) {
            fd = ::open(dev_path.c_str(), O_RDONLY | O_NONBLOCK);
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
                info.name = reinterpret_cast<const char*>(cap.card);
                info.driver = reinterpret_cast<const char*>(cap.driver);
                info.bus_info = reinterpret_cast<const char*>(cap.bus_info);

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
    const auto sz = ifs.tellg();
    if (sz <= 0) {
        err = "Empty file: " + path;
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0);
    ifs.read(reinterpret_cast<char*>(buf.data()), sz);

    tjhandle tj = tjInitDecompress();
    if (!tj) {
        err = "tjInitDecompress failed";
        return false;
    }
    int w = 0, h = 0, subsamp = 0, colorspace = 0;
    if (tjDecompressHeader3(tj, buf.data(), static_cast<unsigned long>(buf.size()),
                            &w, &h, &subsamp, &colorspace) != 0) {
        err = std::string("JPEG header error: ") + tjGetErrorStr2(tj);
        tjDestroy(tj);
        return false;
    }
    out.width = w;
    out.height = h;
    out.data.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);
    if (tjDecompress2(tj, buf.data(), static_cast<unsigned long>(buf.size()),
                      out.data.data(), w, 0, h, TJPF_RGB, TJFLAG_FASTDCT) != 0) {
        err = std::string("JPEG decode error: ") + tjGetErrorStr2(tj);
        tjDestroy(tj);
        return false;
    }
    tjDestroy(tj);
    return true;
}

V4L2Camera::~V4L2Camera() {
    close();
}

bool V4L2Camera::open(const std::string& device_path, int req_width, int req_height, int req_fps, std::string& err) {
    close();

    fd_ = ::open(device_path.c_str(), O_RDWR | O_NONBLOCK);
    if (fd_ < 0) {
        err = "Cannot open " + device_path + ": " + std::strerror(errno);
        return false;
    }

    // Prefer MJPEG for high-FPS USB webcams, fallback to YUYV.
    const uint32_t candidates[] = {V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_YUYV};
    bool fmt_ok = false;
    for (uint32_t cand : candidates) {
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = static_cast<uint32_t>(req_width);
        fmt.fmt.pix.height = static_cast<uint32_t>(req_height);
        fmt.fmt.pix.pixelformat = cand;
        fmt.fmt.pix.field = V4L2_FIELD_ANY;
        if (xioctl(fd_, VIDIOC_S_FMT, &fmt) == 0 && fmt.fmt.pix.pixelformat == cand) {
            width_ = static_cast<int>(fmt.fmt.pix.width);
            height_ = static_cast<int>(fmt.fmt.pix.height);
            pixfmt_ = fmt.fmt.pix.pixelformat;
            pixfmt_str_ = fourcc_to_string(pixfmt_);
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
        width_ = static_cast<int>(fmt.fmt.pix.width);
        height_ = static_cast<int>(fmt.fmt.pix.height);
        pixfmt_ = fmt.fmt.pix.pixelformat;
        pixfmt_str_ = fourcc_to_string(pixfmt_);
        if (pixfmt_ != V4L2_PIX_FMT_MJPEG && pixfmt_ != V4L2_PIX_FMT_YUYV) {
            err = "Unsupported V4L2 pixel format: " + pixfmt_str_;
            close();
            return false;
        }
    }

    v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    parm.parm.capture.timeperframe.numerator = 1;
    parm.parm.capture.timeperframe.denominator = static_cast<uint32_t>(req_fps);
    if (xioctl(fd_, VIDIOC_S_PARM, &parm) == 0 && parm.parm.capture.timeperframe.numerator > 0) {
        fps_ = static_cast<int>(parm.parm.capture.timeperframe.denominator /
                                parm.parm.capture.timeperframe.numerator);
    } else {
        fps_ = req_fps;
    }

    v4l2_requestbuffers req{};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_REQBUFS, &req) != 0 || req.count < 2) {
        err = "VIDIOC_REQBUFS failed: " + std::string(std::strerror(errno));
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
            err = "VIDIOC_QUERYBUF failed";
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
            err = "VIDIOC_QBUF failed";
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
}

bool V4L2Camera::decode_mjpeg(const uint8_t* src, size_t len, FrameRGB& out, std::string& err) {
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

void V4L2Camera::decode_yuyv(const uint8_t* src, size_t len, FrameRGB& out) const {
    out.width = width_;
    out.height = height_;
    out.data.resize(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 3);
    const size_t pairs = std::min(len / 4, static_cast<size_t>(width_) * static_cast<size_t>(height_) / 2);
    uint8_t* dst = out.data.data();
    for (size_t i = 0; i < pairs; ++i) {
        const int y0 = src[4 * i + 0];
        const int u = src[4 * i + 1] - 128;
        const int y1 = src[4 * i + 2];
        const int v = src[4 * i + 3] - 128;

        const int r_off = (359 * v) >> 8;
        const int g_off = (88 * u + 183 * v) >> 8;
        const int b_off = (454 * u) >> 8;

        dst[6 * i + 0] = clamp_u8(y0 + r_off);
        dst[6 * i + 1] = clamp_u8(y0 - g_off);
        dst[6 * i + 2] = clamp_u8(y0 + b_off);
        dst[6 * i + 3] = clamp_u8(y1 + r_off);
        dst[6 * i + 4] = clamp_u8(y1 - g_off);
        dst[6 * i + 5] = clamp_u8(y1 + b_off);
    }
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

    // Drain queued buffers to always grab the freshest frame.
    v4l2_buffer latest{};
    bool got = false;
    while (true) {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd_, VIDIOC_DQBUF, &buf) != 0) {
            if (errno == EAGAIN) break;
            err = "VIDIOC_DQBUF failed: " + std::string(std::strerror(errno));
            return false;
        }
        if (got) {
            xioctl(fd_, VIDIOC_QBUF, &latest);
        }
        latest = buf;
        got = true;
    }

    if (!got) {
        err = "No frame ready";
        return false;
    }

    const auto* src = static_cast<const uint8_t*>(buffers_[latest.index].start);
    const size_t bytes = latest.bytesused;
    bool ok = true;
    if (pixfmt_ == V4L2_PIX_FMT_MJPEG) {
        ok = decode_mjpeg(src, bytes, out, err);
    } else {
        decode_yuyv(src, bytes, out);
    }

    if (xioctl(fd_, VIDIOC_QBUF, &latest) != 0) {
        err = "VIDIOC_QBUF failed";
        return false;
    }
    return ok;
}

} // namespace ofe
