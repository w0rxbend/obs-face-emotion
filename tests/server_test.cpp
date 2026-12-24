#include "server/obs_server.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

namespace {

int connect_local(int port, int timeout_sec = 2) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    timeval tv{timeout_sec, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::string send_raw(int port, const std::string& raw, bool shutdown_write = false) {
    int fd = connect_local(port);
    CHECK(fd >= 0);
    size_t sent = 0;
    while (sent < raw.size()) {
        const ssize_t n = ::send(fd, raw.data() + sent, raw.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
    if (shutdown_write) {
        ::shutdown(fd, SHUT_WR);
    }
    std::string resp;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return resp;
}

std::string http_req(int port, const std::string& method, const std::string& path,
                     const std::string& extra_headers = "") {
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    req += extra_headers;
    req += "Connection: close\r\n\r\n";
    return send_raw(port, req);
}

int start_test_server(ofe::ObsServer& srv, ofe::ServerConfig scfg, int start_port) {
    std::string err;
    for (int i = 0; i < 60; ++i) {
        scfg.port = start_port + i;
        if (srv.start(scfg, err)) {
            return scfg.port;
        }
    }
    std::cerr << "Failed to start ObsServer: " << err << "\n";
    std::exit(1);
}

std::string read_file_all(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string recv_until_double_lf(int fd) {
    std::string out;
    char buf[2048];
    for (int i = 0; i < 16 && out.find("\n\n") == std::string::npos; ++i) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

} // namespace

int main() {
    using namespace ofe;

    // 1. parse_http_request_line() & find_query_param() & is_loopback_origin() edge cases
    {
        HttpRequestLine rl{};

        // Valid request lines (HTTP/1.1, HTTP/1.0, query string, OPTIONS *, LF-only)
        CHECK(parse_http_request_line("GET /mask?shape=blob&motion=1 HTTP/1.1\r\nHost: localhost\r\n\r\n", rl));
        CHECK(rl.method == "GET" && rl.target == "/mask" && rl.query == "shape=blob&motion=1" && rl.version == "HTTP/1.1");

        CHECK(parse_http_request_line("HEAD /emoji/Happiness.svg HTTP/1.0\n", rl));
        CHECK(rl.method == "HEAD" && rl.target == "/emoji/Happiness.svg" && rl.query.empty() && rl.version == "HTTP/1.0");

        CHECK(parse_http_request_line("OPTIONS * HTTP/1.1\r\n", rl));
        CHECK(rl.method == "OPTIONS" && rl.target == "*" && rl.query.empty());

        CHECK(parse_http_request_line("GET /?empty_q= HTTP/1.1", rl));
        CHECK(rl.target == "/" && rl.query == "empty_q=");

        // Invalid request lines
        CHECK(!parse_http_request_line("", rl));
        CHECK(!parse_http_request_line("\r\n", rl));
        CHECK(!parse_http_request_line("   ", rl));
        CHECK(!parse_http_request_line(" GET / HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET  / HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET / HTTP/1.1 extra\r\n", rl));
        CHECK(!parse_http_request_line("GET / HTTP/2.0\r\n", rl));
        CHECK(!parse_http_request_line("get / HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("ABCDEFGHIJKLMNOPQ / HTTP/1.1\r\n", rl)); // method len > 16
        CHECK(!parse_http_request_line("GET relative HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\tpath HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\rpath HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\x7fpath HTTP/1.1\r\n", rl));
        const std::string with_nul = std::string("GET /a") + '\0' + "b HTTP/1.1\r\n";
        CHECK(!parse_http_request_line(with_nul, rl));

        // find_query_param edge cases
        CHECK(find_query_param("name=hearts", "name") == std::optional<std::string_view>("hearts"));
        CHECK(find_query_param("a=1&name=confetti&b=2", "name") == std::optional<std::string_view>("confetti"));
        CHECK(find_query_param("a=1&name=first&name=second", "name") == std::optional<std::string_view>("first"));
        CHECK(find_query_param("flag&name=lasers", "flag") == std::optional<std::string_view>(""));
        CHECK(find_query_param("flag&name=lasers", "name") == std::optional<std::string_view>("lasers"));
        CHECK(find_query_param("a=1&name=&b=2", "name") == std::optional<std::string_view>(""));
        CHECK(!find_query_param("username=hearts&name_extra=balloons", "name").has_value());
        CHECK(!find_query_param("", "name").has_value());
        CHECK(!find_query_param("name=hearts", "").has_value());

        // is_loopback_origin edge cases
        CHECK(is_loopback_origin("http://127.0.0.1"));
        CHECK(is_loopback_origin("http://127.0.0.1:1"));
        CHECK(is_loopback_origin("http://127.0.0.1:8787"));
        CHECK(is_loopback_origin("http://localhost"));
        CHECK(is_loopback_origin("http://localhost:65535"));
        CHECK(is_loopback_origin("http://[::1]"));
        CHECK(is_loopback_origin("http://[::1]:8787"));
        CHECK(!is_loopback_origin("http://evil.example"));
        CHECK(!is_loopback_origin("https://evil.example"));
        CHECK(!is_loopback_origin("https://localhost:8787"));
        CHECK(!is_loopback_origin("http://localhost.evil.example:8787"));
        CHECK(!is_loopback_origin("http://127.0.0.1:0"));
        CHECK(!is_loopback_origin("http://127.0.0.1:080"));
        CHECK(!is_loopback_origin("http://127.0.0.1:65536"));
        CHECK(!is_loopback_origin("http://localhost:8787/"));
        CHECK(!is_loopback_origin("null"));
    }

    // 2. Port range rejection & invalid bind IP rejection
    {
        ObsServer srv;
        std::string err;

        ServerConfig bad_port{};
        bad_port.port = 0;
        CHECK(!srv.start(bad_port, err) && !err.empty());
        bad_port.port = -10;
        CHECK(!srv.start(bad_port, err) && !err.empty());
        bad_port.port = 65536;
        CHECK(!srv.start(bad_port, err) && !err.empty());

        ServerConfig bad_host{};
        bad_host.host = "not.an.ipv4";
        bad_host.port = 19500;
        CHECK(!srv.start(bad_host, err) && !err.empty());
    }

    // 3. HTTP framing (400, 431), methods (OPTIONS 204, 405, HEAD), CORS, nosniff/CORP, /mask, /emoji/*.svg, /api/calibrate/reset
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        scfg.reactions_enabled = true;
        const int port = start_test_server(srv, scfg, 19510);
        CHECK(srv.base_url() == "http://127.0.0.1:" + std::to_string(port) + "/");

        // Malformed HTTP -> 400 (bad version, truncated half-closed request without \r\n\r\n)
        CHECK(send_raw(port, "GET /health HTTP/2.0\r\nHost: 127.0.0.1\r\n\r\n").find("400 Bad Request") != std::string::npos);
        CHECK(send_raw(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1", true).find("400 Bad Request") != std::string::npos);

        // Oversized headers (> 8192 bytes) -> 431
        std::string huge_req = "GET /health HTTP/1.1\r\nX-Overflow: ";
        huge_req.append(9000, 'Z');
        huge_req += "\r\n\r\n";
        CHECK(send_raw(port, huge_req).find("431 Request Header Fields Too Large") != std::string::npos);

        // OPTIONS 204 preflight with zero side effects + loopback CORS reflection
        {
            const std::string opt_ok = http_req(port, "OPTIONS", "/api/calibrate/reset",
                                                "Origin: http://localhost:8787\r\n");
            CHECK(opt_ok.find("204 No Content") != std::string::npos);
            CHECK(opt_ok.find("Allow: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt_ok.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
            CHECK(opt_ok.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(!srv.take_calibrate_reset_request());

            const std::string opt_evil = http_req(port, "OPTIONS", "/api/calibrate/reset",
                                                  "Origin: https://evil.example\r\n");
            CHECK(opt_evil.find("204 No Content") != std::string::npos);
            CHECK(opt_evil.find("Access-Control-Allow-Origin:") == std::string::npos);
        }

        // Loopback CORS vs omitted for evil.example and duplicate Origin headers
        {
            const std::string r_loc = http_req(port, "GET", "/health", "Origin: http://127.0.0.1:8787\r\n");
            CHECK(r_loc.find("Access-Control-Allow-Origin: http://127.0.0.1:8787\r\n") != std::string::npos);
            CHECK(r_loc.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(r_loc.find("Vary: Origin\r\n") != std::string::npos);

            const std::string r_evil = http_req(port, "GET", "/health", "Origin: http://evil.example\r\n");
            CHECK(r_evil.find("Access-Control-Allow-Origin:") == std::string::npos);

            const std::string r_dup = http_req(port, "GET", "/health",
                                               "Origin: http://localhost:8787\r\nOrigin: http://evil.example\r\n");
            CHECK(r_dup.find("Access-Control-Allow-Origin:") == std::string::npos);
        }

        // GET on POST-only endpoints -> 405 with zero side effects
        for (const char* ep : {"/api/calibrate", "/api/calibrate/reset",
                               "/api/framing/reset", "/api/reactions/trigger?name=hearts"}) {
            const std::string r405 = http_req(port, "GET", ep);
            CHECK(r405.find("405 Method Not Allowed") != std::string::npos);
            CHECK(r405.find("Allow: POST\r\n") != std::string::npos);
        }
        CHECK(!srv.take_calibrate_request());
        CHECK(!srv.take_calibrate_reset_request());
        CHECK(!srv.take_framing_reset_request());
        CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

        // POST /api/calibrate and /api/calibrate/reset succeed and latch once
        {
            const std::string cal = http_req(port, "POST", "/api/calibrate");
            CHECK(cal.find("200 OK") != std::string::npos && cal.find("\"action\":\"calibrate\"") != std::string::npos);
            CHECK(srv.take_calibrate_request());
            CHECK(!srv.take_calibrate_request());

            const std::string cal_rst = http_req(port, "POST", "/api/calibrate/reset");
            CHECK(cal_rst.find("200 OK") != std::string::npos && cal_rst.find("\"action\":\"reset\"") != std::string::npos);
            CHECK(srv.take_calibrate_reset_request());
            CHECK(!srv.take_calibrate_reset_request());
        }

        // HEAD without side effects (zero body bytes on read routes, 405 on POST & streaming routes)
        for (const char* path : {"/health", "/api/status", "/mask", "/camera", "/emotion",
                                 "/reactions", "/emoji/Happiness.svg", "/api/framing/state",
                                 "/api/emotion/state", "/api/reactions/state"}) {
            const std::string h = http_req(port, "HEAD", path);
            CHECK(h.find("200 OK") != std::string::npos);
            const size_t sep = h.find("\r\n\r\n");
            CHECK(sep != std::string::npos && sep + 4 == h.size());
        }
        for (const char* spath : {"/video", "/stream", "/camera.mjpg",
                                  "/api/emotion/events", "/api/framing/events",
                                  "/api/reactions/events", "/events"}) {
            const std::string h = http_req(port, "HEAD", spath);
            CHECK(h.find("405 Method Not Allowed") != std::string::npos);
            CHECK(h.find("Allow: GET\r\n") != std::string::npos);
            const size_t sep = h.find("\r\n\r\n");
            CHECK(sep != std::string::npos && sep + 4 == h.size());
        }
        CHECK(srv.video_client_count() == 0 && srv.sse_client_count() == 0);

        const std::string h_post = http_req(port, "HEAD", "/api/calibrate/reset");
        CHECK(h_post.find("405 Method Not Allowed") != std::string::npos);
        CHECK(!srv.take_calibrate_reset_request());

        // /mask & /camera aliases & decoupling check
        {
            const std::string mask = http_req(port, "GET", "/mask");
            CHECK(mask.find("200 OK") != std::string::npos);
            CHECK(mask.find("text/html") != std::string::npos);
            CHECK(mask.find("/api/framing/events") != std::string::npos);

            for (const char* cam_path : {"/camera", "/frame", "/cam"}) {
                const std::string cam = http_req(port, "GET", cam_path);
                CHECK(cam.find("200 OK") != std::string::npos);
                CHECK(cam.find("/api/emotion/events") == std::string::npos);
            }
        }

        // /emoji/<name>.svg for all 8 emotions + unknown fallback + malformed 404
        for (const char* emo_name : kEmotionNames) {
            const std::string svg_resp = http_req(port, "GET", std::string("/emoji/") + emo_name + ".svg");
            CHECK(svg_resp.find("200 OK") != std::string::npos);
            CHECK(svg_resp.find("Content-Type: image/svg+xml") != std::string::npos);
            CHECK(svg_resp.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(svg_resp.find("<svg") != std::string::npos);
        }
        CHECK(http_req(port, "GET", "/emoji/UnknownMood.svg").find("<svg") != std::string::npos);
        CHECK(http_req(port, "GET", "/emoji/.svg").find("404 Not Found") != std::string::npos);
        CHECK(http_req(port, "GET", "/no-such-route").find("404 Not Found") != std::string::npos);

        // /snapshot.jpg 503 timeout (~500ms) + CORP header when no video frame is published
        {
            const auto t0 = std::chrono::steady_clock::now();
            const std::string snap503 = http_req(port, "GET", "/snapshot.jpg");
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            CHECK(snap503.find("503 Service Unavailable") != std::string::npos);
            CHECK(snap503.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(snap503.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(ms >= 350);
        }

        // /snapshot.jpg wakes up immediately and returns 200 JPEG when publish_video arrives during wait
        {
            const std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
            std::string snap200;
            std::thread waiter([&]() {
                snap200 = http_req(port, "GET", "/snapshot.jpg");
            });
            for (int i = 0; i < 40 && !srv.wants_video_frame(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.wants_video_frame());
            srv.publish_video(fake_jpg);
            waiter.join();
            CHECK(snap200.find("200 OK") != std::string::npos);
            CHECK(snap200.find("Content-Type: image/jpeg\r\n") != std::string::npos);
            CHECK(snap200.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
        }

        srv.stop();
    }

    // 4. SSE connect, live broadcast, disconnect pruning, stalled eviction, and 32-client cap across channels
    {
        ObsServer srv;
        ServerConfig scfg;
        const int port = start_test_server(srv, scfg, 19570);

        auto open_sse = [&](const std::string& path) -> int {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            const std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://localhost:8787\r\n\r\n";
            CHECK(::send(fd, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size()));
            return fd;
        };

        // Connect to all 3 SSE channels
        int emo_fd = open_sse("/api/emotion/events");
        int frm_fd = open_sse("/api/framing/events");
        int rct_fd = open_sse("/api/reactions/events");

        CHECK(recv_until_double_lf(emo_fd).find("data: {") != std::string::npos);
        CHECK(recv_until_double_lf(frm_fd).find("data: {") != std::string::npos);
        CHECK(recv_until_double_lf(rct_fd).find("data: {") != std::string::npos);

        for (int i = 0; i < 40 && srv.sse_client_count() < 3; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.sse_client_count() == 3);

        // Live broadcast on all 3 channels
        EmotionState es{};
        es.enabled = true;
        es.visible = true;
        es.emotion = "Surprise";
        es.emoji = "😲";
        es.confidence = 0.89f;
        srv.publish_emotion(es);

        FramingState fs{};
        fs.tracking = true;
        fs.zoom = 1.75f;
        srv.publish_framing(fs);

        ReactionState rs{};
        rs.active = true;
        rs.reaction = ReactionKind::Confetti;
        rs.reaction_id = "confetti";
        rs.trigger_id = 7;
        srv.publish_reaction(rs);

        CHECK(recv_until_double_lf(emo_fd).find("\"emotion\":\"Surprise\"") != std::string::npos);
        CHECK(recv_until_double_lf(frm_fd).find("\"zoom\":1.7500") != std::string::npos);
        CHECK(recv_until_double_lf(rct_fd).find("\"reaction\":\"confetti\"") != std::string::npos);

        // Clean disconnect pruning
        ::close(emo_fd);
        ::close(frm_fd);
        ::close(rct_fd);
        for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(srv.sse_client_count() == 0);

        // SSE 32-client cap evicts oldest so count never exceeds 32
        std::vector<int> sse_fds;
        for (int i = 0; i < 34; ++i) {
            int fd = open_sse("/api/framing/events");
            CHECK(recv_until_double_lf(fd).find("text/event-stream") != std::string::npos);
            sse_fds.push_back(fd);
        }
        CHECK(srv.sse_client_count() <= 32);
        for (int fd : sse_fds) ::close(fd);
        for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(srv.sse_client_count() == 0);

        // Stalled SSE reader eviction under broadcast flood
        int stalled = connect_local(port);
        CHECK(stalled >= 0);
        int small_rcv = 4096;
        ::setsockopt(stalled, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof(small_rcv));
        const std::string sreq = "GET /api/emotion/events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        CHECK(::send(stalled, sreq.data(), sreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(sreq.size()));
        for (int i = 0; i < 40 && srv.sse_client_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.sse_client_count() == 1);

        EmotionState flood = es;
        flood.emotion = std::string(1024, 'S');
        for (int i = 0; i < 4000 && srv.sse_client_count() > 0; ++i) {
            flood.confidence = 0.5f + 0.0001f * static_cast<float>(i % 1000);
            srv.publish_emotion(flood);
        }
        CHECK(srv.sse_client_count() == 0);
        ::close(stalled);

        srv.stop();
    }

    // 5. MJPEG client cap (12 max -> 13th gets 503) & clean stop/restart without races
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.camera_enabled = true;
        const int port = start_test_server(srv, scfg, 19640);

        const std::string vreq = "GET /camera.mjpg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        std::vector<int> fds;
        for (int i = 0; i < 12; ++i) {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            CHECK(::send(fd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            fds.push_back(fd);
        }
        for (int i = 0; i < 50 && srv.video_client_count() < 12; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.video_client_count() == 12);
        CHECK(srv.wants_video_frame());

        const std::string cap_resp = http_req(port, "GET", "/stream");
        CHECK(cap_resp.find("503 Service Unavailable") != std::string::npos);
        CHECK(cap_resp.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);

        const std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
        srv.publish_video(fake_jpg);
        srv.stop();
        for (int fd : fds) ::close(fd);
        CHECK(srv.video_client_count() == 0);
        CHECK(!srv.wants_video_frame());

        // Rapid start/stop/publish cycles verifying clean shutdown & restart
        for (int iter = 0; iter < 8; ++iter) {
            const int p = start_test_server(srv, scfg, 19660 + iter);
            int fd = connect_local(p);
            CHECK(fd >= 0);
            CHECK(::send(fd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            srv.publish_video(fake_jpg);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            srv.stop();
            ::close(fd);
            CHECK(srv.video_client_count() == 0);
        }
    }

    // 6. Atomic --out-svg write, unwritable-dir retry, and symlink safety
    {
        char dir_tmpl[] = "/tmp/obs_smartcam_srv_svg_XXXXXX";
        char* dir_cstr = ::mkdtemp(dir_tmpl);
        CHECK(dir_cstr != nullptr);
        const std::string base_dir(dir_cstr);
        const std::string sub_dir = base_dir + "/delayed";
        const std::string out_svg = sub_dir + "/current.svg";

        // Start with nonexistent parent directory: initial write fails silently, does NOT cache last_svg_emotion_
        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.out_svg_path = out_svg;
        (void)start_test_server(srv, scfg, 19720);
        CHECK(!std::filesystem::exists(out_svg));

        // Publish Happiness while parent dir still missing -> fails cleanly
        EmotionState happy{};
        happy.enabled = true;
        happy.visible = true;
        happy.emotion = "Happiness";
        srv.publish_emotion(happy);
        CHECK(!std::filesystem::exists(out_svg));

        // Create parent dir and plant symlinks at out_svg and out_svg.tmp pointing to victim
        std::error_code ec;
        CHECK(std::filesystem::create_directories(sub_dir, ec));
        const std::string victim = base_dir + "/victim.txt";
        {
            std::ofstream ofs(victim, std::ios::binary | std::ios::trunc);
            ofs << "SACRED";
        }
        CHECK(::symlink(victim.c_str(), out_svg.c_str()) == 0);
        CHECK(::symlink(victim.c_str(), (out_svg + ".tmp").c_str()) == 0);

        // Retry publishing the EXACT SAME Happiness state -> MUST succeed now (not skipped by cache!)
        srv.publish_emotion(happy);
        CHECK(read_file_all(victim) == "SACRED");
        struct stat st{};
        CHECK(::lstat(out_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode));
        CHECK((st.st_mode & 0777) == 0644);
        const std::string happy_svg = read_file_all(out_svg);
        CHECK(happy_svg.find("<svg") != std::string::npos);

        // Transition to hidden -> writes updated empty/transparent SVG
        EmotionState hidden{};
        hidden.enabled = true;
        hidden.visible = false;
        srv.publish_emotion(hidden);
        const std::string hidden_svg = read_file_all(out_svg);
        CHECK(hidden_svg.find("<svg") != std::string::npos);
        CHECK(hidden_svg != happy_svg);

        // Verify no stray .obs_smartcam_svg_* temp files remain
        DIR* dp = ::opendir(sub_dir.c_str());
        CHECK(dp != nullptr);
        while (dirent* ent = ::readdir(dp)) {
            CHECK(std::string(ent->d_name).rfind(".obs_smartcam_svg_", 0) != 0);
        }
        ::closedir(dp);

        srv.stop();
        std::filesystem::remove_all(base_dir, ec);
    }

    std::cout << "All ObsServer HTTP/SSE/MJPEG/CORS/SVG tests passed!\n";
    return 0;
}
