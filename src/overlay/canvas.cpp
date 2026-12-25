#include "overlay/canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>

#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"

namespace ofe {

namespace {

using Pixels = std::vector<uint8_t>;

// Rasterize one flat SVG document to premultiplied RGBA.
Pixels raster_document(std::string doc, int size) {
    std::unique_ptr<NSVGimage, decltype(&nsvgDelete)> image(nsvgParse(doc.data(), "px", 96.0f), &nsvgDelete);
    std::unique_ptr<NSVGrasterizer, decltype(&nsvgDeleteRasterizer)> rast(
        nsvgCreateRasterizer(), &nsvgDeleteRasterizer);
    if (!image || !rast || !(image->width > 0.0f) || !(image->height > 0.0f)) {
        return {};
    }
    Pixels px(static_cast<size_t>(size) * static_cast<size_t>(size) * 4);
    nsvgRasterize(rast.get(), image.get(), 0, 0, static_cast<float>(size) / image->width,
                  px.data(), size, size, size * 4);
    for (size_t i = 0; i < px.size(); i += 4) {
        const int a = px[i + 3];
        for (size_t c = 0; c < 3; ++c) {
            px[i + c] = static_cast<uint8_t>((px[i + c] * a + 127) / 255);
        }
    }
    return px;
}

std::string clip_reference(std::string_view tag) {
    constexpr std::string_view kAttr = "clip-path=\"url(#";
    const size_t at = tag.find(kAttr);
    if (at == std::string_view::npos) return {};
    const size_t begin = at + kAttr.size();
    const size_t end = tag.find(')', begin);
    return end == std::string_view::npos ? std::string{} : std::string(tag.substr(begin, end - begin));
}

} // namespace

// nanosvg has no clip-path support, so shapes are split into runs sharing the same clip stack; each
// run is rasterized separately, multiplied by its clip masks, and composited in document order.
Sprite rasterize_svg(std::string_view svg, int size) {
    struct Group {
        std::string open_tag;
        std::string clip;      // referenced clipPath id, if any
        std::string clip_doc;  // standalone document that draws the clip shape
    };
    std::string root;
    std::string defs;
    std::map<std::string, std::string> clip_shapes;
    std::vector<Group> groups;
    std::string run;
    std::vector<std::string> run_masks;
    std::string current_clip;
    bool in_defs = false;
    Pixels out(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 0);

    const auto flush = [&] {
        if (run.empty()) return;
        Pixels layer = raster_document(root + defs + run + "</svg>", size);
        run.clear();
        if (layer.empty()) return;
        for (const std::string& doc : run_masks) {
            const Pixels mask = raster_document(doc, size);
            if (mask.empty()) continue;
            for (size_t i = 0; i < layer.size(); ++i) {
                layer[i] = static_cast<uint8_t>((layer[i] * mask[i | 3] + 127) / 255);
            }
        }
        for (size_t i = 0; i < out.size(); i += 4) {
            const int inv = 255 - layer[i + 3];
            for (size_t c = 0; c < 4; ++c) {
                out[i + c] = static_cast<uint8_t>(std::min(255, layer[i + c] + (out[i + c] * inv + 127) / 255));
            }
        }
    };

    size_t pos = 0;
    while ((pos = svg.find('<', pos)) != std::string_view::npos) {
        size_t end = svg.find('>', pos);
        if (end == std::string_view::npos) break;
        const std::string tag(svg.substr(pos, end - pos + 1));
        pos = end + 1;
        if (tag.starts_with("<style")) {
            const size_t close = svg.find("</style>", pos);
            if (close == std::string_view::npos) break;
            pos = close + 8;
        } else if (tag.starts_with("<svg")) {
            root = tag;
        } else if (tag.starts_with("<clipPath")) {
            const size_t id = tag.find("id=\"");
            current_clip = id == std::string::npos
                               ? "?"
                               : tag.substr(id + 4, tag.find('"', id + 4) - id - 4);
        } else if (tag.starts_with("</clipPath")) {
            current_clip.clear();
        } else if (!current_clip.empty()) {
            clip_shapes[current_clip] += tag;
        } else if (tag.starts_with("<defs")) {
            in_defs = true;
            defs += tag;
        } else if (tag.starts_with("</defs")) {
            in_defs = false;
            defs += tag;
        } else if (in_defs) {
            defs += tag;
        } else if (tag.starts_with("<g")) {
            Group g{tag, clip_reference(tag), {}};
            if (!g.clip.empty()) {
                flush();
                std::string doc = root;
                for (const Group& parent : groups) doc += parent.open_tag;
                doc += clip_shapes[g.clip];
                for (size_t i = 0; i < groups.size(); ++i) doc += "</g>";
                g.clip_doc = doc + "</svg>";
            }
            groups.push_back(std::move(g));
        } else if (tag.starts_with("</g")) {
            if (groups.empty()) continue;
            if (!groups.back().clip.empty()) flush();
            groups.pop_back();
        } else if (!tag.starts_with("</") && !tag.starts_with("<!") && !tag.starts_with("<?")) {
            if (run.empty()) {
                run_masks.clear();
                for (const Group& g : groups) {
                    if (!g.clip.empty()) run_masks.push_back(g.clip_doc);
                }
            }
            for (const Group& g : groups) run += g.open_tag;
            run += tag;
            for (size_t i = 0; i < groups.size(); ++i) run += "</g>";
        }
    }
    flush();
    if (std::all_of(out.begin(), out.end(), [](uint8_t v) { return v == 0; })) {
        return {};
    }

    Sprite sprite;
    sprite.levels.push_back({size, std::move(out)});
    while (sprite.levels.back().size >= 16) {
        const Sprite::Level& src = sprite.levels.back();
        const int n = src.size / 2;
        Sprite::Level dst{n, Pixels(static_cast<size_t>(n) * static_cast<size_t>(n) * 4)};
        const size_t stride = static_cast<size_t>(src.size) * 4;
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const uint8_t* s = src.rgba.data() + static_cast<size_t>(y) * 2 * stride + static_cast<size_t>(x) * 8;
                uint8_t* d = dst.rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(n) + static_cast<size_t>(x)) * 4;
                for (size_t c = 0; c < 4; ++c) {
                    d[c] = static_cast<uint8_t>((s[c] + s[c + 4] + s[c + stride] + s[c + stride + 4] + 2) / 4);
                }
            }
        }
        sprite.levels.push_back(std::move(dst));
    }
    return sprite;
}

