#include "vision/hand_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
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

float region_iou(const PalmRegion& a, const PalmRegion& b) {
    const float xx1 = std::max(a.x1, b.x1);
    const float yy1 = std::max(a.y1, b.y1);
    const float xx2 = std::min(a.x2, b.x2);
    const float yy2 = std::min(a.y2, b.y2);
    const float inter = std::max(0.0f, xx2 - xx1) * std::max(0.0f, yy2 - yy1);
    const float area_a = std::max(0.0f, a.x2 - a.x1) * std::max(0.0f, a.y2 - a.y1);
    const float area_b = std::max(0.0f, b.x2 - b.x1) * std::max(0.0f, b.y2 - b.y1);
    return inter / std::max(1e-6f, area_a + area_b - inter);
}

float normalize_radians(float angle) {
    return angle - kTwoPi * std::floor((angle + kPi) / kTwoPi);
}

// Pure C++ bilinear affine warp from oriented quad (p0=TL, p1=TR, p3=BL) into dst_w x dst_h RGB24.
void warp_quad_rgb(const uint8_t* src, int src_w, int src_h,
                   float p0x, float p0y,
                   float ux, float uy,
                   float vx, float vy,
                   uint8_t* dst, int dst_w, int dst_h) {
    if (!dst || dst_w <= 0 || dst_h <= 0) return;
    if (!src || src_w < 2 || src_h < 2 ||
        !std::isfinite(p0x) || !std::isfinite(p0y) ||
        !std::isfinite(ux) || !std::isfinite(uy) ||
        !std::isfinite(vx) || !std::isfinite(vy)) {
        std::memset(dst, 0, static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 3);
        return;
    }

    const size_t src_stride = static_cast<size_t>(src_w) * 3;
    const float max_x = static_cast<float>(src_w - 1);
    const float max_y = static_cast<float>(src_h - 1);

    for (int dy = 0; dy < dst_h; ++dy) {
        const float row_x = p0x + static_cast<float>(dy) * vx;
        const float row_y = p0y + static_cast<float>(dy) * vy;
        uint8_t* out = dst + static_cast<size_t>(dy) * static_cast<size_t>(dst_w) * 3;

        for (int dx = 0; dx < dst_w; ++dx) {
            const float sx = row_x + static_cast<float>(dx) * ux;
            const float sy = row_y + static_cast<float>(dx) * uy;
            // NaN-safe inverted bounds check: NaN fails >= / < so !(...) is true and zeros the pixel.
            if (!(sx >= 0.0f && sy >= 0.0f && sx < max_x && sy < max_y)) {
                out[0] = 0;
                out[1] = 0;
                out[2] = 0;
            } else {
                const int x0 = static_cast<int>(sx);
                const int y0 = static_cast<int>(sy);
                const int fx = std::clamp(static_cast<int>((sx - static_cast<float>(x0)) * 256.0f + 0.5f), 0, 256);
                const int fy = std::clamp(static_cast<int>((sy - static_cast<float>(y0)) * 256.0f + 0.5f), 0, 256);
                const int ifx = 256 - fx;
                const int ify = 256 - fy;

                const int w00 = ifx * ify;
                const int w10 = fx * ify;
                const int w01 = ifx * fy;
                const int w11 = fx * fy;

                const uint8_t* r0 = src + static_cast<size_t>(y0) * src_stride + static_cast<size_t>(x0) * 3;
                const uint8_t* r1 = r0 + src_stride;

                out[0] = static_cast<uint8_t>((r0[0] * w00 + r0[3] * w10 + r1[0] * w01 + r1[3] * w11 + 32768) >> 16);
                out[1] = static_cast<uint8_t>((r0[1] * w00 + r0[4] * w10 + r1[1] * w01 + r1[4] * w11 + 32768) >> 16);
                out[2] = static_cast<uint8_t>((r0[2] * w00 + r0[5] * w10 + r1[2] * w01 + r1[5] * w11 + 32768) >> 16);
            }
            out += 3;
        }
    }
}

} // namespace

struct HandDetector::Impl {
    ncnn::Net palm_net;
    ncnn::Net hand_net;
    std::vector<Anchor> anchors;
    std::vector<uint8_t> crop_buf;
};

HandDetector::HandDetector() : impl_(std::make_unique<Impl>()) {
    impl_->anchors = build_palm_anchors();
    impl_->crop_buf.resize(static_cast<size_t>(kHandSize) * kHandSize * 3);
}

HandDetector::~HandDetector() = default;

void HandDetector::warmup() {
    std::vector<uint8_t> dummy(static_cast<size_t>(kHandSize) * kHandSize * 3, 0);
    for (int i = 0; i < 2; ++i) {
        detect_rgb(dummy.data(), kHandSize, kHandSize, 0.99f, 1);
    }

    // Also warm up hand_net directly so Vulkan pipelines compile even when dummy has no palms.
    ncnn::Mat hand_in = ncnn::Mat::from_pixels(
        dummy.data(), ncnn::Mat::PIXEL_RGB, kHandSize, kHandSize);
    if (!hand_in.empty()) {
        hand_in.substract_mean_normalize(nullptr, kNorm255);
        for (int i = 0; i < 2; ++i) {
            ncnn::Mat pts, sc;
            const NcnnOutputSlot hand_slots[2] = {
                {"points", &pts, true},
                {"score", &sc, false},
            };
            (void)extract_ncnn_outputs(impl_->hand_net, "input", hand_in, hand_slots, 2);
        }
    }
}

