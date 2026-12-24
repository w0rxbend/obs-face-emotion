#include "server/obs_server.hpp"
#include "server/web/camera_page.hpp"
#include "server/web/emoji_svgs.hpp"
#include "server/web/emotion_page.hpp"
#include "server/web/mask_page.hpp"
#include "server/web/reactions_page.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace ofe {

namespace {

constexpr size_t kMaxSseClients = 32;
constexpr size_t kMaxMjpegClients = 12;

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
                        const char* body, size_t body_len) {
    std::string hdr;
    hdr.reserve(256);
    hdr += "HTTP/1.1 ";
    hdr += status;
    hdr += "\r\nContent-Type: ";
    hdr += content_type;
    hdr += "\r\nContent-Length: ";
    hdr += std::to_string(body_len);
    hdr += "\r\nCache-Control: no-store, no-cache\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
    if (send_all(fd, hdr.data(), hdr.size()) && body_len > 0) {
        send_all(fd, body, body_len);
    }
}

void send_http_response(int fd, const char* status, const char* content_type, std::string_view body) {
    send_http_response(fd, status, content_type, body.data(), body.size());
}

void broadcast_sse_locked(std::vector<int>& clients, const std::string& sse_msg) {
    auto it = clients.begin();
    while (it != clients.end()) {
        const ssize_t n = ::send(*it, sse_msg.data(), sse_msg.size(), MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ++it;
        } else if (n <= 0) {
            ::close(*it);
            it = clients.erase(it);
        } else {
            ++it;
        }
    }
}

bool attach_sse_client(int client_fd, std::mutex& mu,
                       const std::string& latest_json,
                       std::vector<int>& clients) {
    static constexpr char kSseHeader[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "Access-Control-Allow-Origin: *\r\n\r\n";
    if (!send_all(client_fd, kSseHeader, sizeof(kSseHeader) - 1)) {
        return false;
    }
    int flags = ::fcntl(client_fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK);
    }

    std::lock_guard<std::mutex> lk(mu);
    const std::string init_msg = "data: " + latest_json + "\n\n";
    if (!send_all(client_fd, init_msg.data(), init_msg.size())) {
        return false;
    }
    if (clients.size() >= kMaxSseClients) {
        ::close(clients.front());
        clients.erase(clients.begin());
    }
    clients.push_back(client_fd);
    return true;
}

bool peer_disconnected(int fd) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN | POLLHUP | POLLERR;
    const int r = ::poll(&pfd, 1, 0);
    if (r <= 0) return false;
    if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) return true;
    if (pfd.revents & POLLIN) {
        char tmp = 0;
        const ssize_t n = ::recv(fd, &tmp, 1, MSG_PEEK | MSG_DONTWAIT);
        if (n == 0) return true;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return true;
    }
    return false;
}

} // namespace

ObsServer::~ObsServer() {
    stop();
}

bool ObsServer::start(const ServerConfig& cfg, std::string& err) {
    stop();
    cfg_ = cfg;

    EmotionState init_emo{};
    init_emo.enabled = cfg_.emotion_enabled;
    latest_emotion_json_ = emotion_state_to_json(init_emo);

    FramingState init_frame{};
    init_frame.camera_enabled = cfg_.camera_enabled;
    init_frame.auto_frame = cfg_.camera_enabled && cfg_.auto_frame_enabled;
    latest_framing_json_ = framing_state_to_json(init_frame);

    ReactionState init_react{};
    init_react.enabled = cfg_.reactions_enabled;
    latest_reaction_json_ = reaction_state_to_json(init_react);

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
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

    if (::listen(listen_fd_, 16) != 0) {
        err = "listen() failed: " + std::string(std::strerror(errno));
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        write_svg_file(init_emo);
    }

    running_.store(true);
    accept_thread_ = std::thread(&ObsServer::accept_loop, this);
    return true;
}

void ObsServer::stop() {
    running_.store(false);
    video_cv_.notify_all();

    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }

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

    {
        std::lock_guard<std::mutex> lk(emotion_mu_);
        for (int fd : emotion_sse_clients_) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
        emotion_sse_clients_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(framing_mu_);
        for (int fd : framing_sse_clients_) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
        framing_sse_clients_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(reaction_mu_);
        for (int fd : reaction_sse_clients_) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
        reaction_sse_clients_.clear();
    }
}

bool ObsServer::wants_video_frame() const {
    return cfg_.camera_enabled &&
           (active_mjpeg_clients_.load() > 0 || pending_snapshots_.load() > 0);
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
    const std::string json = emotion_state_to_json(state);
    const std::string sse_msg = "data: " + json + "\n\n";
    {
        std::lock_guard<std::mutex> lk(emotion_mu_);
        latest_emotion_json_ = json;
        broadcast_sse_locked(emotion_sse_clients_, sse_msg);
    }
    if (cfg_.emotion_enabled && !cfg_.out_svg_path.empty()) {
        write_svg_file(state);
    }
}