namespace {

struct Bounds {
    int x0, y0, x1, y1; // half-open
};

// Clamp in float space first: converting an out-of-range float to int is undefined.
Bounds clip_bounds(float x0, float y0, float x1, float y1, int w, int h) {
    const float fw = static_cast<float>(w);
    const float fh = static_cast<float>(h);
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) {
        return {0, 0, 0, 0};
    }
    return {static_cast<int>(std::floor(std::clamp(x0, 0.0f, fw))),
            static_cast<int>(std::floor(std::clamp(y0, 0.0f, fh))),
            static_cast<int>(std::ceil(std::clamp(x1, 0.0f, fw))),
            static_cast<int>(std::ceil(std::clamp(y1, 0.0f, fh)))};
}

} // namespace

inline void Canvas::put(int x, int y, Rgb c, float a, bool additive) {
    uint8_t* p = rgb_ + (static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(x)) * 3;
    const int k = static_cast<int>(std::clamp(a, 0.0f, 1.0f) * 256.0f);
    const int src[3] = {c.r, c.g, c.b};
    for (int i = 0; i < 3; ++i) {
        p[i] = additive ? static_cast<uint8_t>(std::min(255, p[i] + ((src[i] * k) >> 8)))
                        : static_cast<uint8_t>(p[i] + (((src[i] - p[i]) * k) >> 8));
    }
}

void Canvas::dim(float factor) {
    const int k = static_cast<int>(std::clamp(factor, 0.0f, 1.0f) * 256.0f);
    const size_t n = static_cast<size_t>(w_) * static_cast<size_t>(h_) * 3;
    for (size_t i = 0; i < n; ++i) {
        rgb_[i] = static_cast<uint8_t>((rgb_[i] * k) >> 8);
    }
}

