#include "emotion.hpp"

#include <algorithm>
#include <cmath>
#include "datareader.h"
#include "gpu.h"
#include "net.h"

namespace ofe {

struct EmotionClassifier::Impl {
    ncnn::Net net;
    float mean[3] = {127.5f, 127.5f, 127.5f};
    float norm[3] = {1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
};

EmotionClassifier::EmotionClassifier() : impl_(std::make_unique<Impl>()) {}
EmotionClassifier::~EmotionClassifier() = default;

void EmotionClassifier::configure_net(EmotionModelKind kind, bool use_vulkan, int cpu_threads) {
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

    bool vk_active = false;
#if NCNN_VULKAN
    if (use_vulkan && ncnn::get_gpu_count() > 0) {
        vk_active = true;
        backend_label_ = model_name_ + " (Vulkan GPU)";
    }
#endif
    if (!vk_active) {
        backend_label_ = model_name_ + " (ncnn CPU " + std::to_string(cpu_threads) + "T)";
    }

    impl_->net.clear();
    impl_->net.opt = ncnn::Option();
    impl_->net.opt.use_vulkan_compute = vk_active;
    impl_->net.opt.use_fp16_packed = true;
    impl_->net.opt.use_fp16_storage = true;
    impl_->net.opt.use_fp16_arithmetic = false;
    impl_->net.opt.use_winograd_convolution = true;
    impl_->net.opt.use_sgemm_convolution = true;
    impl_->net.opt.num_threads = cpu_threads;
}

void EmotionClassifier::warmup() {
    std::vector<uint8_t> dummy(static_cast<size_t>(input_size_) * input_size_ * 3, 0);
    for (int i = 0; i < 3; ++i) {
        predict_roi_rgb(dummy.data(), input_size_, input_size_, 0, 0, input_size_, input_size_);
    }
}

bool EmotionClassifier::load(EmotionModelKind kind, const std::string& param_path,
                             const std::string& bin_path, bool use_vulkan,
                             int cpu_threads, std::string& err) {
    configure_net(kind, use_vulkan, cpu_threads);

    if (impl_->net.load_param(param_path.c_str()) != 0) {
        err = "Failed to load emotion param: " + param_path;
        return false;
    }
    if (impl_->net.load_model(bin_path.c_str()) != 0) {
        err = "Failed to load emotion bin: " + bin_path;
        return false;
    }

    warmup();
    return true;
}

bool EmotionClassifier::load_from_memory(EmotionModelKind kind, const char* param_mem,
                                         const unsigned char* bin_mem, size_t bin_size,
                                         bool use_vulkan, int cpu_threads, std::string& err) {
    if (!param_mem || !bin_mem || bin_size == 0) {
        err = "Invalid embedded emotion model memory buffer";
        return false;
    }
    configure_net(kind, use_vulkan, cpu_threads);

    if (impl_->net.load_param_mem(param_mem) != 0) {
        err = "Failed to load embedded emotion param: " + model_name_;
        return false;
    }
    const unsigned char* cursor = bin_mem;
    ncnn::DataReaderFromMemory dr(cursor, bin_size);
    if (impl_->net.load_model(dr) != 0 || cursor == bin_mem) {
        err = "Failed to load embedded emotion weights: " + model_name_;
        return false;
    }

    warmup();
    return true;
}

EmotionPrediction EmotionClassifier::predict_roi_rgb(const uint8_t* rgb, int frame_w, int frame_h,
                                                     int x1, int y1, int x2, int y2) {
    EmotionPrediction pred;
    x1 = std::clamp(x1, 0, frame_w - 1);
    y1 = std::clamp(y1, 0, frame_h - 1);
    x2 = std::clamp(x2, x1 + 1, frame_w);
    y2 = std::clamp(y2, y1 + 1, frame_h);
    const int roi_w = x2 - x1;
    const int roi_h = y2 - y1;

    ncnn::Mat in = ncnn::Mat::from_pixels_roi_resize(
        rgb, ncnn::Mat::PIXEL_RGB, frame_w, frame_h, frame_w * 3,
        x1, y1, roi_w, roi_h, input_size_, input_size_);
    in.substract_mean_normalize(impl_->mean, impl_->norm);

    ncnn::Extractor ex = impl_->net.create_extractor();
    ex.input("in0", in);
    ncnn::Mat out;
    ex.extract("out0", out);

    if (out.total() < static_cast<size_t>(kNumEmotions)) {
        return pred;
    }

    const float* raw = out;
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

    int best = 0;
    for (int i = 0; i < kNumEmotions; ++i) {
        pred.probs[i] /= std::max(1e-9f, sum);
        if (pred.probs[i] > pred.probs[best]) {
            best = i;
        }
    }
    pred.top_index = best;
    pred.top_confidence = pred.probs[best];

    if (kind_ == EmotionModelKind::MbfVaMtl && out.total() >= 10) {
        pred.has_va = true;
        pred.valence = std::clamp(raw[8], -1.0f, 1.0f);
        pred.arousal = std::clamp(raw[9], -1.0f, 1.0f);
    }
    return pred;
}

} // namespace ofe
