#pragma once

#include "features/emotion_trigger.hpp"

#include <chrono>
#include <mutex>
#include <string>

namespace ofe {

// Atomic --out-svg writer with symlink/special-file safety, retry backoff,
// and rate-limited stderr diagnostics.
class SvgFileWriter {
public:
    SvgFileWriter() = default;
    SvgFileWriter(const SvgFileWriter&) = delete;
    SvgFileWriter& operator=(const SvgFileWriter&) = delete;

    void reset(std::string out_path);
    void write(const EmotionState& state,
               std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

private:
    std::mutex mu_;
    std::string out_path_;
    std::string last_emotion_ = "__init__";
    std::string last_fail_key_;
    int fail_streak_ = 0;
    std::chrono::steady_clock::time_point last_fail_{};
    std::chrono::steady_clock::time_point last_warn_{};
    bool warn_active_ = false;
};

} // namespace ofe
