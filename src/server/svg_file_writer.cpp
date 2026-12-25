#include "server/svg_file_writer.hpp"
#include "server/socket_io.hpp"
#include "server/web/emoji_svgs.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace ofe {

namespace {

constexpr auto kSvgWarnInterval = std::chrono::seconds(5);
constexpr auto kSvgRetryBackoff = std::chrono::seconds(1);

} // namespace

bool validate_svg_output_path(const std::string& path, int& out_errno, std::string* err_msg) {
    out_errno = 0;
    if (path.empty()) {
        return true;
    }
    const bool is_dir_ref =
        path.back() == '/' ||
        path == "." || path == ".." ||
        (path.size() >= 2 && path.compare(path.size() - 2, 2, "/.") == 0) ||
        (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0);
    if (is_dir_ref) {
        out_errno = EISDIR;
        if (err_msg != nullptr) {
            *err_msg = "Invalid --out-svg path (must name a file, not a directory): '" + path + "'";
        }
        return false;
    }
    struct stat st{};
    if (::lstat(path.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            out_errno = EISDIR;
            if (err_msg != nullptr) {
                *err_msg = "Invalid --out-svg path (target is an existing directory): '" + path + "'";
            }
            return false;
        }
        if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
            out_errno = EINVAL;
            if (err_msg != nullptr) {
                *err_msg = "Invalid --out-svg path (target must be a regular file or symlink): '" + path + "'";
            }
            return false;
        }
    } else {
        const int err_no = errno;
        if (err_no != ENOENT) {
            out_errno = err_no;
            if (err_msg != nullptr) {
                *err_msg = "Invalid --out-svg path ('" + path + "'): " +
                           std::generic_category().message(err_no);
            }
            return false;
        }
    }
    return true;
}

void SvgFileWriter::reset(std::string out_path) {
    std::lock_guard<std::mutex> lk(mu_);
    out_path_ = std::move(out_path);
    last_emotion_ = "__init__";
    last_fail_key_.clear();
    fail_streak_ = 0;
    last_fail_ = {};
    last_warn_ = {};
    warn_active_ = false;
}

void SvgFileWriter::write(const EmotionState& state,
                          std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lk(mu_);
    if (out_path_.empty()) return;

    const std::string key = (state.enabled && state.visible) ? state.emotion : "";
    if (key == last_emotion_) return;

    if (fail_streak_ >= 2 && key == last_fail_key_ &&
        (now - last_fail_) < kSvgRetryBackoff) {
        return;
    }

    auto record_svg_failure = [&](const char* op, int err_no) {
        if (key == last_fail_key_) {
            if (fail_streak_ < 2) ++fail_streak_;
        } else {
            last_fail_key_ = key;
            fail_streak_ = 1;
        }
        last_fail_ = now;
        if (!warn_active_ || (now - last_warn_) >= kSvgWarnInterval) {
            const std::string err_msg = std::generic_category().message(err_no);
            std::fprintf(stderr, "[obs-smartcam] Warning: failed to write --out-svg '%s' (%s: %s)\n",
                         out_path_.c_str(), op, err_msg.c_str());
            last_warn_ = now;
            warn_active_ = true;
        }
    };

    int out_errno = 0;
    if (!validate_svg_output_path(out_path_, out_errno)) {
        record_svg_failure("lstat", out_errno);
        return;
    }

    const size_t slash = out_path_.find_last_of('/');
    const std::string parent = (slash == std::string::npos) ? "" : out_path_.substr(0, slash + 1);
    std::string tmpl = parent + ".obs_smartcam_svg_XXXXXX";

    ScopedFd tmp_fd(::mkostemp(tmpl.data(), O_CLOEXEC));
    if (!tmp_fd.valid()) {
        record_svg_failure("mkostemp", errno);
        return;
    }

    auto fail_and_cleanup = [&](const char* op, int err_no) {
        tmp_fd.reset();
        ::unlink(tmpl.c_str());
        record_svg_failure(op, err_no);
    };

    const std::string_view svg = emotion_svg(key);
    size_t written = 0;
    while (written < svg.size()) {
        const ssize_t n = ::write(tmp_fd.get(), svg.data() + written, svg.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            fail_and_cleanup("write", errno);
            return;
        }
        if (n == 0) {
            fail_and_cleanup("write", EIO);
            return;
        }
        written += static_cast<size_t>(n);
    }

    if (::fchmod(tmp_fd.get(), S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH) != 0) {
        fail_and_cleanup("fchmod", errno);
        return;
    }

    const int fd_to_close = tmp_fd.release();
    if (::close(fd_to_close) != 0) {
        fail_and_cleanup("close", errno);
        return;
    }

    if (::rename(tmpl.c_str(), out_path_.c_str()) != 0) {
        fail_and_cleanup("rename", errno);
        return;
    }

    last_emotion_ = key;
    last_fail_key_.clear();
    fail_streak_ = 0;
    last_fail_ = {};
    warn_active_ = false;
    last_warn_ = {};
}

} // namespace ofe
