#pragma once

#include "capture/jpeg_encoder.hpp"
#include "capture/virtual_camera.hpp"
#include "features/auto_framer.hpp"
#include "server/obs_server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ofe {

// Single-slot latest-frame async crop + resize + JPEG encoder thread, optionally also feeding a
// virtual camera (which must outlive this worker).
// Keeps V4L2 capture & face detection at rock-steady camera FPS with zero queue latency.
class AsyncVideoWorker {
public:
    AsyncVideoWorker() = default;
    ~AsyncVideoWorker() { stop(); }

    AsyncVideoWorker(const AsyncVideoWorker&) = delete;
    AsyncVideoWorker& operator=(const AsyncVideoWorker&) = delete;

    static constexpr int kMaxFrameDim = 8192;

    // Filters a framed RGB24 image from src into dst (same size, not overlapping) on the worker thread.
    using FrameFilter = std::function<void(const uint8_t* src, int w, int h, uint8_t* dst)>;

    // Kept across start()/stop(); call only while stopped.
    void set_filter(FrameFilter filter) { filter_ = std::move(filter); }

    bool start(ObsServer* server, int out_w, int out_h, int jpeg_quality,
               VirtualCamera* virtual_cam = nullptr) {
        stop();
        if (!server || out_w <= 0 || out_h <= 0 ||
            out_w > kMaxFrameDim || out_h > kMaxFrameDim) {
            server_ = nullptr;
            out_w_ = 0;
            out_h_ = 0;
            return false;
        }
        const size_t uw = static_cast<size_t>(out_w);
        const size_t uh = static_cast<size_t>(out_h);
        if (uw > std::numeric_limits<size_t>::max() / 3 / uh) {
            server_ = nullptr;
            out_w_ = 0;
            out_h_ = 0;
            return false;
        }
        {
            std::lock_guard<std::mutex> slk(submit_mu_);
            std::lock_guard<std::mutex> lk(mu_);
            server_ = server;
            out_w_ = out_w;
            out_h_ = out_h;
            quality_ = jpeg_quality;
            virtual_cam_ = virtual_cam;
            staging_rgb_.clear();
            framed_rgb_.clear();
            encode_error_count_.store(0, std::memory_order_relaxed);
            last_err_log_ns_.store(kErrLogUnsetNs, std::memory_order_relaxed);
            pending_rgb_.clear();
            pending_w_ = 0;
            pending_h_ = 0;
            pending_crop_ = CropRect{};
            has_pending_ = false;
            try {
                worker_ = std::thread(&AsyncVideoWorker::loop, this);
            } catch (...) {
                running_.store(false, std::memory_order_release);
                has_pending_ = false;
                pending_w_ = 0;
                pending_h_ = 0;
                pending_crop_ = CropRect{};
                std::vector<uint8_t>{}.swap(staging_rgb_);
                std::vector<uint8_t>{}.swap(pending_rgb_);
                std::vector<uint8_t>{}.swap(framed_rgb_);
                server_ = nullptr;
                out_w_ = 0;
                out_h_ = 0;
                return false;
            }
            running_.store(true, std::memory_order_release);
        }
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            running_.store(false, std::memory_order_release);
            has_pending_ = false;
            pending_rgb_.clear();
            pending_w_ = 0;
            pending_h_ = 0;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        {
            std::lock_guard<std::mutex> slk(submit_mu_);
            std::vector<uint8_t>{}.swap(staging_rgb_);
            std::lock_guard<std::mutex> lk(mu_);
            std::vector<uint8_t>{}.swap(pending_rgb_);
        }
        std::vector<uint8_t>{}.swap(framed_rgb_);
        encoder_.reset();
        server_ = nullptr;
        out_w_ = 0;
        out_h_ = 0;
    }

    bool is_running() const { return running_.load(std::memory_order_acquire); }
    uint64_t encode_error_count() const { return encode_error_count_.load(std::memory_order_relaxed); }