void Canvas::sprite(const Sprite& s, float cx, float cy, float width, float height, float angle, float alpha) {
    if (s.empty() || !(std::abs(width) > 0.5f) || !(std::abs(height) > 0.5f) || !(alpha > 0.004f)) return;
    const float extent = std::max(std::abs(width), std::abs(height));
    const Sprite::Level* level = &s.levels.front();
    for (const Sprite::Level& l : s.levels) {
        if (static_cast<float>(l.size) >= extent) level = &l;
    }

    const float ca = std::cos(angle);
    const float sa = std::sin(angle);
    const float hx = (std::abs(ca * width) + std::abs(sa * height)) * 0.5f + 1.0f;
    const float hy = (std::abs(sa * width) + std::abs(ca * height)) * 0.5f + 1.0f;
    const Bounds b = clip_bounds(cx - hx, cy - hy, cx + hx, cy + hy, w_, h_);
    const int n = level->size;
    const float sx = static_cast<float>(n) / width;
    const float sy = static_cast<float>(n) / height;
    const float half = static_cast<float>(n) * 0.5f - 0.5f;
    const int ka = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 256.0f);
    const uint8_t* tex = level->rgba.data();

    for (int y = b.y0; y < b.y1; ++y) {
        uint8_t* p = rgb_ + (static_cast<size_t>(y) * static_cast<size_t>(w_) + static_cast<size_t>(b.x0)) * 3;
        const float dy = static_cast<float>(y) + 0.5f - cy;
        for (int x = b.x0; x < b.x1; ++x, p += 3) {
            const float dx = static_cast<float>(x) + 0.5f - cx;
            const float u = (dx * ca + dy * sa) * sx + half;
            const float v = (dy * ca - dx * sa) * sy + half;
            if (!(u > -1.0f && v > -1.0f && u < static_cast<float>(n) && v < static_cast<float>(n))) continue;
            const int iu = static_cast<int>(std::floor(u));
            const int iv = static_cast<int>(std::floor(v));
            const int fu = static_cast<int>((u - static_cast<float>(iu)) * 256.0f);
            const int fv = static_cast<int>((v - static_cast<float>(iv)) * 256.0f);
            int acc[4] = {0, 0, 0, 0};
            for (int k = 0; k < 4; ++k) {
                const int tx = iu + (k & 1);
                const int ty = iv + (k >> 1);
                if (tx < 0 || ty < 0 || tx >= n || ty >= n) continue; // transparent outside
                const int wt = ((k & 1) ? fu : 256 - fu) * ((k >> 1) ? fv : 256 - fv);
                const uint8_t* t = tex + (static_cast<size_t>(ty) * static_cast<size_t>(n) + static_cast<size_t>(tx)) * 4;
                for (int c = 0; c < 4; ++c) acc[c] += t[c] * wt;
            }
            const int a = ((acc[3] >> 16) * ka) >> 8;
            if (a == 0) continue;
            for (int c = 0; c < 3; ++c) {
                p[c] = static_cast<uint8_t>(std::min(255, (((acc[c] >> 16) * ka) >> 8) + (p[c] * (255 - a) + 127) / 255));
            }
        }
    }
}

void Canvas::rect(float cx, float cy, float width, float height, float angle, Rgb color, float alpha) {
    const float ca = std::cos(angle);
    const float sa = std::sin(angle);
    const float hw = std::abs(width) * 0.5f;
    const float hh = std::abs(height) * 0.5f;
    const float hx = std::abs(ca) * hw + std::abs(sa) * hh + 1.0f;
    const float hy = std::abs(sa) * hw + std::abs(ca) * hh + 1.0f;
    const Bounds b = clip_bounds(cx - hx, cy - hy, cx + hx, cy + hy, w_, h_);
    for (int y = b.y0; y < b.y1; ++y) {
        const float dy = static_cast<float>(y) + 0.5f - cy;
        for (int x = b.x0; x < b.x1; ++x) {
            const float dx = static_cast<float>(x) + 0.5f - cx;
            const float ex = hw + 0.5f - std::abs(dx * ca + dy * sa);
            const float ey = hh + 0.5f - std::abs(dy * ca - dx * sa);
            if (ex <= 0.0f || ey <= 0.0f) continue;
            put(x, y, color, alpha * std::min(1.0f, ex) * std::min(1.0f, ey), false);
        }
    }
}

