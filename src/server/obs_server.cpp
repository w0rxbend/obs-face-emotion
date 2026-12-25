#include "server/obs_server.hpp"
#include "server/web/camera_page.hpp"
#include "server/web/emoji_svgs.hpp"
#include "server/web/emotion_page.hpp"
#include "server/web/mask_page.hpp"
#include "server/web/reactions_page.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <exception>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <system_error>
#include <unistd.h>

namespace ofe {

namespace {

constexpr size_t kMaxSseClients = 32;
constexpr size_t kMaxSsePendingBytes = 64 * 1024;
constexpr int kMaxSseStalls = 16;
constexpr size_t kMaxMjpegClients = 12;
constexpr size_t kMaxHttpHeaderBytes = 8192;
constexpr size_t kHttpWorkerCount = 4;
constexpr size_t kMaxPendingHttpClients = 32;
constexpr size_t kGracefulDrainMaxBytes = 16 * 1024;
constexpr auto kSendTimeout = std::chrono::milliseconds(2000);
constexpr auto kSnapshotFreshnessWindow = std::chrono::milliseconds(500);
constexpr std::string_view kCorpSameSite = "Cross-Origin-Resource-Policy: same-site\r\n";
constexpr std::string_view kPageSecurityHeaders =
    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
    "img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; "
    "frame-ancestors 'self'\r\n"
    "X-Frame-Options: SAMEORIGIN\r\n"
    "Referrer-Policy: no-referrer\r\n";
constexpr std::string_view kSvgSecurityHeaders =
    "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n";

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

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

struct SendContext {
    int wake_fd = -1;
    const std::atomic<bool>& running;
    std::chrono::steady_clock::time_point deadline;
};

void append_cors_origin_header(std::string& hdr, std::string_view origin) {
    if (is_loopback_origin(origin)) {
        hdr += "Access-Control-Allow-Origin: ";
        hdr.append(origin.data(), origin.size());
        hdr += "\r\n";
    }
}

bool wait_for_writable_until(int fd, const SendContext& ctx) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= ctx.deadline) {
        return false;
    }
    const int rem_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(ctx.deadline - now).count());
    const int wait_ms = (ctx.wake_fd >= 0) ? std::max(1, rem_ms) : std::min(std::max(1, rem_ms), 100);

    pollfd pfds[2]{};
    pfds[0].fd = fd;
    pfds[0].events = POLLOUT;
    nfds_t nfds = 1;
    if (ctx.wake_fd >= 0) {
        pfds[1].fd = ctx.wake_fd;
        pfds[1].events = POLLIN;
        nfds = 2;
    }

    const int pr = ::poll(pfds, nfds, wait_ms);
    if (pr < 0) {
        return errno == EINTR;
    }
    if (pr == 0) {
        return true;
    }
    if (nfds == 2 && (pfds[1].revents & POLLIN)) {
        return false;
    }
    if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        return false;
    }
    return true;
}

bool send_iov_all_until(int fd, iovec* iov, size_t iov_count, const SendContext& ctx) {
    size_t idx = 0;
    while (idx < iov_count && iov[idx].iov_len == 0) {
        ++idx;
    }
    while (idx < iov_count) {
        if (!ctx.running.load(std::memory_order_acquire)) {
            return false;
        }
        msghdr msg{};
        msg.msg_iov = iov + idx;
        msg.msg_iovlen = iov_count - idx;
        const ssize_t n = ::sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            size_t rem = static_cast<size_t>(n);
            while (idx < iov_count && rem > 0) {
                if (rem >= iov[idx].iov_len) {
                    rem -= iov[idx].iov_len;
                    ++idx;
                } else {
                    iov[idx].iov_base = static_cast<char*>(iov[idx].iov_base) + rem;
                    iov[idx].iov_len -= rem;
                    rem = 0;
                }
            }
            while (idx < iov_count && iov[idx].iov_len == 0) {
                ++idx;
            }
            continue;
        }
        if (n == 0) {
            return false;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return false;
        }
        if (!wait_for_writable_until(fd, ctx)) {
            return false;
        }
    }
    return true;
}

bool send_all_until(int fd, std::string_view payload, const SendContext& ctx) {
    if (payload.empty()) return true;
    iovec iov{const_cast<char*>(payload.data()), payload.size()};
    return send_iov_all_until(fd, &iov, 1, ctx);
}

bool send_all_cancellable(int fd, std::string_view payload,
                          int wake_fd, const std::atomic<bool>& running) {
    const SendContext ctx{wake_fd, running, std::chrono::steady_clock::now() + kSendTimeout};
    return send_all_until(fd, payload, ctx);
}

void graceful_close_http_socket(int fd, const std::atomic<bool>& running) {
    if (fd < 0 || !running.load(std::memory_order_acquire)) {
        return;
    }
    // RFC 9112 §9.6: signal EOF and drain unread request bytes (e.g. 431 / POST body)
    // so closing the socket emits a clean FIN instead of TCP RST.
    ::shutdown(fd, SHUT_WR);
    char discard[1024];
    size_t drained = 0;
    while (drained < kGracefulDrainMaxBytes && running.load(std::memory_order_acquire)) {
        const size_t to_read = std::min(sizeof(discard), kGracefulDrainMaxBytes - drained);
        const ssize_t n = ::recv(fd, discard, to_read, MSG_DONTWAIT);
        if (n > 0) {
            drained += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

bool peer_disconnected(int fd) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN | POLLHUP | POLLERR
#ifdef POLLRDHUP
                 | POLLRDHUP
#endif
        ;
    int r = 0;
    do {
        r = ::poll(&pfd, 1, 0);
    } while (r < 0 && errno == EINTR);
    if (r <= 0) return false;
    short dead_mask = POLLHUP | POLLERR | POLLNVAL;
#ifdef POLLRDHUP
    dead_mask |= POLLRDHUP;
#endif
    if (pfd.revents & dead_mask) return true;
    if (pfd.revents & POLLIN) {
        char tmp = 0;
        ssize_t n = 0;
        do {
            n = ::recv(fd, &tmp, 1, MSG_PEEK | MSG_DONTWAIT);
        } while (n < 0 && errno == EINTR);
        if (n == 0) return true;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return true;
    }
    return false;
}

} // namespace

// --- ObsServer::SseChannel ---

void ObsServer::SseChannel::reset(std::string initial_json) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& c : clients_) {
        if (c.fd >= 0) {
            ::shutdown(c.fd, SHUT_RDWR);
            ::close(c.fd);
        }
    }
    clients_.clear();
    latest_json_ = std::move(initial_json);
    closed_ = false;
}

