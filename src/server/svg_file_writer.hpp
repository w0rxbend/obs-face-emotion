#pragma once

#include "features/emotion_trigger.hpp"

#include <chrono>
#include <mutex>
#include <string>

namespace ofe {

// Validate a --out-svg target path without following the final symlink.
// Rejects directory-reference syntax, existing directories, non-regular/non-symlink
// targets, and non-ENOENT lstat() errors.
bool validate_svg_output_path(const std::string& path, int& out_errno,
                              std::string* err_msg = nullptr);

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
