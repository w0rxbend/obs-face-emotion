#include "vision/face_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
constexpr size_t kMaxNmsCandidates = 512;

bool is_fp32_mat_finite(const ncnn::Mat& m) {
    if (!is_unpacked_fp32_mat(m) || m.d != 1 || m.w <= 0 || m.h <= 0 || m.c <= 0) {
        return false;
    }
    const size_t plane_elems = static_cast<size_t>(m.w) * static_cast<size_t>(m.h);
    for (int q = 0; q < m.c; ++q) {
        const float* p = m.channel(q);
        for (size_t i = 0; i < plane_elems; ++i) {
            if (!std::isfinite(p[i])) {
                return false;
            }
        }
    }
    return true;
}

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
    if (!std::isfinite(prob_thres)) return;
    if (!is_unpacked_fp32_mat(score_blob) || !is_unpacked_fp32_mat(bbox_blob)) return;
    if (score_blob.d != 1 || bbox_blob.d != 1) return;
    const int w = score_blob.w;
    const int h = score_blob.h;
    if (w <= 0 || h <= 0 || bbox_blob.w != w || bbox_blob.h != h) return;

    const bool has_kps = is_unpacked_fp32_mat(kps_blob) &&
                         kps_blob.d == 1 &&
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
                if (std::isfinite(prob) && (prob >= prob_thres)) {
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
                    if (is_finite_face_box(box) && box.x2 > box.x1 && box.y2 > box.y1) {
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
    const double xx1 = std::max(static_cast<double>(a.x1), static_cast<double>(b.x1));
    const double yy1 = std::max(static_cast<double>(a.y1), static_cast<double>(b.y1));
    const double xx2 = std::min(static_cast<double>(a.x2), static_cast<double>(b.x2));
    const double yy2 = std::min(static_cast<double>(a.y2), static_cast<double>(b.y2));
    const double w = xx2 - xx1 + 1.0;
    const double h = yy2 - yy1 + 1.0;
    if (!(w > 0.0) || !(h > 0.0)) {
        return 0.0f;
    }
    const double inter = w * h;
    const double aw = std::max(0.0, static_cast<double>(a.x2) - static_cast<double>(a.x1) + 1.0);
    const double ah = std::max(0.0, static_cast<double>(a.y2) - static_cast<double>(a.y1) + 1.0);
    const double bw = std::max(0.0, static_cast<double>(b.x2) - static_cast<double>(b.x1) + 1.0);
    const double bh = std::max(0.0, static_cast<double>(b.y2) - static_cast<double>(b.y1) + 1.0);
    const double area_a = aw * ah;
    const double area_b = bw * bh;
    const double denom = area_a + area_b - inter;
    if (!std::isfinite(inter) || !std::isfinite(denom) || !(denom > 0.0)) {
        return 0.0f;
    }
    return static_cast<float>(inter / denom);
}

std::vector<FaceBox> nms(std::vector<FaceBox>& candidates, float nms_thres) {
    if (!std::isfinite(nms_thres)) return {};
    std::erase_if(candidates, [](const FaceBox& box) { return !is_finite_face_box(box); });
    auto score_desc = [](const FaceBox& a, const FaceBox& b) { return a.score > b.score; };
    if (candidates.size() > kMaxNmsCandidates) {
        std::partial_sort(candidates.begin(),
                          candidates.begin() + static_cast<std::ptrdiff_t>(kMaxNmsCandidates),
                          candidates.end(), score_desc);
        candidates.resize(kMaxNmsCandidates);
    } else {
        std::sort(candidates.begin(), candidates.end(), score_desc);
    }

    std::vector<FaceBox> kept;
    kept.reserve(std::min<size_t>(candidates.size(), 32));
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

    struct BackendParams {
        const std::string& model_name;
        bool use_vulkan = false;
        int cpu_threads = 1;
    };

    template <typename LoadNetFn, typename ProbeFn>
    bool load_with_backend(const BackendParams& params,
                           LoadNetFn&& load_net,
                           ProbeFn&& probe,
                           std::string& err) {
        return load_ncnn_with_fallback(
            params.use_vulkan, params.cpu_threads,
            [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
                apply_ncnn_options(net, cfg);
                if (!load_net(attempt_err)) {
                    return false;
                }
                const int probe_passes = net.opt.use_vulkan_compute ? 3 : 1;
                for (int pass = 0; pass < probe_passes; ++pass) {
                    if (!probe()) {
                        attempt_err = (pass == 0 ? "Face detector inference probe failed for "
                                                 : "Face detector Vulkan warmup probe failed for ") +
                                      params.model_name;
                        return false;
                    }
                }
                return true;
            },
            [&]() { net.clear(); },
            err);
    }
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

bool FaceDetector::probe_inference() const {
    if (kind_ == FaceModelKind::RetinaFace320) {
        ncnn::Mat in(kRetinaW, kRetinaH, 3);
        if (in.empty()) return false;
        in.fill(0.0f);

        ncnn::Mat loc, conf, landms;
        const NcnnOutputSlot slots[3] = {
            {"out0", &loc, true},
            {"out1", &conf, true},
            {"out2", &landms, false},
        };
        if (!extract_ncnn_outputs(impl_->net, "in0", in, slots, 3)) {
            return false;
        }
        if (ncnn_flat_fp32_elements(loc) == 0 ||
            ncnn_flat_fp32_elements(conf) == 0 ||
            loc.w < 4 || conf.w < 2 || loc.h != conf.h) {
            return false;
        }
        if (!is_fp32_mat_finite(loc) || !is_fp32_mat_finite(conf)) {
            return false;
        }
        if (!landms.empty() && !is_fp32_mat_finite(landms)) {
            return false;
        }
        return true;
    }

    const int probe_w = scrfd_target_size_;
    const int probe_h = ((scrfd_target_size_ * 9 / 16 + 31) / 32) * 32;
    ncnn::Mat in(probe_w, probe_h, 3);
    if (in.empty()) return false;
    in.fill(0.0f);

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
    if (!extract_ncnn_outputs(impl_->net, "input.1", in, slots, 9)) {
        return false;
    }
    auto valid_pair = [](const ncnn::Mat& s, const ncnn::Mat& b, const ncnn::Mat& k) {
        if (!is_unpacked_fp32_mat(s) || !is_unpacked_fp32_mat(b) ||
            s.d != 1 || b.d != 1 ||
            s.w <= 0 || s.h <= 0 ||
            s.c < 2 || b.c < 8 ||
            b.w != s.w || b.h != s.h) {
            return false;
        }
        if (!is_fp32_mat_finite(s) || !is_fp32_mat_finite(b)) {
            return false;
        }
        if (!k.empty() && !is_fp32_mat_finite(k)) {
            return false;
        }
        return true;
    };
    return valid_pair(s8, b8, k8) && valid_pair(s16, b16, k16) && valid_pair(s32, b32, k32);
}

bool FaceDetector::load(FaceModelKind kind, const std::string& param_path, const std::string& bin_path,
                        bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    err.clear();
    loaded_ = false;
    model_name_.clear();
    backend_label_.clear();
    prepare_metadata(kind, target_size);

    const bool ok = impl_->load_with_backend(
        {model_name_, use_vulkan, cpu_threads},
        [&](std::string& attempt_err) {
            return load_ncnn_net_files(impl_->net, param_path, bin_path, "face detector", attempt_err);
        },
        [&]() { return probe_inference(); },
        err);
    if (!ok) {
        model_name_.clear();
        return false;
    }

    loaded_ = true;
    backend_label_ = format_ncnn_backend_label(model_name_, impl_->net);
    return true;
}

bool FaceDetector::load_from_memory(FaceModelKind kind, const EmbeddedModelData& model,
                                    bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    err.clear();
    loaded_ = false;
    model_name_.clear();
    backend_label_.clear();
    prepare_metadata(kind, target_size);

    if (!validate_ncnn_embedded_model(model, "face detector", err)) {
        impl_->net.clear();
        model_name_.clear();
        return false;
    }

    const bool ok = impl_->load_with_backend(
        {model_name_, use_vulkan, cpu_threads},
        [&](std::string& attempt_err) {
            return load_ncnn_net_memory(impl_->net,
                                        reinterpret_cast<const char*>(model.param_data), model.param_size,
                                        model.bin_data, model.bin_size, model_name_.c_str(), attempt_err);
        },
        [&]() { return probe_inference(); },
        err);
    if (!ok) {
        model_name_.clear();
        return false;
    }

    loaded_ = true;
    backend_label_ = format_ncnn_backend_label(model_name_, impl_->net);
    return true;
}

bool FaceDetector::load_from_memory(FaceModelKind kind, const char* param_mem,
                                    const unsigned char* bin_mem, size_t bin_size,
                                    bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    err.clear();
    loaded_ = false;
    model_name_.clear();
    backend_label_.clear();

    size_t param_len = 0;
    if (!validate_ncnn_memory_buffers(param_mem, bin_mem, bin_size, param_len, "face detector", err)) {
        impl_->net.clear();
        return false;
    }

    const EmbeddedModelData model{
        nullptr,
        reinterpret_cast<const unsigned char*>(param_mem),
        param_len,
        bin_mem,
        bin_size,
    };
    return load_from_memory(kind, model, use_vulkan, cpu_threads, err, target_size);
}

std::vector<FaceBox> FaceDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                              float conf_thres, float nms_thres) const {
    if (!loaded_ || !rgb || width <= 0 || height <= 0 ||
        !std::isfinite(conf_thres) || !std::isfinite(nms_thres)) {
        return {};
    }
    if (kind_ == FaceModelKind::RetinaFace320) {
        return detect_retinaface(rgb, width, height, conf_thres, nms_thres);
    }
    return detect_scrfd(rgb, width, height, conf_thres, nms_thres);
}

std::vector<FaceBox> FaceDetector::detect_scrfd(const uint8_t* rgb, int width, int height,
                                                float conf_thres, float nms_thres) const {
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
    ncnn::Mat in_pad = ncnn_pad_constant(
        in, hpad / 2, hpad - hpad / 2, wpad / 2, wpad - wpad / 2, 0.0f, impl_->net);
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
                                                     float conf_thres, float nms_thres) const {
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

    ncnn::Mat in = ncnn_pad_constant(
        resized, pad_y, pad_bottom, pad_x, pad_right, 114.0f, impl_->net);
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

    if (ncnn_flat_fp32_elements(loc) == 0 || ncnn_flat_fp32_elements(conf) == 0 ||
        loc.w < 4 || conf.w < 2) {
        return {};
    }

    const bool has_lm = (ncnn_flat_fp32_elements(landms) > 0 && landms.w >= 10);
    std::vector<FaceBox> candidates;
    const int n_priors = static_cast<int>(impl_->retina_priors.size());
    const int rows = std::min({n_priors, conf.h, loc.h});
    for (int i = 0; i < rows; ++i) {
        const float score = conf.row(i)[1];
        if (!std::isfinite(score) || !(score >= conf_thres)) continue;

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