std::string ObsServer::SseChannel::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return latest_json_;
}

bool ObsServer::SseChannel::flush_pending_locked(Client& c) {
    while (c.pending_offset < c.pending.size()) {
        const char* ptr = c.pending.data() + c.pending_offset;
        const size_t rem = c.pending.size() - c.pending_offset;
        const ssize_t n = ::send(c.fd, ptr, rem, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            c.pending_offset += static_cast<size_t>(n);
            c.stall_count = 0;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ++c.stall_count;
            return c.stall_count < kMaxSseStalls;
        }
        return false;
    }
    c.pending.clear();
    c.pending_offset = 0;
    return true;
}

bool ObsServer::SseChannel::send_frame_locked(Client& c, const std::string& sse_msg) {
    if (c.pending_offset < c.pending.size()) {
        if (!flush_pending_locked(c)) {
            return false;
        }
        // Still draining an in-progress frame tail: mark dirty so latest_json_ is resynced once drained.
        if (c.pending_offset < c.pending.size()) {
            c.dirty = true;
            return true;
        }
    }

    size_t sent = 0;
    while (sent < sse_msg.size()) {
        const ssize_t n = ::send(c.fd, sse_msg.data() + sent, sse_msg.size() - sent,
                                 MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            c.stall_count = 0;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ++c.stall_count;
            if (c.stall_count >= kMaxSseStalls) {
                return false;
            }
            if (sent > 0) {
                const size_t rem = sse_msg.size() - sent;
                if (rem > kMaxSsePendingBytes) {
                    return false;
                }
                c.pending.assign(sse_msg, sent, rem);
                c.pending_offset = 0;
                c.dirty = false;
            } else {
                c.dirty = true;
            }
            return true;
        }
        return false;
    }
    c.dirty = false;
    return true;
}

void ObsServer::SseChannel::prune_disconnected_locked() {
    std::string resync_msg;
    auto it = clients_.begin();
    while (it != clients_.end()) {
        if (peer_disconnected(it->fd)) {
            ::shutdown(it->fd, SHUT_RDWR);
            ::close(it->fd);
            it = clients_.erase(it);
            continue;
        }
        if (it->pending_offset < it->pending.size() && !flush_pending_locked(*it)) {
            ::shutdown(it->fd, SHUT_RDWR);
            ::close(it->fd);
            it = clients_.erase(it);
            continue;
        }
        if (it->pending_offset == it->pending.size() && it->dirty) {
            if (resync_msg.empty()) {
                resync_msg = "data: " + latest_json_ + "\n\n";
            }
            if (!send_frame_locked(*it, resync_msg)) {
                ::shutdown(it->fd, SHUT_RDWR);
                ::close(it->fd);
                it = clients_.erase(it);
                continue;
            }
        }
        ++it;
    }
}

