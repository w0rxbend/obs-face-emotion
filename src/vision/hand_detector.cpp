#include "vision/hand_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include "net.h"

namespace ofe {

namespace {

constexpr int kPalmSize = 192;
constexpr int kHandSize = 224;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kNorm255[3] = {1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f};

struct Anchor {
    float cx;
    float cy;
};

struct PalmRegion {
    float score = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    std::array<std::pair<float, float>, 7> kps{};
};

std::vector<Anchor> build_palm_anchors() {
    // MediaPipe BlazePalm SSD anchors: 192x192, strides {8, 16, 16, 16}, 2 anchors per layer -> 2016 total
    std::vector<Anchor> anchors;
    anchors.reserve(2016);

    const std::pair<int, int> groups[2] = {
        {8, 2},   // 24x24 * 2 = 1152
        {16, 6},  // 12x12 * 6 = 864
    };
    for (const auto& [stride, count] : groups) {
        const int fm = (kPalmSize + stride - 1) / stride;
        for (int y = 0; y < fm; ++y) {
            const float cy = (static_cast<float>(y) + 0.5f) / static_cast<float>(fm);
            for (int x = 0; x < fm; ++x) {
                const float cx = (static_cast<float>(x) + 0.5f) / static_cast<float>(fm);
                for (int k = 0; k < count; ++k) {
                    anchors.push_back({cx, cy});
                }
            }
        }
    }
    return anchors;
}

inline float sigmoid(float x) {
    if (x >= 0.0f) {
        const float z = std::exp(-x);
        return 1.0f / (1.0f + z);
    }
    const float z = std::exp(x);
    return z / (1.0f + z);
}

bool is_flat_fp32_finite(const ncnn::Mat& m, size_t min_elems) {
    const size_t elems = ncnn_flat_fp32_elements(m);
    if (elems < min_elems) {
        return false;
    }
    const float* p = static_cast<const float*>(m.data);
    for (size_t i = 0; i < elems; ++i) {
        if (!std::isfinite(p[i])) {
            return false;
        }
    }
    return true;
}

float region_iou(const PalmRegion& a, const PalmRegion& b) {
    const double xx1 = std::max(static_cast<double>(a.x1), static_cast<double>(b.x1));
    const double yy1 = std::max(static_cast<double>(a.y1), static_cast<double>(b.y1));
    const double xx2 = std::min(static_cast<double>(a.x2), static_cast<double>(b.x2));
    const double yy2 = std::min(static_cast<double>(a.y2), static_cast<double>(b.y2));
    const double w = xx2 - xx1;
    const double h = yy2 - yy1;
    if (!(w > 0.0) || !(h > 0.0)) {
        return 0.0f;
    }
    const double inter = w * h;
    const double area_a = std::max(0.0, static_cast<double>(a.x2) - static_cast<double>(a.x1)) *
                          std::max(0.0, static_cast<double>(a.y2) - static_cast<double>(a.y1));
    const double area_b = std::max(0.0, static_cast<double>(b.x2) - static_cast<double>(b.x1)) *
                          std::max(0.0, static_cast<double>(b.y2) - static_cast<double>(b.y1));
    const double denom = area_a + area_b - inter;
    if (!std::isfinite(inter) || !std::isfinite(denom) || !(denom > 0.0)) {
        return 0.0f;
    }
    return static_cast<float>(inter / denom);
}

float normalize_radians(float angle) {
    return angle - kTwoPi * std::floor((angle + kPi) / kTwoPi);
}

// Pure C++ bilinear affine warp from oriented quad (p0=TL, p1=TR, p3=BL) directly into
// a normalized planar float32 ncnn::Mat(dst_w, dst_h, 3) with pixel values in [0, 1].
ncnn::Mat warp_quad_rgb_to_planar_f32(const uint8_t* src, int src_w, int src_h,
                                      float p0x, float p0y,
                                      float ux, float uy,
                                      float vx, float vy,
                                      int dst_w, int dst_h) {
    if (dst_w <= 0 || dst_h <= 0) return {};
    ncnn::Mat dst(dst_w, dst_h, 3);
    if (dst.empty()) return {};

    if (!src || src_w < 2 || src_h < 2 ||
        src_w > std::numeric_limits<int>::max() / 3 ||
        !std::isfinite(p0x) || !std::isfinite(p0y) ||
        !std::isfinite(ux) || !std::isfinite(uy) ||
        !std::isfinite(vx) || !std::isfinite(vy)) {
        dst.fill(0.0f);
        return dst;
    }

    const size_t src_stride = static_cast<size_t>(src_w) * 3;
    const float max_x = static_cast<float>(src_w - 1);
    const float max_y = static_cast<float>(src_h - 1);
    constexpr float kInv255 = 1.0f / 255.0f;

    float* ch_r = dst.channel(0);
    float* ch_g = dst.channel(1);
    float* ch_b = dst.channel(2);

    for (int dy = 0; dy < dst_h; ++dy) {
        const float row_x = p0x + static_cast<float>(dy) * vx;
        const float row_y = p0y + static_cast<float>(dy) * vy;
        float* row_r = ch_r + static_cast<size_t>(dy) * static_cast<size_t>(dst_w);
        float* row_g = ch_g + static_cast<size_t>(dy) * static_cast<size_t>(dst_w);
        float* row_b = ch_b + static_cast<size_t>(dy) * static_cast<size_t>(dst_w);

        for (int dx = 0; dx < dst_w; ++dx) {
            const float sx = row_x + static_cast<float>(dx) * ux;
            const float sy = row_y + static_cast<float>(dx) * uy;
            // NaN-safe inverted bounds check: NaN fails >= / <= so !(...) is true and zeros the pixel.
            if (!(sx >= 0.0f && sy >= 0.0f && sx <= max_x && sy <= max_y)) {
                row_r[dx] = 0.0f;
                row_g[dx] = 0.0f;
                row_b[dx] = 0.0f;
            } else {
                const int x0 = std::clamp(static_cast<int>(sx), 0, src_w - 2);
                const int y0 = std::clamp(static_cast<int>(sy), 0, src_h - 2);
                const float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);
                const float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);
                const float ifx = 1.0f - fx;
                const float ify = 1.0f - fy;

                const float ify_s = ify * kInv255;
                const float fy_s = fy * kInv255;
                const float w00 = ifx * ify_s;
                const float w10 = fx * ify_s;
                const float w01 = ifx * fy_s;
                const float w11 = fx * fy_s;

                const uint8_t* r0 = src + static_cast<size_t>(y0) * src_stride + static_cast<size_t>(x0) * 3;
                const uint8_t* r1 = r0 + src_stride;

                row_r[dx] = r0[0] * w00 + r0[3] * w10 + r1[0] * w01 + r1[3] * w11;
                row_g[dx] = r0[1] * w00 + r0[4] * w10 + r1[1] * w01 + r1[4] * w11;
                row_b[dx] = r0[2] * w00 + r0[5] * w10 + r1[2] * w01 + r1[5] * w11;
            }
        }
    }
    return dst;
}

} // namespace

