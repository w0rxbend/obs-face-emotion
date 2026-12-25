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

struct FaceLandmark {
    float x = 0.0f;
    float y = 0.0f;
};

struct FaceBox {
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    float score = 0.0f;
    bool has_landmarks = false;
    // Standard 5-point landmarks: 0=left_eye, 1=right_eye, 2=nose, 3=left_mouth, 4=right_mouth
    std::array<FaceLandmark, 5> landmarks{};
};

enum class FaceModelKind {
    Scrfd10gKps,    // Best accuracy & landmark stability (640px dynamic, 8.1 MB)
    Scrfd2_5gKps,   // Fast high-accuracy (640px dynamic, 1.6 MB)
    RetinaFace320,  // Ultra-lightweight legacy fallback (320px, 834 KB)
};

class FaceDetector {
public:
    FaceDetector();
    ~FaceDetector();

    FaceDetector(const FaceDetector&) = delete;
    FaceDetector& operator=(const FaceDetector&) = delete;

    bool load(FaceModelKind kind, const std::string& param_path, const std::string& bin_path,
              bool use_vulkan, int cpu_threads, std::string& err, int target_size = 480);

    // Load model from a bounded embedded descriptor using param_size directly (no strnlen).
    bool load_from_memory(FaceModelKind kind, const EmbeddedModelData& model,
                          bool use_vulkan, int cpu_threads, std::string& err, int target_size = 480);

    // Load model from in-memory buffers (e.g. embedded .rodata models).
    // Preconditions:
    // - param_mem must be NUL-terminated plain ncnn param text.
    // - bin_mem must remain valid for the entire lifetime of this FaceDetector (ncnn
    //   references weights zero-copy in place; static storage is recommended) and must
    //   be at least 4-byte aligned ((reinterpret_cast<uintptr_t>(bin_mem) % 4) == 0).
    bool load_from_memory(FaceModelKind kind, const char* param_mem,
                          const unsigned char* bin_mem, size_t bin_size,
                          bool use_vulkan, int cpu_threads, std::string& err, int target_size = 480);

    std::vector<FaceBox> detect_rgb(const uint8_t* rgb, int width, int height,
                                    float conf_thres = 0.45f, float nms_thres = 0.4f) const;

    bool is_loaded() const { return loaded_; }
    std::string model_name() const { return model_name_; }
    std::string backend_label() const { return backend_label_; }

private:
    void prepare_metadata(FaceModelKind kind, int target_size);
    bool load_with_backend(bool use_vulkan, int cpu_threads,
                           const std::function<bool(std::string&)>& load_net,
                           std::string& err);
    bool probe_inference() const;
    void warmup() const;
    std::vector<FaceBox> detect_scrfd(const uint8_t* rgb, int width, int height,
                                      float conf_thres, float nms_thres) const;
    std::vector<FaceBox> detect_retinaface(const uint8_t* rgb, int width, int height,
                                           float conf_thres, float nms_thres) const;

    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool loaded_ = false;
    FaceModelKind kind_ = FaceModelKind::Scrfd10gKps;
    int scrfd_target_size_ = 480;
    std::string model_name_;
    std::string backend_label_;
};

} // namespace ofe
