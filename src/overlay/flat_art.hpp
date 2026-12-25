#pragma once

#include <cstdint>
#include <vector>

namespace ofe {

struct ArtPoint {
    double x;
    double y;
};

// The only drawing primitive: a filled polygon, 0xAARRGGBB, not premultiplied.
struct ArtShape {
    uint32_t argb;
    std::vector<ArtPoint> points;
    uint32_t bottom = argb; // differs from argb for a gradient from the polygon's top to its bottom
    // Neighbors with the same non-zero group are drawn as one solid picture, which then gets this
    // opacity. Without it, overlapping parts would show through each other during a fade.
    int group = 0;
    double opacity = 1.0;
};
using ArtShapes = std::vector<ArtShape>;

// Repeatable randomness, 0..1. The browser pages use the same formula.
double art_noise(uint32_t slot, uint32_t item, uint32_t channel);

// Draws anti-aliased shapes over an RGB frame. A point p lands on pixel (ox + p.x * scale, oy + p.y * scale).
void fill_shapes(uint8_t* rgb, int width, int height, const ArtShapes& shapes, double scale, double ox, double oy);

} // namespace ofe