    // Submit the latest RGB frame + crop rect; overwrites any unconsumed previous slot immediately.
    // Thread-safe: `submit_mu_` serializes `staging_rgb_` and the enqueue handoff (strict lock order
    // `submit_mu_ -> mu_`, never acquired by `worker_`).
    void submit(const std::vector<uint8_t>& rgb, int src_w, int src_h, const CropRect& crop) {
        if (!running_.load(std::memory_order_acquire)) return;
        if (src_w <= 0 || src_h <= 0 ||
            src_w > kMaxFrameDim || src_h > kMaxFrameDim) return;
        const size_t uw = static_cast<size_t>(src_w);
        const size_t uh = static_cast<size_t>(src_h);
        if (uw > std::numeric_limits<size_t>::max() / 3 / uh) return;
        const size_t required_bytes = uw * uh * 3;
        if (rgb.size() < required_bytes) return;

        // Copy into staging buffer under submit_mu_ (outside mu_), then swap O(1) under mu_.
        {
            std::lock_guard<std::mutex> slk(submit_mu_);
            if (!running_.load(std::memory_order_acquire)) return;
            try {
                staging_rgb_.assign(rgb.data(), rgb.data() + required_bytes);
            } catch (const std::bad_alloc&) {
                record_encode_error("out of memory while staging video frame");
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (!running_.load(std::memory_order_relaxed)) return;
                pending_rgb_.swap(staging_rgb_);
                pending_w_ = src_w;
                pending_h_ = src_h;
                pending_crop_ = crop;
                has_pending_ = true;
            }
        }
        cv_.notify_one();
    }

private:
    static int64_t now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    bool is_identity_full_frame(int sw, int sh, const CropRect& crop) const {
        if (sw != out_w_ || sh != out_h_) {
            return false;
        }
        if (!std::isfinite(crop.x) || !std::isfinite(crop.y) ||
            !std::isfinite(crop.w) || !std::isfinite(crop.h)) {
            return false;
        }
        return std::abs(crop.x) < 1e-3f &&
               std::abs(crop.y) < 1e-3f &&
               std::abs(crop.w - static_cast<float>(sw)) < 1e-3f &&
               std::abs(crop.h - static_cast<float>(sh)) < 1e-3f;
    }

    void record_encode_error(const char* detail) {
        const uint64_t errs = encode_error_count_.fetch_add(1, std::memory_order_relaxed) + 1;
        const int64_t raw_now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
        const int64_t now_ns = (raw_now_ns == kErrLogUnsetNs) ? (kErrLogUnsetNs + 1) : raw_now_ns;
        int64_t prev_ns = last_err_log_ns_.load(std::memory_order_relaxed);
        for (;;) {
            const bool should_log =
                (prev_ns == kErrLogUnsetNs) ||
                (now_ns >= prev_ns &&
                 static_cast<uint64_t>(now_ns) - static_cast<uint64_t>(prev_ns) >=
                     static_cast<uint64_t>(kErrLogIntervalNs));
            if (!should_log) {
                return;
            }
            if (last_err_log_ns_.compare_exchange_strong(
                    prev_ns, now_ns, std::memory_order_relaxed, std::memory_order_relaxed)) {
                std::fprintf(stderr, "AsyncVideoWorker: JPEG encode failed (#%llu): %s\n",
                             static_cast<unsigned long long>(errs), detail);
                return;
            }
        }
    }