void ObsServer::SseChannel::publish(std::string json) {
    std::lock_guard<std::mutex> lk(mu_);
    latest_json_ = std::move(json);
    if (clients_.empty()) {
        return;
    }
    std::string sse_msg;
    sse_msg.reserve(latest_json_.size() + 8);
    sse_msg += "data: ";
    sse_msg += latest_json_;
    sse_msg += "\n\n";
    auto it = clients_.begin();
    while (it != clients_.end()) {
        if (!send_frame_locked(*it, sse_msg)) {
            ::shutdown(it->fd, SHUT_RDWR);
            ::close(it->fd);
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

bool ObsServer::SseChannel::attach(int client_fd, std::string_view origin, int wake_fd,
                                   const std::atomic<bool>& running) {
    std::string init_json;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return false;
        init_json = latest_json_;
    }

    // Send SSE headers + initial snapshot with bounded deadline and wake_fd cancellation,
    // never holding mu_ across I/O.
    std::string init_payload;
    init_payload.reserve(288 + init_json.size());
    init_payload += "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: keep-alive\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "Cross-Origin-Resource-Policy: same-site\r\n"
                    "Vary: Origin\r\n";
    append_cors_origin_header(init_payload, origin);
    init_payload += "\r\n";
    init_payload += "data: ";
    init_payload += init_json;
    init_payload += "\n\n";

    if (!send_all_cancellable(client_fd, init_payload, wake_fd, running)) {
        return false;
    }

    const int flags = ::fcntl(client_fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (closed_) return false;
    if (peer_disconnected(client_fd)) return false;

    // Verify delta delivery for the incoming client before evicting an existing healthy slot.
    Client cli;
    cli.fd = client_fd;
    if (latest_json_ != init_json) {
        const std::string delta_msg = "data: " + latest_json_ + "\n\n";
        if (!send_frame_locked(cli, delta_msg)) {
            return false;
        }
    }

    if (clients_.size() >= kMaxSseClients) {
        prune_disconnected_locked();
    }
    while (clients_.size() >= kMaxSseClients) {
        ::shutdown(clients_.front().fd, SHUT_RDWR);
        ::close(clients_.front().fd);
        clients_.erase(clients_.begin());
    }

    clients_.push_back(std::move(cli));
    return true;
}

void ObsServer::SseChannel::prune_disconnected() {
    std::lock_guard<std::mutex> lk(mu_);
    prune_disconnected_locked();
}

void ObsServer::SseChannel::close_all() {
    std::lock_guard<std::mutex> lk(mu_);
    closed_ = true;
    for (auto& c : clients_) {
        if (c.fd >= 0) {
            ::shutdown(c.fd, SHUT_RDWR);
            ::close(c.fd);
        }
    }
    clients_.clear();
}

size_t ObsServer::SseChannel::client_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return clients_.size();
}

// --- ObsServer ---

ObsServer::~ObsServer() {
    stop();
}

bool ObsServer::start(const ServerConfig& cfg, std::string& err) {
    stop();

    if (cfg.port < 1 || cfg.port > 65535) {
        err = "Invalid port (expected 1..65535): " + std::to_string(cfg.port);
        return false;
    }

    cfg_ = cfg;
    svg_writer_.reset(cfg_.out_svg_path);
    calibrate_req_.store(false);
    calibrate_reset_req_.store(false);
    framing_reset_req_.store(false);
    manual_reaction_req_.store(0);

    EmotionState init_emo{};
    init_emo.enabled = cfg_.emotion_enabled;
    emotion_sse_.reset(emotion_state_to_json(init_emo));

    FramingState init_frame{};
    init_frame.camera_enabled = cfg_.camera_enabled;
    init_frame.auto_frame = cfg_.camera_enabled && cfg_.auto_frame_enabled;
    framing_sse_.reset(framing_state_to_json(init_frame));

    ReactionState init_react{};
    init_react.enabled = cfg_.reactions_enabled;
    reaction_sse_.reset(reaction_state_to_json(init_react));

    {
        std::lock_guard<std::mutex> lk(video_mu_);
        latest_jpeg_.reset();
        latest_jpeg_at_ = {};
        jpeg_seq_ = 0;
        mjpeg_clients_.reserve(kMaxMjpegClients);
    }

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        const int err_no = errno;
        err = "socket() failed: " + std::generic_category().message(err_no);
        return false;
    }

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(cfg_.port));
    if (::inet_pton(AF_INET, cfg_.host.c_str(), &addr.sin_addr) != 1) {
        err = "Invalid bind IPv4 address: " + cfg_.host;
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err_no = errno;
        err = "bind(" + cfg_.host + ":" + std::to_string(cfg_.port) + ") failed: " +
              std::generic_category().message(err_no);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::listen(listen_fd_, 32) != 0) {
        const int err_no = errno;
        err = "listen() failed: " + std::generic_category().message(err_no);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        svg_writer_.write(init_emo);
    }

    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        http_stopping_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        running_.store(true);
    }

    try {
        http_workers_.reserve(kHttpWorkerCount);
        for (size_t i = 0; i < kHttpWorkerCount; ++i) {
            http_workers_.emplace_back(&ObsServer::http_worker_loop, this);
        }
        accept_thread_ = std::thread(&ObsServer::accept_loop, this);
    } catch (const std::exception& e) {
        err = std::string("Failed to start server threads: ") + e.what();
        stop();
        return false;
    }
    return true;
}

void ObsServer::stop() {
    // 1. Signal shutdown under locks, close SSE channels immediately so in-flight workers
    // cannot attach new SSE clients, and notify condition variables.
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        running_.store(false);
    }
    video_cv_.notify_all();

    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        http_stopping_ = true;
    }
    http_queue_cv_.notify_all();

    emotion_sse_.close_all();
    framing_sse_.close_all();
    reaction_sse_.close_all();

    // 2. Wake accept_thread_, HTTP workers, and MJPEG workers waiting in poll() BEFORE closing FDs.
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        const ssize_t wr = ::write(wake_fd_, &one, sizeof(one));
        (void)wr;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
    }

    // 3. Join accept_thread_ and short-request HTTP workers before closing listen_fd_.
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    for (auto& w : http_workers_) {
        if (w.joinable()) {
            w.join();
        }
    }
    http_workers_.clear();

    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        while (!http_client_queue_.empty()) {
            const int qfd = http_client_queue_.front();
            http_client_queue_.pop_front();
            if (qfd >= 0) {
                ::close(qfd);
            }
        }
    }

    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }

    // 4. Shut down, join, and only THEN close all MJPEG clients (single-owner FD close).
    std::vector<std::unique_ptr<MjpegClient>> to_join;
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        for (auto& c : mjpeg_clients_) {
            if (c && c->fd >= 0) {
                ::shutdown(c->fd, SHUT_RDWR);
            }
        }
        to_join.swap(mjpeg_clients_);
        latest_jpeg_.reset();
        latest_jpeg_at_ = {};
        jpeg_seq_ = 0;
    }
    video_cv_.notify_all();
    for (auto& c : to_join) {
        if (c && c->worker.joinable()) {
            c->worker.join();
        }
        if (c && c->fd >= 0) {
            ::close(c->fd);
            c->fd = -1;
        }
    }
    active_mjpeg_clients_.store(0);
    pending_snapshots_.store(0);

    // 5. Close wake_fd_ only after every thread polling it (including MJPEG workers) has been joined.
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
        wake_fd_ = -1;
    }
}

bool ObsServer::wants_video_frame() const {
    return cfg_.camera_enabled &&
           (active_mjpeg_clients_.load() > 0 || pending_snapshots_.load() > 0);
}

size_t ObsServer::sse_client_count() const {
    return emotion_sse_.client_count() + framing_sse_.client_count() + reaction_sse_.client_count();
}

void ObsServer::publish_video(std::vector<uint8_t> jpeg) {
    if (!cfg_.camera_enabled || jpeg.empty() || !running_.load(std::memory_order_acquire)) {
        return;
    }
    auto shared = std::make_shared<const std::vector<uint8_t>>(std::move(jpeg));
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        if (!running_.load(std::memory_order_acquire)) {
            return;
        }
        latest_jpeg_ = std::move(shared);
        latest_jpeg_at_ = std::chrono::steady_clock::now();
        ++jpeg_seq_;
    }
    video_cv_.notify_all();
}

