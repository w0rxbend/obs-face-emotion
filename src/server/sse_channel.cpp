#include "server/sse_channel.hpp"
#include "server/http_protocol.hpp"
#include "server/socket_io.hpp"

#include <cerrno>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace ofe {

namespace {

constexpr size_t kMaxSseClients = 32;
constexpr size_t kMaxSsePendingBytes = 64 * 1024;
constexpr int kMaxSseStalls = 16;

} // namespace

void SseChannel::reset(std::string initial_json) {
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

std::string SseChannel::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return latest_json_;
}

bool SseChannel::flush_pending_locked(Client& c) {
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

bool SseChannel::send_frame_locked(Client& c, const std::string& sse_msg) {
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

void SseChannel::prune_disconnected_locked() {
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

void SseChannel::publish(std::string json) {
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

bool SseChannel::attach(int client_fd, std::string_view origin, int wake_fd,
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
    if (is_loopback_origin(origin)) {
        init_payload += "Access-Control-Allow-Origin: ";
        init_payload.append(origin.data(), origin.size());
        init_payload += "\r\n";
    }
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

void SseChannel::prune_disconnected() {
    std::lock_guard<std::mutex> lk(mu_);
    prune_disconnected_locked();
}

void SseChannel::close_all() {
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

size_t SseChannel::client_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return clients_.size();
}

} // namespace ofe
