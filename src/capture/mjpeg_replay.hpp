#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ofe {

// Start offset and size of every complete JPEG picture in a buffer of concatenated pictures.
std::vector<std::pair<size_t, size_t>> split_jpeg_stream(std::span<const uint8_t> data);

// Developer input: plays an MJPEG file (JPEG pictures one after another) in a loop, paced like a
// camera. A picture becomes available every 1/fps seconds; a late caller gets the newest one and
// the ones in between are dropped.
class MjpegReplay {
public:
    using Clock = std::chrono::steady_clock;

    MjpegReplay() = default;
    ~MjpegReplay();

    MjpegReplay(const MjpegReplay&) = delete;
    MjpegReplay& operator=(const MjpegReplay&) = delete;

    bool open(const std::string& path, int fps, std::string& err);

    // Waits up to timeout_ms for a picture that was not returned before; empty on timeout.
    std::span<const uint8_t> next(int timeout_ms);

    std::span<const uint8_t> first() const { return picture(0); }
    size_t frame_count() const { return frames_.size(); }
    Clock::time_point start() const { return start_; }

private:
    std::span<const uint8_t> picture(size_t i) const {
        return {static_cast<const uint8_t*>(map_) + frames_[i].first, frames_[i].second};
    }

    // Mapped, not read, so that a long clip does not count as memory of the app in benchmarks.
    void* map_ = nullptr;
    size_t map_size_ = 0;
    std::vector<std::pair<size_t, size_t>> frames_;
    Clock::time_point start_{};
    Clock::duration period_{};
    int64_t last_ = -1; // number of the picture returned last, counted from start_
};

} // namespace ofe
