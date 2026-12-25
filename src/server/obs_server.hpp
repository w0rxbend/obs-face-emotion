#pragma once

#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/gesture_reactions.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ofe {

struct HttpRequestLine {
    std::string_view method;
    std::string_view target;
    std::string_view query;
    std::string_view version;
};

struct HostHeader {
    bool present = false;
    bool duplicate = false;
    std::string_view value{};
};

struct OriginHeader {
    bool present = false;
    bool ambiguous = false;
    std::string_view value{};
};

struct ServerConfig {
    std::string host = "127.0.0.1";
    int port = 8787;
    std::string out_svg_path;
    bool emotion_enabled = true;
    bool camera_enabled = true;
    bool auto_frame_enabled = true;
    bool reactions_enabled = true;
};

// Pure HTTP parsing and validation helpers (exposed for unit testing).
bool parse_http_request_line(std::string_view raw, HttpRequestLine& out);
bool validate_http_header_block(std::string_view header_block);
std::optional<std::string_view> find_query_param(std::string_view query, std::string_view key);
bool is_loopback_origin(std::string_view origin);
HostHeader extract_host_header(std::string_view header_block);
bool is_allowed_host(std::string_view host_header, std::string_view bind_host, int bind_port);
OriginHeader extract_origin_header(std::string_view header_block);
std::string_view extract_sec_fetch_site(std::string_view header_block);
bool is_allowed_origin_for_request(const OriginHeader& origin, std::string_view sec_fetch_site,
                                   std::string_view host_header, const ServerConfig& cfg);

class ObsServer {
public:
    ObsServer() = default;
    ~ObsServer();

    ObsServer(const ObsServer&) = delete;
    ObsServer& operator=(const ObsServer&) = delete;

    bool start(const ServerConfig& cfg, std::string& err);
    void stop();

    // Independent publishers for each module
    void publish_emotion(const EmotionState& state);
    void publish_framing(const FramingState& state);
    void publish_reaction(const ReactionState& state);
    void publish_video(std::vector<uint8_t> jpeg);

    // True when camera streaming is enabled and at least one /video client or /snapshot.jpg caller needs a frame.
    bool wants_video_frame() const;

    // Poll live control requests from HTTP endpoints
    bool take_calibrate_request();
    bool take_calibrate_reset_request();
    bool take_framing_reset_request();
    ReactionKind take_manual_reaction_request();

    int video_client_count() const { return active_mjpeg_clients_.load(); }
    size_t sse_client_count() const;
    std::string base_url() const;

private:
    class SseChannel {
    public:
        void reset(std::string initial_json);
        std::string snapshot() const;
        void publish(std::string json);
        bool attach(int client_fd, std::string_view origin, int wake_fd,
                    const std::atomic<bool>& running);
        void prune_disconnected();
        void close_all();
        size_t client_count() const;

    private:
        struct Client {
            int fd = -1;
            std::string pending;
            size_t pending_offset = 0;
            int stall_count = 0;
            bool dirty = false;
        };

        static bool flush_pending_locked(Client& c);
        static bool send_frame_locked(Client& c, const std::string& sse_msg);
        void prune_disconnected_locked();

        mutable std::mutex mu_;
        std::string latest_json_;
        std::vector<Client> clients_;
        bool closed_ = false;
    };

    struct MjpegClient {
        int fd = -1;
        std::string origin;
        std::atomic<bool> done{false};
        std::thread worker;
    };

    enum class HttpReadStatus {
        Ok,
        ClosedOrTimeout,
        Malformed,
        HeadersTooLarge,
    };

    struct HttpResponseSpec {
        const char* status = "200 OK";
        const char* content_type = "text/plain";
        std::string_view body{};
        std::string_view origin{};
        std::string_view extra_headers{};
        bool head_only = false;
    };

    struct HttpRequestContext {
        HttpRequestLine line{};
        HostHeader host{};
        OriginHeader origin{};
        std::string_view sec_fetch_site{};
        bool is_get = false;
        bool is_head = false;
        bool is_post = false;
    };

    enum class RouteOutcome {
        NotMatched,
        Responded,
        OwnershipTransferred,
    };

    void accept_loop();
    void http_worker_loop();
    HttpReadStatus read_http_request(int client_fd, std::string& out) const;
    void handle_client(int client_fd);
    void send_http_response(int fd, const HttpResponseSpec& resp) const;
    void send_options_response(int fd, std::string_view origin) const;
    void send_method_not_allowed(int fd, std::string_view allow_header,
                                 std::string_view origin, bool head_only) const;
    void send_cross_origin_forbidden(int fd, std::string_view origin,
                                     std::string_view extra_headers = {},
                                     bool head_only = false) const;
    RouteOutcome handle_page_route(int fd, const HttpRequestContext& req) const;
    RouteOutcome handle_video_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_snapshot_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_api_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_sse_route(int fd, const HttpRequestContext& req, SseChannel& channel);
    RouteOutcome handle_emoji_route(int fd, const HttpRequestContext& req) const;
    void mjpeg_client_loop(MjpegClient* client);
    void reap_finished_mjpeg_clients();
    void write_svg_file(const EmotionState& state);
    std::string status_json() const;

    ServerConfig cfg_{};
    std::mutex svg_mu_;
    std::string last_svg_emotion_ = "__init__";
    std::string last_svg_fail_key_;
    int svg_fail_streak_ = 0;
    std::chrono::steady_clock::time_point last_svg_fail_{};
    std::chrono::steady_clock::time_point last_svg_warn_{};
    bool svg_warn_active_ = false;

    int listen_fd_ = -1;
    int wake_fd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> calibrate_req_{false};
    std::atomic<bool> calibrate_reset_req_{false};
    std::atomic<bool> framing_reset_req_{false};
    std::atomic<int> manual_reaction_req_{0};
    std::atomic<int> active_mjpeg_clients_{0};
    std::atomic<int> pending_snapshots_{0};
    std::thread accept_thread_;

    // Bounded worker pool for short HTTP requests (prevents accept_loop HOL blocking)
    std::mutex http_queue_mu_;
    std::condition_variable http_queue_cv_;
    std::deque<int> http_client_queue_;
    bool http_stopping_ = false;
    std::vector<std::thread> http_workers_;

    // Independent SSE channels
    SseChannel emotion_sse_;
    SseChannel framing_sse_;
    SseChannel reaction_sse_;

    // Independent MJPEG video broadcaster
    std::mutex video_mu_;
    std::condition_variable video_cv_;
    std::shared_ptr<const std::vector<uint8_t>> latest_jpeg_;
    uint64_t jpeg_seq_ = 0;
    std::vector<std::unique_ptr<MjpegClient>> mjpeg_clients_;
};

} // namespace ofe
