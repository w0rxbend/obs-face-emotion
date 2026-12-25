#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace ofe {

// Sharpens RGB24 frames on the Vulkan GPU, or on the CPU when there is no usable GPU, its output does
// not match the CPU version, or it fails later on. Use from one thread at a time.
class FrameSharpener {
public:
    FrameSharpener(float strength, bool use_vulkan);
    ~FrameSharpener();

    FrameSharpener(const FrameSharpener&) = delete;
    FrameSharpener& operator=(const FrameSharpener&) = delete;

    // `src` and `dst` hold width * height * 3 bytes and must not overlap.
    void apply(const uint8_t* src, int width, int height, uint8_t* dst);

    std::string backend_label() const;

private:
    struct Gpu;
    std::unique_ptr<Gpu> gpu_;
    float strength_ = 0.0f;
};

} // namespace ofe
