#include "server/svg_file_writer.hpp"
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

class ScopedFd {
public:
    explicit ScopedFd(int fd) : fd_(fd) {}
    ~ScopedFd() { reset(); }

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    int get() const { return fd_; }
    bool valid() const { return fd_ >= 0; }

    int release() {
        const int f = fd_;
        fd_ = -1;
        return f;
    }

    void reset(int fd = -1) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

} // namespace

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

void SvgFileWriter::write(const EmotionState& state) {
    std::lock_guard<std::mutex> lk(mu_);
    if (out_path_.empty()) return;

    const std::string key = (state.enabled && state.visible) ? state.emotion : "";
    if (key == last_emotion_) return;

    const auto now_check = std::chrono::steady_clock::now();
    if (fail_streak_ >= 2 && key == last_fail_key_ &&
        (now_check - last_fail_) < kSvgRetryBackoff) {
        return;
    }

    auto record_svg_failure = [&](const char* op, int err_no) {
        const auto now = std::chrono::steady_clock::now();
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

    struct stat st{};
    if (::lstat(out_path_.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            record_svg_failure("lstat", EISDIR);
            return;
        }
        if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
            record_svg_failure("lstat", EINVAL);
            return;
        }
    } else if (errno != ENOENT) {
        record_svg_failure("lstat", errno);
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
