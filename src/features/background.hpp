#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ofe {

enum class BackgroundKind { Color, Blur, Image };

struct BackgroundStyle {
    BackgroundKind kind = BackgroundKind::Color;
    std::array<uint8_t, 3> color{0, 177, 64}; // chroma key green
    std::string image_path;                   // JPEG, for Image
};

// Accepts "green", "blur", "#rrggbb" or the path of a JPEG file.
bool parse_background(const std::string& text, BackgroundStyle& out, std::string& err);

// How much of each pixel is the person: 0 = background, 255 = person.
struct PersonMask {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data;
};

// Draws the person over a new background. Use from one thread at a time.
class BackgroundPainter {
public:
    explicit BackgroundPainter(BackgroundStyle style) : style_(std::move(style)) {}

    // RGB24 picture for BackgroundKind::Image; it is scaled to fill the frame.
    void set_image(std::vector<uint8_t> rgb, int width, int height);

    // The mask covers the whole frame at any resolution. `src` and `dst` are RGB24 and must not overlap.
    void paint(const uint8_t* src, int width, int height, const PersonMask& mask, uint8_t* dst);

    // Only the background, without anything from the camera: for when there is no mask.
    void paint_empty(int width, int height, uint8_t* dst);

private:
    void prepare_image(int width, int height);
    void prepare_blur(const uint8_t* src, int width, int height, const PersonMask& mask);

    BackgroundStyle style_;
    std::vector<uint8_t> image_;
    int image_w_ = 0;
    int image_h_ = 0;
    std::vector<uint8_t> backdrop_; // the background at frame size, unless it is a plain color
    int backdrop_w_ = 0;
    int backdrop_h_ = 0;
    std::vector<float> small_;
    std::vector<float> small_tmp_;
    std::vector<uint8_t> small_rgb_;
};

} // namespace ofe
