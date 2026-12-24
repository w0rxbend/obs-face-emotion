#include "features/emotion_trigger.hpp"

#include <cstdlib>
#include <iostream>

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

int main() {
    using namespace ofe;

    // 1. Threshold trigger, hysteresis, and hold duration
    TriggerConfig cfg;
    cfg.threshold = 0.70f;
    cfg.hysteresis = 0.10f; // release at 0.60
    cfg.smooth_alpha = 0.0f;
    cfg.hold_ms = 1000;
    EmotionTrigger trig(cfg);

    EmotionPrediction happy;
    happy.probs[4] = 0.80f; // Happiness
    happy.top_index = 4;
    happy.top_confidence = 0.80f;
    happy.has_va = true;
    happy.valence = 0.75f;
    happy.arousal = 0.40f;

    NormalizedBox box{true, 0.5f, 0.5f, 0.25f, 0.35f};

    // Neutral should not trigger by default
    EmotionPrediction neutral;
    neutral.probs[5] = 0.95f;
    auto s0 = trig.update(neutral, box, 100);
    CHECK(!s0.visible);

    // Happiness >= 0.70 triggers
    auto s1 = trig.update(happy, box, 200);
    CHECK(s1.visible);
    CHECK(s1.emotion == "Happiness");
    CHECK(s1.emoji == "😄");

    // Confidence drops to 0.65 (still above 0.60 hysteresis release) -> stays visible
    EmotionPrediction mild_happy;
    mild_happy.probs[4] = 0.65f;
    auto s2 = trig.update(mild_happy, box, 400);
    CHECK(s2.visible);
    CHECK(s2.emotion == "Happiness");

    // Confidence drops to 0.20 within hold window -> still held visible
    EmotionPrediction low;
    low.probs[4] = 0.20f;
    auto s3 = trig.update(low, box, 600);
    CHECK(s3.visible);

    // After hold expires -> hides
    auto s4 = trig.update(low, box, 2500);
    CHECK(!s4.visible);

    // 2. Custom emotion CSV parser
    std::array<bool, kNumEmotions> mask{};
    std::string err;
    CHECK(parse_emotion_list("Happiness, Surprise", mask, err));
    CHECK(mask[4] && mask[7] && !mask[0] && !mask[5]);
    CHECK(!parse_emotion_list("NotAnEmotion", mask, err));

    // 3. JSON output sanity check
    const std::string json = emotion_state_to_json(s1);
    CHECK(json.find("\"enabled\":true") != std::string::npos);
    CHECK(json.find("\"visible\":true") != std::string::npos);
    CHECK(json.find("\"calibrating\":false") != std::string::npos);
    CHECK(json.find("\"emotion\":\"Happiness\"") != std::string::npos);
    CHECK(json.find("\"valence\":0.7500") != std::string::npos);
    CHECK(json.find("\"framed_box\":{") != std::string::npos);

    // 4. NeutralCalibrator eliminates resting Anger bias while keeping real expressions strong
    NeutralCalibrator cal(500, 2.5f);
    cal.start(1000);
    CHECK(cal.is_calibrating());
    CHECK(!cal.is_calibrated());

    EmotionPrediction resting_angry;
    resting_angry.logits = {2.5f, 0.8f, -0.5f, -1.0f, -0.5f, 0.5f, 0.2f, -1.0f};
    for (int k = 0; k < 5; ++k) {
        cal.feed_sample(resting_angry, 1000 + k * 100);
    }
    const bool done = cal.feed_sample(resting_angry, 1600);
    CHECK(done);
    CHECK(!cal.is_calibrating());
    CHECK(cal.is_calibrated());

    // Resting face now classifies strongly as Neutral with Anger suppressed
    auto cal_rest = cal.apply(resting_angry);
    CHECK(cal_rest.top_index == 5); // Neutral
    CHECK(cal_rest.probs[5] > 0.60f);
    CHECK(cal_rest.probs[0] < 0.10f); // Anger suppressed

    // Real smile shoots well above trigger threshold
    EmotionPrediction real_smile = resting_angry;
    real_smile.logits[4] += 4.5f;
    real_smile.logits[5] -= 1.0f;
    auto cal_smile = cal.apply(real_smile);
    CHECK(cal_smile.top_index == 4); // Happiness
    CHECK(cal_smile.probs[4] > 0.85f);

    std::cout << "All trigger & calibration tests passed!\n";
    return 0;
}