void Canvas::glow(float cx, float cy, float rx, float ry, Rgb color, float alpha, bool additive) {
    if (!(rx > 0.0f) || !(ry > 0.0f) || !(alpha > 0.004f)) return;
    const Bounds b = clip_bounds(cx - rx, cy - ry, cx + rx, cy + ry, w_, h_);
    for (int y = b.y0; y < b.y1; ++y) {
        const float ny = (static_cast<float>(y) + 0.5f - cy) / ry;
        for (int x = b.x0; x < b.x1; ++x) {
            const float nx = (static_cast<float>(x) + 0.5f - cx) / rx;
            const float f = 1.0f - nx * nx - ny * ny;
            if (f > 0.0f) put(x, y, color, alpha * f * f, additive);
        }
    }
}

void Canvas::line(float x0, float y0, float x1, float y1, float w0, float w1,
                  Rgb color, float alpha, bool additive, bool soft) {
    const float len = std::hypot(x1 - x0, y1 - y0);
    if (!(len > 0.01f) || !(alpha > 0.004f)) return;
    const float dx = (x1 - x0) / len;
    const float dy = (y1 - y0) / len;
    const float wide = std::max(w0, w1) + 1.0f;
    const Bounds b = clip_bounds(std::min(x0, x1) - wide, std::min(y0, y1) - wide,
                                 std::max(x0, x1) + wide, std::max(y0, y1) + wide, w_, h_);
    for (int y = b.y0; y < b.y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f - y0;
        int from = b.x0;
        int to = b.x1;
        // Only visit pixels of this row within reach of the line: keeps long thin beams cheap.
        if (std::abs(dy) > 1e-3f) {
            const float mid = x0 + py * dx / dy;
            const float reach = wide / std::abs(dy) + 1.0f;
            const Bounds row = clip_bounds(mid - reach, 0.0f, mid + reach, 0.0f, w_, h_);
            from = std::max(from, row.x0);
            to = std::min(to, row.x1);
        }
        for (int x = from; x < to; ++x) {
            const float px = static_cast<float>(x) + 0.5f - x0;
            const float along = px * dx + py * dy;
            const float t = std::clamp(along, 0.0f, len);
            const float ox = px - t * dx;
            const float oy = py - t * dy;
            const float dist = std::sqrt(ox * ox + oy * oy); // hypot() is several times slower here
            const float half = w0 + (w1 - w0) * (t / len);
            float cover = 0.0f;
            if (soft) {
                cover = half > 0.0f ? std::max(0.0f, 1.0f - dist / half) : 0.0f;
                cover *= cover;
            } else {
                cover = std::clamp(half + 0.5f - dist, 0.0f, 1.0f);
            }
            if (cover > 0.0f) put(x, y, color, alpha * cover, additive);
        }
    }
}

void Canvas::ring(float cx, float cy, float radius, float half_width, Rgb color, float alpha) {
    const float outer = radius + half_width + 1.0f;
    const Bounds b = clip_bounds(cx - outer, cy - outer, cx + outer, cy + outer, w_, h_);
    for (int y = b.y0; y < b.y1; ++y) {
        for (int x = b.x0; x < b.x1; ++x) {
            const float d = std::hypot(static_cast<float>(x) + 0.5f - cx, static_cast<float>(y) + 0.5f - cy);
            const float cover = std::clamp(half_width + 0.5f - std::abs(d - radius), 0.0f, 1.0f);
            if (cover > 0.0f) put(x, y, color, alpha * cover, true);
        }
    }
}

} // namespace ofe
