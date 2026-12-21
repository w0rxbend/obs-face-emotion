#include "trigger.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace ofe {

namespace {

std::string to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

} // namespace

EmotionTrigger::EmotionTrigger(const TriggerConfig& cfg) : cfg_(cfg) {
    cfg_.threshold = std::clamp(cfg_.threshold, 0.01f, 0.99f);
    cfg_.hysteresis = std::clamp(cfg_.hysteresis, 0.0f, cfg_.threshold * 0.9f);
    cfg_.smooth_alpha = std::clamp(cfg_.smooth_alpha, 0.0f, 0.95f);
    cfg_.hold_ms = std::max<int64_t>(0, cfg_.hold_ms);
}

OverlayState EmotionTrigger::update(const EmotionPrediction& pred, const NormalizedBox& box, int64_t now_ms) {
    if (!has_ema_ || cfg_.smooth_alpha <= 0.0f) {
        ema_probs_ = pred.probs;
        ema_valence_ = pred.valence;
        ema_arousal_ = pred.arousal;
        has_ema_ = true;
    } else {
        const float k = cfg_.smooth_alpha;
        const float inv = 1.0f - k;
        for (int i = 0; i < kNumEmotions; ++i) {
            ema_probs_[i] = k * ema_probs_[i] + inv * pred.probs[i];
        }
        ema_valence_ = k * ema_valence_ + inv * pred.valence;
        ema_arousal_ = k * ema_arousal_ + inv * pred.arousal;
    }

    // Find best enabled emotion.
    int best_enabled = -1;
    float best_prob = -1.0f;
    for (int i = 0; i < kNumEmotions; ++i) {
        if (cfg_.enabled[i] && ema_probs_[i] > best_prob) {
            best_prob = ema_probs_[i];
            best_enabled = i;
        }
    }

    const float release_thres = std::max(0.01f, cfg_.threshold - cfg_.hysteresis);

    if (best_enabled >= 0 && best_prob >= cfg_.threshold) {
        state_.visible = true;
        state_.emotion_index = best_enabled;
        state_.emotion = kEmotionNames[best_enabled];
        state_.emoji = kEmotionEmojis[best_enabled];
        state_.confidence = best_prob;
        hold_until_ms_ = now_ms + cfg_.hold_ms;
    } else if (state_.visible) {
        // Stay visible if still above release threshold for current emotion, or within hold window.
        const float cur_prob = (state_.emotion_index >= 0 && state_.emotion_index < kNumEmotions)
                                   ? ema_probs_[state_.emotion_index]
                                   : 0.0f;
        if (cfg_.enabled[state_.emotion_index] && cur_prob >= release_thres) {
            state_.confidence = cur_prob;
            hold_until_ms_ = std::max(hold_until_ms_, now_ms + cfg_.hold_ms / 2);
        } else if (now_ms < hold_until_ms_) {
            state_.confidence = cur_prob;
        } else {
            state_.visible = false;
            state_.confidence = (best_enabled >= 0) ? best_prob : 0.0f;
        }
    } else {
        state_.confidence = (best_enabled >= 0) ? best_prob : 0.0f;
    }

    state_.has_va = pred.has_va;
    state_.valence = ema_valence_;
    state_.arousal = ema_arousal_;
    state_.face_box = box;
    state_.timestamp_ms = now_ms;
    ++state_.seq;
    return state_;
}

OverlayState EmotionTrigger::update_no_face(int64_t now_ms) {
    has_ema_ = false;
    if (state_.visible && now_ms >= hold_until_ms_) {
        state_.visible = false;
    }
    state_.face_box.valid = false;
    state_.timestamp_ms = now_ms;
    ++state_.seq;
    return state_;
}

std::string overlay_state_to_json(const OverlayState& st) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(4);
    os << "{"
       << "\"visible\":" << (st.visible ? "true" : "false") << ","
       << "\"emotion\":\"" << st.emotion << "\","
       << "\"emoji\":\"" << st.emoji << "\","
       << "\"confidence\":" << st.confidence << ","
       << "\"has_va\":" << (st.has_va ? "true" : "false") << ","
       << "\"valence\":" << st.valence << ","
       << "\"arousal\":" << st.arousal << ","
       << "\"box\":{"
       << "\"valid\":" << (st.face_box.valid ? "true" : "false") << ","
       << "\"x\":" << st.face_box.x << ","
       << "\"y\":" << st.face_box.y << ","
       << "\"w\":" << st.face_box.w << ","
       << "\"h\":" << st.face_box.h
       << "},"
       << "\"ts\":" << st.timestamp_ms << ","
       << "\"seq\":" << st.seq
       << "}";
    return os.str();
}

bool parse_emotion_list(const std::string& csv, std::array<bool, kNumEmotions>& out, std::string& err) {
    out.fill(false);
    std::stringstream ss(csv);
    std::string token;
    int count = 0;
    while (std::getline(ss, token, ',')) {
        const std::string t = to_lower(trim(token));
        if (t.empty()) continue;
        if (t == "all") {
            out.fill(true);
            return true;
        }
        bool matched = false;
        for (int i = 0; i < kNumEmotions; ++i) {
            if (to_lower(kEmotionNames[i]) == t) {
                out[i] = true;
                matched = true;
                ++count;
                break;
            }
        }
        if (!matched) {
            err = "Unknown emotion name: '" + token + "' (valid: Anger, Contempt, Disgust, Fear, Happiness, Neutral, Sadness, Surprise, all)";
            return false;
        }
    }
    if (count == 0) {
        err = "Empty emotion list";
        return false;
    }
    return true;
}

} // namespace ofe
