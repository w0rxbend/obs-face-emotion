#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ofe {

struct FaceBox {
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    float score = 0.0f;
};

class RetinaFaceDetector {
public:
    RetinaFaceDetector();
    ~RetinaFaceDetector();

    RetinaFaceDetector(const RetinaFaceDetector&) = delete;
    RetinaFaceDetector& operator=(const RetinaFaceDetector&) = delete;

    bool load(const std::string& param_path, const std::string& bin_path,
              bool use_vulkan, int cpu_threads, std::string& err);

    std::vector<FaceBox> detect_rgb(const uint8_t* rgb, int width, int height,
                                    float conf_thres = 0.45f, float nms_thres = 0.4f);

    std::string backend_label() const { return backend_label_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string backend_label_;
};

} // namespace ofe
