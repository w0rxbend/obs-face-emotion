#include "features/emotion_trigger.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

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

    // 5. update_no_face clears confidence when visible transitions to false
    {
        TriggerConfig nfc;
        nfc.threshold = 0.65f;
        nfc.hold_ms = 500;
        nfc.smooth_alpha = 0.0f;
        EmotionTrigger t(nfc);
        auto st_on = t.update(happy, box, 1000);
        CHECK(st_on.visible && st_on.confidence >= 0.79f);
        auto st_held = t.update_no_face(1200);
        CHECK(st_held.visible);
        auto st_off = t.update_no_face(1600);
        CHECK(!st_off.visible);
        CHECK(st_off.confidence == 0.0f);
    }

    // 6. Non-finite guards in EmotionTrigger, NeutralCalibrator, and JSON serialization
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();

        TriggerConfig bad_cfg;
        bad_cfg.threshold = kNaN;
        bad_cfg.hysteresis = kInf;
        bad_cfg.smooth_alpha = kNaN;
        EmotionTrigger safe_trig(bad_cfg);
        auto st = safe_trig.update(happy, box, 100);
        CHECK(std::isfinite(st.confidence) && st.visible);

        NeutralCalibrator safe_cal(500, kNaN);
        safe_cal.start(1000);
        EmotionPrediction bad_sample = resting_angry;
        bad_sample.logits[2] = kNaN;
        CHECK(!safe_cal.feed_sample(bad_sample, 1000));
        CHECK(safe_cal.sample_count() == 0);
        bad_sample.logits[2] = kInf;
        CHECK(!safe_cal.feed_sample(bad_sample, 1100));
        CHECK(safe_cal.sample_count() == 0);

        for (int k = 0; k < 5; ++k) {
            safe_cal.feed_sample(resting_angry, 1000 + k * 100);
        }
        CHECK(safe_cal.feed_sample(resting_angry, 1600));
        CHECK(safe_cal.is_calibrated());

        // Non-finite logits in apply() must return finite values
        EmotionPrediction bad_apply = resting_angry;
        bad_apply.logits[0] = kNaN;
        bad_apply.probs[0] = kNaN;
        bad_apply.top_confidence = kNaN;
        auto applied_bad = safe_cal.apply(bad_apply);
        CHECK(std::isfinite(applied_bad.top_confidence));
        for (int i = 0; i < kNumEmotions; ++i) {
            CHECK(std::isfinite(applied_bad.logits[i]));
            CHECK(std::isfinite(applied_bad.probs[i]));
        }

        // Very negative logits (< -1e30f) still produce a valid normalized distribution
        EmotionPrediction deep_neg;
        deep_neg.logits.fill(-1e35f);
        auto applied_neg = safe_cal.apply(deep_neg);
        float psum = 0.0f;
        for (int i = 0; i < kNumEmotions; ++i) {
            CHECK(std::isfinite(applied_neg.probs[i]));
            psum += applied_neg.probs[i];
        }
        CHECK(std::abs(psum - 1.0f) < 1e-4f);

        // parse_emotion_list must validate tokens after "all"
        std::array<bool, kNumEmotions> mask2{};
        std::string err2;
        CHECK(!parse_emotion_list("all,NotAnEmotion", mask2, err2));
        CHECK(parse_emotion_list("all,Happiness", mask2, err2));
        for (bool b : mask2) CHECK(b);
        CHECK(!parse_emotion_list("", mask2, err2));

        // emotion_state_to_json sanitizes non-finite floats
        EmotionState nan_st = s1;
        nan_st.confidence = kNaN;
        nan_st.valence = kInf;
        nan_st.arousal = -kInf;
        nan_st.face_box.x = kNaN;
        const std::string nan_json = emotion_state_to_json(nan_st);
        CHECK(nan_json.find("nan") == std::string::npos);
        CHECK(nan_json.find("inf") == std::string::npos);
        CHECK(nan_json.find("\"confidence\":0.0000") != std::string::npos);
    }

    // 7. compute_emotion_roi unit tests
    {
        FaceBox f{};
        f.x1 = 100.0f;
        f.y1 = 100.0f;
        f.x2 = 200.0f;
        f.y2 = 240.0f;
        int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
        compute_emotion_roi(f, false, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 100 && ry1 == 100 && rx2 == 200 && ry2 == 240);

        compute_emotion_roi(f, true, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 < 100 && rx2 > 200);
        CHECK(ry1 < 100 && ry2 < 240);
        CHECK(rx1 >= 0 && rx2 <= 640 && ry1 >= 0 && ry2 <= 480);

        // Non-finite face box stays safely within frame bounds
        FaceBox nan_f{};
        nan_f.x1 = std::numeric_limits<float>::quiet_NaN();
        nan_f.y1 = 10.0f;
        nan_f.x2 = 50.0f;
        nan_f.y2 = 60.0f;
        compute_emotion_roi(nan_f, true, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 == 640 && ry2 == 480);

        // Zero frame size safely returns zeroed box
        compute_emotion_roi(f, true, 0, 0, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 == 0 && ry2 == 0);
        compute_emotion_roi(f, false, -10, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 == 0 && ry2 == 0);

        // Border clamping on all 4 edges (both SCRFD and RetinaFace)
        FaceBox top_left{-25.0f, -30.0f, 40.0f, 50.0f, 0.9f, false, {}};
        compute_emotion_roi(top_left, true, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 > rx1 && rx2 <= 640 && ry2 > ry1 && ry2 <= 480);
        compute_emotion_roi(top_left, false, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 == 40 && ry2 == 50);

        FaceBox bot_right{600.0f, 430.0f, 690.0f, 520.0f, 0.9f, false, {}};
        compute_emotion_roi(bot_right, true, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 >= 0 && rx1 < rx2 && rx2 == 640);
        CHECK(ry1 >= 0 && ry1 < ry2 && ry2 <= 480);
        compute_emotion_roi(bot_right, false, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 600 && ry1 == 430 && rx2 == 640 && ry2 == 480);

        // Degenerate box at far bottom-right pixel still yields valid >=1px ROI
        FaceBox tiny_corner{639.0f, 479.0f, 639.0f, 479.0f, 0.9f, false, {}};
        compute_emotion_roi(tiny_corner, false, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 639 && ry1 == 479 && rx2 == 640 && ry2 == 480);
        compute_emotion_roi(tiny_corner, true, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 >= 0 && rx1 < rx2 && rx2 <= 640 && ry1 >= 0 && ry1 < ry2 && ry2 <= 480);

        // Inf coordinate safely falls back to full frame
        FaceBox inf_f{0.0f, 0.0f, std::numeric_limits<float>::infinity(), 100.0f, 0.9f, false, {}};
        compute_emotion_roi(inf_f, false, 640, 480, rx1, ry1, rx2, ry2);
        CHECK(rx1 == 0 && ry1 == 0 && rx2 == 640 && ry2 == 480);
    }

    // 8. EMA smoothing (smooth_alpha > 0), update_no_face EMA reset & box invalidation
    {
        TriggerConfig ema_cfg;
        ema_cfg.threshold = 0.70f;
        ema_cfg.hysteresis = 0.10f;
        ema_cfg.smooth_alpha = 0.50f;
        ema_cfg.hold_ms = 500;
        EmotionTrigger t(ema_cfg);

        // First frame initializes EMA directly (not blended with 0)
        EmotionPrediction p_low;
        p_low.probs[4] = 0.20f;
        p_low.has_va = true;
        p_low.valence = -0.20f;
        p_low.arousal = 0.10f;
        auto e0 = t.update(p_low, box, 1000);
        CHECK(!e0.visible);
        CHECK(std::abs(e0.confidence - 0.20f) < 1e-4f);
        CHECK(std::abs(e0.valence - (-0.20f)) < 1e-4f);
        CHECK(std::abs(e0.arousal - 0.10f) < 1e-4f);

        // Single high spike (0.90) blends to 0.5*0.20 + 0.5*0.90 = 0.55 < 0.70 -> suppressed!
        EmotionPrediction p_high;
        p_high.probs[4] = 0.90f;
        p_high.has_va = true;
        p_high.valence = 0.80f;
        p_high.arousal = 0.70f;
        auto e1 = t.update(p_high, box, 1033);
        CHECK(!e1.visible);
        CHECK(std::abs(e1.confidence - 0.55f) < 1e-4f);
        CHECK(std::abs(e1.valence - 0.30f) < 1e-4f);
        CHECK(std::abs(e1.arousal - 0.40f) < 1e-4f);

        // Second high frame blends to 0.5*0.55 + 0.5*0.90 = 0.725 >= 0.70 -> triggers!
        auto e2 = t.update(p_high, box, 1066);
        CHECK(e2.visible && e2.emotion == "Happiness");
        CHECK(std::abs(e2.confidence - 0.725f) < 1e-4f);
        CHECK(e2.face_box.valid);

        // update_no_face invalidates face_box & framed_box, holds during hold window, resets EMA
        auto nf1 = t.update_no_face(1200);
        CHECK(nf1.visible);
        CHECK(!nf1.face_box.valid && !nf1.framed_box.valid);
        CHECK(nf1.timestamp_ms == 1200 && nf1.seq == e2.seq + 1);

        // Hold expires at 1066 + 500 = 1566 -> hides and resets confidence to 0.0
        auto nf2 = t.update_no_face(1600);
        CHECK(!nf2.visible);
        CHECK(nf2.confidence == 0.0f);
        CHECK(!nf2.face_box.valid && !nf2.framed_box.valid);

        // Because update_no_face reset has_ema_, a single frame of 0.80 now triggers immediately (no stale EMA blend!)
        EmotionPrediction p_fresh;
        p_fresh.probs[7] = 0.80f; // Surprise
        auto e3 = t.update(p_fresh, box, 1650);
        CHECK(e3.visible && e3.emotion == "Surprise");
        CHECK(std::abs(e3.confidence - 0.80f) < 1e-4f);
    }

    // 9. Active-emotion switching and hysteresis hold extension
    {
        TriggerConfig sw_cfg;
        sw_cfg.threshold = 0.70f;
        sw_cfg.hysteresis = 0.10f; // release at 0.60
        sw_cfg.smooth_alpha = 0.0f;
        sw_cfg.hold_ms = 1000;
        EmotionTrigger t(sw_cfg);

        // Trigger Happiness at t=200 (hold_until = 1200)
        auto a0 = t.update(happy, box, 200);
        CHECK(a0.visible && a0.emotion == "Happiness");

        // At t=1000, Happiness confidence 0.65 (in [0.60, 0.70)) extends hold_until to max(1200, 1000 + 500) = 1500
        EmotionPrediction mid_happy;
        mid_happy.probs[4] = 0.65f;
        auto a1 = t.update(mid_happy, box, 1000);
        CHECK(a1.visible && a1.emotion == "Happiness" && std::abs(a1.confidence - 0.65f) < 1e-4f);

        // At t=1350 (past original 1200, before extended 1500), low prob still stays visible!
        EmotionPrediction low_p;
        low_p.probs[4] = 0.15f;
        auto a2 = t.update(low_p, box, 1350);
        CHECK(a2.visible && a2.emotion == "Happiness" && std::abs(a2.confidence - 0.15f) < 1e-4f);

        // While Happiness is still visible at t=1400, Surprise >= 0.70 switches active emotion immediately
        EmotionPrediction surprise;
        surprise.probs[7] = 0.88f;
        auto a3 = t.update(surprise, box, 1400);
        CHECK(a3.visible && a3.emotion == "Surprise" && a3.emoji == "😲");
        CHECK(std::abs(a3.confidence - 0.88f) < 1e-4f);

        // New hold_until = 1400 + 1000 = 2400 -> held at 2300, hidden at 2450
        auto a4 = t.update(low_p, box, 2300);
        CHECK(a4.visible && a4.emotion == "Surprise");
        auto a5 = t.update(low_p, box, 2450);
        CHECK(!a5.visible);
    }

    // 10. parse_emotion_list edge cases (all, all+bad, empty, commas-only, mixed-case, out preservation)
    {
        std::array<bool, kNumEmotions> mask{};
        mask.fill(false);
        mask[4] = true;
        const auto saved_mask = mask;
        std::string e;

        // Invalid inputs must return false AND preserve `mask` untouched
        CHECK(!parse_emotion_list("", mask, e) && mask == saved_mask);
        CHECK(!parse_emotion_list(",,, ,  ,", mask, e) && mask == saved_mask);
        CHECK(!parse_emotion_list("all,BadName", mask, e) && mask == saved_mask);
        CHECK(!parse_emotion_list("Happiness,BadName", mask, e) && mask == saved_mask);

        // Valid edge cases: "all", mixed-case, whitespace, leading/trailing commas, duplicates
        CHECK(parse_emotion_list("all", mask, e));
        for (bool b : mask) CHECK(b);

        CHECK(parse_emotion_list("  aLl  ", mask, e));
        for (bool b : mask) CHECK(b);

        CHECK(parse_emotion_list(", hApPiNeSs , sUrPrIsE , happiness ,", mask, e));
        CHECK(mask[4] && mask[7]);
        CHECK(!mask[0] && !mask[1] && !mask[2] && !mask[3] && !mask[5] && !mask[6]);
    }

    // 11. NeutralCalibrator::reset(), <5 sample minimum gate, and extreme negative/asymmetric logits
    {
        NeutralCalibrator cal(500, 2.5f);
        // feed_sample while NOT calibrating returns false
        CHECK(!cal.feed_sample(resting_angry, 1000));
        CHECK(!cal.is_calibrated() && cal.sample_count() == 0);

        // Uncalibrated apply() returns input untouched
        const auto uncal_out = cal.apply(resting_angry);
        for (int i = 0; i < kNumEmotions; ++i) {
            CHECK(uncal_out.logits[i] == resting_angry.logits[i]);
        }

        // Start calibration: <5 samples MUST NOT finish even well past duration_ms (500ms)
        cal.start(1000);
        CHECK(cal.is_calibrating() && !cal.is_calibrated());
        CHECK(!cal.feed_sample(resting_angry, 1000));
        CHECK(!cal.feed_sample(resting_angry, 1200));
        CHECK(!cal.feed_sample(resting_angry, 1500));
        CHECK(!cal.feed_sample(resting_angry, 3000)); // 2000ms elapsed, still only 4 samples!
        CHECK(cal.is_calibrating() && !cal.is_calibrated() && cal.sample_count() == 4);

        // Non-finite samples (NaN, +Inf, -Inf) rejected without incrementing count
        EmotionPrediction neg_inf_sample = resting_angry;
        neg_inf_sample.logits[7] = -std::numeric_limits<float>::infinity();
        CHECK(!cal.feed_sample(neg_inf_sample, 3100));
        CHECK(cal.sample_count() == 4);

        // 5th valid sample completes calibration
        CHECK(cal.feed_sample(resting_angry, 3200));
        CHECK(!cal.is_calibrating() && cal.is_calibrated() && cal.sample_count() == 5);

        // Extreme negative asymmetric logits (< -1e30f) produce finite normalized softmax
        EmotionPrediction asym_neg;
        asym_neg.logits.fill(-1e35f);
        asym_neg.logits[4] = -1e35f; // equal extreme negative; baseline subtraction in double stays finite
        const auto asym_res = cal.apply(asym_neg);
        float psum = 0.0f;
        for (int i = 0; i < kNumEmotions; ++i) {
            CHECK(std::isfinite(asym_res.logits[i]));
            CHECK(std::isfinite(asym_res.probs[i]) && asym_res.probs[i] >= 0.0f);
            psum += asym_res.probs[i];
        }
        CHECK(std::abs(psum - 1.0f) < 1e-4f);

        // reset() clears calibrated state, sample count, baseline, and makes apply() pass-through again
        cal.reset();
        CHECK(!cal.is_calibrating() && !cal.is_calibrated());
        CHECK(cal.sample_count() == 0);
        for (float b : cal.baseline()) CHECK(b == 0.0f);
        const auto post_reset = cal.apply(resting_angry);
        for (int i = 0; i < kNumEmotions; ++i) {
            CHECK(post_reset.logits[i] == resting_angry.logits[i]);
        }

        // reset() mid-calibration cancels calibration cleanly
        cal.start(5000);
        CHECK(!cal.feed_sample(resting_angry, 5100));
        CHECK(cal.is_calibrating() && cal.sample_count() == 1);
        cal.reset();
        CHECK(!cal.is_calibrating() && !cal.is_calibrated() && cal.sample_count() == 0);
    }

    // 12. Hidden-state synchronization, upper-bound clamping, INT64_MAX saturation, and JSON escaping
    {
        // Hidden state synchronizes emotion_index/emotion/emoji with best_enabled or resets to Neutral/0.0f
        TriggerConfig cfg_sync;
        cfg_sync.threshold = 0.70f;
        cfg_sync.hysteresis = 0.10f;
        cfg_sync.smooth_alpha = 0.0f;
        cfg_sync.hold_ms = 500;
        EmotionTrigger trig_sync(cfg_sync);

        // Initial below-threshold Sadness -> hidden, but emotion/emoji/index match Sadness (6)
        EmotionPrediction mild_sad;
        mild_sad.probs[6] = 0.45f; // Sadness
        auto hs0 = trig_sync.update(mild_sad, box, 100);
        CHECK(!hs0.visible);
        CHECK(hs0.emotion_index == 6 && hs0.emotion == "Sadness" && hs0.emoji == "😢");
        CHECK(std::abs(hs0.confidence - 0.45f) < 1e-5f);

        // Trigger Happiness (4), then expire hold while Surprise (7) is best below-threshold
        auto hs1 = trig_sync.update(happy, box, 200);
        CHECK(hs1.visible && hs1.emotion_index == 4 && hs1.emotion == "Happiness");
        EmotionPrediction mild_surp;
        mild_surp.probs[7] = 0.42f; // Surprise
        auto hs2 = trig_sync.update(mild_surp, box, 900); // > 200 + 500
        CHECK(!hs2.visible);
        CHECK(hs2.emotion_index == 7 && hs2.emotion == "Surprise" && hs2.emoji == "😲");
        CHECK(std::abs(hs2.confidence - 0.42f) < 1e-5f);

        // No enabled emotion with positive confidence (Neutral-only) -> resets to Neutral / 0.0f
        auto hs3 = trig_sync.update(neutral, box, 1000);
        CHECK(!hs3.visible);
        CHECK(hs3.emotion_index == 5 && hs3.emotion == "Neutral" && hs3.emoji == "😐");
        CHECK(hs3.confidence == 0.0f);

        // update_no_face after expiry resets emotion/emoji/index to Neutral / 0.0f
        auto hs4 = trig_sync.update(happy, box, 1200);
        CHECK(hs4.visible && hs4.emotion == "Happiness");
        auto hs5 = trig_sync.update_no_face(1900);
        CHECK(!hs5.visible);
        CHECK(hs5.emotion_index == 5 && hs5.emotion == "Neutral" && hs5.emoji == "😐" && hs5.confidence == 0.0f);

        // Saturated int64 addition near INT64_MAX & hold_ms clamped <= 600000
        TriggerConfig cfg_huge;
        cfg_huge.threshold = 0.65f;
        cfg_huge.hold_ms = std::numeric_limits<int64_t>::max();
        cfg_huge.smooth_alpha = 0.0f;
        EmotionTrigger trig_huge(cfg_huge);
        const int64_t near_max = std::numeric_limits<int64_t>::max() - 10;
        auto sh = trig_huge.update(happy, box, near_max);
        CHECK(sh.visible && sh.emotion == "Happiness");
        // Hysteresis branch near INT64_MAX also saturates without UB
        EmotionPrediction mild_h;
        mild_h.probs[4] = 0.60f;
        auto sh2 = trig_huge.update(mild_h, box, near_max);
        CHECK(sh2.visible);
        auto sh3 = trig_huge.update_no_face(near_max);
        CHECK(sh3.visible);

        // NaN / Inf EmotionPrediction fed directly into EmotionTrigger::update (smooth_alpha == 0 and > 0)
        {
            const float kNaN = std::numeric_limits<float>::quiet_NaN();
            const float kInf = std::numeric_limits<float>::infinity();
            EmotionPrediction bad_pred{};
            bad_pred.probs.fill(kNaN);
            bad_pred.probs[4] = kInf;
            bad_pred.probs[7] = -kInf;
            bad_pred.has_va = true;
            bad_pred.valence = kNaN;
            bad_pred.arousal = kInf;

            for (float alpha : {0.0f, 0.5f}) {
                TriggerConfig ncfg;
                ncfg.threshold = 0.70f;
                ncfg.smooth_alpha = alpha;
                EmotionTrigger nt(ncfg);
                auto s_bad = nt.update(bad_pred, box, 1000);
                CHECK(!s_bad.visible);
                CHECK(std::isfinite(s_bad.confidence) && s_bad.confidence == 0.0f);
                CHECK(std::isfinite(s_bad.valence) && s_bad.valence == 0.0f);
                CHECK(std::isfinite(s_bad.arousal) && s_bad.arousal == 0.0f);
                CHECK(s_bad.emotion_index == 5 && s_bad.emotion == "Neutral");

                // Subsequent valid prediction recovers cleanly without NaN poisoning
                auto s_rec = nt.update(happy, box, 1033);
                CHECK(std::isfinite(s_rec.confidence) && std::isfinite(s_rec.valence) && std::isfinite(s_rec.arousal));
                if (alpha == 0.0f) {
                    CHECK(s_rec.visible && s_rec.emotion == "Happiness");
                }
            }
        }

        // All-disabled emotion mask never triggers and stays consistent on Neutral / 0.0f
        {
            TriggerConfig off_mask;
            off_mask.enabled.fill(false);
            off_mask.threshold = 0.50f;
            off_mask.smooth_alpha = 0.0f;
            EmotionTrigger t_off(off_mask);
            auto s_off = t_off.update(happy, box, 1000);
            CHECK(!s_off.visible);
            CHECK(s_off.emotion_index == 5 && s_off.emotion == "Neutral" && s_off.emoji == "😐");
            CHECK(s_off.confidence == 0.0f);
        }

        // NeutralCalibrator clamps duration_ms to [200, 60000]
        NeutralCalibrator cal_cap(std::numeric_limits<int64_t>::max(), 2.5f);
        cal_cap.start(1000);
        for (int k = 0; k < 4; ++k) {
            CHECK(!cal_cap.feed_sample(resting_angry, 1000 + k * 1000));
        }
        CHECK(!cal_cap.feed_sample(resting_angry, 60999)); // 59999ms < 60000ms
        CHECK(cal_cap.feed_sample(resting_angry, 61000));  // 60000ms >= 60000ms -> completes!
        CHECK(cal_cap.is_calibrated());

        // emotion_state_to_json escapes quotes, backslashes, newlines, and control bytes
        EmotionState esc_st{};
        esc_st.emotion = "Bad\"Name\\Here\n\t\x05";
        esc_st.emoji = "😄\r";
        const std::string ej = emotion_state_to_json(esc_st);
        CHECK(ej.find("\"emotion\":\"Bad\\\"Name\\\\Here\\n\\t\\u0005\"") != std::string::npos);
        CHECK(ej.find("\"emoji\":\"😄\\r\"") != std::string::npos);
    }

    // 13. NeutralCalibrator live recalibration, constructor clamps, and wide int64 UBSan timestamp spans
    {
        constexpr int64_t kI64Min = std::numeric_limits<int64_t>::min();
        constexpr int64_t kI64Max = std::numeric_limits<int64_t>::max();

        // Live recalibration: preserves prior calibrated baseline until new calibration completes, then replaces it
        NeutralCalibrator live_cal(300, 2.5f);
        EmotionPrediction base_a{};
        base_a.logits = {3.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        live_cal.start(1000);
        for (int k = 0; k < 4; ++k) {
            CHECK(!live_cal.feed_sample(base_a, 1000 + k * 50));
        }
        CHECK(live_cal.feed_sample(base_a, 1350));
        CHECK(live_cal.is_calibrated() && !live_cal.is_calibrating());
        CHECK(std::abs(live_cal.baseline()[0] - 3.0f) < 1e-4f);

        // Start a second live calibration with baseline B (Sadness biased instead of Anger)
        EmotionPrediction base_b{};
        base_b.logits = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 4.0f, 0.0f};
        live_cal.start(2000);
        CHECK(live_cal.is_calibrating() && live_cal.is_calibrated() && live_cal.sample_count() == 0);
        // Mid-recalibration apply() still uses baseline A
        auto mid_apply = live_cal.apply(base_a);
        CHECK(mid_apply.top_index == 5);
        for (int k = 0; k < 4; ++k) {
            CHECK(!live_cal.feed_sample(base_b, 2000 + k * 50));
        }
        CHECK(live_cal.feed_sample(base_b, 2350));
        CHECK(!live_cal.is_calibrating() && live_cal.is_calibrated());
        CHECK(std::abs(live_cal.baseline()[0]) < 1e-4f);
        CHECK(std::abs(live_cal.baseline()[6] - 4.0f) < 1e-4f);
        auto post_recal = live_cal.apply(base_b);
        CHECK(post_recal.top_index == 5 && post_recal.probs[5] > 0.55f);

        // Constructor clamps: duration_ms clamped >= 200; neutral_bias clamped to [0.0, 6.0] (NaN -> 2.5)
        NeutralCalibrator cal_min_dur(0, -5.0f); // duration -> 200, bias -> 0.0
        cal_min_dur.start(1000);
        EmotionPrediction zero_logits{};
        for (int k = 0; k < 4; ++k) {
            CHECK(!cal_min_dur.feed_sample(zero_logits, 1000 + k * 40));
        }
        CHECK(!cal_min_dur.feed_sample(zero_logits, 1199)); // 199ms < 200ms clamp
        CHECK(cal_min_dur.feed_sample(zero_logits, 1200));  // 200ms completes
        auto uniform_out = cal_min_dur.apply(zero_logits);
        // With neutral_bias clamped to 0.0, all 8 classes have equal probability 1/8 = 0.125
        CHECK(std::abs(uniform_out.probs[5] - 0.125f) < 1e-4f);

        NeutralCalibrator cal_max_bias(200, 100.0f); // bias clamped to 6.0
        cal_max_bias.start(1000);
        for (int k = 0; k < 4; ++k) {
            CHECK(!cal_max_bias.feed_sample(zero_logits, 1000 + k * 40));
        }
        CHECK(cal_max_bias.feed_sample(zero_logits, 1250));
        auto max_bias_out = cal_max_bias.apply(zero_logits);
        const float expected_max_p = std::exp(6.0f) / (std::exp(6.0f) + 7.0f);
        CHECK(std::abs(max_bias_out.probs[5] - expected_max_p) < 1e-4f);

        // Wide signed int64 timestamp spans (no signed subtraction UB under UBSan)
        NeutralCalibrator cal_span(200, 2.5f);
        cal_span.start(kI64Min);
        for (int k = 0; k < 4; ++k) {
            CHECK(!cal_span.feed_sample(zero_logits, kI64Min + k * 10));
        }
        CHECK(cal_span.feed_sample(zero_logits, kI64Max));
        CHECK(cal_span.is_calibrated());

        // Backwards full-span timestamp (start at INT64_MAX, sample at INT64_MIN) does not overflow or finish
        NeutralCalibrator cal_back(200, 2.5f);
        cal_back.start(kI64Max);
        for (int k = 0; k < 6; ++k) {
            CHECK(!cal_back.feed_sample(zero_logits, kI64Min + k));
        }
        CHECK(cal_back.is_calibrating() && !cal_back.is_calibrated());

        // EmotionTrigger wide int64 spans
        TriggerConfig span_cfg;
        span_cfg.threshold = 0.70f;
        span_cfg.hold_ms = 500;
        span_cfg.smooth_alpha = 0.0f;
        EmotionTrigger span_trig(span_cfg);
        auto st_min = span_trig.update(happy, box, kI64Min);
        CHECK(st_min.visible);
        auto st_max = span_trig.update(neutral, box, kI64Max);
        CHECK(!st_max.visible);
        auto st_nf = span_trig.update_no_face(kI64Min);
        CHECK(!st_nf.visible);
    }

    std::cout << "All trigger & calibration tests passed!\n";
    return 0;
}