    void loop() {
        std::vector<uint8_t> work_rgb;
        const uint8_t* last_src = nullptr; // latest output image, in one of the buffers below or work_rgb
        int64_t last_frame_ms = 0;
        int64_t last_write_ms = 0;
        for (;;) {
            int sw = 0, sh = 0;
            CropRect crop{};
            {
                std::unique_lock<std::mutex> lk(mu_);
                const auto wake = [&] { return !running_.load(std::memory_order_acquire) || has_pending_; };
                // Webcams often drop to ~15 FPS in dim light. While an overlay is on screen, redraw it
                // over the latest frame so animations stay smooth; stop if the camera stalls.
                const int64_t now = now_ms();
                if (last_src && now - last_frame_ms < kRepeatLimitMs && virtual_cam_->animating(now)) {
                    const int64_t wait_ms = std::max<int64_t>(0, last_write_ms + kRepeatIntervalMs - now);
                    if (!cv_.wait_for(lk, std::chrono::milliseconds(wait_ms), wake)) {
                        lk.unlock();
                        last_write_ms = now_ms();
                        virtual_cam_->write_rgb(last_src, out_w_, out_h_, last_write_ms);
                        continue;
                    }
                } else {
                    cv_.wait(lk, wake);
                }
                if (!running_.load(std::memory_order_acquire)) break;
                last_src = nullptr;
                work_rgb.swap(pending_rgb_);
                sw = pending_w_;
                sh = pending_h_;
                crop = pending_crop_;
                has_pending_ = false;
            }
            if (sw <= 0 || sh <= 0 || sw > kMaxFrameDim || sh > kMaxFrameDim) continue;
            const size_t usw = static_cast<size_t>(sw);
            const size_t ush = static_cast<size_t>(sh);
            if (usw > std::numeric_limits<size_t>::max() / 3 / ush) continue;
            if (work_rgb.size() < usw * ush * 3) continue;

            try {
                const uint8_t* encode_src = nullptr;
                if (is_identity_full_frame(sw, sh, crop)) {
                    encode_src = work_rgb.data();
                } else {
                    const size_t framed_bytes =
                        static_cast<size_t>(out_w_) * static_cast<size_t>(out_h_) * 3;
                    if (framed_rgb_.size() != framed_bytes) {
                        framed_rgb_.resize(framed_bytes);
                    }
                    crop_and_resize_rgb(work_rgb.data(), sw, sh, crop, framed_rgb_.data(), out_w_, out_h_);
                    encode_src = framed_rgb_.data();
                }
                if (filter_) {
                    filtered_rgb_.resize(static_cast<size_t>(out_w_) * static_cast<size_t>(out_h_) * 3);
                    filter_(encode_src, out_w_, out_h_, filtered_rgb_.data());
                    encode_src = filtered_rgb_.data();
                }
                if (!running_.load(std::memory_order_acquire)) break;
                if (virtual_cam_) {
                    last_src = encode_src;
                    last_frame_ms = last_write_ms = now_ms();
                    virtual_cam_->write_rgb(encode_src, out_w_, out_h_, last_write_ms);
                    // The virtual camera needs every frame; skip JPEG work when no web client does.
                    if (!server_->wants_video_frame()) continue;
                }
                std::vector<uint8_t> jpeg_bytes;
                std::string jerr;
                if (encoder_.encode_rgb(encode_src, out_w_, out_h_, quality_, jpeg_bytes, jerr)) {
                    if (!running_.load(std::memory_order_acquire)) break;
                    server_->publish_video(std::move(jpeg_bytes));
                } else {
                    record_encode_error(jerr.c_str());
                }
            } catch (const std::bad_alloc&) {
                record_encode_error("out of memory while framing or encoding video frame");
            }
        }
    }

    static constexpr int64_t kRepeatIntervalMs = 33;
    static constexpr int64_t kRepeatLimitMs = 500;
    static constexpr int64_t kErrLogUnsetNs = std::numeric_limits<int64_t>::min();
    static constexpr int64_t kErrLogIntervalNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::seconds(5)).count();

    ObsServer* server_ = nullptr;
    VirtualCamera* virtual_cam_ = nullptr;
    int out_w_ = 0;
    int out_h_ = 0;
    int quality_ = 85;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> encode_error_count_{0};
    std::atomic<int64_t> last_err_log_ns_{kErrLogUnsetNs};

    // Strict lock order: submit_mu_ -> mu_ (worker_ never acquires submit_mu_).
    std::mutex submit_mu_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool has_pending_ = false;
    std::vector<uint8_t> staging_rgb_;
    std::vector<uint8_t> pending_rgb_;
    int pending_w_ = 0;
    int pending_h_ = 0;
    CropRect pending_crop_{};

    FrameFilter filter_;
    std::vector<uint8_t> framed_rgb_;
    std::vector<uint8_t> filtered_rgb_;
    JpegEncoder encoder_;
    std::thread worker_;
};

} // namespace ofe
