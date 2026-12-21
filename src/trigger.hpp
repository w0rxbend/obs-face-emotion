#pragma once

#include "emotion.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace ofe {

struct TriggerConfig {
    float threshold = 0.65f;
    float hysteresis = 0.10f;
    float smooth_alpha = 0.45f; // 0 = no smoothing, 0.8 = heavy smoothing
    int64_t hold_ms = 1500;
    std::array<bool, kNumEmotions> enabled = {
        true,  // Anger
        true,  // Contempt
        true,  // Disgust
        true,  // Fear
        true,  // Happiness
        false, // Neutral (off by default for stream emoji popups)
        true,  // Sadness
        true,  // Surprise
    };
};

struct NormalizedBox {
    bool valid = false;
    float x = 0.5f; // normalized [0, 1] center-x
    float y = 0.5f; // normalized [0, 1] center-y
    float w = 0.0f;
    float h = 0.0f;
};

struct OverlayState {
    bool visible = false;
    int emotion_index = 5; // Neutral
    std::string emotion = "Neutral";
    std::string emoji = "😐";
    float confidence = 0.0f;
    bool has_va = false;
    float valence = 0.0f;
    float arousal = 0.0f;
    NormalizedBox face_box{};
    int64_t timestamp_ms = 0;
    uint64_t seq = 0;
};

class EmotionTrigger {
public:
    explicit EmotionTrigger(const TriggerConfig& cfg);

    // Feed a new prediction at monotonic timestamp now_ms; returns updated OverlayState.
    OverlayState update(const EmotionPrediction& pred, const NormalizedBox& box, int64_t now_ms);

    // Feed a frame where no face was detected.
    OverlayState update_no_face(int64_t now_ms);

    const OverlayState& state() const { return state_; }

private:
    TriggerConfig cfg_;
    bool has_ema_ = false;
    std::array<float, kNumEmotions> ema_probs_{};
    float ema_valence_ = 0.0f;
    float ema_arousal_ = 0.0f;
    int64_t hold_until_ms_ = 0;
    OverlayState state_{};
};

// Serialize OverlayState to a compact single-line JSON string (safe for SSE data: lines).
std::string overlay_state_to_json(const OverlayState& st);

// Parse comma-separated emotion names (case-insensitive) into an enabled bitmask.
bool parse_emotion_list(const std::string& csv, std::array<bool, kNumEmotions>& out, std::string& err);

} // namespace ofe
