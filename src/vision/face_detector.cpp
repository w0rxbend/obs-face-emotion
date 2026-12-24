#include "vision/face_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "net.h"

namespace ofe {

namespace {

constexpr int kRetinaW = 320;
constexpr int kRetinaH = 320;
constexpr float kRetinaMeanBGR[3] = {104.0f, 117.0f, 123.0f};
constexpr float kRetinaVar0 = 0.1f;
constexpr float kRetinaVar1 = 0.2f;

constexpr float kScrfdMeanRGB[3] = {127.5f, 127.5f, 127.5f};
constexpr float kScrfdNormRGB[3] = {1.0f / 128.0f, 1.0f / 128.0f, 1.0f / 128.0f};

struct Prior {
    float cx;
    float cy;
    float sx;
    float sy;
};

bool is_finite_face_box(const FaceBox& box) {
    if (!std::isfinite(box.score) ||
        !std::isfinite(box.x1) || !std::isfinite(box.y1) ||
        !std::isfinite(box.x2) || !std::isfinite(box.y2)) {
        return false;
    }
    if (box.has_landmarks) {
        for (const auto& lm : box.landmarks) {
            if (!std::isfinite(lm.x) || !std::isfinite(lm.y)) {
                return false;
            }
        }
    }
    return true;
}

std::vector<Prior> build_retina_priors() {
    std::vector<Prior> priors;
    priors.reserve(4200);
    const int steps[3] = {8, 16, 32};
    const int min_sizes[3][2] = {{16, 32}, {64, 128}, {256, 512}};
    for (int k = 0; k < 3; ++k) {
        const int fm_h = static_cast<int>(std::ceil(static_cast<float>(kRetinaH) / steps[k]));
        const int fm_w = static_cast<int>(std::ceil(static_cast<float>(kRetinaW) / steps[k]));
        for (int i = 0; i < fm_h; ++i) {
            const float cy = (static_cast<float>(i) + 0.5f) * steps[k] / kRetinaH;
            for (int j = 0; j < fm_w; ++j) {
                const float cx = (static_cast<float>(j) + 0.5f) * steps[k] / kRetinaW;
                for (int m = 0; m < 2; ++m) {
                    const float sx = static_cast<float>(min_sizes[k][m]) / kRetinaW;
                    const float sy = static_cast<float>(min_sizes[k][m]) / kRetinaH;
                    priors.push_back({cx, cy, sx, sy});
                }
            }
        }
    }
    return priors;
}

struct ScrfdAnchor {
    float x0;
    float y0;
    float w;
    float h;
};

std::array<ScrfdAnchor, 2> build_scrfd_anchors(int base_size) {
    // ratio=1.0, scales={1.0, 2.0} matching InsightFace SCRFD config
    std::array<ScrfdAnchor, 2> anchors{};
    const float scales[2] = {1.0f, 2.0f};
    for (int i = 0; i < 2; ++i) {
        const float s = static_cast<float>(base_size) * scales[i];
        anchors[i] = {-s * 0.5f, -s * 0.5f, s, s};
    }
    return anchors;
}

void decode_scrfd_stride(const std::array<ScrfdAnchor, 2>& anchors, int feat_stride,
                         const ncnn::Mat& score_blob, const ncnn::Mat& bbox_blob,
                         const ncnn::Mat& kps_blob, float prob_thres,
                         std::vector<FaceBox>& proposals) {
    if (score_blob.empty() || bbox_blob.empty()) return;
    if (score_blob.elemsize != 4 || bbox_blob.elemsize != 4) return;
    const int w = score_blob.w;
    const int h = score_blob.h;
    if (w <= 0 || h <= 0 || bbox_blob.w != w || bbox_blob.h != h) return;

    const bool has_kps = !kps_blob.empty() &&
                         kps_blob.elemsize == 4 &&
                         kps_blob.c >= 20 &&
                         kps_blob.w == w &&
                         kps_blob.h == h;

    for (int q = 0; q < 2; ++q) {
        if (q >= score_blob.c || (q * 4 + 3) >= bbox_blob.c) break;
        const auto& a = anchors[q];
        const ncnn::Mat score = score_blob.channel(q);
        const ncnn::Mat bbox = bbox_blob.channel_range(q * 4, 4);
        const ncnn::Mat kps = has_kps ? kps_blob.channel_range(q * 10, 10) : ncnn::Mat();

        float anchor_y = a.y0;
        for (int i = 0; i < h; ++i) {
            float anchor_x = a.x0;
            for (int j = 0; j < w; ++j) {
                const int idx = i * w + j;
                const float prob = score[idx];
                if (std::isfinite(prob) && prob >= prob_thres) {
                    const float dx = bbox.channel(0)[idx] * feat_stride;
                    const float dy = bbox.channel(1)[idx] * feat_stride;
                    const float dw = bbox.channel(2)[idx] * feat_stride;
                    const float dh = bbox.channel(3)[idx] * feat_stride;

                    const float cx = anchor_x + a.w * 0.5f;
                    const float cy = anchor_y + a.h * 0.5f;

                    FaceBox box{};
                    box.x1 = cx - dx;
                    box.y1 = cy - dy;
                    box.x2 = cx + dw + 1.0f;
                    box.y2 = cy + dh + 1.0f;
                    box.score = prob;
                    if (has_kps) {
                        box.has_landmarks = true;
                        for (int k = 0; k < 5; ++k) {
                            box.landmarks[k].x = cx + kps.channel(k * 2)[idx] * feat_stride;
                            box.landmarks[k].y = cy + kps.channel(k * 2 + 1)[idx] * feat_stride;
                        }
                    }
                    if (is_finite_face_box(box)) {
                        proposals.push_back(box);
                    }
                }
                anchor_x += static_cast<float>(feat_stride);
            }
            anchor_y += static_cast<float>(feat_stride);
        }
    }
}

float iou(const FaceBox& a, const FaceBox& b) {
    const float xx1 = std::max(a.x1, b.x1);
    const float yy1 = std::max(a.y1, b.y1);
    const float xx2 = std::min(a.x2, b.x2);
    const float yy2 = std::min(a.y2, b.y2);
    const float w = std::max(0.0f, xx2 - xx1 + 1.0f);
    const float h = std::max(0.0f, yy2 - yy1 + 1.0f);
    const float inter = w * h;
    const float aw = std::max(0.0f, a.x2 - a.x1 + 1.0f);
    const float ah = std::max(0.0f, a.y2 - a.y1 + 1.0f);
    const float bw = std::max(0.0f, b.x2 - b.x1 + 1.0f);
    const float bh = std::max(0.0f, b.y2 - b.y1 + 1.0f);
    const float area_a = aw * ah;
    const float area_b = bw * bh;
    return inter / std::max(1e-6f, area_a + area_b - inter);
}

std::vector<FaceBox> nms(std::vector<FaceBox>& candidates, float nms_thres) {
    std::erase_if(candidates, [](const FaceBox& box) { return !is_finite_face_box(box); });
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

} // namespace

struct FaceDetector::Impl {
    ncnn::Net net;
    std::vector<Prior> retina_priors;
    std::array<ScrfdAnchor, 2> scrfd_anchors8{};
    std::array<ScrfdAnchor, 2> scrfd_anchors16{};
    std::array<ScrfdAnchor, 2> scrfd_anchors32{};
};

FaceDetector::FaceDetector() : impl_(std::make_unique<Impl>()) {
    impl_->retina_priors = build_retina_priors();
    impl_->scrfd_anchors8 = build_scrfd_anchors(16);
    impl_->scrfd_anchors16 = build_scrfd_anchors(64);
    impl_->scrfd_anchors32 = build_scrfd_anchors(256);
}

FaceDetector::~FaceDetector() = default;

void FaceDetector::prepare_metadata(FaceModelKind kind, int target_size) {
    kind_ = kind;
    const int clamped_target = std::clamp(target_size, 256, 960);
    scrfd_target_size_ = std::clamp(((clamped_target + 16) / 32) * 32, 256, 960);
    switch (kind_) {
        case FaceModelKind::Scrfd10gKps:
            model_name_ = "scrfd_10g_kps";
            break;
        case FaceModelKind::Scrfd2_5gKps:
            model_name_ = "scrfd_2.5g_kps";
            break;
        case FaceModelKind::RetinaFace320:
            model_name_ = "RetinaFace_mobile320";
            break;
    }
}

void FaceDetector::warmup() {
    // Warmup Vulkan pipelines / caches at realistic 16:9 size
    const int warm_w = (kind_ == FaceModelKind::RetinaFace320) ? 320 : scrfd_target_size_;
    const int warm_h = (kind_ == FaceModelKind::RetinaFace320) ? 320 : ((scrfd_target_size_ * 9 / 16 + 31) / 32 * 32);
    std::vector<uint8_t> dummy(static_cast<size_t>(warm_w) * static_cast<size_t>(warm_h) * 3, 0);
    for (int i = 0; i < 3; ++i) {
        detect_rgb(dummy.data(), warm_w, warm_h, 0.9f, 0.4f);
    }
}

bool FaceDetector::load(FaceModelKind kind, const std::string& param_path, const std::string& bin_path,
                        bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    loaded_ = false;
    backend_label_.clear();
    prepare_metadata(kind, target_size);

    const bool ok = load_ncnn_with_fallback(
        use_vulkan, cpu_threads,
        [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
            apply_ncnn_options(impl_->net, cfg);
            return load_ncnn_net_files(impl_->net, param_path, bin_path, "face detector", attempt_err);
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

bool FaceDetector::load_from_memory(FaceModelKind kind, const char* param_mem,
                                    const unsigned char* bin_mem, size_t bin_size,
                                    bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    loaded_ = false;
    backend_label_.clear();
    prepare_metadata(kind, target_size);

    size_t param_len = 0;
    if (!validate_ncnn_memory_buffers(param_mem, bin_mem, bin_size, param_len, "face detector", err)) {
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

std::vector<FaceBox> FaceDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                              float conf_thres, float nms_thres) {
    if (!loaded_ || !rgb || width <= 0 || height <= 0) {
        return {};
    }
    if (kind_ == FaceModelKind::RetinaFace320) {
        return detect_retinaface(rgb, width, height, conf_thres, nms_thres);
    }
    return detect_scrfd(rgb, width, height, conf_thres, nms_thres);
}

std::vector<FaceBox> FaceDetector::detect_scrfd(const uint8_t* rgb, int width, int height,
                                                float conf_thres, float nms_thres) {
    int w = width;
    int h = height;
    float scale = 1.0f;
    if (w > h) {
        scale = static_cast<float>(scrfd_target_size_) / static_cast<float>(w);
        w = scrfd_target_size_;
        h = std::max(1, static_cast<int>(h * scale));
    } else {
        scale = static_cast<float>(scrfd_target_size_) / static_cast<float>(h);
        h = scrfd_target_size_;
        w = std::max(1, static_cast<int>(w * scale));
    }

    ncnn::Mat in = ncnn_from_pixels_resize_c3(rgb, ncnn::Mat::PIXEL_RGB, width, height, w, h);
    if (in.empty()) return {};

    const int wpad = (w + 31) / 32 * 32 - w;
    const int hpad = (h + 31) / 32 * 32 - h;
    ncnn::Mat in_pad;
    ncnn::copy_make_border(in, in_pad, hpad / 2, hpad - hpad / 2,
                           wpad / 2, wpad - wpad / 2, ncnn::BORDER_CONSTANT, 0.0f);
    if (in_pad.empty()) return {};
    in_pad.substract_mean_normalize(kScrfdMeanRGB, kScrfdNormRGB);

    ncnn::Mat s8, b8, k8;
    ncnn::Mat s16, b16, k16;
    ncnn::Mat s32, b32, k32;
    const NcnnOutputSlot slots[9] = {
        {"score_8", &s8, true},
        {"bbox_8", &b8, true},
        {"kps_8", &k8, false},
        {"score_16", &s16, true},
        {"bbox_16", &b16, true},
        {"kps_16", &k16, false},
        {"score_32", &s32, true},
        {"bbox_32", &b32, true},
        {"kps_32", &k32, false},
    };
    if (!extract_ncnn_outputs(impl_->net, "input.1", in_pad, slots, 9)) {
        return {};
    }

    std::vector<FaceBox> proposals;
    proposals.reserve(64);
    decode_scrfd_stride(impl_->scrfd_anchors8, 8, s8, b8, k8, conf_thres, proposals);
    decode_scrfd_stride(impl_->scrfd_anchors16, 16, s16, b16, k16, conf_thres, proposals);
    decode_scrfd_stride(impl_->scrfd_anchors32, 32, s32, b32, k32, conf_thres, proposals);

    std::vector<FaceBox> kept = nms(proposals, nms_thres);
    const float pad_x = static_cast<float>(wpad / 2);
    const float pad_y = static_cast<float>(hpad / 2);
    const float max_x = static_cast<float>(width - 1);
    const float max_y = static_cast<float>(height - 1);

    std::vector<FaceBox> result;
    result.reserve(kept.size());
    for (auto& f : kept) {
        f.x1 = std::clamp((f.x1 - pad_x) / scale, 0.0f, max_x);
        f.y1 = std::clamp((f.y1 - pad_y) / scale, 0.0f, max_y);
        f.x2 = std::clamp((f.x2 - pad_x) / scale, 0.0f, max_x);
        f.y2 = std::clamp((f.y2 - pad_y) / scale, 0.0f, max_y);
        if (f.has_landmarks) {
            for (auto& lm : f.landmarks) {
                lm.x = std::clamp((lm.x - pad_x) / scale, 0.0f, max_x);
                lm.y = std::clamp((lm.y - pad_y) / scale, 0.0f, max_y);
            }
        }
        if (f.x2 - f.x1 >= 8.0f && f.y2 - f.y1 >= 8.0f) {
            result.push_back(f);
        }
    }
    return result;
}

std::vector<FaceBox> FaceDetector::detect_retinaface(const uint8_t* rgb, int width, int height,
                                                     float conf_thres, float nms_thres) {
    const float ar = std::min(static_cast<float>(kRetinaW) / width,
                              static_cast<float>(kRetinaH) / height);
    if (!(ar > 0.0f) || !std::isfinite(ar)) return {};

    const int new_w = std::max(1, static_cast<int>(width * ar));
    const int new_h = std::max(1, static_cast<int>(height * ar));
    const int pad_x = (kRetinaW - new_w) / 2;
    const int pad_y = (kRetinaH - new_h) / 2;
    const int pad_right = kRetinaW - new_w - pad_x;
    const int pad_bottom = kRetinaH - new_h - pad_y;

    ncnn::Mat resized = ncnn_from_pixels_resize_c3(
        rgb, ncnn::Mat::PIXEL_RGB2BGR, width, height, new_w, new_h);
    if (resized.empty()) return {};

    ncnn::Mat in;
    ncnn::copy_make_border(resized, in, pad_y, pad_bottom, pad_x, pad_right,
                           ncnn::BORDER_CONSTANT, 114.0f);
    if (in.empty()) return {};
    in.substract_mean_normalize(kRetinaMeanBGR, nullptr);

    ncnn::Mat loc, conf, landms;
    const NcnnOutputSlot slots[3] = {
        {"out0", &loc, true},
        {"out1", &conf, true},
        {"out2", &landms, false},
    };
    if (!extract_ncnn_outputs(impl_->net, "in0", in, slots, 3)) {
        return {};
    }

    if (loc.empty() || conf.empty() ||
        loc.c != 1 || conf.c != 1 ||
        loc.elemsize != 4 || conf.elemsize != 4 ||
        loc.w < 4 || conf.w < 2 || loc.h <= 0 || conf.h <= 0) {
        return {};
    }

    const bool has_lm = (!landms.empty() && landms.c == 1 &&
                         landms.elemsize == 4 && landms.w >= 10 && landms.h > 0);
    std::vector<FaceBox> candidates;
    const int n_priors = static_cast<int>(impl_->retina_priors.size());
    const int rows = std::min({n_priors, conf.h, loc.h});
    for (int i = 0; i < rows; ++i) {
        const float score = conf.row(i)[1];
        if (!std::isfinite(score) || score < conf_thres) continue;

        const float* l = loc.row(i);
        if (!std::isfinite(l[0]) || !std::isfinite(l[1]) ||
            !std::isfinite(l[2]) || !std::isfinite(l[3])) {
            continue;
        }
        const Prior& p = impl_->retina_priors[i];
        const float cx = p.cx + l[0] * kRetinaVar0 * p.sx;
        const float cy = p.cy + l[1] * kRetinaVar0 * p.sy;
        const float bw = p.sx * std::exp(l[2] * kRetinaVar1);
        const float bh = p.sy * std::exp(l[3] * kRetinaVar1);
        if (!std::isfinite(cx) || !std::isfinite(cy) ||
            !std::isfinite(bw) || !std::isfinite(bh)) {
            continue;
        }

        FaceBox box{};
        box.x1 = std::clamp(((cx - bw * 0.5f) * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
        box.y1 = std::clamp(((cy - bh * 0.5f) * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
        box.x2 = std::clamp(((cx + bw * 0.5f) * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
        box.y2 = std::clamp(((cy + bh * 0.5f) * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
        box.score = score;

        if (has_lm && i < landms.h) {
            const float* m = landms.row(i);
            bool lm_valid = true;
            box.has_landmarks = true;
            for (int k = 0; k < 5; ++k) {
                const float mx = m[k * 2];
                const float my = m[k * 2 + 1];
                if (!std::isfinite(mx) || !std::isfinite(my)) {
                    lm_valid = false;
                    break;
                }
                const float lx = p.cx + mx * kRetinaVar0 * p.sx;
                const float ly = p.cy + my * kRetinaVar0 * p.sy;
                box.landmarks[k].x = std::clamp((lx * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
                box.landmarks[k].y = std::clamp((ly * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
            }
            if (!lm_valid) continue;
        }

        if (is_finite_face_box(box) && box.x2 - box.x1 >= 8.0f && box.y2 - box.y1 >= 8.0f) {
            candidates.push_back(box);
        }
    }

    return nms(candidates, nms_thres);
}

} // namespace ofe
