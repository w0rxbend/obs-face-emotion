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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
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

struct HttpResponseOptions {
    std::string_view origin;
    std::string_view extra_headers;
    bool head_only = false;
};

char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

std::string_view trim_ows(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view extract_origin_header(std::string_view header_block) {
    const size_t first_nl = header_block.find('\n');
    if (first_nl == std::string_view::npos) return {};

    std::string_view found;
    bool seen = false;
    size_t pos = first_nl + 1;
    while (pos < header_block.size()) {
        const size_t nl = header_block.find('\n', pos);
        const size_t end = (nl == std::string_view::npos) ? header_block.size() : nl;
        std::string_view line = header_block.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) break;

        const size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            const std::string_view name = line.substr(0, colon);
            if (ascii_iequals(name, "origin")) {
                if (seen) {
                    // Reject ambiguous duplicate Origin headers.
                    return {};
                }
                seen = true;
                found = trim_ows(line.substr(colon + 1));
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return found;
}

void append_cors_origin_header(std::string& hdr, std::string_view origin) {
    if (is_loopback_origin(origin)) {
        hdr += "Access-Control-Allow-Origin: ";
        hdr.append(origin.data(), origin.size());
        hdr += "\r\n";
    }
}

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

void send_http_response(int fd, const char* status, const char* content_type,
                        const char* body, size_t body_len,
                        const HttpResponseOptions& opts = {}) {
    std::string hdr;
    hdr.reserve(320);
    hdr += "HTTP/1.1 ";
    hdr += status;
    hdr += "\r\nContent-Type: ";
    hdr += content_type;
    hdr += "\r\nContent-Length: ";
    hdr += std::to_string(body_len);
    hdr += "\r\nCache-Control: no-store, no-cache\r\n"
           "X-Content-Type-Options: nosniff\r\n"
           "Vary: Origin\r\n";
    append_cors_origin_header(hdr, opts.origin);
    if (!opts.extra_headers.empty()) {
        hdr.append(opts.extra_headers.data(), opts.extra_headers.size());
    }
    hdr += "Connection: close\r\n\r\n";
    if (send_all(fd, hdr.data(), hdr.size()) && !opts.head_only && body_len > 0) {
        send_all(fd, body, body_len);
    }
}

void send_http_response(int fd, const char* status, const char* content_type,
                        std::string_view body,
                        const HttpResponseOptions& opts = {}) {
    send_http_response(fd, status, content_type, body.data(), body.size(), opts);
}

void send_options_response(int fd, std::string_view origin) {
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
    send_all(fd, hdr.data(), hdr.size());
}

void send_method_not_allowed(int fd, std::string_view allow_header,
                             std::string_view origin, bool head_only) {
    std::string extra = "Allow: ";
    extra.append(allow_header.data(), allow_header.size());
    extra += "\r\n";
    send_http_response(fd, "405 Method Not Allowed", "text/plain", "Method Not Allowed",
                       HttpResponseOptions{origin, extra, head_only});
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

// --- Pure testable HTTP helpers ---

bool parse_http_request_line(std::string_view raw, HttpRequestLine& out) {
    out = HttpRequestLine{};
    if (raw.empty()) return false;

    const size_t lf = raw.find('\n');
    std::string_view line = (lf == std::string_view::npos) ? raw : raw.substr(0, lf);
    if (lf != std::string_view::npos && !line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    if (line.empty()) return false;

    // Reject control chars (including bare CR, NUL, tabs, DEL) anywhere in the request line.
    for (char c : line) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7F) return false;
    }

    const size_t sp1 = line.find(' ');
    if (sp1 == std::string_view::npos || sp1 == 0) return false;
    const size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos || sp2 == sp1 + 1) return false;

    const std::string_view method = line.substr(0, sp1);
    const std::string_view full_target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string_view version = line.substr(sp2 + 1);

    if (method.size() > 16) return false;
    for (char c : method) {
        if (c < 'A' || c > 'Z') return false;
    }

    if (full_target.empty()) return false;
    if (full_target[0] != '/' && full_target != "*") return false;
    for (char c : full_target) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc <= 0x20 || uc >= 0x7F) return false;
    }

    if (version != "HTTP/1.1" && version != "HTTP/1.0") return false;

    std::string_view target = full_target;
    std::string_view query;
    const size_t qpos = full_target.find('?');
    if (qpos != std::string_view::npos) {
        target = full_target.substr(0, qpos);
        query = full_target.substr(qpos + 1);
    }

    out.method = method;
    out.target = target;
    out.query = query;
    out.version = version;
    return true;
}

