#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ofe {

struct VideoDeviceInfo {
    int index = 0;
    std::string path;
    std::string name;
    std::string driver;
    std::string bus_info;
    std::vector<std::string> formats;
};

struct FrameRGB {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data; // RGB24, width * height * 3 bytes
};

// Enumerate Linux V4L2 video capture devices (skips metadata-only nodes).
std::vector<VideoDeviceInfo> list_video_devices();

// Decode a JPEG image file from disk into RGB24 (useful for offline --image testing).
bool load_jpeg_file(const std::string& path, FrameRGB& out, std::string& err);

class V4L2Camera {
public:
    V4L2Camera() = default;
    ~V4L2Camera();

    V4L2Camera(const V4L2Camera&) = delete;
    V4L2Camera& operator=(const V4L2Camera&) = delete;

    bool open(const std::string& device_path, int req_width, int req_height, int req_fps, std::string& err);
    void close();

    // Grab the latest frame (blocking up to timeout_ms) and decode to RGB24.
    bool grab_rgb(FrameRGB& out, int timeout_ms, std::string& err);

    int width() const { return width_; }
    int height() const { return height_; }
    int fps() const { return fps_; }
    std::string pixel_format() const { return pixfmt_str_; }

private:
    struct MmapBuffer {
        void* start = nullptr;
        size_t length = 0;
    };

    bool decode_mjpeg(const uint8_t* src, size_t len, FrameRGB& out, std::string& err);
    void decode_yuyv(const uint8_t* src, size_t len, FrameRGB& out) const;

    int fd_ = -1;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 30;
    uint32_t pixfmt_ = 0;
    std::string pixfmt_str_;
    bool streaming_ = false;
    std::vector<MmapBuffer> buffers_;
    void* tj_handle_ = nullptr;
};

} // namespace ofe
