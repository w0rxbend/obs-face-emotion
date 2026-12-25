#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ofe {

class JpegEncoder {
public:
    JpegEncoder() = default;
    ~JpegEncoder();

    JpegEncoder(const JpegEncoder&) = delete;
    JpegEncoder& operator=(const JpegEncoder&) = delete;

    // Release internal TurboJPEG compressor and output buffer.
    void reset();

    // Encode an RGB24 frame into a JPEG byte vector. Reuses internal TurboJPEG compressor & buffer.
    bool encode_rgb(const uint8_t* rgb, int width, int height, int quality,
                    std::vector<uint8_t>& out, std::string& err);

private:
    void* tj_handle_ = nullptr;
    unsigned char* buf_ = nullptr;
    unsigned long buf_cap_ = 0;
};

} // namespace ofe