void ObsServer::publish_emotion(const EmotionState& state) {
    emotion_sse_.publish(emotion_state_to_json(state));
    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        svg_writer_.write(state);
    }
}

void ObsServer::publish_framing(const FramingState& state) {
    framing_sse_.publish(framing_state_to_json(state));
}

void ObsServer::publish_reaction(const ReactionState& state) {
    reaction_sse_.publish(reaction_state_to_json(state));
}

bool ObsServer::take_calibrate_request() {
    return calibrate_req_.exchange(false);
}

bool ObsServer::take_calibrate_reset_request() {
    return calibrate_reset_req_.exchange(false);
}

bool ObsServer::take_framing_reset_request() {
    return framing_reset_req_.exchange(false);
}

ReactionKind ObsServer::take_manual_reaction_request() {
    return static_cast<ReactionKind>(manual_reaction_req_.exchange(0));
}

std::string ObsServer::base_url() const {
    return "http://" + cfg_.host + ":" + std::to_string(cfg_.port) + "/";
}

std::string ObsServer::status_json() const {
    return std::string("{\"ok\":true,\"features\":{\"emotion\":") +
           (cfg_.emotion_enabled ? "true" : "false") +
           ",\"camera\":" + (cfg_.camera_enabled ? "true" : "false") +
           ",\"auto_frame\":" + ((cfg_.camera_enabled && cfg_.auto_frame_enabled) ? "true" : "false") +
           ",\"reactions\":" + (cfg_.reactions_enabled ? "true" : "false") +
           "}}";
}