std::optional<std::string_view> find_query_param(std::string_view query, std::string_view key) {
    if (key.empty() || query.empty()) return std::nullopt;
    size_t pos = 0;
    while (pos <= query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string_view pair =
            (amp == std::string_view::npos) ? query.substr(pos) : query.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        const std::string_view k = (eq == std::string_view::npos) ? pair : pair.substr(0, eq);
        if (k == key) {
            return (eq == std::string_view::npos) ? std::string_view{} : pair.substr(eq + 1);
        }
        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }
    return std::nullopt;
}

bool is_loopback_origin(std::string_view origin) {
    constexpr std::string_view kPrefixes[] = {
        "http://127.0.0.1",
        "http://localhost",
        "http://[::1]",
    };
    std::string_view rest;
    bool matched = false;
    for (std::string_view prefix : kPrefixes) {
        if (origin.size() >= prefix.size() && origin.substr(0, prefix.size()) == prefix) {
            rest = origin.substr(prefix.size());
            matched = true;
            break;
        }
    }
    if (!matched) return false;
    if (rest.empty()) return true;
    if (rest.front() != ':') return false;
    rest.remove_prefix(1);
    if (rest.empty() || rest.size() > 5 || rest.front() == '0') return false;

    int port = 0;
    for (char c : rest) {
        if (c < '0' || c > '9') return false;
        port = port * 10 + (c - '0');
    }
    return port >= 1 && port <= 65535;
}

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
        const ssize_t n = ::send(c.fd, ptr, rem, MSG_NOSIGNAL);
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
        // Still draining an in-progress frame tail: never interleave a new frame on the wire.
        if (c.pending_offset < c.pending.size()) {
            return true;
        }
    }

    size_t sent = 0;
    while (sent < sse_msg.size()) {
        const ssize_t n = ::send(c.fd, sse_msg.data() + sent, sse_msg.size() - sent, MSG_NOSIGNAL);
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
            }
            return true;
        }
        return false;
    }
    return true;
}

void ObsServer::SseChannel::prune_disconnected_locked() {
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
        ++it;
    }
}

void ObsServer::SseChannel::publish(std::string json) {
    const std::string sse_msg = "data: " + json + "\n\n";
    std::lock_guard<std::mutex> lk(mu_);
    latest_json_ = std::move(json);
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

bool ObsServer::SseChannel::attach(int client_fd, std::string_view origin) {
    std::string init_json;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return false;
        init_json = latest_json_;
    }

    // Send SSE headers + initial snapshot while blocking (with SO_SNDTIMEO),
    // never holding mu_ across blocking I/O.
    std::string init_payload;
    init_payload.reserve(256 + init_json.size());
    init_payload += "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: keep-alive\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "Vary: Origin\r\n";
    append_cors_origin_header(init_payload, origin);
    init_payload += "\r\n";
    init_payload += "data: ";
    init_payload += init_json;
    init_payload += "\n\n";

    if (!send_all(client_fd, init_payload.data(), init_payload.size())) {
        return false;
    }

    const int flags = ::fcntl(client_fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (closed_) return false;

    if (clients_.size() >= kMaxSseClients) {
        prune_disconnected_locked();
    }
    while (clients_.size() >= kMaxSseClients) {
        ::shutdown(clients_.front().fd, SHUT_RDWR);
        ::close(clients_.front().fd);
        clients_.erase(clients_.begin());
    }

    Client cli;
    cli.fd = client_fd;
    if (latest_json_ != init_json) {
        const std::string delta_msg = "data: " + latest_json_ + "\n\n";
        if (!send_frame_locked(cli, delta_msg)) {
            return false;
        }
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
    {
        std::lock_guard<std::mutex> lk(svg_mu_);
        last_svg_emotion_ = "__init__";
    }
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
        jpeg_seq_ = 0;
    }

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        err = "socket() failed: " + std::string(std::strerror(errno));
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
        err = "bind(" + cfg_.host + ":" + std::to_string(cfg_.port) + ") failed: " + std::strerror(errno);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::listen(listen_fd_, 32) != 0) {
        err = "listen() failed: " + std::string(std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);

    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        write_svg_file(init_emo);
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
    } catch (const std::system_error& e) {
        err = std::string("Failed to start server threads: ") + e.what();
        stop();
        return false;
    }
    return true;
}

void ObsServer::stop() {
    // 1. Signal shutdown under locks before notifying condition variables (eliminates lost wakeups).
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

    // 2. Wake accept_thread_ and any workers waiting in poll() BEFORE closing listen_fd_/wake_fd_.
    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        const ssize_t wr = ::write(wake_fd_, &one, sizeof(one));
        (void)wr;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
    }

    // 3. Join accept_thread_ and short-request HTTP workers before closing listen_fd_/wake_fd_.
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
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
        wake_fd_ = -1;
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

    // 5. Close all SSE channels.
    emotion_sse_.close_all();
    framing_sse_.close_all();
    reaction_sse_.close_all();
}

