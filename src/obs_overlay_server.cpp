#include "obs_overlay_server.hpp"
#include "overlay_assets.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ofe {

namespace {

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

void send_http_response(int fd, const char* status, const char* content_type, std::string_view body) {
    std::string hdr;
    hdr.reserve(256);
    hdr += "HTTP/1.1 ";
    hdr += status;
    hdr += "\r\nContent-Type: ";
    hdr += content_type;
    hdr += "\r\nContent-Length: ";
    hdr += std::to_string(body.size());
    hdr += "\r\nCache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
    if (send_all(fd, hdr.data(), hdr.size())) {
        send_all(fd, body.data(), body.size());
    }
}

} // namespace

ObsOverlayServer::~ObsOverlayServer() {
    stop();
}

bool ObsOverlayServer::start(const std::string& host, int port, const std::string& out_svg_path, std::string& err) {
    stop();
    host_ = host;
    port_ = port;
    out_svg_path_ = out_svg_path;
    latest_json_ = overlay_state_to_json(OverlayState{});

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        err = "socket() failed: " + std::string(std::strerror(errno));
        return false;
    }

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    if (::inet_pton(AF_INET, host_.c_str(), &addr.sin_addr) != 1) {
        err = "Invalid bind IPv4 address: " + host_;
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        err = "bind(" + host_ + ":" + std::to_string(port_) + ") failed: " + std::strerror(errno);
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::listen(listen_fd_, 16) != 0) {
        err = "listen() failed: " + std::string(std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (!out_svg_path_.empty()) {
        write_svg_file(OverlayState{});
    }

    running_.store(true);
    accept_thread_ = std::thread(&ObsOverlayServer::accept_loop, this);
    return true;
}

void ObsOverlayServer::stop() {
    running_.store(false);
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    std::lock_guard<std::mutex> lk(mu_);
    for (int fd : sse_clients_) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    sse_clients_.clear();
}

bool ObsOverlayServer::take_calibrate_request() {
    return calibrate_req_.exchange(false);
}

bool ObsOverlayServer::take_calibrate_reset_request() {
    return calibrate_reset_req_.exchange(false);
}

std::string ObsOverlayServer::url() const {
    return "http://" + host_ + ":" + std::to_string(port_) + "/";
}

void ObsOverlayServer::accept_loop() {
    while (running_.load()) {
        pollfd pfd{};
        pfd.fd = listen_fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 150);
        if (pr <= 0) continue;

        sockaddr_in cli{};
        socklen_t len = sizeof(cli);
        int cfd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&cli), &len);
        if (cfd < 0) continue;

        timeval tv{};
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        handle_client(cfd);
    }
}

void ObsOverlayServer::handle_client(int client_fd) {
    char buf[2048];
    const ssize_t n = ::recv(client_fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) {
        ::close(client_fd);
        return;
    }
    buf[n] = '\0';

    std::string_view req(buf, static_cast<size_t>(n));
    const size_t sp1 = req.find(' ');
    if (sp1 == std::string_view::npos) {
        ::close(client_fd);
        return;
    }
    const size_t sp2 = req.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) {
        ::close(client_fd);
        return;
    }
    std::string_view target = req.substr(sp1 + 1, sp2 - sp1 - 1);
    const size_t qpos = target.find('?');
    if (qpos != std::string_view::npos) {
        target = target.substr(0, qpos);
    }

    if (target == "/" || target == "/index.html") {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", kOverlayHtml);
        ::close(client_fd);
        return;
    }
    if (target == "/health") {
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true}");
        ::close(client_fd);
        return;
    }
    if (target == "/api/calibrate") {
        calibrate_req_.store(true);
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true,\"action\":\"calibrate\"}");
        ::close(client_fd);
        return;
    }
    if (target == "/api/calibrate/reset") {
        calibrate_reset_req_.store(true);
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true,\"action\":\"reset\"}");
        ::close(client_fd);
        return;
    }
    if (target == "/api/state") {
        std::string snap;
        {
            std::lock_guard<std::mutex> lk(mu_);
            snap = latest_json_;
        }
        send_http_response(client_fd, "200 OK", "application/json", snap);
        ::close(client_fd);
        return;
    }
    if (target.rfind("/emoji/", 0) == 0 && target.size() > 11 && target.substr(target.size() - 4) == ".svg") {
        const std::string_view name = target.substr(7, target.size() - 11);
        const std::string_view svg = emotion_svg(name);
        send_http_response(client_fd, "200 OK", "image/svg+xml; charset=utf-8", svg);
        ::close(client_fd);
        return;
    }
    if (target == "/events") {
        const std::string hdr =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: keep-alive\r\n"
            "Access-Control-Allow-Origin: *\r\n\r\n";
        if (!send_all(client_fd, hdr.data(), hdr.size())) {
            ::close(client_fd);
            return;
        }
        // Switch SSE socket to non-blocking so slow clients never stall inference.
        int flags = ::fcntl(client_fd, F_GETFL, 0);
        if (flags >= 0) {
            ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK);
        }

        std::lock_guard<std::mutex> lk(mu_);
        const std::string init_msg = "data: " + latest_json_ + "\n\n";
        if (!send_all(client_fd, init_msg.data(), init_msg.size())) {
            ::close(client_fd);
            return;
        }
        // Bound concurrent SSE clients to prevent unbounded fd growth.
        if (sse_clients_.size() >= 32) {
            ::close(sse_clients_.front());
            sse_clients_.erase(sse_clients_.begin());
        }
        sse_clients_.push_back(client_fd);
        return;
    }

    send_http_response(client_fd, "404 Not Found", "text/plain", "Not Found");
    ::close(client_fd);
}

void ObsOverlayServer::write_svg_file(const OverlayState& state) {
    if (out_svg_path_.empty()) return;
    const std::string key = state.visible ? state.emotion : "";
    if (key == last_svg_emotion_) return;
    last_svg_emotion_ = key;

    const std::string tmp = out_svg_path_ + ".tmp";
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    const std::string_view svg = emotion_svg(key);
    ofs.write(svg.data(), static_cast<std::streamsize>(svg.size()));
    ofs.close();
    ::rename(tmp.c_str(), out_svg_path_.c_str());
}

void ObsOverlayServer::publish(const OverlayState& state) {
    const std::string json = overlay_state_to_json(state);
    const std::string sse_msg = "data: " + json + "\n\n";

    {
        std::lock_guard<std::mutex> lk(mu_);
        latest_json_ = json;
        auto it = sse_clients_.begin();
        while (it != sse_clients_.end()) {
            const ssize_t n = ::send(*it, sse_msg.data(), sse_msg.size(), MSG_NOSIGNAL);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                // Skip one frame for a busy client without stalling pipeline.
                ++it;
            } else if (n <= 0) {
                ::close(*it);
                it = sse_clients_.erase(it);
            } else {
                ++it;
            }
        }
    }

    if (!out_svg_path_.empty()) {
        write_svg_file(state);
    }
}

} // namespace ofe