void ObsServer::reap_finished_mjpeg_clients() {
    std::vector<std::unique_ptr<MjpegClient>> finished;
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        auto it = mjpeg_clients_.begin();
        while (it != mjpeg_clients_.end()) {
            if ((*it)->done.load(std::memory_order_acquire)) {
                finished.push_back(std::move(*it));
                it = mjpeg_clients_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& c : finished) {
        if (c->worker.joinable()) {
            c->worker.join();
        }
        if (c->fd >= 0) {
            ::close(c->fd);
            c->fd = -1;
        }
    }
}

void ObsServer::mjpeg_client_loop(MjpegClient* client) {
    // Single-owner FD close: only shut down here; close() happens exclusively after worker.join()
    // in reap_finished_mjpeg_clients() or stop().
    struct ScopeExit {
        ObsServer* srv;
        MjpegClient* cli;
        ~ScopeExit() {
            if (cli->fd >= 0) {
                ::shutdown(cli->fd, SHUT_RDWR);
            }
            srv->active_mjpeg_clients_.fetch_sub(1);
            if (srv->active_mjpeg_clients_.load() == 0 && srv->pending_snapshots_.load() == 0) {
                std::lock_guard<std::mutex> lk(srv->video_mu_);
                if (srv->active_mjpeg_clients_.load() == 0 && srv->pending_snapshots_.load() == 0) {
                    srv->latest_jpeg_.reset();
                    srv->latest_jpeg_at_ = {};
                }
            }
            cli->done.store(true, std::memory_order_release);
        }
    } guard{this, client};

    std::string mjpeg_hdr;
    mjpeg_hdr.reserve(384);
    mjpeg_hdr += "HTTP/1.1 200 OK\r\n"
                 "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
                 "Cache-Control: no-store, no-cache, must-revalidate, pre-check=0, post-check=0, max-age=0\r\n"
                 "Pragma: no-cache\r\n"
                 "X-Content-Type-Options: nosniff\r\n"
                 "Cross-Origin-Resource-Policy: same-site\r\n"
                 "Vary: Origin\r\n";
    append_cors_origin_header(mjpeg_hdr, client->origin);
    mjpeg_hdr += "Connection: close\r\n\r\n";

    if (!send_all_cancellable(client->fd, mjpeg_hdr, wake_fd_, running_)) {
        return;
    }

    uint64_t last_seq = 0;
    std::string part_hdr;
    part_hdr.reserve(128);

    while (running_.load()) {
        std::shared_ptr<const std::vector<uint8_t>> jpg;
        {
            std::unique_lock<std::mutex> lk(video_mu_);
            video_cv_.wait_for(lk, std::chrono::milliseconds(200), [&] {
                return !running_.load() ||
                       (jpeg_seq_ != last_seq && latest_jpeg_ && !latest_jpeg_->empty());
            });
            if (!running_.load()) break;
            if (jpeg_seq_ == last_seq || !latest_jpeg_ || latest_jpeg_->empty()) {
                lk.unlock();
                if (peer_disconnected(client->fd)) break;
                continue;
            }
            last_seq = jpeg_seq_;
            jpg = latest_jpeg_;
        }

        part_hdr.clear();
        part_hdr += "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: ";
        part_hdr += std::to_string(jpg->size());
        part_hdr += "\r\n\r\n";

        static constexpr std::string_view kPartTrailer = "\r\n";
        const SendContext frame_ctx{wake_fd_, running_, std::chrono::steady_clock::now() + kSendTimeout};
        iovec iov[3]{
            {const_cast<char*>(part_hdr.data()), part_hdr.size()},
            {const_cast<uint8_t*>(jpg->data()), jpg->size()},
            {const_cast<char*>(kPartTrailer.data()), kPartTrailer.size()},
        };
        if (!send_iov_all_until(client->fd, iov, 3, frame_ctx)) break;
    }
}

void ObsServer::accept_loop() {
    auto last_maintenance = std::chrono::steady_clock::now();

    while (running_.load()) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_maintenance >= std::chrono::milliseconds(150)) {
            reap_finished_mjpeg_clients();
            emotion_sse_.prune_disconnected();
            framing_sse_.prune_disconnected();
            reaction_sse_.prune_disconnected();
            if (active_mjpeg_clients_.load() == 0 && pending_snapshots_.load() == 0) {
                std::lock_guard<std::mutex> lk(video_mu_);
                if (active_mjpeg_clients_.load() == 0 && pending_snapshots_.load() == 0 &&
                    latest_jpeg_ &&
                    (std::chrono::steady_clock::now() - latest_jpeg_at_) > kSnapshotFreshnessWindow) {
                    latest_jpeg_.reset();
                    latest_jpeg_at_ = {};
                }
            }
            last_maintenance = now;
        }

        pollfd pfds[2]{};
        pfds[0].fd = listen_fd_;
        pfds[0].events = POLLIN;
        nfds_t nfds = 1;
        if (wake_fd_ >= 0) {
            pfds[1].fd = wake_fd_;
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        const int pr = ::poll(pfds, nfds, 150);
        if (pr < 0) {
            if (errno == EINTR) continue;
            if (!running_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (pr == 0) {
            continue;
        }
        if (nfds == 2 && (pfds[1].revents & POLLIN)) {
            if (!running_.load()) break;
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (!running_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (!(pfds[0].revents & POLLIN)) {
            continue;
        }

        sockaddr_in cli{};
        socklen_t len = sizeof(cli);
        const int cfd = ::accept4(listen_fd_, reinterpret_cast<sockaddr*>(&cli), &len, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
                continue;
            }
            if (errno == EMFILE || errno == ENFILE) {
                reap_finished_mjpeg_clients();
                emotion_sse_.prune_disconnected();
                framing_sse_.prune_disconnected();
                reaction_sse_.prune_disconnected();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            } else {
                if (!running_.load()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            continue;
        }

        bool queued = false;
        {
            std::lock_guard<std::mutex> lk(http_queue_mu_);
            if (!http_stopping_ && http_client_queue_.size() < kMaxPendingHttpClients) {
                http_client_queue_.push_back(cfd);
                queued = true;
            }
        }
        if (queued) {
            http_queue_cv_.notify_one();
        } else {
            ::close(cfd);
        }
    }
}

void ObsServer::http_worker_loop() {
    while (true) {
        int cfd = -1;
        {
            std::unique_lock<std::mutex> lk(http_queue_mu_);
            http_queue_cv_.wait(lk, [&] {
                return http_stopping_ || !http_client_queue_.empty();
            });
            if (http_stopping_) {
                break;
            }
            cfd = http_client_queue_.front();
            http_client_queue_.pop_front();
        }

        int nodelay = 1;
        ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        handle_client(cfd);
    }
}

ObsServer::HttpReadStatus ObsServer::read_http_request(int client_fd, std::string& out) const {
    out.clear();
    out.reserve(1024);

    constexpr auto kTotalTimeout = std::chrono::milliseconds(2000);
    const auto deadline = std::chrono::steady_clock::now() + kTotalTimeout;

    char chunk[1024];
    while (running_.load()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return HttpReadStatus::ClosedOrTimeout;
        }
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        const int wait_ms = (wake_fd_ >= 0) ? std::max(1, rem_ms) : std::min(std::max(1, rem_ms), 100);

        pollfd pfds[2]{};
        pfds[0].fd = client_fd;
        pfds[0].events = POLLIN;
        nfds_t nfds = 1;
        if (wake_fd_ >= 0) {
            pfds[1].fd = wake_fd_;
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        const int pr = ::poll(pfds, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return HttpReadStatus::ClosedOrTimeout;
        }
        if (pr == 0) {
            continue;
        }
        if (nfds == 2 && (pfds[1].revents & POLLIN)) {
            return HttpReadStatus::ClosedOrTimeout;
        }
        if (pfds[0].revents & (POLLERR | POLLNVAL)) {
            return HttpReadStatus::ClosedOrTimeout;
        }
        if (!(pfds[0].revents & (POLLIN | POLLHUP))) {
            continue;
        }

        const size_t space = kMaxHttpHeaderBytes - out.size();
        const size_t to_read = std::min(space, sizeof(chunk));
        ssize_t n = 0;
        do {
            n = ::recv(client_fd, chunk, to_read, MSG_DONTWAIT);
        } while (n < 0 && errno == EINTR);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return HttpReadStatus::ClosedOrTimeout;
        }
        if (n == 0) {
            return out.empty() ? HttpReadStatus::ClosedOrTimeout : HttpReadStatus::Malformed;
        }

        const size_t prev_len = out.size();
        out.append(chunk, static_cast<size_t>(n));
        const size_t search_from = (prev_len >= 3) ? (prev_len - 3) : 0;
        if (out.find("\r\n\r\n", search_from) != std::string::npos) {
            return HttpReadStatus::Ok;
        }
        if (out.size() >= kMaxHttpHeaderBytes) {
            return HttpReadStatus::HeadersTooLarge;
        }
    }
    return HttpReadStatus::ClosedOrTimeout;
}

void ObsServer::send_http_response(int fd, const HttpResponseSpec& resp) const {
    std::string hdr;
    hdr.reserve(320);
    hdr += "HTTP/1.1 ";
    hdr += resp.status;
    hdr += "\r\nContent-Type: ";
    hdr += resp.content_type;
    hdr += "\r\nContent-Length: ";
    hdr += std::to_string(resp.body.size());
    hdr += "\r\nCache-Control: no-store, no-cache\r\n"
           "X-Content-Type-Options: nosniff\r\n"
           "Vary: Origin\r\n";
    append_cors_origin_header(hdr, resp.origin);
    if (!resp.extra_headers.empty()) {
        hdr.append(resp.extra_headers.data(), resp.extra_headers.size());
    }
    hdr += "Connection: close\r\n\r\n";

    const SendContext ctx{wake_fd_, running_, std::chrono::steady_clock::now() + kSendTimeout};
    iovec iov[2]{
        {const_cast<char*>(hdr.data()), hdr.size()},
        {const_cast<char*>(resp.body.data()), (resp.head_only ? 0 : resp.body.size())},
    };
    const size_t iov_count = (!resp.head_only && !resp.body.empty()) ? 2 : 1;
    if (send_iov_all_until(fd, iov, iov_count, ctx)) {
        graceful_close_http_socket(fd, running_);
    }
}

void ObsServer::send_options_response(int fd, std::string_view origin) const {
    std::string hdr;
    hdr.reserve(256);
    hdr += "HTTP/1.1 204 No Content\r\n"
           "Allow: GET, POST, OPTIONS\r\n"
           "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
           "Cache-Control: no-store, no-cache\r\n"
           "X-Content-Type-Options: nosniff\r\n"
           "Vary: Origin\r\n";
    append_cors_origin_header(hdr, origin);
    hdr += "Connection: close\r\n\r\n";
    if (send_all_cancellable(fd, hdr, wake_fd_, running_)) {
        graceful_close_http_socket(fd, running_);
    }
}

void ObsServer::send_method_not_allowed(int fd, std::string_view allow_header,
                                        std::string_view origin, bool head_only) const {
    std::string extra = "Allow: ";
    extra.append(allow_header.data(), allow_header.size());
    extra += "\r\n";
    send_http_response(fd, {.status = "405 Method Not Allowed",
                            .content_type = "text/plain",
                            .body = "Method Not Allowed",
                            .origin = origin,
                            .extra_headers = extra,
                            .head_only = head_only});
}

void ObsServer::send_cross_origin_forbidden(int fd, std::string_view origin,
                                            std::string_view extra_headers,
                                            bool head_only) const {
    send_http_response(fd, {.status = "403 Forbidden",
                            .content_type = "application/json",
                            .body = R"({"ok":false,"error":"cross_origin_forbidden"})",
                            .origin = origin,
                            .extra_headers = extra_headers,
                            .head_only = head_only});
}

ObsServer::RouteOutcome ObsServer::handle_page_route(int fd, const HttpRequestContext& req) const {
    const std::string_view target = req.line.target;
    std::string_view html;
    if (target == "/emotion" || target == "/emotion.html" || target == "/" || target == "/index.html") {
        html = kEmotionPageHtml;
    } else if (target == "/camera" || target == "/frame" || target == "/cam" || target == "/camera.html") {
        html = kCameraPageHtml;
    } else if (target == "/reactions" || target == "/reactions.html") {
        html = kReactionsPageHtml;
    } else if (target == "/mask" || target == "/mask.html") {
        html = kMaskPageHtml;
    } else {
        return RouteOutcome::NotMatched;
    }

    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.origin.value, req.is_head);
        return RouteOutcome::Responded;
    }
    send_http_response(fd, {.status = "200 OK",
                            .content_type = "text/html; charset=utf-8",
                            .body = html,
                            .origin = req.origin.value,
                            .extra_headers = kPageSecurityHeaders,
                            .head_only = req.is_head});
    return RouteOutcome::Responded;
}

ObsServer::RouteOutcome ObsServer::handle_video_route(int fd, const HttpRequestContext& req) {
    const std::string_view target = req.line.target;
    if (target != "/video" && target != "/stream" && target != "/camera.mjpg") {
        return RouteOutcome::NotMatched;
    }
    if (!req.is_get) {
        send_method_not_allowed(fd, "GET", req.origin.value, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
        send_cross_origin_forbidden(fd, req.origin.value, kCorpSameSite, false);
        return RouteOutcome::Responded;
    }
    if (!cfg_.camera_enabled) {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = "Camera streaming disabled (--no-camera)",
                                .origin = req.origin.value,
                                .extra_headers = kCorpSameSite});
        return RouteOutcome::Responded;
    }

    reap_finished_mjpeg_clients();
    bool stopping = false;
    bool too_many = false;
    bool thread_failed = false;
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        if (!running_.load()) {
            stopping = true;
        } else if (mjpeg_clients_.size() >= kMaxMjpegClients) {
            too_many = true;
        } else {
            try {
                auto client = std::make_unique<MjpegClient>();
                client->fd = fd;
                client->origin = std::string(req.origin.value);
                MjpegClient* raw = client.get();
                mjpeg_clients_.push_back(std::move(client));
                active_mjpeg_clients_.fetch_add(1);
                try {
                    raw->worker = std::thread(&ObsServer::mjpeg_client_loop, this, raw);
                } catch (const std::exception&) {
                    active_mjpeg_clients_.fetch_sub(1);
                    raw->fd = -1;
                    mjpeg_clients_.pop_back();
                    if (active_mjpeg_clients_.load() == 0 && pending_snapshots_.load() == 0) {
                        latest_jpeg_.reset();
                        latest_jpeg_at_ = {};
                    }
                    thread_failed = true;
                }
            } catch (const std::exception&) {
                thread_failed = true;
            }
        }
    }
    if (stopping) {
        return RouteOutcome::Responded;
    }
    if (too_many || thread_failed) {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = too_many ? "Too many video clients" : "Unable to start video stream",
                                .origin = req.origin.value,
                                .extra_headers = kCorpSameSite});
        return RouteOutcome::Responded;
    }
    return RouteOutcome::OwnershipTransferred;
}

