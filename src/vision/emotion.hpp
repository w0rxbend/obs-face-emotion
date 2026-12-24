#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace ofe {

constexpr int kNumEmotions = 8;

inline constexpr std::array<const char*, kNumEmotions> kEmotionNames = {
    "Anger",
    "Contempt",
    "Disgust",
    "Fear",
    "Happiness",
    "Neutral",
    "Sadness",
    "Surprise",
};

inline constexpr std::array<const char*, kNumEmotions> kEmotionEmojis = {
    "😠",
    "😒",
    "🤢",
    "😨",
    "😄",
    "😐",
    "😢",
    "😲",
};

struct EmotionPrediction {
    std::array<float, kNumEmotions> logits{};
    std::array<float, kNumEmotions> probs{};
    int top_index = 5; // Neutral
    float top_confidence = 0.0f;
    bool has_va = false;
    float valence = 0.0f;
    float arousal = 0.0f;
};

enum class EmotionModelKind {
    MbfVaMtl,         // 112x112, mean=0.5, std=0.5, 8 emotions + Valence/Arousal
    EnetB0BestVgaf,   // 224x224, ImageNet mean/std, 8 emotions
};

class EmotionClassifier {
public:
    EmotionClassifier();
    ~EmotionClassifier();

    EmotionClassifier(const EmotionClassifier&) = delete;
    EmotionClassifier& operator=(const EmotionClassifier&) = delete;

    bool load(EmotionModelKind kind, const std::string& param_path, const std::string& bin_path,
              bool use_vulkan, int cpu_threads, std::string& err);

    bool load_from_memory(EmotionModelKind kind, const char* param_mem,
                          const unsigned char* bin_mem, size_t bin_size,
                          bool use_vulkan, int cpu_threads, std::string& err);

    // Classify a cropped face region inside an RGB24 frame.
    EmotionPrediction predict_roi_rgb(const uint8_t* rgb, int frame_w, int frame_h,
                                      int x1, int y1, int x2, int y2);

    std::string model_name() const { return model_name_; }
    std::string backend_label() const { return backend_label_; }

private:
    void configure_net(EmotionModelKind kind, bool use_vulkan, int cpu_threads);
    void warmup();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    EmotionModelKind kind_ = EmotionModelKind::MbfVaMtl;
    int input_size_ = 112;
    std::string model_name_;
    std::string backend_label_;
};

} // namespace ofe