struct HandDetector::Impl {
    ncnn::Net palm_net;
    ncnn::Net hand_net;
    std::vector<Anchor> anchors;
};

HandDetector::HandDetector() : impl_(std::make_unique<Impl>()) {
    impl_->anchors = build_palm_anchors();
}

HandDetector::~HandDetector() = default;

bool HandDetector::probe_inference() const {
    ncnn::Mat palm_in(kPalmSize, kPalmSize, 3);
    if (palm_in.empty()) return false;
    palm_in.fill(0.0f);

    ncnn::Mat cls, reg;
    const NcnnOutputSlot palm_slots[2] = {
        {"cls", &cls, true},
        {"reg", &reg, true},
    };
    if (!extract_ncnn_outputs(impl_->palm_net, "input", palm_in, palm_slots, 2)) {
        return false;
    }
    if (!is_flat_fp32_finite(cls, 1) || !is_flat_fp32_finite(reg, 18)) {
        return false;
    }

    ncnn::Mat hand_in(kHandSize, kHandSize, 3);
    if (hand_in.empty()) return false;
    hand_in.fill(0.0f);

    ncnn::Mat pts, sc;
    const NcnnOutputSlot hand_slots[2] = {
        {"points", &pts, true},
        {"score", &sc, false},
    };
    if (!extract_ncnn_outputs(impl_->hand_net, "input", hand_in, hand_slots, 2)) {
        return false;
    }
    if (!is_flat_fp32_finite(pts, 63)) {
        return false;
    }
    if (!sc.empty() && !is_flat_fp32_finite(sc, 1)) {
        return false;
    }
    return true;
}