bool HandDetector::load(const std::string& palm_param, const std::string& palm_bin,
                        const std::string& hand_param, const std::string& hand_bin,
                        bool use_vulkan, int cpu_threads, std::string& err) {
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
            if (!load_ncnn_net_files(impl_->palm_net, palm_param, palm_bin, "palm", attempt_err)) {
                return false;
            }
            if (!load_ncnn_net_files(impl_->hand_net, hand_param, hand_bin, "hand landmark", attempt_err)) {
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

bool HandDetector::load_from_memory(const char* palm_param_mem, const unsigned char* palm_bin_mem, size_t palm_bin_size,
                                    const char* hand_param_mem, const unsigned char* hand_bin_mem, size_t hand_bin_size,
                                    bool use_vulkan, int cpu_threads, std::string& err) {
    loaded_ = false;
    backend_label_.clear();

    auto clear_all = [&]() {
        impl_->palm_net.clear();
        impl_->hand_net.clear();
    };

    size_t palm_param_len = 0;
    size_t hand_param_len = 0;
    if (!validate_ncnn_memory_buffers(palm_param_mem, palm_bin_mem, palm_bin_size, palm_param_len, "palm", err) ||
        !validate_ncnn_memory_buffers(hand_param_mem, hand_bin_mem, hand_bin_size, hand_param_len, "hand landmark", err)) {
        clear_all();
        return false;
    }

    const bool ok = load_ncnn_with_fallback(
        use_vulkan, cpu_threads,
        [&](const NcnnBackendConfig& cfg, std::string& attempt_err) {
            apply_ncnn_options(impl_->palm_net, cfg);
            apply_ncnn_options(impl_->hand_net, cfg);
            if (!load_ncnn_net_memory(impl_->palm_net, palm_param_mem, palm_param_len,
                                      palm_bin_mem, palm_bin_size, "palm", attempt_err)) {
                return false;
            }
            if (!load_ncnn_net_memory(impl_->hand_net, hand_param_mem, hand_param_len,
                                      hand_bin_mem, hand_bin_size, "hand landmark", attempt_err)) {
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

std::vector<HandLandmarks> HandDetector::detect_rgb(const uint8_t* rgb, int width, int height,
                                                    float palm_thres, int max_hands) {
    std::vector<HandLandmarks> results;
    if (!loaded_ || !rgb || width <= 0 || height <= 0 || max_hands <= 0) return results;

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
    ncnn::Mat in_pad;
    ncnn::copy_make_border(in, in_pad, hpad / 2, hpad - hpad / 2,
                           wpad / 2, wpad - wpad / 2, ncnn::BORDER_CONSTANT, 0.0f);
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

    if (cls.empty() || reg.empty() ||
        cls.c != 1 || cls.elemsize != 4 ||
        reg.c != 1 || reg.elemsize != 4) {
        return results;
    }

    const size_t num_anchors = std::min({impl_->anchors.size(), cls.total(), reg.total() / 18});
    const float* scores_ptr = static_cast<const float*>(cls.data);
    const float* bboxes_ptr = static_cast<const float*>(reg.data);

    std::vector<PalmRegion> candidates;
    for (size_t i = 0; i < num_anchors; ++i) {
        const float raw_score = scores_ptr[i];
        if (!std::isfinite(raw_score)) continue;
        const float score = sigmoid(raw_score);
        if (!std::isfinite(score) || score < palm_thres) continue;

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
        const auto [p3x, p3y] = to_src_px(-half, +half); // bottom-left

        const float ux = (p1x - p0x) / static_cast<float>(kHandSize);
        const float uy = (p1y - p0y) / static_cast<float>(kHandSize);
        const float vx = (p3x - p0x) / static_cast<float>(kHandSize);
        const float vy = (p3y - p0y) / static_cast<float>(kHandSize);
        if (!std::isfinite(p0x) || !std::isfinite(p0y) ||
            !std::isfinite(ux) || !std::isfinite(uy) ||
            !std::isfinite(vx) || !std::isfinite(vy)) {
            continue;
        }

        warp_quad_rgb(rgb, width, height, p0x, p0y, ux, uy, vx, vy,
                      impl_->crop_buf.data(), kHandSize, kHandSize);

        ncnn::Mat hand_in = ncnn::Mat::from_pixels(
            impl_->crop_buf.data(), ncnn::Mat::PIXEL_RGB, kHandSize, kHandSize);
        if (hand_in.empty()) continue;
        hand_in.substract_mean_normalize(nullptr, kNorm255);

        ncnn::Mat pts, sc;
        const NcnnOutputSlot hand_slots[2] = {
            {"points", &pts, true},
            {"score", &sc, false},
        };
        if (!extract_ncnn_outputs(impl_->hand_net, "input", hand_in, hand_slots, 2)) {
            continue;
        }
        if (pts.empty() || pts.c != 1 || pts.elemsize != 4 || pts.total() < 63) continue;

        const float* pdata = static_cast<const float*>(pts.data);
        float lm_score = 1.0f;
        if (!sc.empty() && sc.c == 1 && sc.elemsize == 4 && sc.total() >= 1) {
            lm_score = static_cast<const float*>(sc.data)[0];
            if (!std::isfinite(lm_score)) continue;
        }

        HandLandmarks hl{};
        hl.palm_score = reg_box.score;
        hl.landmark_score = lm_score;
        float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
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
