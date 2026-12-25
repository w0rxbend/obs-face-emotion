#include "overlay/flat_reaction.hpp"

#include "overlay/flat_face.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace ofe {

namespace {

constexpr double kPi = 3.141592653589793;
constexpr double kTau = 2.0 * kPi;
constexpr double kFade = 0.5; // seconds

constexpr uint32_t kWhite = 0xffffffff;

// Fill color from a shape's top to its bottom.
struct Paint {
    uint32_t top, bottom;
    constexpr Paint(uint32_t c) : top(c), bottom(c) {}
    constexpr Paint(uint32_t t, uint32_t b) : top(t), bottom(b) {}
};
struct Tone {
    uint32_t light, dark;
    constexpr operator Paint() const { return {light, dark}; }
};
constexpr std::array<Tone, 6> kTones{{{0xffff6b8b, 0xfff0285f}, {0xffffcf4a, 0xffff9620}, {0xff4fdcf5, 0xff1597ea},
                                      {0xffa78bfa, 0xff6d3df0}, {0xff4be3ab, 0xff0fae7f}, {0xffff9ad5, 0xffe0379a}}};
constexpr std::array<Tone, 4> kHeartTones{{{0xffff6b8b, 0xfff0285f}, {0xffff9ad5, 0xffe0379a}, {0xffff8f70, 0xfff2413f}, {0xffc79bff, 0xff8b45f0}}};
constexpr Tone kGold{0xffffe08a, 0xffffb02e};

const Tone& tone(int i) { return kTones[static_cast<size_t>(i) % kTones.size()]; }

// The same color with its opacity multiplied by `a`.
uint32_t fade(uint32_t argb, double a) {
    return (argb & 0x00ffffffu) | (static_cast<uint32_t>(std::floor(static_cast<double>(argb >> 24) * std::clamp(a, 0.0, 1.0) + 0.5)) << 24);
}
Paint fade(const Tone& c, double a) { return {fade(c.light, a), fade(c.dark, a)}; }

// Overshoots a little, then settles at 1.
double pop(double t) { return t <= 0.0 ? 0.0 : 1.0 - std::exp(-7.0 * t) * std::cos(12.0 * t); }
double ease_out(double u) { return 1.0 - std::pow(1.0 - std::clamp(u, 0.0, 1.0), 3.0); }
// Distance covered after t seconds when drag `k` slows a start speed of `v`.
double drag(double v, double k, double t) { return v * (1.0 - std::exp(-k * t)) / k; }

class Painter {
public:
    Painter(ArtShapes& out, uint32_t seed, double width) : w(width), out_(out), seed_(seed) {}
    const double w;

    double rnd(int item, uint32_t channel, double lo = 0.0, double hi = 1.0) const {
        return lo + (hi - lo) * art_noise(seed_, static_cast<uint32_t>(item), channel);
    }

