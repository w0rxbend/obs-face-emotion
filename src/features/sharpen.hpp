#pragma once

#include <cstdint>

namespace ofe {

// Contrast-adaptive sharpening of a packed RGB24 image, after AMD FSR 1's RCAS (MIT): each pixel is
// sharpened as far as its neighbours allow without clipping, and less where it looks like noise.
// `strength` is 0..1. `src` and `dst` must not overlap.
void sharpen_rgb(const uint8_t* src, int width, int height, float strength, uint8_t* dst);

} // namespace ofe