void HandDetector::warmup() const {
    // probe_inference() already ran one pass on both nets inside load_ncnn_with_fallback().
    // Extra warmup passes are only needed when Vulkan compute is active to settle pipelines.
    if (!impl_->palm_net.opt.use_vulkan_compute && !impl_->hand_net.opt.use_vulkan_compute) {
        return;
    }
    (void)probe_inference();
}

bool HandDetector::load_with_backend(bool use_vulkan, int cpu_threads,
                                     const std::function<bool(std::string&)>& load_nets,
                                     std::string& err) {
    err.clear();
    loaded_ = false;
    backend_label_.clear();

    auto clear_all = [&]() {
        impl_->palm_net.clear();
        impl_->hand_net.clear();
    };

    const bool ok = load_ncnn_with_fallback(
        use_vulkan, cpu_threads,
        [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
            apply_ncnn_options(impl_->palm_net, cfg);
            apply_ncnn_options(impl_->hand_net, cfg);
            if (!load_nets(attempt_err)) {
                return false;
            }
            if (!probe_inference()) {
                attempt_err = "Hand detector inference probe failed";
                return false;
            }
            return true;
        },
        clear_all,
        err);

    if (!ok) {
        loaded_ = false;
        backend_label_.clear();
        return false;
    }

    loaded_ = true;
    backend_label_ = format_ncnn_backend_label("MediaPipe Hands", impl_->palm_net);
    warmup();
    return true;
}

bool HandDetector::load(const std::string& palm_param, const std::string& palm_bin,
                        const std::string& hand_param, const std::string& hand_bin,
                        bool use_vulkan, int cpu_threads, std::string& err) {
    return load_with_backend(
        use_vulkan, cpu_threads,
        [&](std::string& attempt_err) {
            if (!load_ncnn_net_files(impl_->palm_net, palm_param, palm_bin, "palm", attempt_err)) {
                return false;
            }
            return load_ncnn_net_files(impl_->hand_net, hand_param, hand_bin, "hand landmark", attempt_err);
        },
        err);
}

bool HandDetector::load_from_memory(const EmbeddedModelData& palm_model,
                                    const EmbeddedModelData& hand_model,
                                    bool use_vulkan, int cpu_threads, std::string& err) {
    err.clear();
    loaded_ = false;
    backend_label_.clear();

    if (!validate_ncnn_embedded_model(palm_model, "palm", err) ||
        !validate_ncnn_embedded_model(hand_model, "hand landmark", err)) {
        impl_->palm_net.clear();
        impl_->hand_net.clear();
        return false;
    }

    return load_with_backend(
        use_vulkan, cpu_threads,
        [&](std::string& attempt_err) {
            if (!load_ncnn_net_memory(impl_->palm_net,
                                      reinterpret_cast<const char*>(palm_model.param_data), palm_model.param_size,
                                      palm_model.bin_data, palm_model.bin_size, "palm", attempt_err)) {
                return false;
            }
            return load_ncnn_net_memory(impl_->hand_net,
                                        reinterpret_cast<const char*>(hand_model.param_data), hand_model.param_size,
                                        hand_model.bin_data, hand_model.bin_size, "hand landmark", attempt_err);
        },
        err);
}

