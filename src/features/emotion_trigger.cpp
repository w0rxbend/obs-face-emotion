#include "features/emotion_trigger.hpp"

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

void write_box_json(std::ostringstream& os, const NormalizedBox& box) {
    os << "{\"valid\":" << (box.valid ? "true" : "false")
       << ",\"x\":" << box.x
       << ",\"y\":" << box.y
       << ",\"w\":" << box.w
       << ",\"h\":" << box.h
       << "}";
}

} // namespace

EmotionTrigger::EmotionTrigger(const TriggerConfig& cfg) : cfg_(cfg) {
    cfg_.threshold = std::clamp(cfg_.threshold, 0.01f, 0.99f);
    cfg_.hysteresis = std::clamp(cfg_.hysteresis, 0.0f, cfg_.threshold * 0.9f);
    cfg_.smooth_alpha = std::clamp(cfg_.smooth_alpha, 0.0f, 0.95f);
    cfg_.hold_ms = std::max<int64_t>(0, cfg_.hold_ms);
}

EmotionState EmotionTrigger::update(const EmotionPrediction& pred, const NormalizedBox& box, int64_t now_ms) {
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
        const bool cur_valid = (state_.emotion_index >= 0 && state_.emotion_index < kNumEmotions);
        const float cur_prob = cur_valid ? ema_probs_[state_.emotion_index] : 0.0f;
        if (cur_valid && cfg_.enabled[state_.emotion_index] && cur_prob >= release_thres) {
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

    state_.enabled = true;
    state_.has_va = pred.has_va;
    state_.valence = ema_valence_;
    state_.arousal = ema_arousal_;
    state_.face_box = box;
    state_.timestamp_ms = now_ms;
    ++state_.seq;
    return state_;
}

EmotionState EmotionTrigger::update_no_face(int64_t now_ms) {
    has_ema_ = false;
    if (state_.visible && now_ms >= hold_until_ms_) {
        state_.visible = false;
    }
    state_.enabled = true;
    state_.face_box.valid = false;
    state_.framed_box.valid = false;
    state_.timestamp_ms = now_ms;
    ++state_.seq;
    return state_;
}

NeutralCalibrator::NeutralCalibrator(int64_t duration_ms, float neutral_bias)
    : duration_ms_(std::max<int64_t>(200, duration_ms)),
      neutral_bias_(std::clamp(neutral_bias, 0.0f, 6.0f)) {}

void NeutralCalibrator::start(int64_t now_ms) {
    calibrating_ = true;
    start_ms_ = now_ms;
    samples_ = 0;
    sum_.fill(0.0);
}

void NeutralCalibrator::reset() {
    calibrating_ = false;
    calibrated_ = false;
    samples_ = 0;
    sum_.fill(0.0);
    baseline_.fill(0.0f);
}

bool NeutralCalibrator::feed_sample(const EmotionPrediction& pred, int64_t now_ms) {
    if (!calibrating_) return false;
    for (int i = 0; i < kNumEmotions; ++i) {
        sum_[i] += static_cast<double>(pred.logits[i]);
    }
    ++samples_;
    if (now_ms - start_ms_ >= duration_ms_ && samples_ >= 5) {
        for (int i = 0; i < kNumEmotions; ++i) {
            baseline_[i] = static_cast<float>(sum_[i] / static_cast<double>(samples_));
        }
        calibrating_ = false;
        calibrated_ = true;
        return true;
    }
    return false;
}

EmotionPrediction NeutralCalibrator::apply(const EmotionPrediction& pred) const {
    if (!calibrated_) return pred;

    EmotionPrediction out = pred;
    float max_l = -1e30f;
    for (int i = 0; i < kNumEmotions; ++i) {
        float adj = pred.logits[i] - baseline_[i];
        if (i == 5) {
            adj += neutral_bias_;
        }
        out.logits[i] = adj;
        max_l = std::max(max_l, adj);
    }

    float sum = 0.0f;
    for (int i = 0; i < kNumEmotions; ++i) {
        out.probs[i] = std::exp(out.logits[i] - max_l);
        sum += out.probs[i];
    }

    int best = 0;
    for (int i = 0; i < kNumEmotions; ++i) {
        out.probs[i] /= std::max(1e-9f, sum);
        if (out.probs[i] > out.probs[best]) {
            best = i;
        }
    }
    out.top_index = best;
    out.top_confidence = out.probs[best];
    return out;
}

std::string emotion_state_to_json(const EmotionState& st) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(4);
    os << "{"
       << "\"enabled\":" << (st.enabled ? "true" : "false") << ","
       << "\"visible\":" << (st.visible ? "true" : "false") << ","
       << "\"calibrating\":" << (st.calibrating ? "true" : "false") << ","
       << "\"emotion\":\"" << st.emotion << "\","
       << "\"emoji\":\"" << st.emoji << "\","
       << "\"confidence\":" << st.confidence << ","
       << "\"has_va\":" << (st.has_va ? "true" : "false") << ","
       << "\"valence\":" << st.valence << ","
       << "\"arousal\":" << st.arousal << ","
       << "\"box\":";
    write_box_json(os, st.face_box);
    os << ",\"framed_box\":";
    write_box_json(os, st.framed_box);
    os << ",\"ts\":" << st.timestamp_ms << ","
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
