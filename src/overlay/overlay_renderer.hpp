#pragma once

#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/gesture_reactions.hpp"
#include "overlay/canvas.hpp"

#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

namespace ofe {

struct OverlayConfig {
    bool reactions = false;
    bool emotion = false;
    bool any() const { return reactions || emotion; }
};

// Draws reactions and the emotion emoji straight into RGB frames, for outputs that cannot layer the
// browser overlays (the virtual camera). Animations depend only on elapsed time, so they run at the
// right speed at any frame rate. update() and draw() may be called from different threads.
class OverlayRenderer {
public:
    explicit OverlayRenderer(const OverlayConfig& cfg);

    // Publish the latest state. Positions are mapped from sensor to framed coordinates here.
    void update(const EmotionState& emotion, const ReactionState& reaction,
                const FramingState& framing, int64_t now_ms);

    // True if draw() would change the frame.
    bool visible(int64_t now_ms) const;
    void draw(uint8_t* rgb, int width, int height, int64_t now_ms);

    static int64_t reaction_duration_ms(ReactionKind kind);

private:
    struct Effect {
        ReactionKind kind = ReactionKind::None;
        int64_t start_ms = 0;
        uint32_t seed = 0;
        float anchor_x = 0.5f;
        float anchor_y = 0.5f;
    };
    struct Emoji {
        bool shown = false;
        int index = 0;
        int64_t changed_ms = 0; // last show / hide / switch
        bool ever_shown = false;
        float x = 0.8f; // smoothed framed position
        float y = 0.25f;
        int64_t moved_ms = 0;
    };

    bool emoji_visible(int64_t now_ms) const;
    void draw_emoji(Canvas& canvas, const Emoji& emoji, int64_t now_ms) const;
    void draw_effect(Canvas& canvas, const Effect& fx, float t) const;
    void draw_hearts(Canvas& c, const Effect& fx, float t) const;
    void draw_balloons(Canvas& c, const Effect& fx, float t) const;
    void draw_confetti(Canvas& c, const Effect& fx, float t) const;
    void draw_fireworks(Canvas& c, const Effect& fx, float t) const;
    void draw_rain(Canvas& c, const Effect& fx, float t) const;
    void draw_lasers(Canvas& c, const Effect& fx, float t) const;
    void draw_thumb(Canvas& c, const Effect& fx, float t) const;

    OverlayConfig cfg_;
    std::array<Sprite, kNumEmotions> emoji_sprites_;
    std::vector<Sprite> hearts_;
    std::vector<Sprite> balloons_;
    Sprite thumb_up_;
    Sprite thumb_down_;

    mutable std::mutex mu_;
    std::vector<Effect> effects_;
    Emoji emoji_;
    uint64_t last_trigger_id_ = 0;
};

} // namespace ofe