bool HandDetector::load_from_memory(const char* palm_param_mem, const unsigned char* palm_bin_mem, size_t palm_bin_size,
                                    const char* hand_param_mem, const unsigned char* hand_bin_mem, size_t hand_bin_size,
                                    bool use_vulkan, int cpu_threads, std::string& err) {
    err.clear();
    loaded_ = false;
    backend_label_.clear();

    size_t palm_param_len = 0;
    size_t hand_param_len = 0;
    if (!validate_ncnn_memory_buffers(palm_param_mem, palm_bin_mem, palm_bin_size, palm_param_len, "palm", err) ||
        !validate_ncnn_memory_buffers(hand_param_mem, hand_bin_mem, hand_bin_size, hand_param_len, "hand landmark", err)) {
        impl_->palm_net.clear();
        impl_->hand_net.clear();
        return false;
    }

    const EmbeddedModelData palm_model{
        nullptr,
        reinterpret_cast<const unsigned char*>(palm_param_mem),
        palm_param_len,
        palm_bin_mem,
        palm_bin_size,
    };
    const EmbeddedModelData hand_model{
        nullptr,
        reinterpret_cast<const unsigned char*>(hand_param_mem),
        hand_param_len,
        hand_bin_mem,
        hand_bin_size,
    };
    return load_from_memory(palm_model, hand_model, use_vulkan, cpu_threads, err);
}

