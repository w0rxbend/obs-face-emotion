#include "features/sharpen.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace ofe {

// Keep the maths identical to kShader in src/vision/frame_sharpener.cpp; a test compares them.
void sharpen_rgb(const uint8_t* src, int width, int height, float strength, uint8_t* dst) {
    if (!src || !dst || width <= 0 || height <= 0) {
        return;
    }
    constexpr float kInv = 1.0f / 255.0f;
    constexpr float kMaxLobe = 0.1875f;
    constexpr float kEps = 1e-5f;
    const size_t stride = static_cast<size_t>(width) * 3;
    for (int y = 0; y < height; ++y) {
        const uint8_t* row = src + static_cast<size_t>(y) * stride;
        const uint8_t* above = y > 0 ? row - stride : row;
        const uint8_t* below = y + 1 < height ? row + stride : row;
        uint8_t* out = dst + static_cast<size_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            const size_t i = static_cast<size_t>(x) * 3;
            const size_t left = x > 0 ? i - 3 : i;
            const size_t right = x + 1 < width ? i + 3 : i;
            float center[3];
            float ring[3];
            float lobe = -kMaxLobe;
            float luma_c = 0.0f, luma_ring = 0.0f;
            float luma[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            constexpr float kLuma[3] = {0.5f, 1.0f, 0.5f};
            for (size_t c = 0; c < 3; ++c) {
                const float n[4] = {above[i + c] * kInv, row[left + c] * kInv, row[right + c] * kInv, below[i + c] * kInv};
                const float e = row[i + c] * kInv;
                const float lo = std::min(std::min(n[0], n[1]), std::min(n[2], n[3]));
                const float hi = std::max(std::max(n[0], n[1]), std::max(n[2], n[3]));
                const float hit_min = std::min(lo, e) / std::max(4.0f * hi, kEps);
                const float hit_max = (1.0f - std::max(hi, e)) / std::max(4.0f - 4.0f * lo, kEps);
                lobe = std::max(lobe, -std::min(hit_min, hit_max));
                center[c] = e;
                ring[c] = n[0] + n[1] + n[2] + n[3];
                luma_c += kLuma[c] * e;
                luma_ring += kLuma[c] * ring[c];
                for (size_t k = 0; k < 4; ++k) luma[k] += kLuma[c] * n[k];
            }
            const float luma_lo = std::min(luma_c, std::min(std::min(luma[0], luma[1]), std::min(luma[2], luma[3])));
            const float luma_hi = std::max(luma_c, std::max(std::max(luma[0], luma[1]), std::max(luma[2], luma[3])));
            const float noise = std::min(1.0f, std::abs(0.25f * luma_ring - luma_c) / std::max(luma_hi - luma_lo, kEps));
            lobe *= strength * (1.0f - 0.5f * noise);
            const float norm = 1.0f / (4.0f * lobe + 1.0f);
            for (size_t c = 0; c < 3; ++c) {
                const float v = std::clamp((lobe * ring[c] + center[c]) * norm, 0.0f, 1.0f);
                out[i + c] = static_cast<uint8_t>(v * 255.0f + 0.5f);
            }
        }
    }
}

} // namespace ofe