ObsServer::RouteOutcome ObsServer::handle_snapshot_route(int fd, const HttpRequestContext& req) {
    if (req.line.target != "/snapshot.jpg") {
        return RouteOutcome::NotMatched;
    }
    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.origin.value, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
        send_cross_origin_forbidden(fd, req.origin.value, kCorpSameSite, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!cfg_.camera_enabled) {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = "Camera streaming disabled (--no-camera)",
                                .origin = req.origin.value,
                                .extra_headers = kCorpSameSite,
                                .head_only = req.is_head});
        return RouteOutcome::Responded;
    }

    std::shared_ptr<const std::vector<uint8_t>> jpg;
    {
        std::unique_lock<std::mutex> lk(video_mu_);
        const auto now = std::chrono::steady_clock::now();
        const bool can_reuse =
            latest_jpeg_ && !latest_jpeg_->empty() &&
            (active_mjpeg_clients_.load() > 0 ||
             (latest_jpeg_at_ != std::chrono::steady_clock::time_point{} &&
              (now - latest_jpeg_at_) <= kSnapshotFreshnessWindow));
        if (can_reuse) {
            jpg = latest_jpeg_;
            if (active_mjpeg_clients_.load() == 0 && pending_snapshots_.load() == 0) {
                latest_jpeg_.reset();
                latest_jpeg_at_ = {};
            }
        } else {
            latest_jpeg_.reset();
            latest_jpeg_at_ = {};
            {
                struct PendingGuard {
                    std::atomic<int>& counter;
                    explicit PendingGuard(std::atomic<int>& c) : counter(c) { counter.fetch_add(1); }
                    ~PendingGuard() { counter.fetch_sub(1); }
                } pending_guard(pending_snapshots_);

                const uint64_t start_seq = jpeg_seq_;
                video_cv_.wait_for(lk, std::chrono::milliseconds(500), [&] {
                    return !running_.load() ||
                           (jpeg_seq_ != start_seq && latest_jpeg_ && !latest_jpeg_->empty());
                });
                if (running_.load() && jpeg_seq_ != start_seq && latest_jpeg_ && !latest_jpeg_->empty()) {
                    jpg = latest_jpeg_;
                }
            }
            if (active_mjpeg_clients_.load() == 0 && pending_snapshots_.load() == 0) {
                latest_jpeg_.reset();
                latest_jpeg_at_ = {};
            }
            if (!running_.load()) {
                return RouteOutcome::Responded;
            }
        }
    }

    if (jpg && !jpg->empty()) {
        const std::string_view jpg_view(reinterpret_cast<const char*>(jpg->data()), jpg->size());
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "image/jpeg",
                                .body = jpg_view,
                                .origin = req.origin.value,
                                .extra_headers = kCorpSameSite,
                                .head_only = req.is_head});
    } else {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = "No video frame available yet",
                                .origin = req.origin.value,
                                .extra_headers = kCorpSameSite,
                                .head_only = req.is_head});
    }
    return RouteOutcome::Responded;
}