void ObsServer::publish_framing(const FramingState& state) {
    const std::string json = framing_state_to_json(state);
    const std::string sse_msg = "data: " + json + "\n\n";
    {
        std::lock_guard<std::mutex> lk(framing_mu_);
        latest_framing_json_ = json;
        broadcast_sse_locked(framing_sse_clients_, sse_msg);
    }
}

void ObsServer::publish_reaction(const ReactionState& state) {
    const std::string json = reaction_state_to_json(state);
    const std::string sse_msg = "data: " + json + "\n\n";
    {
        std::lock_guard<std::mutex> lk(reaction_mu_);
        latest_reaction_json_ = json;
        broadcast_sse_locked(reaction_sse_clients_, sse_msg);
    }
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
            if ((*it)->done.load()) {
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
    struct ScopeExit {
        ObsServer* srv;
        MjpegClient* cli;
        ~ScopeExit() {
            if (cli->fd >= 0) {
                ::shutdown(cli->fd, SHUT_RDWR);
                ::close(cli->fd);
                cli->fd = -1;
            }
            srv->active_mjpeg_clients_.fetch_sub(1);
            cli->done.store(true);
        }
    } guard{this, client};

    static constexpr char kMjpegHeader[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-store, no-cache, must-revalidate, pre-check=0, post-check=0, max-age=0\r\n"
        "Pragma: no-cache\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n\r\n";

    if (!send_all(client->fd, kMjpegHeader, sizeof(kMjpegHeader) - 1)) {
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
                return !running_.load() || jpeg_seq_ != last_seq;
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
    while (running_.load()) {
        reap_finished_mjpeg_clients();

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

void ObsServer::handle_client(int client_fd) {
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
    std::string_view full_target = req.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string_view target = full_target;
    std::string_view query;
    const size_t qpos = full_target.find('?');
    if (qpos != std::string_view::npos) {
        target = full_target.substr(0, qpos);
        query = full_target.substr(qpos + 1);
    }

    // --- Dedicated Browser Source pages ---
    if (target == "/emotion" || target == "/emotion.html" || target == "/" || target == "/index.html") {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", kEmotionPageHtml);
        ::close(client_fd);
        return;
    }
    if (target == "/camera" || target == "/frame" || target == "/cam" || target == "/camera.html") {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", kCameraPageHtml);
        ::close(client_fd);
        return;
    }
    if (target == "/reactions" || target == "/reactions.html") {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", kReactionsPageHtml);
        ::close(client_fd);
        return;
    }
    if (target == "/mask" || target == "/mask.html") {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", kMaskPageHtml);
        ::close(client_fd);
        return;
    }

    // --- Health & capabilities ---
    if (target == "/health" || target == "/api/status") {
        send_http_response(client_fd, "200 OK", "application/json", status_json());
        ::close(client_fd);
        return;
    }

    // --- Camera & Auto-Framing endpoints ---
    if (target == "/video" || target == "/stream" || target == "/camera.mjpg") {
        if (!cfg_.camera_enabled) {
            send_http_response(client_fd, "503 Service Unavailable", "text/plain", "Camera streaming disabled (--no-camera)");
            ::close(client_fd);
            return;
        }
        reap_finished_mjpeg_clients();
        {
            std::lock_guard<std::mutex> lk(video_mu_);
            if (mjpeg_clients_.size() >= kMaxMjpegClients) {
                send_http_response(client_fd, "503 Service Unavailable", "text/plain", "Too many video clients");
                ::close(client_fd);
                return;
            }
            auto client = std::make_unique<MjpegClient>();
            client->fd = client_fd;
            MjpegClient* raw = client.get();
            active_mjpeg_clients_.fetch_add(1);
            client->worker = std::thread(&ObsServer::mjpeg_client_loop, this, raw);
            mjpeg_clients_.push_back(std::move(client));
        }
        return;
    }
    if (target == "/snapshot.jpg") {
        if (!cfg_.camera_enabled) {
            send_http_response(client_fd, "503 Service Unavailable", "text/plain", "Camera streaming disabled (--no-camera)");
            ::close(client_fd);
            return;
        }
        std::shared_ptr<const std::vector<uint8_t>> jpg;
        pending_snapshots_.fetch_add(1);
        {
            std::unique_lock<std::mutex> lk(video_mu_);
            const uint64_t start_seq = jpeg_seq_;
            if (active_mjpeg_clients_.load() > 0 && latest_jpeg_ && !latest_jpeg_->empty()) {
                jpg = latest_jpeg_;
            } else {
                video_cv_.wait_for(lk, std::chrono::milliseconds(500), [&] {
                    return !running_.load() || (jpeg_seq_ != start_seq && latest_jpeg_ && !latest_jpeg_->empty());
                });
                if (latest_jpeg_ && !latest_jpeg_->empty()) {
                    jpg = latest_jpeg_;
                }
            }
        }
        pending_snapshots_.fetch_sub(1);
        if (jpg && !jpg->empty()) {
            send_http_response(client_fd, "200 OK", "image/jpeg",
                               reinterpret_cast<const char*>(jpg->data()), jpg->size());
        } else {
            send_http_response(client_fd, "503 Service Unavailable", "text/plain", "No video frame available yet");
        }
        ::close(client_fd);
        return;
    }
    if (target == "/api/framing/state") {
        std::string snap;
        {
            std::lock_guard<std::mutex> lk(framing_mu_);
            snap = latest_framing_json_;
        }
        send_http_response(client_fd, "200 OK", "application/json", snap);
        ::close(client_fd);
        return;
    }
    if (target == "/api/framing/events") {
        if (!attach_sse_client(client_fd, framing_mu_, latest_framing_json_, framing_sse_clients_)) {
            ::close(client_fd);
        }
        return;
    }
    if (target == "/api/framing/reset") {
        if (!cfg_.camera_enabled) {
            send_http_response(client_fd, "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"camera_disabled\"}");
            ::close(client_fd);
            return;
        }
        framing_reset_req_.store(true);
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true,\"action\":\"framing_reset\"}");
        ::close(client_fd);
        return;
    }

    // --- Hand Gesture Reactions endpoints ---
    if (target == "/api/reactions/state") {
        std::string snap;
        {
            std::lock_guard<std::mutex> lk(reaction_mu_);
            snap = latest_reaction_json_;
        }
        send_http_response(client_fd, "200 OK", "application/json", snap);
        ::close(client_fd);
        return;
    }
    if (target == "/api/reactions/events") {
        if (!attach_sse_client(client_fd, reaction_mu_, latest_reaction_json_, reaction_sse_clients_)) {
            ::close(client_fd);
        }
        return;
    }
    if (target == "/api/reactions/trigger") {
        if (!cfg_.reactions_enabled) {
            send_http_response(client_fd, "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"reactions_disabled\"}");
            ::close(client_fd);
            return;
        }
        std::string_view name;
        const size_t npos = query.find("name=");
        if (npos != std::string_view::npos) {
            name = query.substr(npos + 5);
            const size_t amp = name.find('&');
            if (amp != std::string_view::npos) name = name.substr(0, amp);
        }
        ReactionKind rk = ReactionKind::None;
        if (!parse_reaction_name(name, rk)) {
            send_http_response(client_fd, "400 Bad Request", "application/json",
                               "{\"ok\":false,\"error\":\"invalid_reaction\",\"valid\":[\"thumbs_up\",\"thumbs_down\",\"balloons\",\"confetti\",\"fireworks\",\"rain\",\"hearts\",\"lasers\"]}");
            ::close(client_fd);
            return;
        }
        manual_reaction_req_.store(static_cast<int>(rk));
        send_http_response(client_fd, "200 OK", "application/json",
                           std::string("{\"ok\":true,\"reaction\":\"") + reaction_id_str(rk) + "\"}");
        ::close(client_fd);
        return;
    }

    // --- Emotion endpoints ---
    if (target == "/api/emotion/state" || target == "/api/state") {
        std::string snap;
        {
            std::lock_guard<std::mutex> lk(emotion_mu_);
            snap = latest_emotion_json_;
        }
        send_http_response(client_fd, "200 OK", "application/json", snap);
        ::close(client_fd);
        return;
    }
    if (target == "/api/emotion/events" || target == "/events") {
        if (!attach_sse_client(client_fd, emotion_mu_, latest_emotion_json_, emotion_sse_clients_)) {
            ::close(client_fd);
        }
        return;
    }
    if (target == "/api/calibrate") {
        if (!cfg_.emotion_enabled) {
            send_http_response(client_fd, "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"emotion_disabled\"}");
            ::close(client_fd);
            return;
        }
        calibrate_req_.store(true);
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true,\"action\":\"calibrate\"}");
        ::close(client_fd);
        return;
    }
    if (target == "/api/calibrate/reset") {
        if (!cfg_.emotion_enabled) {
            send_http_response(client_fd, "409 Conflict", "application/json",
                               "{\"ok\":false,\"error\":\"emotion_disabled\"}");
            ::close(client_fd);
            return;
        }
        calibrate_reset_req_.store(true);
        send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true,\"action\":\"reset\"}");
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

    send_http_response(client_fd, "404 Not Found", "text/plain", "Not Found");
    ::close(client_fd);
}

void ObsServer::write_svg_file(const EmotionState& state) {
    if (cfg_.out_svg_path.empty()) return;
    const std::string key = (state.enabled && state.visible) ? state.emotion : "";
    if (key == last_svg_emotion_) return;
    last_svg_emotion_ = key;

    const std::string tmp = cfg_.out_svg_path + ".tmp";
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    const std::string_view svg = emotion_svg(key);
    ofs.write(svg.data(), static_cast<std::streamsize>(svg.size()));
    ofs.close();
    ::rename(tmp.c_str(), cfg_.out_svg_path.c_str());
}

} // namespace ofe
