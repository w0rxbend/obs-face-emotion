#include "retinaface.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "gpu.h"
#include "net.h"

namespace ofe {

namespace {

constexpr int kModelW = 320;
constexpr int kModelH = 320;
constexpr float kMeanBGR[3] = {104.0f, 117.0f, 123.0f};
constexpr float kVar0 = 0.1f;
constexpr float kVar1 = 0.2f;

struct Prior {
    float cx;
    float cy;
    float sx;
    float sy;
};

std::vector<Prior> build_priors() {
    std::vector<Prior> priors;
    priors.reserve(4200);
    const int steps[3] = {8, 16, 32};
    const int min_sizes[3][2] = {{16, 32}, {64, 128}, {256, 512}};
    for (int k = 0; k < 3; ++k) {
        const int fm_h = static_cast<int>(std::ceil(static_cast<float>(kModelH) / steps[k]));
        const int fm_w = static_cast<int>(std::ceil(static_cast<float>(kModelW) / steps[k]));
        for (int i = 0; i < fm_h; ++i) {
            const float cy = (static_cast<float>(i) + 0.5f) * steps[k] / kModelH;
            for (int j = 0; j < fm_w; ++j) {
                const float cx = (static_cast<float>(j) + 0.5f) * steps[k] / kModelW;
                for (int m = 0; m < 2; ++m) {
                    const float sx = static_cast<float>(min_sizes[k][m]) / kModelW;
                    const float sy = static_cast<float>(min_sizes[k][m]) / kModelH;
                    priors.push_back({cx, cy, sx, sy});
                }
            }
        }
    }
    return priors;
}

float iou(const FaceBox& a, const FaceBox& b) {
    const float xx1 = std::max(a.x1, b.x1);
    const float yy1 = std::max(a.y1, b.y1);
    const float xx2 = std::min(a.x2, b.x2);
    const float yy2 = std::min(a.y2, b.y2);
    const float w = std::max(0.0f, xx2 - xx1 + 1.0f);
    const float h = std::max(0.0f, yy2 - yy1 + 1.0f);
    const float inter = w * h;
    const float area_a = (a.x2 - a.x1 + 1.0f) * (a.y2 - a.y1 + 1.0f);
    const float area_b = (b.x2 - b.x1 + 1.0f) * (b.y2 - b.y1 + 1.0f);
    return inter / std::max(1e-6f, area_a + area_b - inter);
}

} // namespace

struct RetinaFaceDetector::Impl {
    ncnn::Net net;
    std::vector<Prior> priors;
};

RetinaFaceDetector::RetinaFaceDetector() : impl_(std::make_unique<Impl>()) {
    impl_->priors = build_priors();
}

RetinaFaceDetector::~RetinaFaceDetector() = default;

bool RetinaFaceDetector::load(const std::string& param_path, const std::string& bin_path,
                              bool use_vulkan, int cpu_threads, std::string& err) {
    bool vk_active = false;
#if NCNN_VULKAN
    if (use_vulkan && ncnn::get_gpu_count() > 0) {
        vk_active = true;
        backend_label_ = std::string("ncnn Vulkan GPU (") + ncnn::get_gpu_info(0).device_name() + ")";
    }
#endif
    if (!vk_active) {
        backend_label_ = "ncnn CPU (" + std::to_string(cpu_threads) + "T)";
    }

    impl_->net.opt.use_vulkan_compute = vk_active;
    impl_->net.opt.use_fp16_packed = true;
    impl_->net.opt.use_fp16_storage = true;
    impl_->net.opt.use_fp16_arithmetic = false;
    impl_->net.opt.use_winograd_convolution = true;
    impl_->net.opt.use_sgemm_convolution = true;
    impl_->net.opt.num_threads = cpu_threads;

    if (impl_->net.load_param(param_path.c_str()) != 0) {
        err = "Failed to load RetinaFace param: " + param_path;
        return false;
    }
    if (impl_->net.load_model(bin_path.c_str()) != 0) {
        err = "Failed to load RetinaFace bin: " + bin_path;
        return false;
    }

    // Warmup Vulkan pipelines / caches
    std::vector<uint8_t> dummy(kModelW * kModelH * 3, 0);
    for (int i = 0; i < 3; ++i) {
        detect_rgb(dummy.data(), kModelW, kModelH, 0.9f, 0.4f);
    }
    return true;
}

std::vector<FaceBox> RetinaFaceDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                                    float conf_thres, float nms_thres) {
    const float ar = std::min(static_cast<float>(kModelW) / width,
                              static_cast<float>(kModelH) / height);
    const int new_w = std::max(1, static_cast<int>(width * ar));
    const int new_h = std::max(1, static_cast<int>(height * ar));
    const int pad_x = (kModelW - new_w) / 2;
    const int pad_y = (kModelH - new_h) / 2;
    const int pad_right = kModelW - new_w - pad_x;
    const int pad_bottom = kModelH - new_h - pad_y;

    // RetinaFace_mobile320 expects BGR with mean (104, 117, 123).
    ncnn::Mat resized = ncnn::Mat::from_pixels_resize(
        rgb, ncnn::Mat::PIXEL_RGB2BGR, width, height, new_w, new_h);
    ncnn::Mat in;
    ncnn::copy_make_border(resized, in, pad_y, pad_bottom, pad_x, pad_right,
                           ncnn::BORDER_CONSTANT, 114.0f);
    in.substract_mean_normalize(kMeanBGR, nullptr);

    ncnn::Extractor ex = impl_->net.create_extractor();
    ex.input("in0", in);
    ncnn::Mat loc, conf;
    ex.extract("out0", loc);
    ex.extract("out1", conf);

    std::vector<FaceBox> candidates;
    const int n_priors = static_cast<int>(impl_->priors.size());
    const int rows = std::min(n_priors, conf.h);
    for (int i = 0; i < rows; ++i) {
        const float score = conf.row(i)[1];
        if (score < conf_thres) continue;

        const float* l = loc.row(i);
        const Prior& p = impl_->priors[i];
        const float cx = p.cx + l[0] * kVar0 * p.sx;
        const float cy = p.cy + l[1] * kVar0 * p.sy;
        const float bw = p.sx * std::exp(l[2] * kVar1);
        const float bh = p.sy * std::exp(l[3] * kVar1);

        float x1 = ((cx - bw * 0.5f) * kModelW - pad_x) / ar;
        float y1 = ((cy - bh * 0.5f) * kModelH - pad_y) / ar;
        float x2 = ((cx + bw * 0.5f) * kModelW - pad_x) / ar;
        float y2 = ((cy + bh * 0.5f) * kModelH - pad_y) / ar;

        x1 = std::clamp(x1, 0.0f, static_cast<float>(width));
        y1 = std::clamp(y1, 0.0f, static_cast<float>(height));
        x2 = std::clamp(x2, 0.0f, static_cast<float>(width));
        y2 = std::clamp(y2, 0.0f, static_cast<float>(height));

        if (x2 - x1 >= 8.0f && y2 - y1 >= 8.0f) {
            candidates.push_back({x1, y1, x2, y2, score});
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const FaceBox& a, const FaceBox& b) { return a.score > b.score; });

    std::vector<FaceBox> kept;
    for (const auto& c : candidates) {
        bool suppressed = false;
        for (const auto& k : kept) {
            if (iou(c, k) > nms_thres) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            kept.push_back(c);
        }
    }
    return kept;
}

} // namespace ofe
