#include "vision/emotion.hpp"
#include "vision/ncnn_loader.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include "net.h"

namespace ofe {

struct EmotionClassifier::Impl {
    ncnn::Net net;
    float mean[3] = {127.5f, 127.5f, 127.5f};
    float norm[3] = {1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
};

EmotionClassifier::EmotionClassifier() : impl_(std::make_unique<Impl>()) {}
EmotionClassifier::~EmotionClassifier() = default;

void EmotionClassifier::prepare_metadata(EmotionModelKind kind) {
    kind_ = kind;
    if (kind == EmotionModelKind::MbfVaMtl) {
        input_size_ = 112;
        model_name_ = "mbf_va_mtl";
        for (int i = 0; i < 3; ++i) {
            impl_->mean[i] = 127.5f;
            impl_->norm[i] = 1.0f / 127.5f;
        }
    } else {
        input_size_ = 224;
        model_name_ = "enet_b0_8_best_vgaf";
        impl_->mean[0] = 0.485f * 255.0f;
        impl_->mean[1] = 0.456f * 255.0f;
        impl_->mean[2] = 0.406f * 255.0f;
        impl_->norm[0] = 1.0f / (0.229f * 255.0f);
        impl_->norm[1] = 1.0f / (0.224f * 255.0f);
        impl_->norm[2] = 1.0f / (0.225f * 255.0f);
    }
}

void EmotionClassifier::warmup() {
    std::vector<uint8_t> dummy(static_cast<size_t>(input_size_) * static_cast<size_t>(input_size_) * 3, 0);
    for (int i = 0; i < 3; ++i) {
        predict_roi_rgb(dummy.data(), input_size_, input_size_, 0, 0, input_size_, input_size_);
    }
}

bool EmotionClassifier::load(EmotionModelKind kind, const std::string& param_path,
                             const std::string& bin_path, bool use_vulkan,
                             int cpu_threads, std::string& err) {
    loaded_ = false;
    backend_label_.clear();
    prepare_metadata(kind);

    const bool ok = load_ncnn_with_fallback(
        use_vulkan, cpu_threads,
        [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
            apply_ncnn_options(impl_->net, cfg);
            return load_ncnn_net_files(impl_->net, param_path, bin_path, "emotion", attempt_err);
        },
        [&]() { impl_->net.clear(); },
        err);

    if (!ok) {
        loaded_ = false;
        backend_label_.clear();
        return false;
    }

    loaded_ = true;
    backend_label_ = format_ncnn_backend_label(model_name_, impl_->net);
    warmup();
    return true;
}

bool EmotionClassifier::load_from_memory(EmotionModelKind kind, const char* param_mem,
                                         const unsigned char* bin_mem, size_t bin_size,
                                         bool use_vulkan, int cpu_threads, std::string& err) {
    loaded_ = false;
    backend_label_.clear();
    prepare_metadata(kind);

    size_t param_len = 0;
    if (!validate_ncnn_memory_buffers(param_mem, bin_mem, bin_size, param_len, "emotion", err)) {
        impl_->net.clear();
        return false;
    }

    const bool ok = load_ncnn_with_fallback(
        use_vulkan, cpu_threads,
        [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
            apply_ncnn_options(impl_->net, cfg);
            return load_ncnn_net_memory(impl_->net, param_mem, param_len,
                                        bin_mem, bin_size, model_name_.c_str(), attempt_err);
        },
        [&]() { impl_->net.clear(); },
        err);

    if (!ok) {
        loaded_ = false;
        backend_label_.clear();
        return false;
    }

    loaded_ = true;
    backend_label_ = format_ncnn_backend_label(model_name_, impl_->net);
    warmup();
    return true;
}

EmotionPrediction EmotionClassifier::predict_roi_rgb(const uint8_t* rgb, int frame_w, int frame_h,
                                                     int x1, int y1, int x2, int y2) {
    EmotionPrediction pred;
    if (!loaded_ || !rgb || frame_w <= 0 || frame_h <= 0 ||
        frame_w > std::numeric_limits<int>::max() / 3) {
        return pred;
    }

    x1 = std::clamp(x1, 0, frame_w - 1);
    y1 = std::clamp(y1, 0, frame_h - 1);
    x2 = std::clamp(x2, x1 + 1, frame_w);
    y2 = std::clamp(y2, y1 + 1, frame_h);
    const int roi_w = x2 - x1;
    const int roi_h = y2 - y1;

    ncnn::Mat in = ncnn_from_pixels_roi_resize_c3(
        rgb, ncnn::Mat::PIXEL_RGB, frame_w, frame_h,
        x1, y1, roi_w, roi_h, input_size_, input_size_);
    if (in.empty()) {
        return pred;
    }
    in.substract_mean_normalize(impl_->mean, impl_->norm);

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in) != 0) {
        return pred;
    }
    ncnn::Mat out;
    if (ex.extract("out0", out) != 0) {
        return pred;
    }

    if (out.empty() || out.c != 1 || out.elemsize != 4 ||
        out.total() < static_cast<size_t>(kNumEmotions)) {
        return pred;
    }

    const float* raw = out;
    for (int i = 0; i < kNumEmotions; ++i) {
        if (!std::isfinite(raw[i])) {
            return EmotionPrediction{};
        }
    }

    float max_logit = raw[0];
    for (int i = 0; i < kNumEmotions; ++i) {
        pred.logits[i] = raw[i];
        max_logit = std::max(max_logit, raw[i]);
    }
    float sum = 0.0f;
    for (int i = 0; i < kNumEmotions; ++i) {
        pred.probs[i] = std::exp(raw[i] - max_logit);
        sum += pred.probs[i];
    }
    if (!std::isfinite(sum) || !(sum > 0.0f)) {
        return EmotionPrediction{};
    }

    int best = 0;
    for (int i = 0; i < kNumEmotions; ++i) {
        pred.probs[i] /= sum;
        if (pred.probs[i] > pred.probs[best]) {
            best = i;
        }
    }
    pred.top_index = best;
    pred.top_confidence = pred.probs[best];

    if (kind_ == EmotionModelKind::MbfVaMtl && out.total() >= 10) {
        if (std::isfinite(raw[8]) && std::isfinite(raw[9])) {
            pred.has_va = true;
            pred.valence = std::clamp(raw[8], -1.0f, 1.0f);
            pred.arousal = std::clamp(raw[9], -1.0f, 1.0f);
        }
    }
    return pred;
}

} // namespace ofe
