#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace ofe {

struct Rgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

// Square premultiplied-RGBA image with a mip chain, so it stays smooth when drawn small.
struct Sprite {
    struct Level {
        int size = 0;
        std::vector<uint8_t> rgba;
    };
    std::vector<Level> levels;
    bool empty() const { return levels.empty(); }
};

// Rasterize the first frame of an SVG with a square viewBox. Supports nested <g clip-path>;
// CSS animation and filters are ignored. Returns an empty sprite if the SVG cannot be parsed.
Sprite rasterize_svg(std::string_view svg, int size);

// Draws anti-aliased, clipped primitives onto a caller-owned RGB24 frame. Coordinates are pixels.
class Canvas {
public:
    Canvas(uint8_t* rgb, int width, int height) : rgb_(rgb), w_(width), h_(height) {}

    int width() const { return w_; }
    int height() const { return h_; }

    // Multiply the whole frame by `factor` (0..1).
    void dim(float factor);
    // Center (cx, cy), drawn `width` x `height`, rotated clockwise by `angle` radians.
    void sprite(const Sprite& s, float cx, float cy, float width, float height, float angle, float alpha);
    // Solid rotated rectangle.
    void rect(float cx, float cy, float width, float height, float angle, Rgb color, float alpha);
    // Soft ellipse: additive (light) or blended (smoke/cloud).
    void glow(float cx, float cy, float rx, float ry, Rgb color, float alpha, bool additive = true);
    // Line tapering from half-width w0 to w1. `soft` fades across the full width.
    void line(float x0, float y0, float x1, float y1, float w0, float w1,
              Rgb color, float alpha, bool additive = false, bool soft = false);
    void ring(float cx, float cy, float radius, float half_width, Rgb color, float alpha);

private:
    void put(int x, int y, Rgb c, float a, bool additive);

    uint8_t* rgb_;
    int w_;
    int h_;
};

} // namespace ofe
