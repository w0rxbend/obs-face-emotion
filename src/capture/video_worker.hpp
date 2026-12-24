#pragma once

#include "capture/jpeg_encoder.hpp"
#include "features/auto_framer.hpp"
#include "server/obs_server.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace ofe {

// Single-slot latest-frame async crop + resize + JPEG encoder thread.
// Keeps V4L2 capture & face detection at rock-steady camera FPS with zero queue latency.
class AsyncVideoWorker {
public:
    AsyncVideoWorker() = default;
    ~AsyncVideoWorker() { stop(); }

    AsyncVideoWorker(const AsyncVideoWorker&) = delete;
    AsyncVideoWorker& operator=(const AsyncVideoWorker&) = delete;

    void start(ObsServer* server, int out_w, int out_h, int jpeg_quality) {
        stop();
        server_ = server;
        out_w_ = out_w;
        out_h_ = out_h;
        quality_ = jpeg_quality;
        framed_rgb_.resize(static_cast<size_t>(out_w_) * static_cast<size_t>(out_h_) * 3);
        running_.store(true);
        worker_ = std::thread(&AsyncVideoWorker::loop, this);
    }

    void stop() {
        running_.store(false);
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    // Submit the latest RGB frame + crop rect; overwrites any unconsumed previous slot immediately.
    void submit(const std::vector<uint8_t>& rgb, int src_w, int src_h, const CropRect& crop) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            pending_rgb_ = rgb;
            pending_w_ = src_w;
            pending_h_ = src_h;
            pending_crop_ = crop;
            has_pending_ = true;
        }
        cv_.notify_one();
    }

private:
    void loop() {
        std::vector<uint8_t> work_rgb;
        while (running_.load()) {
            int sw = 0, sh = 0;
            CropRect crop{};
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [&] { return !running_.load() || has_pending_; });
                if (!running_.load()) break;
                work_rgb.swap(pending_rgb_);
                sw = pending_w_;
                sh = pending_h_;
                crop = pending_crop_;
                has_pending_ = false;
            }
            if (work_rgb.empty() || sw <= 0 || sh <= 0) continue;

            crop_and_resize_rgb(work_rgb.data(), sw, sh, crop, framed_rgb_.data(), out_w_, out_h_);
            std::vector<uint8_t> jpeg_bytes;
            std::string jerr;
            if (encoder_.encode_rgb(framed_rgb_.data(), out_w_, out_h_, quality_, jpeg_bytes, jerr)) {
                server_->publish_video(std::move(jpeg_bytes));
            }
        }
    }

    ObsServer* server_ = nullptr;
    int out_w_ = 0;
    int out_h_ = 0;
    int quality_ = 85;
    std::atomic<bool> running_{false};
    std::thread worker_;

    std::mutex mu_;
    std::condition_variable cv_;
    bool has_pending_ = false;
    std::vector<uint8_t> pending_rgb_;
    int pending_w_ = 0;
    int pending_h_ = 0;
    CropRect pending_crop_{};

    std::vector<uint8_t> framed_rgb_;
    JpegEncoder encoder_;
};

} // namespace ofe
