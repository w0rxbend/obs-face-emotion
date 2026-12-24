#pragma once

#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/gesture_reactions.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ofe {

struct ServerConfig {
    std::string host = "127.0.0.1";
    int port = 8787;
    std::string out_svg_path;
    bool emotion_enabled = true;
    bool camera_enabled = true;
    bool auto_frame_enabled = true;
    bool reactions_enabled = true;
};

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
    std::string base_url() const;

private:
    struct MjpegClient {
        int fd = -1;
        std::atomic<bool> done{false};
        std::thread worker;
    };

    void accept_loop();
    void handle_client(int client_fd);
    void mjpeg_client_loop(MjpegClient* client);
    void reap_finished_mjpeg_clients();
    void write_svg_file(const EmotionState& state);
    std::string status_json() const;

    ServerConfig cfg_{};
    std::string last_svg_emotion_ = "__init__";

    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> calibrate_req_{false};
    std::atomic<bool> calibrate_reset_req_{false};
    std::atomic<bool> framing_reset_req_{false};
    std::atomic<int> manual_reaction_req_{0};
    std::atomic<int> active_mjpeg_clients_{0};
    std::atomic<int> pending_snapshots_{0};
    std::thread accept_thread_;

    // Independent emotion SSE channel
    std::mutex emotion_mu_;
    std::string latest_emotion_json_;
    std::vector<int> emotion_sse_clients_;

    // Independent framing SSE channel
    std::mutex framing_mu_;
    std::string latest_framing_json_;
    std::vector<int> framing_sse_clients_;

    // Independent reactions SSE channel
    std::mutex reaction_mu_;
    std::string latest_reaction_json_;
    std::vector<int> reaction_sse_clients_;

    // Independent MJPEG video broadcaster
    std::mutex video_mu_;
    std::condition_variable video_cv_;
    std::shared_ptr<const std::vector<uint8_t>> latest_jpeg_;
    uint64_t jpeg_seq_ = 0;
    std::vector<std::unique_ptr<MjpegClient>> mjpeg_clients_;
};

} // namespace ofe
