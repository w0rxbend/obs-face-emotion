#pragma once

#include "trigger.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ofe {

class ObsOverlayServer {
public:
    ObsOverlayServer() = default;
    ~ObsOverlayServer();

    ObsOverlayServer(const ObsOverlayServer&) = delete;
    ObsOverlayServer& operator=(const ObsOverlayServer&) = delete;

    bool start(const std::string& host, int port, const std::string& out_svg_path, std::string& err);
    void stop();

    // Publish updated state to all connected OBS Browser Source SSE clients (+ optional --out-svg).
    void publish(const OverlayState& state);

    // Poll calibration commands triggered via /api/calibrate or /api/calibrate/reset.
    bool take_calibrate_request();
    bool take_calibrate_reset_request();

    std::string url() const;

private:
    void accept_loop();
    void handle_client(int client_fd);
    void write_svg_file(const OverlayState& state);

    std::string host_ = "127.0.0.1";
    int port_ = 8787;
    std::string out_svg_path_;
    std::string last_svg_emotion_ = "__init__";

    int listen_fd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> calibrate_req_{false};
    std::atomic<bool> calibrate_reset_req_{false};
    std::thread accept_thread_;

    std::mutex mu_;
    std::string latest_json_;
    std::vector<int> sse_clients_;
};

} // namespace ofe
