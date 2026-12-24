#include "jpeg_encoder.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <turbojpeg.h>

namespace ofe {

JpegEncoder::~JpegEncoder() {
    if (buf_) {
        tjFree(buf_);
        buf_ = nullptr;
        buf_cap_ = 0;
    }
    if (tj_handle_) {
        tjDestroy(tj_handle_);
        tj_handle_ = nullptr;
    }
}

bool JpegEncoder::encode_rgb(const uint8_t* rgb, int width, int height, int quality,
                             std::vector<uint8_t>& out, std::string& err) {
    if (!rgb || width <= 0 || height <= 0) {
        err = "Invalid RGB frame dimensions for JPEG encoding";
        return false;
    }
    if (!tj_handle_) {
        tj_handle_ = tjInitCompress();
        if (!tj_handle_) {
            err = "tjInitCompress failed";
            return false;
        }
    }

    const int q = std::clamp(quality, 30, 98);
    const unsigned long needed = tjBufSize(width, height, TJSAMP_420);
    if (needed == 0 ||
        needed == static_cast<unsigned long>(-1) ||
        needed > static_cast<unsigned long>(std::numeric_limits<int>::max())) {
        err = "tjBufSize failed or overflowed for requested dimensions";
        return false;
    }
    if (needed > buf_cap_) {
        unsigned char* next = tjAlloc(static_cast<int>(needed));
        if (!next) {
            err = "tjAlloc failed";
            return false;
        }
        if (buf_) tjFree(buf_);
        buf_ = next;
        buf_cap_ = needed;
    }

    unsigned long jpeg_size = buf_cap_;
    if (tjCompress2(tj_handle_, rgb, width, 0, height, TJPF_RGB,
                    &buf_, &jpeg_size, TJSAMP_420, q,
                    TJFLAG_FASTDCT | TJFLAG_NOREALLOC) != 0) {
        err = std::string("JPEG encode error: ") + tjGetErrorStr2(tj_handle_);
        return false;
    }
    if (jpeg_size == 0) {
        err = "JPEG encoder produced empty output";
        return false;
    }

    out.resize(static_cast<size_t>(jpeg_size));
    std::memcpy(out.data(), buf_, static_cast<size_t>(jpeg_size));
    return true;
}

} // namespace ofe