ObsServer::RouteOutcome ObsServer::handle_sse_route(int fd, const HttpRequestContext& req,
                                                    SseChannel& channel) {
    if (!req.is_get) {
        send_method_not_allowed(fd, "GET", req.origin.value, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
        send_cross_origin_forbidden(fd, req.origin.value, kCorpSameSite, false);
        return RouteOutcome::Responded;
    }
    return channel.attach(fd, req.origin.value, wake_fd_, running_)
               ? RouteOutcome::OwnershipTransferred
               : RouteOutcome::Responded;
}

ObsServer::RouteOutcome ObsServer::handle_api_route(int fd, const HttpRequestContext& req) {
    const std::string_view target = req.line.target;

    auto respond_json_read = [&](std::string_view body, std::string_view extra_headers = {},
                                 bool require_allowed_origin = false) -> RouteOutcome {
        if (!req.is_get && !req.is_head) {
            send_method_not_allowed(fd, "GET, HEAD", req.origin.value, req.is_head);
            return RouteOutcome::Responded;
        }
        if (require_allowed_origin &&
            !is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
            send_cross_origin_forbidden(fd, req.origin.value, kCorpSameSite, req.is_head);
            return RouteOutcome::Responded;
        }
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "application/json",
                                .body = body,
                                .origin = req.origin.value,
                                .extra_headers = extra_headers,
                                .head_only = req.is_head});
        return RouteOutcome::Responded;
    };

    if (target == "/health" || target == "/api/status") {
        return respond_json_read(status_json(), {}, false);
    }
    if (target == "/api/framing/state") {
        return respond_json_read(framing_sse_.snapshot(), kCorpSameSite, true);
    }
    if (target == "/api/reactions/state") {
        return respond_json_read(reaction_sse_.snapshot(), kCorpSameSite, true);
    }
    if (target == "/api/emotion/state" || target == "/api/state") {
        return respond_json_read(emotion_sse_.snapshot(), kCorpSameSite, true);
    }

    if (target == "/api/framing/events") {
        return handle_sse_route(fd, req, framing_sse_);
    }
    if (target == "/api/reactions/events") {
        return handle_sse_route(fd, req, reaction_sse_);
    }
    if (target == "/api/emotion/events" || target == "/events") {
        return handle_sse_route(fd, req, emotion_sse_);
    }

    auto respond_post_flag = [&](bool feature_enabled, std::string_view disabled_body,
                                 std::atomic<bool>& flag, std::string_view ok_body) -> RouteOutcome {
        if (!req.is_post) {
            send_method_not_allowed(fd, "POST", req.origin.value, req.is_head);
            return RouteOutcome::Responded;
        }
        if (!is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
            send_cross_origin_forbidden(fd, req.origin.value, {}, false);
            return RouteOutcome::Responded;
        }
        if (!feature_enabled) {
            send_http_response(fd, {.status = "409 Conflict",
                                    .content_type = "application/json",
                                    .body = disabled_body,
                                    .origin = req.origin.value});
            return RouteOutcome::Responded;
        }
        flag.store(true);
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "application/json",
                                .body = ok_body,
                                .origin = req.origin.value});
        return RouteOutcome::Responded;
    };

    if (target == "/api/framing/reset") {
        return respond_post_flag(cfg_.camera_enabled,
                                 R"({"ok":false,"error":"camera_disabled"})",
                                 framing_reset_req_,
                                 R"({"ok":true,"action":"framing_reset"})");
    }
    if (target == "/api/calibrate") {
        return respond_post_flag(cfg_.emotion_enabled,
                                 R"({"ok":false,"error":"emotion_disabled"})",
                                 calibrate_req_,
                                 R"({"ok":true,"action":"calibrate"})");
    }
    if (target == "/api/calibrate/reset") {
        return respond_post_flag(cfg_.emotion_enabled,
                                 R"({"ok":false,"error":"emotion_disabled"})",
                                 calibrate_reset_req_,
                                 R"({"ok":true,"action":"reset"})");
    }
    if (target == "/api/reactions/trigger") {
        if (!req.is_post) {
            send_method_not_allowed(fd, "POST", req.origin.value, req.is_head);
            return RouteOutcome::Responded;
        }
        if (!is_allowed_origin_for_request(req.origin, req.sec_fetch_site, req.host.value, cfg_)) {
            send_cross_origin_forbidden(fd, req.origin.value, {}, false);
            return RouteOutcome::Responded;
        }
        if (!cfg_.reactions_enabled) {
            send_http_response(fd, {.status = "409 Conflict",
                                    .content_type = "application/json",
                                    .body = R"({"ok":false,"error":"reactions_disabled"})",
                                    .origin = req.origin.value});
            return RouteOutcome::Responded;
        }
        const auto name_param = find_query_param(req.line.query, "name");
        const std::string_view name = name_param.value_or(std::string_view{});
        ReactionKind rk = ReactionKind::None;
        if (!parse_reaction_name(name, rk)) {
            send_http_response(
                fd, {.status = "400 Bad Request",
                     .content_type = "application/json",
                     .body = R"({"ok":false,"error":"invalid_reaction","valid":["thumbs_up","thumbs_down","balloons","confetti","fireworks","rain","hearts","lasers"]})",
                     .origin = req.origin.value});
            return RouteOutcome::Responded;
        }
        manual_reaction_req_.store(static_cast<int>(rk));
        const std::string body = std::string(R"({"ok":true,"reaction":")") + reaction_id_str(rk) + "\"}";
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "application/json",
                                .body = body,
                                .origin = req.origin.value});
        return RouteOutcome::Responded;
    }

    return RouteOutcome::NotMatched;
}