bool ObsServer::wants_video_frame() const {
    return cfg_.camera_enabled &&
           (active_mjpeg_clients_.load() > 0 || pending_snapshots_.load() > 0);
}

size_t ObsServer::sse_client_count() const {
    return emotion_sse_.client_count() + framing_sse_.client_count() + reaction_sse_.client_count();
}

void ObsServer::publish_video(std::vector<uint8_t> jpeg) {
    if (!cfg_.camera_enabled || jpeg.empty()) return;
    auto shared = std::make_shared<const std::vector<uint8_t>>(std::move(jpeg));
    {
        std::lock_guard<std::mutex> lk(video_mu_);
        latest_jpeg_ = std::move(shared);
        ++jpeg_seq_;
    }
    video_cv_.notify_all();
}

void ObsServer::publish_emotion(const EmotionState& state) {
    emotion_sse_.publish(emotion_state_to_json(state));
    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        write_svg_file(state);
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

    if (!send_all(client->fd, mjpeg_hdr.data(), mjpeg_hdr.size())) {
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

        if (!send_all(client->fd, part_hdr.data(), part_hdr.size())) break;
        if (!send_all(client->fd, reinterpret_cast<const char*>(jpg->data()), jpg->size())) break;
        if (!send_all(client->fd, "\r\n", 2)) break;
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

        timeval tv{};
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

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
            n = ::recv(client_fd, chunk, to_read, 0);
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

void ObsServer::handle_client(int client_fd) {
    UniqueFd fd(client_fd);

    std::string raw_req;
    const HttpReadStatus read_status = read_http_request(fd.get(), raw_req);
    if (read_status == HttpReadStatus::ClosedOrTimeout) {
        return;
    }
    if (read_status == HttpReadStatus::HeadersTooLarge) {
        send_http_response(fd.get(), "431 Request Header Fields Too Large", "text/plain",
                           "Request Header Fields Too Large");
        return;
    }
    if (read_status == HttpReadStatus::Malformed) {
        send_http_response(fd.get(), "400 Bad Request", "text/plain", "Bad Request");
        return;
    }

    const size_t hdr_end = raw_req.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        send_http_response(fd.get(), "400 Bad Request", "text/plain", "Bad Request");
        return;
    }
    const std::string_view header_block(raw_req.data(), hdr_end + 2);

    HttpRequestLine req{};
    if (!parse_http_request_line(header_block, req)) {
        send_http_response(fd.get(), "400 Bad Request", "text/plain", "Bad Request");
        return;
    }

    const std::string_view origin = extract_origin_header(header_block);
    const std::string_view method = req.method;
    const std::string_view target = req.target;
    const std::string_view query = req.query;
    const bool is_get = (method == "GET");
    const bool is_head = (method == "HEAD");
    const bool is_post = (method == "POST");

    if (method == "OPTIONS") {
        send_options_response(fd.get(), origin);
        return;
    }

    const HttpResponseOptions read_opts{origin, {}, is_head};

    // --- Dedicated Browser Source pages (GET/HEAD) ---
    if (target == "/emotion" || target == "/emotion.html" || target == "/" || target == "/index.html") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "text/html; charset=utf-8", kEmotionPageHtml, read_opts);
        return;
    }
    if (target == "/camera" || target == "/frame" || target == "/cam" || target == "/camera.html") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "text/html; charset=utf-8", kCameraPageHtml, read_opts);
        return;
    }
    if (target == "/reactions" || target == "/reactions.html") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "text/html; charset=utf-8", kReactionsPageHtml, read_opts);
        return;
    }
    if (target == "/mask" || target == "/mask.html") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "text/html; charset=utf-8", kMaskPageHtml, read_opts);
        return;
    }

    // --- Health & capabilities (GET/HEAD) ---
    if (target == "/health" || target == "/api/status") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "application/json", status_json(), read_opts);
        return;
    }

    // --- Camera & Auto-Framing endpoints ---
    if (target == "/video" || target == "/stream" || target == "/camera.mjpg") {
        if (!is_get) {
            send_method_not_allowed(fd.get(), "GET", origin, is_head);
            return;
        }
        constexpr std::string_view kCorpSameSite = "Cross-Origin-Resource-Policy: same-site\r\n";
        if (!cfg_.camera_enabled) {
            send_http_response(fd.get(), "503 Service Unavailable", "text/plain",
                               "Camera streaming disabled (--no-camera)",
                               HttpResponseOptions{origin, kCorpSameSite, false});
            return;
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
                auto client = std::make_unique<MjpegClient>();
                client->fd = fd.get();
                client->origin = std::string(origin);
                MjpegClient* raw = client.get();
                active_mjpeg_clients_.fetch_add(1);
                try {
                    client->worker = std::thread(&ObsServer::mjpeg_client_loop, this, raw);
                    fd.release();
                    mjpeg_clients_.push_back(std::move(client));
                } catch (const std::system_error&) {
                    active_mjpeg_clients_.fetch_sub(1);
                    thread_failed = true;
                }
            }
        }
        if (stopping) {
            return;
        }
        if (too_many || thread_failed) {
            send_http_response(fd.get(), "503 Service Unavailable", "text/plain",
                               too_many ? "Too many video clients" : "Unable to start video stream",
                               HttpResponseOptions{origin, kCorpSameSite, false});
            return;
        }
        return;
    }
    if (target == "/snapshot.jpg") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        constexpr std::string_view kCorpSameSite = "Cross-Origin-Resource-Policy: same-site\r\n";
        const HttpResponseOptions snap_opts{origin, kCorpSameSite, is_head};
        if (!cfg_.camera_enabled) {
            send_http_response(fd.get(), "503 Service Unavailable", "text/plain",
                               "Camera streaming disabled (--no-camera)", snap_opts);
            return;
        }
        struct PendingGuard {
            std::atomic<int>& counter;
            explicit PendingGuard(std::atomic<int>& c) : counter(c) { counter.fetch_add(1); }
            ~PendingGuard() { counter.fetch_sub(1); }
        } pending_guard(pending_snapshots_);

        std::shared_ptr<const std::vector<uint8_t>> jpg;
        {
            std::unique_lock<std::mutex> lk(video_mu_);
            const uint64_t start_seq = jpeg_seq_;
            if (active_mjpeg_clients_.load() > 0 && latest_jpeg_ && !latest_jpeg_->empty()) {
                jpg = latest_jpeg_;
            } else {
                video_cv_.wait_for(lk, std::chrono::milliseconds(500), [&] {
                    return !running_.load() ||
                           (jpeg_seq_ != start_seq && latest_jpeg_ && !latest_jpeg_->empty());
                });
                if (latest_jpeg_ && !latest_jpeg_->empty()) {
                    jpg = latest_jpeg_;
                }
            }
        }
        if (jpg && !jpg->empty()) {
            send_http_response(fd.get(), "200 OK", "image/jpeg",
                               reinterpret_cast<const char*>(jpg->data()), jpg->size(), snap_opts);
        } else {
            send_http_response(fd.get(), "503 Service Unavailable", "text/plain",
                               "No video frame available yet", snap_opts);
        }
        return;
    }
    if (target == "/api/framing/state") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "application/json", framing_sse_.snapshot(), read_opts);
        return;
    }
    if (target == "/api/framing/events") {
        if (!is_get) {
            send_method_not_allowed(fd.get(), "GET", origin, is_head);
            return;
        }
        if (framing_sse_.attach(fd.get(), origin)) {
            fd.release();
        }
        return;
    }
    if (target == "/api/framing/reset") {
        if (!is_post) {
            send_method_not_allowed(fd.get(), "POST", origin, is_head);
            return;
        }
        if (!cfg_.camera_enabled) {
            send_http_response(fd.get(), "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"camera_disabled\"}",
                               HttpResponseOptions{origin, {}, false});
            return;
        }
        framing_reset_req_.store(true);
        send_http_response(fd.get(), "200 OK", "application/json",
                           "{\"ok\":true,\"action\":\"framing_reset\"}",
                           HttpResponseOptions{origin, {}, false});
        return;
    }

    // --- Hand Gesture Reactions endpoints ---
    if (target == "/api/reactions/state") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "application/json", reaction_sse_.snapshot(), read_opts);
        return;
    }
    if (target == "/api/reactions/events") {
        if (!is_get) {
            send_method_not_allowed(fd.get(), "GET", origin, is_head);
            return;
        }
        if (reaction_sse_.attach(fd.get(), origin)) {
            fd.release();
        }
        return;
    }
    if (target == "/api/reactions/trigger") {
        if (!is_post) {
            send_method_not_allowed(fd.get(), "POST", origin, is_head);
            return;
        }
        if (!cfg_.reactions_enabled) {
            send_http_response(fd.get(), "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"reactions_disabled\"}",
                               HttpResponseOptions{origin, {}, false});
            return;
        }
        const auto name_param = find_query_param(query, "name");
        const std::string_view name = name_param.value_or(std::string_view{});
        ReactionKind rk = ReactionKind::None;
        if (!parse_reaction_name(name, rk)) {
            send_http_response(fd.get(), "400 Bad Request", "application/json",
                               "{\"ok\":false,\"error\":\"invalid_reaction\",\"valid\":[\"thumbs_up\",\"thumbs_down\",\"balloons\",\"confetti\",\"fireworks\",\"rain\",\"hearts\",\"lasers\"]}",
                               HttpResponseOptions{origin, {}, false});
            return;
        }
        manual_reaction_req_.store(static_cast<int>(rk));
        send_http_response(fd.get(), "200 OK", "application/json",
                           std::string("{\"ok\":true,\"reaction\":\"") + reaction_id_str(rk) + "\"}",
                           HttpResponseOptions{origin, {}, false});
        return;
    }

    // --- Emotion endpoints ---
    if (target == "/api/emotion/state" || target == "/api/state") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        send_http_response(fd.get(), "200 OK", "application/json", emotion_sse_.snapshot(), read_opts);
        return;
    }
    if (target == "/api/emotion/events" || target == "/events") {
        if (!is_get) {
            send_method_not_allowed(fd.get(), "GET", origin, is_head);
            return;
        }
        if (emotion_sse_.attach(fd.get(), origin)) {
            fd.release();
        }
        return;
    }
    if (target == "/api/calibrate") {
        if (!is_post) {
            send_method_not_allowed(fd.get(), "POST", origin, is_head);
            return;
        }
        if (!cfg_.emotion_enabled) {
            send_http_response(fd.get(), "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"emotion_disabled\"}",
                               HttpResponseOptions{origin, {}, false});
            return;
        }
        calibrate_req_.store(true);
        send_http_response(fd.get(), "200 OK", "application/json",
                           "{\"ok\":true,\"action\":\"calibrate\"}",
                           HttpResponseOptions{origin, {}, false});
        return;
    }
    if (target == "/api/calibrate/reset") {
        if (!is_post) {
            send_method_not_allowed(fd.get(), "POST", origin, is_head);
            return;
        }
        if (!cfg_.emotion_enabled) {
            send_http_response(fd.get(), "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"emotion_disabled\"}",
                               HttpResponseOptions{origin, {}, false});
            return;
        }
        calibrate_reset_req_.store(true);
        send_http_response(fd.get(), "200 OK", "application/json",
                           "{\"ok\":true,\"action\":\"reset\"}",
                           HttpResponseOptions{origin, {}, false});
        return;
    }
    if (target.rfind("/emoji/", 0) == 0 && target.size() > 11 &&
        target.substr(target.size() - 4) == ".svg") {
        if (!is_get && !is_head) {
            send_method_not_allowed(fd.get(), "GET, HEAD", origin, is_head);
            return;
        }
        const std::string_view name = target.substr(7, target.size() - 11);
        const std::string_view svg = emotion_svg(name);
        send_http_response(fd.get(), "200 OK", "image/svg+xml; charset=utf-8", svg, read_opts);
        return;
    }

    send_http_response(fd.get(), "404 Not Found", "text/plain", "Not Found", read_opts);
}

