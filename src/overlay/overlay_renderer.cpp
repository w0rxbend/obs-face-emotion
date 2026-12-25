#include "overlay/overlay_renderer.hpp"

#include "server/web/emoji_svgs.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace ofe {

namespace {

constexpr float kTau = 6.28318530717958647692f;
constexpr size_t kMaxEffects = 3;
constexpr int64_t kEmojiFadeMs = 180;
constexpr int64_t kEmojiPopMs = 420;

float smoothstep(float lo, float hi, float x) {
    const float u = std::clamp((x - lo) / (hi - lo), 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

float fade_out(float t, float duration, float over) {
    return std::clamp((duration - t) / over, 0.0f, 1.0f);
}

// Deterministic per-particle randomness: the same (seed, item, channel) gives the same value every
// frame, so no simulation state has to be kept.
class Rand {
public:
    Rand(uint32_t seed, int item) : h_(seed * 0x9E3779B1u ^ (static_cast<uint32_t>(item) + 1u) * 0x85EBCA77u) {}
    float operator()(float lo, float hi) {
        h_ += 0x9E3779B9u;
        uint32_t z = h_;
        z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
        z = (z ^ (z >> 13)) * 0xC2B2AE35u;
        z ^= z >> 16;
        return lo + (hi - lo) * (static_cast<float>(z >> 8) / 16777216.0f);
    }

private:
    uint32_t h_;
};

// Displacement after t seconds with velocity decaying to `keep` of itself every second.
float drag_travel(float v0, float keep, float t) {
    const float k = -std::log(keep);
    return v0 * (1.0f - std::exp(-k * t)) / k;
}

float drag_fall(float v0, float keep, float gravity, float t) {
    const float k = -std::log(keep);
    const float terminal = gravity / k;
    return terminal * t + (v0 - terminal) * (1.0f - std::exp(-k * t)) / k;
}

struct Shades {
    const char* hi;
    const char* mid;
    const char* deep;
};

constexpr Shades kHeartShades[] = {
    {"#ff9ebb", "#ff2d55", "#8f0b32"}, {"#ffb3d1", "#ff3773", "#9b0f47"}, {"#ff9aa2", "#f42b4e", "#7f0922"},
    {"#ffc2e2", "#ec388c", "#83104c"}, {"#ffa6b8", "#e11d48", "#760726"},
};
constexpr Shades kBalloonShades[] = {
    {"#ffb3c1", "#ff4d6d", "#9d0d38"}, {"#a8ecff", "#0ea5e9", "#075985"}, {"#fef08a", "#f59e0b", "#9a3412"},
    {"#a7f3d0", "#10b981", "#065f46"}, {"#e9d5ff", "#8b5cf6", "#4c1d95"}, {"#fed7aa", "#fb7c3c", "#9a2c12"},
};

std::string shaded_svg(const Shades& s, const std::string& shapes) {
    return std::string("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 100\"><defs>"
                       "<radialGradient id=\"g\" cx=\"36%\" cy=\"28%\" r=\"78%\">"
                       "<stop offset=\"0%\" stop-color=\"") + s.hi +
           "\"/><stop offset=\"42%\" stop-color=\"" + s.mid + "\"/><stop offset=\"100%\" stop-color=\"" + s.deep +
           "\"/></radialGradient></defs>" + shapes + "</svg>";
}

std::string heart_svg(const Shades& s) {
    return shaded_svg(s,
        "<path d=\"M 50 90 C 20 66, 6 50, 6 32 C 6 16, 18 8, 29 8 C 39 8, 46 14, 50 23 "
        "C 54 14, 61 8, 71 8 C 82 8, 94 16, 94 32 C 94 50, 80 66, 50 90 Z\" fill=\"url(#g)\"/>"
        "<ellipse cx=\"27\" cy=\"25\" rx=\"10\" ry=\"6\" transform=\"rotate(-35 27 25)\" fill=\"#ffffff\" opacity=\"0.6\"/>");
}

std::string balloon_svg(const Shades& s) {
    return shaded_svg(s,
        std::string("<path d=\"M 50 88 L 44 97 L 56 97 Z\" fill=\"") + s.deep + "\"/>"
        "<path d=\"M 50 90 C 28 78, 13 60, 13 39 C 13 18, 29 3, 50 3 C 71 3, 87 18, 87 39 C 87 60, 72 78, 50 90 Z\" "
        "fill=\"url(#g)\"/>"
        "<ellipse cx=\"33\" cy=\"25\" rx=\"7\" ry=\"12\" transform=\"rotate(28 33 25)\" fill=\"#ffffff\" opacity=\"0.55\"/>");
}

// Same glass sphere and hand outline as the /reactions page; sphere radius is 100 of a 240 box.
std::string thumb_svg(bool down) {
    const std::string glass = down ? "<stop offset=\"0%\" stop-color=\"#ffe4e8\" stop-opacity=\"0.92\"/>"
                                     "<stop offset=\"46%\" stop-color=\"#e11d48\" stop-opacity=\"0.78\"/>"
                                     "<stop offset=\"100%\" stop-color=\"#4c0519\" stop-opacity=\"0.88\"/>"
                                   : "<stop offset=\"0%\" stop-color=\"#e0f7ff\" stop-opacity=\"0.92\"/>"
                                     "<stop offset=\"46%\" stop-color=\"#0ea5e9\" stop-opacity=\"0.78\"/>"
                                     "<stop offset=\"100%\" stop-color=\"#0c2248\" stop-opacity=\"0.88\"/>";
    const std::string cuff = down ? "#f43f5e" : "#0284c7";
    const std::string rim = down ? "#fda4af" : "#7dd3fc";
    return "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 240 240\"><defs>"
           "<radialGradient id=\"s\" cx=\"34%\" cy=\"31%\" r=\"76%\">" + glass + "</radialGradient>"
           "<linearGradient id=\"h\" x1=\"0%\" y1=\"" + (down ? "100%" : "0%") + "\" x2=\"100%\" y2=\"" + (down ? "0%" : "100%") + "\">"
           "<stop offset=\"0%\" stop-color=\"#fff8db\"/><stop offset=\"24%\" stop-color=\"#fde047\"/>"
           "<stop offset=\"62%\" stop-color=\"#f59e0b\"/><stop offset=\"100%\" stop-color=\"#b45309\"/></linearGradient></defs>"
           "<circle cx=\"120\" cy=\"120\" r=\"100\" fill=\"url(#s)\"/>"
           "<ellipse cx=\"102\" cy=\"64\" rx=\"64\" ry=\"32\" transform=\"rotate(-15 102 64)\" fill=\"#ffffff\" opacity=\"0.22\"/>"
           "<g transform=\"translate(122 " + (down ? "112" : "128") + ") scale(1 " + (down ? "-1" : "1") + ")\">"
           "<rect x=\"-52\" y=\"-12\" width=\"22\" height=\"48\" rx=\"6.5\" fill=\"" + cuff + "\" stroke=\"#ffffff\" stroke-opacity=\"0.6\" stroke-width=\"2.2\"/>"
           "<circle cx=\"-41\" cy=\"24\" r=\"3.4\" fill=\"#ffffff\" opacity=\"0.88\"/>"
           "<path d=\"M -24 -8 C -14 -12, -8 -28, -5 -46 C -3 -55, 11 -56, 13 -44 C 15 -34, 12 -22, 10 -14 L 34 -14 "
           "C 46 -14, 48 -2, 36 -2 C 47 -2, 47 10, 35 10 C 44 10, 44 22, 32 22 C 39 22, 39 34, 26 34 L -14 34 "
           "C -22 34, -24 30, -24 24 Z\" fill=\"url(#h)\" stroke=\"#fffbeb\" stroke-opacity=\"0.68\" stroke-width=\"2.1\"/>"
           "<path d=\"M 21 -2 L 37 -2 M 21 10 L 37 10 M 21 22 L 34 22\" fill=\"none\" stroke=\"#92400e\" "
           "stroke-opacity=\"0.58\" stroke-width=\"2.4\" stroke-linecap=\"round\"/></g>"
           "<circle cx=\"120\" cy=\"120\" r=\"98\" fill=\"none\" stroke=\"" + rim + "\" stroke-opacity=\"0.8\" stroke-width=\"4.4\"/></svg>";
}

} // namespace

OverlayRenderer::OverlayRenderer(const OverlayConfig& cfg) : cfg_(cfg) {
    if (cfg_.emotion) {
        for (size_t i = 0; i < emoji_sprites_.size(); ++i) {
            emoji_sprites_[i] = rasterize_svg(emotion_svg(kEmotionNames[i]), 256);
        }
    }
    if (cfg_.reactions) {
        for (const Shades& s : kHeartShades) hearts_.push_back(rasterize_svg(heart_svg(s), 128));
        for (const Shades& s : kBalloonShades) balloons_.push_back(rasterize_svg(balloon_svg(s), 128));
        thumb_up_ = rasterize_svg(thumb_svg(false), 256);
        thumb_down_ = rasterize_svg(thumb_svg(true), 256);
    }
}

int64_t OverlayRenderer::reaction_duration_ms(ReactionKind kind) {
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

void OverlayRenderer::update(const EmotionState& emotion, const ReactionState& reaction,
                             const FramingState& framing, int64_t now_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    if (cfg_.reactions) {
        std::erase_if(effects_, [&](const Effect& fx) {
            return now_ms - fx.start_ms >= reaction_duration_ms(fx.kind);
        });
        if (reaction.active && reaction.reaction != ReactionKind::None && reaction.trigger_id != last_trigger_id_) {
            last_trigger_id_ = reaction.trigger_id;
            Effect fx;
            fx.kind = reaction.reaction;
            fx.start_ms = now_ms;
            fx.seed = static_cast<uint32_t>(reaction.trigger_id) * 7919u + static_cast<uint32_t>(now_ms);
            const float w = std::max(framing.w, 0.01f);
            const float h = std::max(framing.h, 0.01f);
            fx.anchor_x = std::clamp((reaction.anchor_x - framing.x) / w, 0.0f, 1.0f);
            fx.anchor_y = std::clamp((reaction.anchor_y - framing.y) / h, 0.0f, 1.0f);
            if (effects_.size() >= kMaxEffects) effects_.erase(effects_.begin());
            effects_.push_back(fx);
        }
    }

    if (cfg_.emotion) {
        const bool show = emotion.visible && !emotion.calibrating &&
                          emotion.emotion_index >= 0 && emotion.emotion_index < kNumEmotions;
        const bool appearing = show && !emoji_.shown;
        if (show != emoji_.shown || (show && emotion.emotion_index != emoji_.index)) {
            emoji_.changed_ms = now_ms;
        }
        emoji_.shown = show;
        if (show) {
            emoji_.ever_shown = true;
            emoji_.index = emotion.emotion_index;
            // Beside the face, matching /emotion?track=1&framed=1.
            const NormalizedBox& box = framing.face_rel;
            if (box.valid) {
                const float tx = std::clamp(box.x + box.w * 0.55f, 0.08f, 0.92f);
                const float ty = std::clamp(box.y - box.h * 0.42f, 0.10f, 0.88f);
                const float dt = static_cast<float>(std::clamp<int64_t>(now_ms - emoji_.moved_ms, 0, 1000)) * 0.001f;
                const float k = appearing ? 1.0f : 1.0f - std::exp(-dt / 0.09f);
                emoji_.x += (tx - emoji_.x) * k;
                emoji_.y += (ty - emoji_.y) * k;
            }
            emoji_.moved_ms = now_ms;
        }
    }
}

bool OverlayRenderer::emoji_visible(int64_t now_ms) const {
    return emoji_.shown || (emoji_.ever_shown && now_ms - emoji_.changed_ms < kEmojiFadeMs);
}

bool OverlayRenderer::visible(int64_t now_ms) const {
    std::lock_guard<std::mutex> lk(mu_);
    return emoji_visible(now_ms) || std::any_of(effects_.begin(), effects_.end(), [&](const Effect& fx) {
        return now_ms - fx.start_ms < reaction_duration_ms(fx.kind);
    });
}

void OverlayRenderer::draw(uint8_t* rgb, int width, int height, int64_t now_ms) {
    if (!rgb || width <= 0 || height <= 0) return;
    std::vector<Effect> effects;
    Emoji emoji;
    bool show_emoji = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        effects = effects_;
        emoji = emoji_;
        show_emoji = emoji_visible(now_ms);
    }
    Canvas canvas(rgb, width, height);
    if (show_emoji) draw_emoji(canvas, emoji, now_ms);
    for (const Effect& fx : effects) {
        const int64_t age = std::max<int64_t>(0, now_ms - fx.start_ms);
        if (age < reaction_duration_ms(fx.kind)) {
            draw_effect(canvas, fx, static_cast<float>(age) * 0.001f);
        }
    }
}

void OverlayRenderer::draw_emoji(Canvas& c, const Emoji& e, int64_t now_ms) const {
    const float age = static_cast<float>(std::max<int64_t>(0, now_ms - e.changed_ms));
    float alpha = 1.0f;
    float scale = 1.0f;
    if (e.shown) {
        const float u = std::min(1.0f, age / static_cast<float>(kEmojiPopMs));
        scale = 1.0f - std::exp(-7.0f * u) * std::cos(u * kTau);
        alpha = smoothstep(0.0f, 0.3f, u);
    } else {
        alpha = 1.0f - age / static_cast<float>(kEmojiFadeMs);
        scale = 0.8f + 0.2f * alpha;
    }
    const float base = static_cast<float>(std::min(c.width(), c.height()));
    const float phase = static_cast<float>(now_ms % 2600) / 2600.0f * kTau;
    const float size = base * 0.32f * scale * (1.0f + 0.009f * std::sin(phase));
    const float x = e.x * static_cast<float>(c.width());
    const float y = e.y * static_cast<float>(c.height()) - base * 0.007f * std::sin(phase);
    // Keep the whole emoji inside the frame, even when the face is near an edge.
    const float margin = base * 0.16f;
    c.sprite(emoji_sprites_[static_cast<size_t>(e.index)],
             std::clamp(x, margin, static_cast<float>(c.width()) - margin),
             std::clamp(y, margin, static_cast<float>(c.height()) - margin), size, size, 0.0f, alpha);
}

void OverlayRenderer::draw_effect(Canvas& c, const Effect& fx, float t) const {
    switch (fx.kind) {
        case ReactionKind::None: break;
        case ReactionKind::ThumbsUp:
        case ReactionKind::ThumbsDown: draw_thumb(c, fx, t); break;
        case ReactionKind::Fireworks: draw_fireworks(c, fx, t); break;
        case ReactionKind::Rain: draw_rain(c, fx, t); break;
        case ReactionKind::Balloons: draw_balloons(c, fx, t); break;
        case ReactionKind::Confetti: draw_confetti(c, fx, t); break;
        case ReactionKind::Hearts: draw_hearts(c, fx, t); break;
        case ReactionKind::Lasers: draw_lasers(c, fx, t); break;
    }
}

// Sizes and speeds below are in pixels of a 720-line frame, scaled by `u` to the real one.

void OverlayRenderer::draw_hearts(Canvas& c, const Effect& fx, float t) const {
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = fade_out(t, 4.7f, 0.75f);
    struct Layer { int count; float size0, size1, vy0, vy1; };
    constexpr Layer kLayers[] = {{16, 11, 20, 78, 130}, {18, 21, 34, 155, 235}, {10, 38, 56, 235, 345}};
    int item = 0;
    for (const Layer& layer : kLayers) {
        for (int i = 0; i < layer.count; ++i, ++item) {
            Rand r(fx.seed, item);
            const float age = t - r(0.0f, 1.0f);
            const float life = r(3.0f, 3.7f);
            const float x0 = r(0.08f, 0.92f) * w;
            const float y0 = h + r(20.0f, 200.0f) * u;
            const float vy = r(layer.vy0, layer.vy1) * u;
            const float size = r(layer.size0, layer.size1) * u;
            const float sway = r(18.0f, 50.0f) * u;
            const float freq = r(1.2f, 2.5f);
            const float phase = r(0.0f, kTau);
            const float tilt = r(-0.22f, 0.22f);
            if (age < 0.0f || age > life) continue;
            const float k = age / life;
            const float alpha = smoothstep(0.0f, 0.1f, k) * (1.0f - smoothstep(0.62f, 1.0f, k)) * env;
            const float x = x0 + std::sin(age * freq + phase) * sway;
            const float y = y0 - vy * age;
            c.glow(x, y, size * 1.7f, size * 1.7f, {255, 45, 100}, alpha * 0.28f);
            c.sprite(hearts_[static_cast<size_t>(item) % hearts_.size()], x, y, size * 2.0f, size * 2.0f,
                     tilt + 0.12f * std::cos(age * freq + phase), alpha);
        }
    }
}

void OverlayRenderer::draw_balloons(Canvas& c, const Effect& fx, float t) const {
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = fade_out(t, 5.2f, 0.85f);
    constexpr int kCount = 24;
    for (int i = 0; i < kCount; ++i) {
        Rand r(fx.seed, i);
        // Increasing depth with index draws far balloons first.
        const float depth = 0.55f + 0.65f * static_cast<float>(i) / (kCount - 1);
        const float age = t - r(0.0f, 1.0f);
        const float x0 = r(0.06f, 0.94f) * w;
        const float ry = r(40.0f, 50.0f) * depth * u;
        const float y0 = h + ry + r(30.0f, 380.0f) * u;
        const float vy = r(190.0f, 270.0f) * (0.62f + 0.45f * depth) * u;
        const float amp = r(18.0f, 44.0f) * depth * u;
        const float freq = r(1.05f, 2.05f);
        const float phase = r(0.0f, kTau);
        if (age < 0.0f) continue;
        const float y = y0 - vy * age;
        if (y < -ry * 5.0f) continue;
        const float alpha = smoothstep(0.0f, 0.3f, age) * env;
        const float x = x0 + std::sin(age * freq + phase) * amp;
        const float tilt = std::clamp(std::cos(age * freq + phase) * freq * 0.09f, -0.2f, 0.2f);

        float px = x - std::sin(tilt) * ry;
        float py = y + std::cos(tilt) * ry;
        for (int k = 1; k <= 7; ++k) {
            const float d = static_cast<float>(k);
            const float nx = x - std::sin(tilt) * ry + std::sin(age * 3.1f + phase - d * 0.6f) * d * 1.6f * u;
            const float ny = y + std::cos(tilt) * ry + d * 13.0f * depth * u;
            c.line(px, py, nx, ny, 0.8f * u, 0.8f * u, {245, 245, 250}, alpha * 0.6f);
            px = nx;
            py = ny;
        }
        c.sprite(balloons_[static_cast<size_t>(i) % balloons_.size()], x, y, ry * 2.1f, ry * 2.1f, tilt, alpha);
    }
}

void OverlayRenderer::draw_confetti(Canvas& c, const Effect& fx, float t) const {
    constexpr Rgb kFront[] = {{255, 46, 99}, {255, 209, 102}, {6, 214, 160}, {56, 189, 248},
                              {168, 85, 247}, {255, 123, 84}, {248, 250, 252}, {250, 204, 21}};
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = fade_out(t, 4.6f, 0.85f);
    if (t < 0.26f) {
        const float flash = (1.0f - t / 0.26f) * 0.7f;
        c.glow(0.0f, h, 190.0f * u, 190.0f * u, {255, 225, 150}, flash);
        c.glow(w, h, 190.0f * u, 190.0f * u, {255, 225, 150}, flash);
    }
    constexpr int kCannon = 136;
    constexpr int kTotal = kCannon + 74;
    for (int i = 0; i < kTotal; ++i) {
        Rand r(fx.seed, i);
        float x0, y0, vx, vy, delay;
        if (i < kCannon) {
            const bool left = i % 2 == 0;
            const float angle = r(0.44f, 1.30f);
            const float speed = r(680.0f, 1340.0f) * u;
            x0 = left ? r(-0.01f, 0.06f) * w : r(0.94f, 1.01f) * w;
            y0 = h + r(-10.0f, 26.0f) * u;
            vx = (left ? 1.0f : -1.0f) * std::cos(angle) * speed;
            vy = -std::sin(angle) * speed;
            delay = r(0.0f, 0.14f);
        } else {
            x0 = r(0.05f, 0.95f) * w;
            y0 = -r(12.0f, 60.0f) * u;
            vx = r(-140.0f, 140.0f) * u;
            vy = r(120.0f, 380.0f) * u;
            delay = r(0.14f, 0.65f);
        }
        const float age = t - delay;
        const float flutter = r(8.0f, 26.0f) * u;
        const float flutter_freq = r(2.4f, 5.2f);
        const float phase = r(0.0f, kTau);
        const float pitch = phase + age * r(6.5f, 15.5f);
        const float rot = phase + age * r(-7.5f, 7.5f);
        const bool streamer = i % 9 == 0;
        const float pw = (streamer ? r(18.0f, 30.0f) : r(9.0f, 17.0f)) * u;
        const float ph = (streamer ? r(3.0f, 4.8f) : r(5.5f, 10.5f)) * u;
        const float gravity = r(380.0f, 540.0f) * u;
        if (age < 0.0f) continue;
        const float x = x0 + drag_travel(vx, 0.30f, age) + std::sin(age * flutter_freq + phase) * flutter;
        const float y = y0 + drag_fall(vy, 0.44f, gravity, age);
        const float turn = std::cos(pitch); // foreshortening as the piece tumbles
        Rgb col = kFront[static_cast<size_t>(i * 5 + 3) % std::size(kFront)];
        const float shade = turn > 0.0f ? 1.0f : 0.68f;
        col = {static_cast<uint8_t>(col.r * shade), static_cast<uint8_t>(col.g * shade), static_cast<uint8_t>(col.b * shade)};
        c.rect(x, y, pw, std::max(1.0f, ph * std::abs(turn)), rot, col, env);
    }
}

void OverlayRenderer::draw_fireworks(Canvas& c, const Effect& fx, float t) const {
    struct Shell { float delay, flight, x0, x1, y0, y1; bool willow; };
    constexpr Shell kShells[] = {
        {0.00f, 0.58f, 0.24f, 0.38f, 0.20f, 0.36f, false}, {0.28f, 0.62f, 0.60f, 0.78f, 0.18f, 0.34f, true},
        {0.62f, 0.60f, 0.42f, 0.58f, 0.16f, 0.30f, false}, {0.98f, 0.62f, 0.16f, 0.30f, 0.26f, 0.44f, false},
        {1.24f, 0.64f, 0.70f, 0.85f, 0.24f, 0.42f, true},  {1.56f, 0.60f, 0.44f, 0.58f, 0.22f, 0.38f, false},
    };
    constexpr Rgb kColors[4][3] = {{{255, 221, 87}, {255, 107, 107}, {255, 159, 28}},
                                   {{56, 189, 248}, {168, 85, 247}, {244, 114, 182}},
                                   {{74, 222, 128}, {250, 204, 21}, {45, 212, 191}},
                                   {{251, 113, 133}, {251, 146, 60}, {244, 63, 94}}};
    constexpr Rgb kGold[3] = {{254, 240, 138}, {252, 211, 77}, {245, 158, 11}};
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = fade_out(t, 4.8f, 0.6f);
    c.dim(1.0f - 0.30f * smoothstep(0.0f, 0.4f, t) * env);

    for (int s = 0; s < static_cast<int>(std::size(kShells)); ++s) {
        const Shell& shell = kShells[s];
        Rand r(fx.seed, 1000 + s);
        const float tx = r(shell.x0, shell.x1) * w;
        const float ty = r(shell.y0, shell.y1) * h;
        const float sx = tx + r(-0.1f, 0.1f) * w;
        const float age = t - shell.delay;
        if (age < 0.0f) continue;
        if (age < shell.flight) {
            const auto at = [&](float k) {
                const float e = 1.0f - (1.0f - k) * (1.0f - k);
                return std::pair(sx + (tx - sx) * e, h + (ty - h) * e);
            };
            const float k = age / shell.flight;
            const auto [hx, hy] = at(k);
            const auto [qx, qy] = at(std::max(0.0f, k - 0.14f));
            c.line(qx, qy, hx, hy, 0.5f * u, 2.6f * u, {255, 224, 150}, 0.9f * env, true);
            c.glow(hx, hy, 16.0f * u, 16.0f * u, {255, 236, 190}, 0.8f * env);
            continue;
        }
        const float burst = age - shell.flight;
        if (burst < 0.35f) {
            const float f = 1.0f - burst / 0.35f;
            c.glow(tx, ty, 190.0f * u, 190.0f * u, {255, 244, 220}, f * f * 0.85f * env);
        }
        const Rgb* colors = shell.willow ? kGold : kColors[s % 4];
        const int count = shell.willow ? 64 : 74;
        const float keep = shell.willow ? 0.34f : 0.20f;
        const float gravity = (shell.willow ? 255.0f : 155.0f) * u;
        const float trail = shell.willow ? 0.22f : 0.12f;
        for (int i = 0; i < count; ++i) {
            Rand pr(fx.seed, 2000 + s * 100 + i);
            const float life = shell.willow ? pr(1.95f, 2.55f) : pr(1.45f, 1.95f);
            if (burst > life) continue;
            // Golden-angle points on a sphere, projected: reads as a volume rather than a disc.
            const float phi = std::acos(1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / static_cast<float>(count));
            const float theta = static_cast<float>(i) * 2.39996323f + pr(-0.12f, 0.12f);
            const float speed = (shell.willow ? pr(175.0f, 290.0f) : pr(215.0f, 365.0f)) * 1.5f * u;
            const float vx = std::sin(phi) * std::cos(theta) * speed;
            const float vy = std::cos(phi) * speed;
            const float tail = std::max(0.0f, burst - trail);
            const float hx = tx + drag_travel(vx, keep, burst);
            const float hy = ty + drag_fall(vy, keep, gravity, burst);
            const float qx = tx + drag_travel(vx, keep, tail);
            const float qy = ty + drag_fall(vy, keep, gravity, tail);
            const float k = burst / life;
            const float twinkle = k > 0.6f ? 0.6f + 0.4f * std::sin(burst * 34.0f + static_cast<float>(i)) : 1.0f;
            const float alpha = (1.0f - smoothstep(0.55f, 1.0f, k)) * twinkle * env;
            const float size = pr(1.5f, 2.7f) * u;
            c.line(qx, qy, hx, hy, size * 0.2f, size, colors[i % 3], alpha, true);
            c.glow(hx, hy, size * 3.2f, size * 3.2f, colors[i % 3], alpha * 0.7f);
        }
    }
}

void OverlayRenderer::draw_rain(Canvas& c, const Effect& fx, float t) const {
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = smoothstep(0.0f, 0.48f, t) * fade_out(t, 4.6f, 0.78f);
    c.dim(1.0f - 0.34f * env);

    struct Layer { int count; float len0, len1, v0, v1, width, alpha; };
    constexpr Layer kLayers[] = {{105, 16, 28, 560, 740, 0.5f, 0.24f},
                                 {85, 28, 46, 840, 1120, 0.75f, 0.42f},
                                 {55, 48, 80, 1260, 1680, 1.15f, 0.68f}};
    constexpr float kSlant = 0.21f;
    int item = 0;
    for (const Layer& layer : kLayers) {
        for (int i = 0; i < layer.count; ++i, ++item) {
            Rand r(fx.seed, item);
            const float len = r(layer.len0, layer.len1) * u;
            const float travel = h + 2.0f * len;
            const float fallen = r(0.0f, 1.0f) * travel + r(layer.v0, layer.v1) * u * t;
            const float y = std::fmod(fallen, travel) - len;
            const float x = r(0.0f, 1.25f) * w - (y + len) * kSlant;
            c.line(x + len * kSlant, y - len, x, y, layer.width * u * 0.4f, layer.width * u,
                   {190, 215, 245}, layer.alpha * env);
        }
    }

    for (int i = 0; i < 34; ++i) {
        Rand r(fx.seed, 500 + i);
        const int depth = i % 3;
        const float drift = (i % 2 == 0 ? 1.0f : -0.7f) * static_cast<float>(10 + 8 * depth) * t * u;
        const float x = (static_cast<float>(i) + r(-0.5f, 0.5f)) / 33.0f * (w + 160.0f * u) - 80.0f * u + drift;
        const uint8_t v = static_cast<uint8_t>(52 + depth * 17);
        c.glow(x, r(-6.0f, 62.0f) * u, r(130.0f, 210.0f) * u, r(62.0f, 104.0f) * u,
               {v, static_cast<uint8_t>(v + 7), static_cast<uint8_t>(v + 20)}, 0.85f * env, false);
    }

    constexpr float kStrikes[] = {0.92f, 2.38f};
    for (int s = 0; s < 2; ++s) {
        const float age = t - kStrikes[s];
        if (age < 0.0f || age > 0.42f) continue;
        const float flicker = (1.0f - age / 0.42f) * (0.65f + 0.35f * std::cos(age * 70.0f)) * env;
        Rand r(fx.seed, 900 + s);
        float x = (s == 0 ? r(0.20f, 0.44f) : r(0.56f, 0.80f)) * w;
        float y = 50.0f * u;
        const float end = r(0.62f, 0.80f) * h;
        c.glow(x, y, 330.0f * u, 190.0f * u, {200, 215, 255}, flicker * 0.8f);
        constexpr int kSegments = 13;
        const float step = (end - y) / kSegments;
        for (int k = 0; k < kSegments; ++k) {
            const float nx = x + r(-34.0f, 34.0f) * u;
            const float ny = y + step;
            c.line(x, y, nx, ny, 13.0f * u, 13.0f * u, {130, 160, 255}, flicker * 0.55f, true, true);
            c.line(x, y, nx, ny, 1.9f * u, 1.7f * u, {245, 248, 255}, flicker, true);
            if (k % 4 == 2) {
                const float bx = nx + r(-95.0f, 95.0f) * u;
                c.line(nx, ny, bx, ny + step * 1.9f, 1.3f * u, 0.4f * u, {215, 225, 255}, flicker * 0.8f, true);
            }
            x = nx;
            y = ny;
        }
    }
}

void OverlayRenderer::draw_lasers(Canvas& c, const Effect& fx, float t) const {
    constexpr Rgb kColors[] = {{0, 245, 212}, {255, 0, 212}, {157, 78, 221}, {255, 214, 10}, {56, 189, 248}, {255, 42, 133}};
    constexpr float kTop[] = {0.36f, 0.56f, 0.78f, 1.00f};
    constexpr float kSide[] = {-0.30f, -0.06f, 0.18f, 0.42f};
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float env = smoothstep(0.0f, 0.26f, t) * fade_out(t, 4.2f, 0.62f);
    const float pulse = 0.5f + 0.5f * std::sin(t * 10.5f);
    const float beat = 0.80f + 0.20f * pulse * pulse;
    c.dim(1.0f - 0.38f * env);

    const float reach = std::hypot(w, h) * 1.18f;
    for (int e = 0; e < 4; ++e) {
        const bool right = e % 2 == 1;
        const bool side = e >= 2;
        const float ox = right ? w : 0.0f;
        const float oy = side ? 0.44f * h : 0.0f;
        for (int b = 0; b < 4; ++b) {
            const float phase = static_cast<float>(b) * 0.52f + static_cast<float>(e) * 0.78f;
            const float angle = (side ? kSide[b] : kTop[b]) +
                                std::sin(t * (1.85f + static_cast<float>(e % 2) * 0.35f) + phase) * (0.24f + static_cast<float>(b % 2) * 0.14f) +
                                std::sin(t * 3.7f + phase * 1.7f) * 0.07f;
            const float ex = ox + (right ? -1.0f : 1.0f) * std::cos(angle) * reach;
            const float ey = oy + std::sin(angle) * reach;
            const Rgb col = kColors[(e * 2 + b) % 6];
            c.line(ox, oy, ex, ey, 5.0f * u, 38.0f * u, col, 0.42f * beat * env, true, true);
            c.line(ox, oy, ex, ey, 1.2f * u, 2.0f * u, col, 0.85f * beat * env, true);
        }
        c.glow(ox, oy, 120.0f * u, 120.0f * u, {255, 255, 255}, 0.75f * beat * env);
    }
    for (int i = 0; i < 60; ++i) {
        Rand r(fx.seed, i);
        const float x = r(0.04f, 0.96f) * w + r(-14.0f, 14.0f) * u * t;
        const float y = r(0.04f, 0.96f) * h - r(6.0f, 22.0f) * u * t;
        const float size = r(3.0f, 8.0f) * u;
        const float twinkle = 0.35f + 0.35f * std::sin(t * 4.0f + r(0.0f, kTau));
        c.glow(x, y, size, size, kColors[i % 6], twinkle * env);
    }
}

void OverlayRenderer::draw_thumb(Canvas& c, const Effect& fx, float t) const {
    const bool down = fx.kind == ReactionKind::ThumbsDown;
    const Rgb glow = down ? Rgb{251, 113, 133} : Rgb{56, 189, 248};
    const float w = static_cast<float>(c.width());
    const float h = static_cast<float>(c.height());
    const float u = h / 720.0f;
    const float radius = std::min(w, h) * 0.112f;
    const float alpha = smoothstep(0.0f, 0.14f, t) * fade_out(t, 3.0f, 0.5f);
    float scale = 1.0f + 0.022f * std::sin(t * 3.4f);
    float tilt = 0.0f;
    if (t < 0.42f) {
        const float k = t / 0.42f;
        scale = 1.0f - std::exp(-7.5f * k) * std::cos(k * 7.697f);
        tilt = (down ? 0.22f : -0.22f) * std::exp(-6.5f * k) * std::cos(k * kTau);
    }
    const float x = std::clamp(fx.anchor_x * w, w * 0.16f, w * 0.84f);
    const float y = std::clamp(fx.anchor_y * h - 55.0f * u, h * 0.22f, h * 0.72f) - t * 22.0f * u +
                    std::sin(t * 3.4f) * 5.5f * u;

    c.glow(x, y, radius * 2.15f, radius * 2.15f, glow, alpha * 0.55f);
    for (int k = 0; k < 2; ++k) {
        const float age = (t - static_cast<float>(k) * 0.11f) / 0.72f;
        if (age <= 0.0f || age >= 1.0f) continue;
        const float grown = 1.0f - std::pow(1.0f - age, 2.5f);
        c.ring(x, y, radius * (0.85f + 1.5f * grown), (2.3f - 1.9f * age) * u, glow,
               std::pow(1.0f - age, 1.8f) * 0.75f * alpha);
    }
    const auto sparkles = [&](bool front) {
        for (int i = 0; i < 16; ++i) {
            Rand r(fx.seed, i);
            const float a = static_cast<float>(i) / 16.0f * kTau + t * r(1.15f, 2.25f) * (i % 2 == 0 ? 1.0f : -1.0f);
            if ((std::sin(a) >= 0.0f) != front) continue;
            const float grow = smoothstep(0.0f, 0.28f, t) * radius;
            const float lx = std::cos(a) * r(1.18f, 1.56f) * grow;
            const float ly = std::sin(a) * r(0.42f, 0.95f) * grow;
            const float tip = r(-0.65f, 0.65f);
            const float size = r(4.0f, 9.0f) * u;
            const float twinkle = 0.55f + 0.45f * std::sin(t * 11.0f + r(0.0f, kTau));
            c.glow(x + lx * std::cos(tip) - ly * std::sin(tip), y + lx * std::sin(tip) + ly * std::cos(tip),
                   size, size, i % 3 == 0 ? Rgb{255, 255, 255} : glow, alpha * twinkle * (front ? 1.0f : 0.5f));
        }
    };
    sparkles(false);
    const float size = radius * 2.4f * scale; // the sphere fills 200 of the sprite's 240 units
    c.sprite(down ? thumb_down_ : thumb_up_, x, y, size, size, tilt, alpha);
    sparkles(true);
}

} // namespace ofe
