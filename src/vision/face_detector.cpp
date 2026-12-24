#include "vision/face_detector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "datareader.h"
#include "gpu.h"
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
    const int w = score_blob.w;
    const int h = score_blob.h;
    const bool has_kps = !kps_blob.empty() && kps_blob.c >= 20;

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
                if (prob >= prob_thres) {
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
                    proposals.push_back(box);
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
    const float area_a = (a.x2 - a.x1 + 1.0f) * (a.y2 - a.y1 + 1.0f);
    const float area_b = (b.x2 - b.x1 + 1.0f) * (b.y2 - b.y1 + 1.0f);
    return inter / std::max(1e-6f, area_a + area_b - inter);
}

std::vector<FaceBox> nms(std::vector<FaceBox>& candidates, float nms_thres) {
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

void FaceDetector::configure_net(FaceModelKind kind, bool use_vulkan, int cpu_threads, int target_size) {
    kind_ = kind;
    scrfd_target_size_ = std::clamp((target_size + 16) / 32 * 32, 256, 960);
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

    bool vk_active = false;
#if NCNN_VULKAN
    if (use_vulkan && ncnn::get_gpu_count() > 0) {
        vk_active = true;
        backend_label_ = model_name_ + " (Vulkan GPU: " + ncnn::get_gpu_info(0).device_name() + ")";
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

void FaceDetector::warmup() {
    // Warmup Vulkan pipelines / caches at realistic 16:9 size
    const int warm_w = (kind_ == FaceModelKind::RetinaFace320) ? 320 : scrfd_target_size_;
    const int warm_h = (kind_ == FaceModelKind::RetinaFace320) ? 320 : ((scrfd_target_size_ * 9 / 16 + 31) / 32 * 32);
    std::vector<uint8_t> dummy(static_cast<size_t>(warm_w) * warm_h * 3, 0);
    for (int i = 0; i < 3; ++i) {
        detect_rgb(dummy.data(), warm_w, warm_h, 0.9f, 0.4f);
    }
}

bool FaceDetector::load(FaceModelKind kind, const std::string& param_path, const std::string& bin_path,
                        bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    configure_net(kind, use_vulkan, cpu_threads, target_size);

    if (impl_->net.load_param(param_path.c_str()) != 0) {
        err = "Failed to load face detector param: " + param_path;
        return false;
    }
    if (impl_->net.load_model(bin_path.c_str()) != 0) {
        err = "Failed to load face detector bin: " + bin_path;
        return false;
    }

    warmup();
    return true;
}

bool FaceDetector::load_from_memory(FaceModelKind kind, const char* param_mem,
                                    const unsigned char* bin_mem, size_t bin_size,
                                    bool use_vulkan, int cpu_threads, std::string& err, int target_size) {
    if (!param_mem || !bin_mem || bin_size == 0) {
        err = "Invalid embedded face detector memory buffer";
        return false;
    }
    configure_net(kind, use_vulkan, cpu_threads, target_size);

    if (impl_->net.load_param_mem(param_mem) != 0) {
        err = "Failed to load embedded face detector param: " + model_name_;
        return false;
    }
    const unsigned char* cursor = bin_mem;
    ncnn::DataReaderFromMemory dr(cursor, bin_size);
    if (impl_->net.load_model(dr) != 0 || cursor == bin_mem) {
        err = "Failed to load embedded face detector weights: " + model_name_;
        return false;
    }

    warmup();
    return true;
}

std::vector<FaceBox> FaceDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                              float conf_thres, float nms_thres) {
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

    ncnn::Mat in = ncnn::Mat::from_pixels_resize(rgb, ncnn::Mat::PIXEL_RGB, width, height, w, h);

    const int wpad = (w + 31) / 32 * 32 - w;
    const int hpad = (h + 31) / 32 * 32 - h;
    ncnn::Mat in_pad;
    ncnn::copy_make_border(in, in_pad, hpad / 2, hpad - hpad / 2,
                           wpad / 2, wpad - wpad / 2, ncnn::BORDER_CONSTANT, 0.0f);
    in_pad.substract_mean_normalize(kScrfdMeanRGB, kScrfdNormRGB);

    ncnn::Extractor ex = impl_->net.create_extractor();
    ex.input("input.1", in_pad);

    std::vector<FaceBox> proposals;
    proposals.reserve(64);

    {
        ncnn::Mat s, b, k;
        ex.extract("score_8", s);
        ex.extract("bbox_8", b);
        ex.extract("kps_8", k);
        decode_scrfd_stride(impl_->scrfd_anchors8, 8, s, b, k, conf_thres, proposals);
    }
    {
        ncnn::Mat s, b, k;
        ex.extract("score_16", s);
        ex.extract("bbox_16", b);
        ex.extract("kps_16", k);
        decode_scrfd_stride(impl_->scrfd_anchors16, 16, s, b, k, conf_thres, proposals);
    }
    {
        ncnn::Mat s, b, k;
        ex.extract("score_32", s);
        ex.extract("bbox_32", b);
        ex.extract("kps_32", k);
        decode_scrfd_stride(impl_->scrfd_anchors32, 32, s, b, k, conf_thres, proposals);
    }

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
    const int new_w = std::max(1, static_cast<int>(width * ar));
    const int new_h = std::max(1, static_cast<int>(height * ar));
    const int pad_x = (kRetinaW - new_w) / 2;
    const int pad_y = (kRetinaH - new_h) / 2;
    const int pad_right = kRetinaW - new_w - pad_x;
    const int pad_bottom = kRetinaH - new_h - pad_y;

    ncnn::Mat resized = ncnn::Mat::from_pixels_resize(
        rgb, ncnn::Mat::PIXEL_RGB2BGR, width, height, new_w, new_h);
    ncnn::Mat in;
    ncnn::copy_make_border(resized, in, pad_y, pad_bottom, pad_x, pad_right,
                           ncnn::BORDER_CONSTANT, 114.0f);
    in.substract_mean_normalize(kRetinaMeanBGR, nullptr);

    ncnn::Extractor ex = impl_->net.create_extractor();
    ex.input("in0", in);
    ncnn::Mat loc, conf, landms;
    ex.extract("out0", loc);
    ex.extract("out1", conf);
    ex.extract("out2", landms);

    const bool has_lm = (!landms.empty() && landms.w >= 10);
    std::vector<FaceBox> candidates;
    const int n_priors = static_cast<int>(impl_->retina_priors.size());
    const int rows = std::min(n_priors, conf.h);
    for (int i = 0; i < rows; ++i) {
        const float score = conf.row(i)[1];
        if (score < conf_thres) continue;

        const float* l = loc.row(i);
        const Prior& p = impl_->retina_priors[i];
        const float cx = p.cx + l[0] * kRetinaVar0 * p.sx;
        const float cy = p.cy + l[1] * kRetinaVar0 * p.sy;
        const float bw = p.sx * std::exp(l[2] * kRetinaVar1);
        const float bh = p.sy * std::exp(l[3] * kRetinaVar1);

        FaceBox box{};
        box.x1 = std::clamp(((cx - bw * 0.5f) * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
        box.y1 = std::clamp(((cy - bh * 0.5f) * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
        box.x2 = std::clamp(((cx + bw * 0.5f) * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
        box.y2 = std::clamp(((cy + bh * 0.5f) * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
        box.score = score;

        if (has_lm && i < landms.h) {
            const float* m = landms.row(i);
            box.has_landmarks = true;
            for (int k = 0; k < 5; ++k) {
                const float lx = p.cx + m[k * 2] * kRetinaVar0 * p.sx;
                const float ly = p.cy + m[k * 2 + 1] * kRetinaVar0 * p.sy;
                box.landmarks[k].x = std::clamp((lx * kRetinaW - pad_x) / ar, 0.0f, static_cast<float>(width));
                box.landmarks[k].y = std::clamp((ly * kRetinaH - pad_y) / ar, 0.0f, static_cast<float>(height));
            }
        }

        if (box.x2 - box.x1 >= 8.0f && box.y2 - box.y1 >= 8.0f) {
            candidates.push_back(box);
        }
    }

    return nms(candidates, nms_thres);
}

} // namespace ofe