void ObsServer::write_svg_file(const EmotionState& state) {
    if (cfg_.out_svg_path.empty()) return;

    std::lock_guard<std::mutex> lk(svg_mu_);
    const std::string key = (state.enabled && state.visible) ? state.emotion : "";
    if (key == last_svg_emotion_) return;

    const size_t slash = cfg_.out_svg_path.find_last_of('/');
    const std::string parent = (slash == std::string::npos) ? "" : cfg_.out_svg_path.substr(0, slash + 1);
    std::string tmpl = parent + ".obs_smartcam_svg_XXXXXX";

    const int fd = ::mkstemp(tmpl.data());
    if (fd < 0) return;

    const std::string_view svg = emotion_svg(key);
    size_t written = 0;
    bool ok = true;
    while (written < svg.size()) {
        const ssize_t n = ::write(fd, svg.data() + written, svg.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = false;
            break;
        }
        written += static_cast<size_t>(n);
    }

    if (ok && ::fchmod(fd, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH) != 0) {
        ok = false;
    }
    if (::close(fd) != 0) {
        ok = false;
    }
    if (!ok) {
        ::unlink(tmpl.c_str());
        return;
    }

    if (::rename(tmpl.c_str(), cfg_.out_svg_path.c_str()) != 0) {
        ::unlink(tmpl.c_str());
        return;
    }

    last_svg_emotion_ = key;
}

} // namespace ofe