std::vector<HandLandmarks> HandDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                                    float palm_thres, int max_hands) const {
    std::vector<HandLandmarks> results;
    if (!loaded_ || !rgb || width < 2 || height < 2 || max_hands <= 0 ||
        !std::isfinite(palm_thres)) {
        return results;
    }

    int w = width;
    int h = height;
    float scale = 1.0f;
    if (w > h) {
        scale = static_cast<float>(kPalmSize) / static_cast<float>(w);
        w = kPalmSize;
        h = std::max(1, static_cast<int>(h * scale));
    } else {
        scale = static_cast<float>(kPalmSize) / static_cast<float>(h);
        h = kPalmSize;
        w = std::max(1, static_cast<int>(w * scale));
    }

    ncnn::Mat in = ncnn_from_pixels_resize_c3(rgb, ncnn::Mat::PIXEL_RGB, width, height, w, h);
    if (in.empty()) return results;
    const int wpad = kPalmSize - w;
    const int hpad = kPalmSize - h;
    ncnn::Mat in_pad = ncnn_pad_constant(
        in, hpad / 2, hpad - hpad / 2, wpad / 2, wpad - wpad / 2, 0.0f, impl_->palm_net);
    if (in_pad.empty()) return results;
    in_pad.substract_mean_normalize(nullptr, kNorm255);

    ncnn::Mat cls, reg;
    const NcnnOutputSlot palm_slots[2] = {
        {"cls", &cls, true},
        {"reg", &reg, true},
    };
    if (!extract_ncnn_outputs(impl_->palm_net, "input", in_pad, palm_slots, 2)) {
        return results;
    }

    const size_t cls_elems = ncnn_flat_fp32_elements(cls);
    const size_t reg_elems = ncnn_flat_fp32_elements(reg);
    if (cls_elems == 0 || reg_elems < 18) {
        return results;
    }

    const size_t num_anchors = std::min({impl_->anchors.size(), cls_elems, reg_elems / 18});
    const float* scores_ptr = static_cast<const float*>(cls.data);
    const float* bboxes_ptr = static_cast<const float*>(reg.data);

    std::vector<PalmRegion> candidates;
    for (size_t i = 0; i < num_anchors; ++i) {
        const float raw_score = scores_ptr[i];
        if (!std::isfinite(raw_score)) continue;
        const float score = sigmoid(raw_score);
        if (!std::isfinite(score) || !(score >= palm_thres)) continue;

        const float* p = bboxes_ptr + i * 18;
        bool reg_finite = true;
        for (int k = 0; k < 18; ++k) {
            if (!std::isfinite(p[k])) {
                reg_finite = false;
                break;
            }
        }
        if (!reg_finite) continue;

        const Anchor& anc = impl_->anchors[i];
        const float cx = p[0] / kPalmSize + anc.cx;
        const float cy = p[1] / kPalmSize + anc.cy;
        const float bw = p[2] / kPalmSize;
        const float bh = p[3] / kPalmSize;
        if (!std::isfinite(cx) || !std::isfinite(cy) ||
            !std::isfinite(bw) || !std::isfinite(bh) ||
            bw <= 0.0f || bh <= 0.0f) {
            continue;
        }

        PalmRegion r{};
        r.score = score;
        r.x1 = cx - bw * 0.5f;
        r.y1 = cy - bh * 0.5f;
        r.x2 = cx + bw * 0.5f;
        r.y2 = cy + bh * 0.5f;
        bool kps_finite = std::isfinite(r.x1) && std::isfinite(r.y1) &&
                          std::isfinite(r.x2) && std::isfinite(r.y2);
        for (int j = 0; j < 7 && kps_finite; ++j) {
            const float lx = (p[4 + 2 * j] + anc.cx * kPalmSize) / kPalmSize;
            const float ly = (p[4 + 2 * j + 1] + anc.cy * kPalmSize) / kPalmSize;
            if (!std::isfinite(lx) || !std::isfinite(ly)) {
                kps_finite = false;
                break;
            }
            r.kps[j] = {lx, ly};
        }
        if (kps_finite) {
            candidates.push_back(r);
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const PalmRegion& a, const PalmRegion& b) { return a.score > b.score; });

    std::vector<PalmRegion> kept;
    for (const auto& c : candidates) {
        bool suppressed = false;
        for (const auto& k : kept) {
            if (region_iou(c, k) >= 0.45f) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            kept.push_back(c);
            if (static_cast<int>(kept.size()) >= max_hands) break;
        }
    }

    const float pad_x = static_cast<float>(wpad / 2);
    const float pad_y = static_cast<float>(hpad / 2);

    for (const auto& reg_box : kept) {
        // Compute hand rotation from wrist (kp 0) to middle MCP (kp 2)
        const float kx0 = reg_box.kps[0].first;
        const float ky0 = reg_box.kps[0].second;
        const float kx1 = reg_box.kps[2].first;
        const float ky1 = reg_box.kps[2].second;
        const float rotation = normalize_radians(kPi * 0.5f - std::atan2(-(ky1 - ky0), kx1 - kx0));
        if (!std::isfinite(rotation)) continue;
        const float cos_r = std::cos(rotation);
        const float sin_r = std::sin(rotation);

        const float bw = reg_box.x2 - reg_box.x1;
        const float bh = reg_box.y2 - reg_box.y1;
        const float palm_cx = reg_box.x1 + bw * 0.5f;
        const float palm_cy = reg_box.y1 + bh * 0.5f;

        // Shift ROI center along palm orientation (-0.5 * h) and expand 2.6x to cover all fingers
        const float shift_y = -0.5f * bh;
        const float hand_cx = palm_cx - shift_y * sin_r;
        const float hand_cy = palm_cy + shift_y * cos_r;
        const float hand_side = std::max(bw, bh) * 2.6f;
        if (!std::isfinite(hand_cx) || !std::isfinite(hand_cy) ||
            !std::isfinite(hand_side) || hand_side <= 1e-4f) {
            continue;
        }
        const float half = hand_side * 0.5f;

        // Oriented ROI corners in normalized 192x192 space -> original pixel space
        auto to_src_px = [&](float lx, float ly) -> std::pair<float, float> {
            const float rx = lx * cos_r - ly * sin_r + hand_cx;
            const float ry = lx * sin_r + ly * cos_r + hand_cy;
            return {
                (rx * kPalmSize - pad_x) / scale,
                (ry * kPalmSize - pad_y) / scale,
            };
        };

        const auto [p0x, p0y] = to_src_px(-half, -half); // top-left
        const auto [p1x, p1y] = to_src_px(+half, -half); // top-right
        const auto [p2x, p2y] = to_src_px(+half, +half); // bottom-right
        const auto [p3x, p3y] = to_src_px(-half, +half); // bottom-left

        const float ux = (p1x - p0x) / static_cast<float>(kHandSize);
        const float uy = (p1y - p0y) / static_cast<float>(kHandSize);
        const float vx = (p3x - p0x) / static_cast<float>(kHandSize);
        const float vy = (p3y - p0y) / static_cast<float>(kHandSize);
        if (!std::isfinite(p0x) || !std::isfinite(p0y) ||
            !std::isfinite(p1x) || !std::isfinite(p1y) ||
            !std::isfinite(p2x) || !std::isfinite(p2y) ||
            !std::isfinite(p3x) || !std::isfinite(p3y) ||
            !std::isfinite(ux) || !std::isfinite(uy) ||
            !std::isfinite(vx) || !std::isfinite(vy)) {
            continue;
        }

        const float quad_min_x = std::min({p0x, p1x, p2x, p3x});
        const float quad_max_x = std::max({p0x, p1x, p2x, p3x});
        const float quad_min_y = std::min({p0y, p1y, p2y, p3y});
        const float quad_max_y = std::max({p0y, p1y, p2y, p3y});
        const float img_max_x = static_cast<float>(width - 1);
        const float img_max_y = static_cast<float>(height - 1);
        if (quad_max_x < 0.0f || quad_min_x > img_max_x ||
            quad_max_y < 0.0f || quad_min_y > img_max_y) {
            continue;
        }

        ncnn::Mat hand_in = warp_quad_rgb_to_planar_f32(
            rgb, width, height, p0x, p0y, ux, uy, vx, vy, kHandSize, kHandSize);
        if (hand_in.empty()) continue;

        ncnn::Mat pts, sc;
        const NcnnOutputSlot hand_slots[2] = {
            {"points", &pts, true},
            {"score", &sc, false},
        };
        if (!extract_ncnn_outputs(impl_->hand_net, "input", hand_in, hand_slots, 2)) {
            continue;
        }
        if (ncnn_flat_fp32_elements(pts) < 63) continue;

        const float* pdata = static_cast<const float*>(pts.data);
        float lm_score = 1.0f;
        if (ncnn_flat_fp32_elements(sc) >= 1) {
            lm_score = static_cast<const float*>(sc.data)[0];
            if (!std::isfinite(lm_score)) continue;
        }

        HandLandmarks hl{};
        hl.palm_score = reg_box.score;
        hl.landmark_score = lm_score;
        float min_x = std::numeric_limits<float>::infinity();
        float min_y = std::numeric_limits<float>::infinity();
        float max_x = -std::numeric_limits<float>::infinity();
        float max_y = -std::numeric_limits<float>::infinity();
        bool landmarks_finite = true;
        for (int i = 0; i < 21; ++i) {
            const float lx = pdata[i * 3 + 0];
            const float ly = pdata[i * 3 + 1];
            const float lz = pdata[i * 3 + 2];
            if (!std::isfinite(lx) || !std::isfinite(ly) || !std::isfinite(lz)) {
                landmarks_finite = false;
                break;
            }
            const float ox = p0x + lx * ux + ly * vx;
            const float oy = p0y + lx * uy + ly * vy;
            if (!std::isfinite(ox) || !std::isfinite(oy)) {
                landmarks_finite = false;
                break;
            }
            hl.points[i] = {ox, oy, lz};
            min_x = std::min(min_x, ox);
            min_y = std::min(min_y, oy);
            max_x = std::max(max_x, ox);
            max_y = std::max(max_y, oy);
        }
        if (!landmarks_finite) continue;

        hl.cx = 0.5f * (min_x + max_x);
        hl.cy = 0.5f * (min_y + max_y);
        hl.size = std::max(max_x - min_x, max_y - min_y);
        if (!std::isfinite(hl.cx) || !std::isfinite(hl.cy) || !std::isfinite(hl.size)) continue;

        const float min_hand_px = std::max(48.0f, static_cast<float>(std::min(width, height)) * 0.10f);
        if (hl.size >= min_hand_px) {
            results.push_back(hl);
        }
    }

    return results;
}

} // namespace ofe