    // Everything drawn next is relative to (x, y), scaled and then turned.
    void at(double x, double y, double sx = 1.0, double sy = 1.0, double angle = 0.0) {
        x_ = x;
        y_ = y;
        sx_ = sx;
        sy_ = sy;
        c_ = std::cos(angle);
        s_ = std::sin(angle);
    }
    void poly(const std::vector<ArtPoint>& points, Paint paint, double x = 0.0, double y = 0.0, double kx = 1.0, double ky = 1.0) {
        ArtShape shape{paint.top, {}, paint.bottom, group_, opacity_};
        shape.points.reserve(points.size());
        for (const ArtPoint& p : points) {
            const double px = (x + p.x * kx) * sx_, py = (y + p.y * ky) * sy_;
            shape.points.push_back({x_ + px * c_ - py * s_, y_ + px * s_ + py * c_});
        }
        out_.push_back(std::move(shape));
    }
    // Shapes between begin() and end() are drawn as one solid picture with this opacity.
    void begin(double opacity) {
        group_ = ++groups_;
        opacity_ = opacity;
    }
    void end() {
        group_ = 0;
        opacity_ = 1.0;
    }
    void dot(double x, double y, double rx, double ry, Paint paint) { poly(sprite(Sprite::Dot), paint, x, y, rx / 50.0, ry / 50.0); }
    void rect(double x, double y, double rw, double rh, Paint paint) { // centered
        poly({{x - rw / 2, y - rh / 2}, {x + rw / 2, y - rh / 2}, {x + rw / 2, y + rh / 2}, {x - rw / 2, y + rh / 2}}, paint);
    }
    // Line with round ends; the two ends can have different widths.
    void bar(double x0, double y0, double x1, double y1, double thick0, double thick1, Paint paint) {
        const double from = std::atan2(y1 - y0, x1 - x0) + kPi / 2.0;
        std::vector<ArtPoint> p;
        for (int i = 0; i < 16; ++i) {
            const double a = from + kPi * (i % 8) / 7.0 + (i < 8 ? 0.0 : kPi), r = (i < 8 ? thick0 : thick1) / 2.0;
            p.push_back({(i < 8 ? x0 : x1) + std::cos(a) * r, (i < 8 ? y0 : y1) + std::sin(a) * r});
        }
        poly(p, paint);
    }
    void ring(double x, double y, double rx, double ry, double thick, Paint paint) {
        std::vector<ArtPoint> p;
        for (int i = 0; i <= 193; ++i) {
            const bool outer = i <= 96;
            const double a = kTau * (outer ? i : 193 - i) / 96.0, k = outer ? 1.0 : std::max(0.0, 1.0 - thick / rx);
            p.push_back({x + std::cos(a) * rx * k, y + std::sin(a) * ry * k});
        }
        poly(p, paint);
    }
    void sparkle(double x, double y, double r, Paint paint) { // four-pointed star
        std::vector<ArtPoint> p;
        for (int i = 0; i < 24; ++i) {
            const double c = std::cos(kTau * i / 24.0), s = std::sin(kTau * i / 24.0);
            p.push_back({x + r * c * c * c, y + r * s * s * s});
        }
        poly(p, paint);
    }
    void glow(double x, double y, double r, uint32_t rgb, double strength) { // stacked soft discs
        for (int i = 0; i < 5; ++i) dot(x, y, r * (1.0 - i * 0.18), r * (1.0 - i * 0.18), fade(rgb, strength));
    }
    void backdrop(Paint paint) {
        at(0.0, 0.0);
        rect(w / 2.0, 50.0, w + 2.0, 102.0, paint);
    }

private:
    ArtShapes& out_;
    uint32_t seed_;
    int groups_ = 0, group_ = 0;
    double opacity_ = 1.0;
    double x_ = 0.0, y_ = 0.0, sx_ = 1.0, sy_ = 1.0, c_ = 1.0, s_ = 0.0;
};

// Opacity of something that appears and disappears during its life u = 0..1.
double in_out(double u, double in, double out) { return std::clamp(std::min(u / in, (1.0 - u) / out), 0.0, 1.0); }

// A small, plain emoji: it pops in, nods and leaves.
void draw_thumb(Painter& p, double t, bool down, double ax, double ay) {
    constexpr uint32_t skin = 0xffffc31a, line = 0xffe59a0c;
    const double cx = std::clamp(ax * p.w, 13.0, std::max(13.0, p.w - 13.0)), cy = std::clamp(ay * 100.0, 13.0, 87.0);
    const double size = 0.24 * pop(t), nod = (0.22 * std::exp(-1.2 * t) + 0.05) * std::sin(t * 7.0), flip = down ? -1.0 : 1.0;
    // The same drawing is upside down for thumbs down.
    p.begin(1.0);
    p.at(cx, cy + 0.5 * std::sin(t * 2.2), size, size * flip, flip * nod);
    p.poly(sprite(Sprite::Body), down ? 0xffee4b5e : 0xff3d8bf2, -26.0, 11.0, 0.17, 0.42);
    p.bar(-3.0, 6.0, 5.5, -27.0, 19.0, 13.5, skin);
    p.poly(sprite(Sprite::Body), skin, 4.0, 11.0, 0.44, 0.42);
    for (int i = 0; i < 4; ++i) {
        const double y = -4.8 + i * 10.5, end = 26.0 - (i == 0 ? 1.0 : i == 3 ? 4.0 : 0.0);
        p.bar(9.0, y, end, y, 10.6, 10.6, skin);
        if (i < 3) p.bar(13.0, y + 5.25, i == 2 ? 21.0 : 24.5, y + 5.25, 1.9, 1.9, line);
    }
    p.end();
}

void folded_heart(Painter& p, const Tone& c, double opacity) {
    static const std::vector<ArtPoint> half = [] {
        std::vector<ArtPoint> h;
        for (const ArtPoint& q : sprite(Sprite::Heart)) {
            if (q.x >= 0.0) h.push_back(q);
        }
        return h;
    }();
    p.begin(opacity);
    p.poly(sprite(Sprite::Heart), c);
    p.poly(half, fade(c.dark, 0.38));
    p.bar(-33.0, -12.0, -25.0, -26.0, 7.0, 7.0, fade(kWhite, 0.6));
    p.dot(-16.5, -31.5, 3.4, 3.4, fade(kWhite, 0.6));
    p.end();
}

void draw_hearts(Painter& p, double t) {
    for (int i = 0; i < 66; ++i) {
        const int depth = i < 26 ? 0 : i < 52 ? 1 : 2; // far, middle, near
        const double age = t - p.rnd(i, 1, -0.25, 2.2), u = age / (p.rnd(i, 2, 2.1, 2.6) - 0.25 * depth);
        if (u < 0.0 || u > 1.0) continue;
        const double size = (depth == 0 ? 3.5 : depth == 1 ? 7.5 : 14.0) * p.rnd(i, 5, 0.8, 1.4);
        const double phase = p.rnd(i, 4, 0.0, kTau), x = p.rnd(i, 3) * p.w + std::sin(age * 2.2 + phase) * (2.0 + 1.5 * depth);
        const double y = 110.0 - (108.0 + size) * (0.35 * u + 0.65 * ease_out(u)), alpha = in_out(u, 0.05, 0.25) * (depth == 0 ? 0.55 : 1.0);
        const double beat = size / 100.0 * (1.0 + 0.08 * std::pow(std::abs(std::sin(age * 4.5)), 6.0)) * (0.6 + 0.4 * alpha);
        const double angle = 0.28 * std::sin(age * 1.8 + phase + 1.2);
        const Tone& c = kHeartTones[static_cast<size_t>(i) % kHeartTones.size()];
        if (depth == 0) {
            p.at(x, y, beat, beat, angle);
            p.poly(sprite(Sprite::Heart), fade(c, alpha));
            continue;
        }
        for (int k = 1; k <= 3; ++k) { // little dots left behind
            const double back = age - k * 0.11;
            p.at(p.rnd(i, 3) * p.w + std::sin(back * 2.2 + phase) * (2.0 + 1.5 * depth), y + size * (0.35 + 0.3 * k));
            p.dot(0.0, 0.0, size * (0.075 - 0.015 * k), size * (0.075 - 0.015 * k), fade(c.light, alpha * (0.8 - 0.2 * k)));
        }
        p.at(x + size * 0.04, y + size * 0.1, beat, beat, angle);
        p.poly(sprite(Sprite::Heart), fade(0xff2a0a2e, 0.2 * alpha));
        p.at(x, y, beat, beat, angle);
        folded_heart(p, c, alpha);
    }
    for (int i = 0; i < 34; ++i) {
        const double life = p.rnd(i + 200, 3, 0.7, 1.3), age = t - 0.3 + p.rnd(i + 200, 0) * life;
        const int round = static_cast<int>(age / life);
        const double u = age / life - round, r = p.rnd(i + 200, 4, 0.7, 2.2) * std::sin(kPi * u);
        p.at(p.rnd(i + 200 + round * 100, 1) * p.w, 100.0 * p.rnd(i + 200 + round * 100, 2) - 6.0 * u);
        if (t > 0.3) p.sparkle(0.0, 0.0, r, i % 3 ? Paint(kWhite) : Paint(0xffffc2dc));
    }
}

void draw_balloons(Painter& p, double t) {
    static const std::vector<ArtPoint> crescent = [] { // shade along the right edge
        std::vector<ArtPoint> c;
        for (int i = 0; i <= 20; ++i) c.push_back({0.5 * std::sin(kPi * i / 20.0), -0.58 * std::cos(kPi * i / 20.0)});
        for (int i = 19; i > 0; --i) c.push_back({0.2 * std::sin(kPi * i / 20.0), -0.58 * std::cos(kPi * i / 20.0)});
        return c;
    }();
    for (int i = 0; i < 27; ++i) {
        const int depth = i / 9;
        const double age = t - p.rnd(i, 0, -0.35, 1.7), u = age / (p.rnd(i, 1, 3.1, 3.6) - 0.25 * depth);
        if (u < 0.0 || u > 1.0) continue;
        const double size = (depth == 0 ? 6.0 : depth == 1 ? 10.0 : 16.0) * p.rnd(i, 5, 0.88, 1.15), phase = p.rnd(i, 3, 0.0, kTau);
        const double x = (((i * 5) % 9) + 0.5 + p.rnd(i, 2, -0.45, 0.45)) / 9.0 * p.w + std::sin(age * 1.5 + phase) * (1.5 + depth);
        const double y = 112.0 - (124.0 + size * 2.4) * u, angle = 0.13 * std::cos(age * 1.5 + phase), alpha = depth == 0 ? 0.6 : 1.0;
        const Tone& c = tone(i);
        p.begin(alpha);
        p.at(x, y, 1.0, 1.0, angle);
        const auto sway = [&](int k) { return std::sin(k * 0.55 - age * 4.0 + phase) * 0.012 * size * k; };
        for (int k = 0; k < 10; ++k) {
            const double top = size * 0.68, step = size * 0.13;
            p.bar(sway(k), top + k * step, sway(k + 1), top + (k + 1) * step, 0.02 * size + 0.1, 0.02 * size + 0.1, fade(kWhite, 0.85 - 0.075 * k));
        }
        p.poly({{-0.025, 0.55}, {0.025, 0.55}, {0.085, 0.69}, {0.0, 0.665}, {-0.085, 0.69}}, c.dark, 0.0, 0.0, size, size);
        p.dot(0.0, 0.0, size * 0.5, size * 0.58, c);
        if (depth == 0) {
            p.end();
            continue;
        }
        p.poly(crescent, fade(c.dark, 0.55), 0.0, 0.0, size, size);
        p.at(x, y, size / 100.0, size / 100.0, angle + 0.55);
        p.dot(-23.0, -30.0, 7.0, 14.0, Paint(0xb0ffffff, 0x30ffffff));
        p.dot(-26.0, -8.0, 3.2, 4.4, 0x70ffffff);
        p.end();
    }
}

void draw_confetti(Painter& p, double t) {
    for (int side = 0; side < 2; ++side) { // muzzle flash
        const double u = t / 0.45;
        if (u >= 1.0) break;
        p.at(side ? p.w : 0.0, 100.0);
        p.glow(0.0, 0.0, 34.0 * ease_out(u), kGold.light, 0.16 * (1.0 - u));
        p.ring(0.0, 0.0, 46.0 * ease_out(u) + 1.0, 46.0 * ease_out(u) + 1.0, 2.5 * (1.0 - u) + 0.1, fade(kWhite, 0.8 * (1.0 - u)));
    }
    for (int i = 0; i < 270; ++i) {
        const int gun = i % 5; // two from each corner, one from the top
        const double near = i < 110 ? 0.65 : i < 220 ? 1.0 : 1.7; // depth
        const double age = t - p.rnd(i, 0, 0.0, gun == 4 ? 1.7 : 0.4);
        if (age < 0.0) continue;
        const double k = 1.6, fall = 25.0 + 11.0 * near, phase = p.rnd(i, 4, 0.0, kTau);
        double x, y;
        if (gun == 4) {
            x = p.rnd(i, 1) * p.w;
            y = -6.0 + fall * 0.9 * age;
        } else {
            const double dir = gun % 2 ? 1.0 : -1.0;
            x = (gun % 2 ? 0.0 : p.w) + dir * drag(p.rnd(i, 1, 0.05, 0.85) * p.w * k, k, age);
            y = 102.0 - drag(p.rnd(i, 2, 0.55, 1.35) * 100.0 * k + fall, k, age) + fall * age;
        }
        x += std::sin(age * 2.6 + phase) * 2.6 * std::min(1.0, age); // flutter
        if (y > 110.0) continue;
        const double spin = p.rnd(i, 3, 4.0, 10.0), turn = std::cos(age * spin + phase), angle = phase + age * (i % 2 ? 1.6 : -1.6);
        const Tone& c = tone(i / 5 + i);
        const Paint side = turn > 0.0 ? Paint(c) : Paint(c.dark); // front and back
        const double open = std::max(0.12, std::abs(turn)), alpha = near < 0.8 ? 0.75 : 1.0;
        const Paint paint{fade(side.top, alpha), fade(side.bottom, alpha)};
        p.at(x, y, near, near * open, angle);
        switch (i % 9) {
            case 0: case 1: p.dot(0.0, 0.0, 0.95, 0.95, paint); break;
            case 2: p.poly({{0.0, -1.3}, {1.25, 0.9}, {-1.25, 0.9}}, paint); break;
            case 3: p.at(x, y, near, near, angle); p.ring(0.0, 0.0, 1.2, 1.2 * open, 0.45, paint); break;
            case 4: { // curling ribbon
                p.at(x, y, near, near, angle * 0.4);
                std::vector<ArtPoint> r;
                const auto curl = [&](int n, double dx) { return ArtPoint{std::sin(n * 0.75 - age * 7.0 + phase) * 1.1 + dx, (n - 8) * 0.55}; };
                for (int n = 0; n <= 16; ++n) r.push_back(curl(n, -0.4));
                for (int n = 16; n >= 0; --n) r.push_back(curl(n, 0.4));
                p.poly(r, {fade(c.light, alpha), fade(c.dark, alpha)});
                break;
            }
            case 5: p.at(x, y, near, near, angle * 0.5); p.sparkle(0.0, 0.0, 1.8 * open, fade(kWhite, alpha)); break;
            default: p.poly(sprite(Sprite::Body), paint, 0.0, 0.0, i % 2 ? 0.032 : 0.017, i % 2 ? 0.018 : 0.026); break;
        }
    }
}

void draw_fireworks(Painter& p, double t) {
    p.backdrop({0x8c0b1030, 0x400b1030});
    for (int i = 0; i < 9; ++i) {
        const int id = i * 100, kind = i % 3; // peony, double ring, willow
        const double age = t - i * 0.33, fuse = 0.6;
        if (age < 0.0) continue;
        const double tx = ((i * 4) % 9 + 0.5 + p.rnd(id, 0, -0.4, 0.4)) / 9.0 * p.w, ty = p.rnd(id, 1, 18.0, 46.0);
        const Tone main = kind == 2 ? kGold : tone(i + 2), other = kind == 2 ? kGold : tone(i + 4);
        if (age < fuse) { // rising comet
            const auto rise = [&](double a) { return 102.0 + (ty - 102.0) * ease_out(a / fuse); };
            const double y = rise(age), tail = rise(std::max(0.0, age - 0.13)), wobble = 0.5 * std::sin(age * 22.0);
            p.at(0.0, 0.0);
            p.bar(tx, tail + 2.0, tx + wobble, y, 0.1, 1.5, {0xffffffff, fade(main.light, 0.0)});
            p.glow(tx + wobble, y, 2.6, main.light, 0.22);
            continue;
        }
        const double boom = age - fuse, life = kind == 2 ? 1.9 : 1.45, u = boom / life;
        if (u >= 1.0) continue;
        p.at(tx, ty);
        if (boom < 0.35) p.glow(0.0, 0.0, 26.0 * ease_out(boom / 0.2), main.light, 0.3 * (1.0 - boom / 0.35));
        if (u < 0.6) p.ring(0.0, 0.0, 30.0 * ease_out(u / 0.6) + 0.5, 30.0 * ease_out(u / 0.6) + 0.5, 0.8 * (1.0 - u / 0.6) + 0.05, fade(kWhite, 0.4 * (1.0 - u / 0.6)));
        const int count = kind == 2 ? 44 : 72;
        for (int j = 0; j < count; ++j) {
            const int item = id + 10 + j;
            const bool inner = kind == 1 ? j >= 40 : j % 2;
            double a = kTau * j / count, v;
            if (kind == 1) {
                a = inner ? kTau * j / 32.0 : kTau * j / 40.0;
                v = inner ? 62.0 : 112.0;
            } else {
                a += p.rnd(item, 0, -0.08, 0.08);
                v = (kind == 2 ? 78.0 : 118.0) * std::sqrt(p.rnd(item, 1, 0.12, 1.0));
            }
            const double k = kind == 2 ? 2.3 : 3.4, g = kind == 2 ? 15.0 : 6.0, trail = kind == 2 ? 0.36 : 0.17;
            const auto where = [&](double b) { return ArtPoint{std::cos(a) * drag(v, k, b), std::sin(a) * drag(v, k, b) + g * b * b}; };
            const ArtPoint head = where(boom), tail = where(std::max(0.0, boom - trail * (1.0 + boom)));
            const double alpha = std::pow(1.0 - u, 0.5), thick = (inner ? 1.15 : 1.6) * (1.0 - 0.55 * u);
            const Tone& c = inner ? other : main;
            p.bar(tail.x, tail.y, head.x, head.y, 0.05, thick, fade(boom < 0.1 ? kWhite : c.light, alpha));
            if (u > 0.4 && p.rnd(item + static_cast<int>(t * 14.0) * 37, 5) < 0.25) p.sparkle(head.x, head.y, 1.9 * (1.2 - u), kWhite);
            else if (j % 3 == 0) p.dot(head.x, head.y, thick * 0.42, thick * 0.42, fade(kWhite, alpha));
        }
    }
}

void draw_meteors(Painter& p, double t) {
    const double in = ease_out(t / 0.6);
    p.backdrop({fade(0xd0100c36, in), fade(0x603a1a5e, in)});
    for (int i = 0; i < 80; ++i) { // twinkling stars
        const double r = p.rnd(i, 2, 0.15, 0.5) * in * (0.65 + 0.35 * std::sin(t * p.rnd(i, 3, 2.0, 6.0) + i));
        p.at(p.rnd(i, 0) * p.w, 100.0 * std::pow(p.rnd(i, 1), 1.4));
        if (i % 6) p.dot(0.0, 0.0, r, r, fade(kWhite, 0.8));
        else p.sparkle(0.0, 0.0, r * 3.6, i % 12 ? Paint(kWhite) : Paint(0xffc9b8ff));
    }
    const double slant = 0.62, dx = -std::cos(slant), dy = std::sin(slant); // flying down and to the left
    for (int i = 0; i < 40; ++i) {
        const int depth = i < 20 ? 0 : i < 34 ? 1 : 2; // far, middle, near
        const double age = t - (depth == 2 ? 0.45 + (i - 34) * 0.58 : p.rnd(i + 100, 0, 0.1, 3.7)), life = 1.5 - 0.25 * depth;
        const double u = age / life;
        if (u <= 0.0 || u >= 1.0) continue;
        const double size = (depth == 0 ? 0.55 : depth == 1 ? 1.2 : 2.7) * p.rnd(i + 100, 2, 0.85, 1.2);
        const double tail = (depth == 0 ? 20.0 : depth == 1 ? 38.0 : 62.0) * std::min(1.0, u * 3.0);
        const double sx = p.rnd(i + 100, 1, 0.25, 1.0) * p.w + 85.0, sy = depth == 2 ? -48.0 + 9.0 * ((i * 2) % 5) : p.rnd(i + 100, 3, -55.0, 0.0);
        const double far = u * 255.0, x = sx + dx * far, y = sy + dy * far, alpha = (depth == 0 ? 0.6 : 1.0) * in_out(u, 0.05, 0.2);
        const Tone& c = tone(i * 5 + depth);
        p.at(0.0, 0.0);
        const auto trail = [&](double length, double thick, uint32_t argb) {
            p.bar(x - dx * length, y - dy * length, x, y, 0.05, thick, {fade(argb, 0.0), argb});
        };
        if (depth > 0) {
            p.glow(x, y, size * 3.6, c.light, 0.13 * alpha);
            trail(tail, size * 3.0, fade(c.dark, 0.3 * alpha));
        }
        trail(tail * 0.85, size * 1.7, fade(c.light, 0.9 * alpha));
        trail(tail * 0.4, size * 0.9, fade(kWhite, alpha));
        p.dot(x, y, size * 0.62, size * 0.62, fade(kWhite, alpha));
        for (int k = 0; k < depth * 9; ++k) { // sparks shed along the way
            const int id = 2000 + i * 40 + k;
            const double back = std::fmod(age * 1.6 + p.rnd(id, 0), 1.0), side = (p.rnd(id, 1) - 0.5) * size * 5.0 * back;
            const double at = 3.0 + back * tail * 0.75, fade_out = 1.0 - back;
            const double px = x - dx * at + dy * side, py = y - dy * at - dx * side + 5.0 * back * back;
            if (k % 3) p.dot(px, py, size * 0.2 * fade_out, size * 0.2 * fade_out, fade(k % 2 ? kWhite : c.light, alpha));
            else p.sparkle(px, py, size * 0.75 * fade_out, fade(kGold.light, alpha));
        }
    }
}

// Small music icons, about ten units tall around (0, 0). `c` is the main tone.
void music_note(Painter& p, bool pair, const Paint& head, const Paint& stem) {
    p.dot(-1.6, 3.0, 1.75, 1.35, head);
    p.bar(-0.2, 3.0, -0.2, -3.4, 0.62, 0.62, stem);
    if (pair) {
        p.dot(3.4, 2.2, 1.75, 1.35, head);
        p.bar(4.8, 2.2, 4.8, -4.2, 0.62, 0.62, stem);
        p.poly({{-0.5, -3.9}, {5.1, -4.8}, {5.1, -2.9}, {-0.5, -2.0}}, stem);
    } else {
        p.poly({{-0.5, -3.9}, {0.6, -2.6}, {2.5, -1.5}, {2.6, 0.6}, {1.7, -0.4}, {-0.5, -1.4}}, stem);
    }
}

void guitar(Painter& p, const Tone& c) {
    const uint32_t wood = 0xffa0664a;
    p.bar(0.0, 0.0, 0.0, -6.0, 0.95, 0.8, wood);
    p.poly({{-0.75, -5.6}, {0.75, -5.6}, {1.0, -7.8}, {-1.0, -7.8}}, wood);
    for (int i = 0; i < 2; ++i) { // tuning pegs
        p.dot(-1.15, -6.3 - i * 0.9, 0.32, 0.26, kGold.light);
        p.dot(1.15, -6.3 - i * 0.9, 0.32, 0.26, kGold.light);
    }
    p.dot(0.0, 0.7, 2.05, 1.9, c.light);
    p.dot(0.0, 3.7, 2.85, 2.55, c);
    p.dot(0.0, 1.7, 0.95, 0.95, 0xff3a2038);
    p.bar(-1.0, 4.5, 1.0, 4.5, 0.6, 0.6, wood);
    p.bar(0.0, 4.5, 0.0, -6.0, 0.16, 0.16, fade(kWhite, 0.8));
    p.bar(-1.9, 3.2, -1.6, 2.5, 0.45, 0.45, fade(kWhite, 0.6));
}

void microphone(Painter& p, const Tone& c) {
    p.bar(0.0, 0.0, 0.0, 6.0, 2.7, 1.5, c);
    p.bar(-0.55, 1.2, -0.4, 4.6, 0.4, 0.3, fade(kWhite, 0.5));
    p.dot(0.0, -2.6, 2.4, 2.4, Tone{0xfff4f6fb, 0xffb9c1d6});
    for (int i = -1; i <= 1; ++i) { // mesh
        p.bar(i * 1.1 - 0.5, -4.1 + std::abs(i) * 0.5, i * 1.1 + 0.5, -1.5 - std::abs(i) * 0.2, 0.22, 0.22, 0xff8b94b0);
        p.bar(i * 1.1 + 0.5, -4.1 + std::abs(i) * 0.5, i * 1.1 - 0.5, -1.5 - std::abs(i) * 0.2, 0.22, 0.22, 0xff8b94b0);
    }
    p.bar(-1.7, -0.6, 1.7, -0.6, 0.95, 0.95, c.dark);
}

void sound_wave(Painter& p, const Tone& c, double t) {
    constexpr std::array<double, 5> kHeights{1.4, 2.9, 4.2, 2.6, 1.5};
    for (int i = 0; i < 5; ++i) {
        const double h = kHeights[static_cast<size_t>(i)] * (0.7 + 0.35 * std::sin(t * 11.0 + i * 1.7));
        p.bar((i - 2) * 1.75, -h, (i - 2) * 1.75, h, 1.0, 1.0, c);
    }
}

// Small and at the sides, so that the person in the middle remains visible.
void draw_music(Painter& p, double t) {
    const double in = ease_out(t / 0.6) * std::clamp((4.2 - t) / 0.5, 0.0, 1.0);
    for (int n = 0; n < 3; ++n) { // thin waves along the bottom edge
        std::vector<ArtPoint> upper, lower;
        for (int k = 0; k <= 90; ++k) {
            const double u = k / 90.0, beat = 0.75 + 0.25 * std::sin(t * 6.0 + n);
            const double y = 95.5 + n * 0.8 + 2.3 * in * beat * std::sin(u * kTau * (2.5 + 0.5 * n) - t * (3.2 - 0.7 * n) + n * 2.0) * (0.35 + 0.65 * std::sin(kPi * u * 3.0 + n + t) * std::sin(kPi * u * 3.0 + n + t));
            upper.push_back({u * p.w, y - 0.3});
            lower.push_back({u * p.w, y + 0.3});
        }
        upper.insert(upper.end(), lower.rbegin(), lower.rend());
        p.at(0.0, 0.0);
        p.poly(upper, fade(tone(n * 2 + 1).light, 0.9 * in));
    }

    for (int i = 0; i < 44; ++i) {
        const int depth = i < 14 ? 0 : i < 32 ? 1 : 2; // far, middle, near
        const int order = (i * 17) % 44; // launch order, alternating between the sides
        const double age = t - 0.05 - 2.3 * (order + p.rnd(i, 0)) / 44.0, u = age / p.rnd(i, 1, 1.6, 2.1);
        if (u <= 0.0 || u >= 1.0) continue;
        const double spot = ((i * 7) % 11 + p.rnd(i, 2)) / 11.0 * 0.33 + 0.01; // the middle third stays empty
        const double x = ((order + order / 4) % 2 ? 1.0 - spot : spot) * p.w + std::sin(age * 2.4 + i) * 1.6;
        const double y = 97.0 - (72.0 + 22.0 * p.rnd(i, 3)) * (0.5 * u + 0.5 * ease_out(u));
        const double size = (depth == 0 ? 0.45 : depth == 1 ? 0.72 : 0.98) * pop(age) * (1.0 + 0.06 * std::sin(t * 12.5));
        const double alpha = in_out(u, 0.06, 0.3) * (depth == 0 ? 0.6 : 1.0), swing = 0.2 * std::sin(age * 2.8 + i * 2.0);
        const Tone& c = tone(i * 5 + i / 6);
        p.begin(alpha);
        p.at(x, y, size, size, swing);
        switch (i % 4) {
            case 0: music_note(p, i % 8 != 0, c, c.dark); break;
            case 1: p.at(x, y, size, size, swing + 0.55); guitar(p, c); break;
            case 2: p.at(x, y, size, size, swing + (i % 8 == 2 ? 0.5 : -0.5)); microphone(p, c); break;
            default: sound_wave(p, c, t + i); break;
        }
        p.end();
    }
}

} // namespace