ObsServer::RouteOutcome ObsServer::handle_emoji_route(int fd, const HttpRequestContext& req) const {
    const std::string_view target = req.line.target;
    if (target.rfind("/emoji/", 0) != 0 || target.size() <= 11 ||
        target.substr(target.size() - 4) != ".svg") {
        return RouteOutcome::NotMatched;
    }
    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.origin.value, req.is_head);
        return RouteOutcome::Responded;
    }
    const std::string_view name = target.substr(7, target.size() - 11);
    const std::string_view svg = emotion_svg(name);
    send_http_response(fd, {.status = "200 OK",
                            .content_type = "image/svg+xml; charset=utf-8",
                            .body = svg,
                            .origin = req.origin.value,
                            .extra_headers = kSvgSecurityHeaders,
                            .head_only = req.is_head});
    return RouteOutcome::Responded;
}

void ObsServer::handle_client(int client_fd) {
    UniqueFd fd(client_fd);

    std::string raw_req;
    const HttpReadStatus read_status = read_http_request(fd.get(), raw_req);
    if (read_status == HttpReadStatus::ClosedOrTimeout) {
        return;
    }
    if (read_status == HttpReadStatus::HeadersTooLarge) {
        send_http_response(fd.get(), {.status = "431 Request Header Fields Too Large",
                                      .content_type = "text/plain",
                                      .body = "Request Header Fields Too Large"});
        return;
    }
    if (read_status == HttpReadStatus::Malformed) {
        send_http_response(fd.get(), {.status = "400 Bad Request",
                                      .content_type = "text/plain",
                                      .body = "Bad Request"});
        return;
    }

    const size_t hdr_end = raw_req.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        send_http_response(fd.get(), {.status = "400 Bad Request",
                                      .content_type = "text/plain",
                                      .body = "Bad Request"});
        return;
    }
    const std::string_view header_block(raw_req.data(), hdr_end + 2);

    HttpRequestContext req{};
    if (!parse_http_request_line(header_block, req.line) ||
        !validate_http_header_block(header_block)) {
        send_http_response(fd.get(), {.status = "400 Bad Request",
                                      .content_type = "text/plain",
                                      .body = "Bad Request",
                                      .head_only = (req.line.method == "HEAD")});
        return;
    }

    req.host = extract_host_header(header_block);
    req.origin = extract_origin_header(header_block);
    req.sec_fetch_site = extract_sec_fetch_site(header_block);
    req.is_get = (req.line.method == "GET");
    req.is_head = (req.line.method == "HEAD");
    req.is_post = (req.line.method == "POST");

    if (req.host.duplicate || (!req.host.present && req.line.version == "HTTP/1.1")) {
        send_http_response(fd.get(), {.status = "400 Bad Request",
                                      .content_type = "text/plain",
                                      .body = "Bad Request",
                                      .origin = req.origin.value,
                                      .head_only = req.is_head});
        return;
    }
    if (req.host.present && !is_allowed_host(req.host.value, cfg_.host, cfg_.port)) {
        send_http_response(fd.get(), {.status = "403 Forbidden",
                                      .content_type = "text/plain",
                                      .body = "Forbidden",
                                      .origin = req.origin.value,
                                      .head_only = req.is_head});
        return;
    }

    if (req.line.method == "OPTIONS") {
        send_options_response(fd.get(), req.origin.value);
        return;
    }

    auto dispatch = [&](RouteOutcome outcome) -> bool {
        if (outcome == RouteOutcome::OwnershipTransferred) {
            fd.release();
            return true;
        }
        return outcome == RouteOutcome::Responded;
    };

    if (dispatch(handle_page_route(fd.get(), req))) return;
    if (dispatch(handle_video_route(fd.get(), req))) return;
    if (dispatch(handle_snapshot_route(fd.get(), req))) return;
    if (dispatch(handle_api_route(fd.get(), req))) return;
    if (dispatch(handle_emoji_route(fd.get(), req))) return;

    send_http_response(fd.get(), {.status = "404 Not Found",
                                  .content_type = "text/plain",
                                  .body = "Not Found",
                                  .origin = req.origin.value,
                                  .head_only = req.is_head});
}

} // namespace ofe
