#include "overlay/overlay_renderer.hpp"
#include "test_macros.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>

using namespace ofe;

namespace {

constexpr ReactionKind kKinds[] = {
    ReactionKind::ThumbsUp, ReactionKind::ThumbsDown, ReactionKind::Fireworks, ReactionKind::Rain,
    ReactionKind::Balloons, ReactionKind::Confetti,   ReactionKind::Hearts,    ReactionKind::Lasers};

ReactionState fired(ReactionKind kind, uint64_t id) {
    ReactionState st;
    st.active = true;
    st.reaction = kind;
    st.trigger_id = id;
    return st;
}

std::vector<uint8_t> frame(int w, int h) {
    return std::vector<uint8_t>(static_cast<size_t>(w) * static_cast<size_t>(h) * 3, 90);
}

// Optional visual inspection: overlay_test <dir> writes PPM frames.
void dump(const std::string& dir, const std::string& name, const std::vector<uint8_t>& rgb, int w, int h) {
    if (dir.empty()) return;
    std::FILE* f = std::fopen((dir + "/" + name + ".ppm").c_str(), "wb");
    CHECK(f != nullptr);
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    CHECK(std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size());
    std::fclose(f);
}

void test_svg_clipping() {
    const Sprite s = rasterize_svg(
        "<svg viewBox=\"0 0 64 64\"><defs><clipPath id=\"c\"><rect x=\"0\" y=\"0\" width=\"32\" height=\"64\"/></clipPath></defs>"
        "<g clip-path=\"url(#c)\"><rect x=\"0\" y=\"0\" width=\"64\" height=\"64\" fill=\"#ff0000\"/></g></svg>", 64);
    CHECK(!s.empty());
    const auto& px = s.levels.front().rgba;
    CHECK(px[(32 * 64 + 10) * 4] == 255 && px[(32 * 64 + 10) * 4 + 3] == 255);
    CHECK(px[(32 * 64 + 50) * 4 + 3] == 0);
    CHECK(rasterize_svg("not svg", 64).empty());
    CHECK(rasterize_svg("<svg viewBox=\"0 0 1 1\"", 64).empty());
}

void test_reactions(const std::string& dir) {
    OverlayRenderer r({true, false});
    uint64_t id = 0;
    int64_t now = 1000;
    for (const ReactionKind kind : kKinds) {
        const std::string name = reaction_id_str(kind);
        CHECK(!r.visible(now));
        const ReactionState st = fired(kind, ++id);
        r.update({}, st, {}, now);
        CHECK(r.visible(now));

        const int64_t dur = OverlayRenderer::reaction_duration_ms(kind);
        double total_ms = 0.0;
        int frames = 0;
        for (int64_t t = 0; t < dur; t += 200, ++frames) {
            auto rgb = frame(1280, 720);
            const auto t0 = std::chrono::steady_clock::now();
            r.draw(rgb.data(), 1280, 720, now + t);
            total_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (t == 1200) {
                CHECK(rgb != frame(1280, 720));
                auto again = frame(1280, 720);
                r.draw(again.data(), 1280, 720, now + t);
                CHECK(again == rgb); // stateless: same time, same picture
            }
            if (t == 600 || t == 1000 || t == 1600 || t == 2400) {
                dump(dir, name + "_" + std::to_string(t), rgb, 1280, 720);
            }
        }
        std::cout << name << ": " << total_ms / frames << " ms/frame\n";

        // The same trigger must not restart, and the frame is untouched once it ends.
        now += dur;
        r.update({}, st, {}, now);
        CHECK(!r.visible(now));
        auto rgb = frame(64, 64);
        r.draw(rgb.data(), 64, 64, now);
        CHECK(rgb == frame(64, 64));
    }
}

void test_emotion(const std::string& dir) {
    OverlayRenderer r({false, true});
    FramingState framing;
    framing.face_rel.valid = true;
    framing.face_rel.x = 0.4f;
    framing.face_rel.y = 0.55f;
    framing.face_rel.w = 0.2f;
    framing.face_rel.h = 0.35f;
    EmotionState st;
    r.update(st, fired(ReactionKind::Hearts, 1), framing, 0);
    CHECK(!r.visible(0)); // reactions disabled in this config

    for (int i = 0; i < kNumEmotions; ++i) {
        st.visible = true;
        st.emotion_index = i;
        r.update(st, {}, framing, 1000 * (i + 1));
        auto rgb = frame(640, 360);
        r.draw(rgb.data(), 640, 360, 1000 * (i + 1) + 600);
        // Drawn beside the face (x = 0.51, y = 0.40) and nowhere near the far corner.
        const size_t center = (size_t{147} * 640 + 326) * 3;
        CHECK(!std::equal(rgb.begin() + static_cast<long>(center), rgb.begin() + static_cast<long>(center) + 3,
                          frame(1, 1).begin()));
        CHECK(rgb[(size_t{350} * 640 + 20) * 3] == 90);
        dump(dir, std::string("emotion_") + kEmotionNames[static_cast<size_t>(i)], rgb, 640, 360);
    }
    st.visible = false;
    r.update(st, {}, framing, 20000);
    CHECK(r.visible(20050)); // fading
    CHECK(!r.visible(20500));
}

void test_any_frame_size() {
    OverlayRenderer r({true, true});
    EmotionState emo;
    emo.visible = true;
    uint64_t id = 0;
    for (const auto& [w, h] : {std::pair{2, 2}, {64, 64}, {33, 640}, {640, 34}}) {
        for (const ReactionKind kind : kKinds) {
            r.update(emo, fired(kind, ++id), {}, 0);
            for (int64_t t = 0; t < 5200; t += 130) {
                auto rgb = frame(w, h);
                r.draw(rgb.data(), w, h, t);
            }
        }
    }
    r.draw(nullptr, 64, 64, 0);
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "";
    test_svg_clipping();
    test_reactions(dir);
    test_emotion(dir);
    test_any_frame_size();
    std::cout << "All overlay tests passed!\n";
    return 0;
}