int64_t reaction_duration_ms(ReactionKind kind) {
    switch (kind) {
        case ReactionKind::None: return 0;
        case ReactionKind::ThumbsUp:
        case ReactionKind::ThumbsDown: return 3000;
        case ReactionKind::Fireworks: return 4800;
        case ReactionKind::Rain: return 4600;
        case ReactionKind::Balloons: return 5200;
        case ReactionKind::Confetti: return 4600;
        case ReactionKind::Hearts: return 4700;
        case ReactionKind::Lasers: return 4200;
    }
    return 0;
}

ArtShapes reaction_shapes(ReactionKind kind, double t, uint32_t seed, double width, double anchor_x, double anchor_y) {
    ArtShapes out;
    const double left = static_cast<double>(reaction_duration_ms(kind)) / 1000.0 - t;
    if (t < 0.0 || left <= 0.0) return out;
    Painter p(out, seed, width);
    switch (kind) {
        case ReactionKind::None: break;
        case ReactionKind::ThumbsUp: draw_thumb(p, t, false, anchor_x, anchor_y); break;
        case ReactionKind::ThumbsDown: draw_thumb(p, t, true, anchor_x, anchor_y); break;
        case ReactionKind::Fireworks: draw_fireworks(p, t); break;
        case ReactionKind::Rain: draw_meteors(p, t); break;
        case ReactionKind::Balloons: draw_balloons(p, t); break;
        case ReactionKind::Confetti: draw_confetti(p, t); break;
        case ReactionKind::Hearts: draw_hearts(p, t); break;
        case ReactionKind::Lasers: draw_music(p, t); break;
    }
    if (left < kFade) {
        for (ArtShape& s : out) {
            if (s.group != 0) {
                s.opacity *= left / kFade;
                continue;
            }
            s.argb = fade(s.argb, left / kFade);
            s.bottom = fade(s.bottom, left / kFade);
        }
    }
    return out;
}

} // namespace ofe
