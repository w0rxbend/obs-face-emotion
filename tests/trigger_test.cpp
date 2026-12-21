#include "trigger.hpp"

#include <cassert>
#include <iostream>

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

    // Below threshold neutral should not trigger
    EmotionPrediction neutral;
    neutral.probs[5] = 0.95f;
    auto s0 = trig.update(neutral, box, 100);
    assert(!s0.visible);

    // Happiness >= 0.70 triggers
    auto s1 = trig.update(happy, box, 200);
    assert(s1.visible);
    assert(s1.emotion == "Happiness");
    assert(s1.emoji == "😄");

    // Confidence drops to 0.65 (still above 0.60 hysteresis release) -> stays visible
    EmotionPrediction mild_happy;
    mild_happy.probs[4] = 0.65f;
    auto s2 = trig.update(mild_happy, box, 400);
    assert(s2.visible);
    assert(s2.emotion == "Happiness");

    // Confidence drops to 0.20 within hold window -> still held visible
    EmotionPrediction low;
    low.probs[4] = 0.20f;
    auto s3 = trig.update(low, box, 600);
    assert(s3.visible);

    // After hold expires -> hides
    auto s4 = trig.update(low, box, 2500);
    assert(!s4.visible);

    // 2. Custom emotion CSV parser
    std::array<bool, kNumEmotions> mask{};
    std::string err;
    assert(parse_emotion_list("Happiness, Surprise", mask, err));
    assert(mask[4] && mask[7] && !mask[0] && !mask[5]);
    assert(!parse_emotion_list("NotAnEmotion", mask, err));

    // 3. JSON output sanity check
    const std::string json = overlay_state_to_json(s1);
    assert(json.find("\"visible\":true") != std::string::npos);
    assert(json.find("\"emotion\":\"Happiness\"") != std::string::npos);
    assert(json.find("\"valence\":0.7500") != std::string::npos);

    std::cout << "All trigger tests passed!\n";
    return 0;
}
