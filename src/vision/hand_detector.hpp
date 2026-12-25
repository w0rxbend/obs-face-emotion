#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "vision/embedded_models.hpp"

namespace ofe {

struct HandPoint {
    float x = 0.0f; // pixel X in source image
    float y = 0.0f; // pixel Y in source image
    float z = 0.0f; // relative depth from MediaPipe landmark model
};

struct HandLandmarks {
    float palm_score = 0.0f;
    float landmark_score = 0.0f;
    float cx = 0.0f; // center X in source pixels
    float cy = 0.0f; // center Y in source pixels
    float size = 0.0f;
    // Standard MediaPipe 21 hand landmarks:
    // 0: wrist
    // 1-4: thumb (CMC, MCP, IP, TIP)
    // 5-8: index (MCP, PIP, DIP, TIP)
    // 9-12: middle (MCP, PIP, DIP, TIP)
    // 13-16: ring (MCP, PIP, DIP, TIP)
    // 17-20: pinky (MCP, PIP, DIP, TIP)
    std::array<HandPoint, 21> points{};
};

class HandDetector {
public:
    HandDetector();
    ~HandDetector();

    HandDetector(const HandDetector&) = delete;
    HandDetector& operator=(const HandDetector&) = delete;

    bool load(const std::string& palm_param, const std::string& palm_bin,
              const std::string& hand_param, const std::string& hand_bin,
              bool use_vulkan, int cpu_threads, std::string& err);

    // Load palm + hand landmark models from bounded embedded descriptors (no strnlen).
    bool load_from_memory(const EmbeddedModelData& palm_model,
                          const EmbeddedModelData& hand_model,
                          bool use_vulkan, int cpu_threads, std::string& err);

    // Load palm + hand landmark models from in-memory buffers (e.g. embedded .rodata models).
    // Preconditions:
    // - palm_param_mem and hand_param_mem must be NUL-terminated plain ncnn param text.
    // - palm_bin_mem and hand_bin_mem must remain valid for the entire lifetime of this
    //   HandDetector (ncnn references weights zero-copy in place; static storage is recommended)
    //   and must be at least 4-byte aligned ((reinterpret_cast<uintptr_t>(ptr) % 4) == 0).
    bool load_from_memory(const char* palm_param_mem, const unsigned char* palm_bin_mem, size_t palm_bin_size,
                          const char* hand_param_mem, const unsigned char* hand_bin_mem, size_t hand_bin_size,
                          bool use_vulkan, int cpu_threads, std::string& err);

    // Detect up to max_hands (default 2) and regress 21 landmarks per hand.
    std::vector<HandLandmarks> detect_rgb(const uint8_t* rgb, int width, int height,
                                          float palm_thres = 0.55f, int max_hands = 2) const;

    bool is_loaded() const { return loaded_; }
    std::string backend_label() const { return backend_label_; }

private:
    bool load_with_backend(bool use_vulkan, int cpu_threads,
                           const std::function<bool(std::string&)>& load_nets,
                           std::string& err);
    bool probe_inference() const;
    void warmup() const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool loaded_ = false;
    std::string backend_label_;
};

} // namespace ofe
