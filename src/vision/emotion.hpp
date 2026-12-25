#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "vision/embedded_models.hpp"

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

    // Load emotion model from a bounded embedded descriptor using param_size directly (no strnlen).
    bool load_from_memory(EmotionModelKind kind, const EmbeddedModelData& model,
                          bool use_vulkan, int cpu_threads, std::string& err);

    // Load emotion model from in-memory buffers (e.g. embedded .rodata models).
    // Preconditions:
    // - param_mem must be NUL-terminated plain ncnn param text.
    // - bin_mem must remain valid for the entire lifetime of this EmotionClassifier (ncnn
    //   references weights zero-copy in place; static storage is recommended) and must
    //   be at least 4-byte aligned ((reinterpret_cast<uintptr_t>(bin_mem) % 4) == 0).
    bool load_from_memory(EmotionModelKind kind, const char* param_mem,
                          const unsigned char* bin_mem, size_t bin_size,
                          bool use_vulkan, int cpu_threads, std::string& err);

    // Classify a cropped face region inside an RGB24 frame.
    EmotionPrediction predict_roi_rgb(const uint8_t* rgb, int frame_w, int frame_h,
                                      int x1, int y1, int x2, int y2) const;

    bool is_loaded() const { return loaded_; }
    std::string model_name() const { return model_name_; }
    std::string backend_label() const { return backend_label_; }

private:
    void prepare_metadata(EmotionModelKind kind);
    bool load_with_backend(bool use_vulkan, int cpu_threads,
                           const std::function<bool(std::string&)>& load_net,
                           std::string& err);
    bool probe_inference() const;
    void warmup() const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool loaded_ = false;
    EmotionModelKind kind_ = EmotionModelKind::MbfVaMtl;
    int input_size_ = 112;
    std::string model_name_;
    std::string backend_label_;
};

} // namespace ofe
