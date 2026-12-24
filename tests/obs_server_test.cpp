#include "server/obs_server.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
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

std::string raw_http_request(int port, const std::string& raw_req) {
    int fd = connect_local(port);
    CHECK(fd >= 0);
    size_t sent = 0;
    while (sent < raw_req.size()) {
        const ssize_t n = ::send(fd, raw_req.data() + sent, raw_req.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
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

std::string http_request(int port, const std::string& method, const std::string& path,
                         const std::string& extra_headers = "") {
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    req += extra_headers;
    req += "Connection: close\r\n\r\n";
    return raw_http_request(port, req);
}

int start_test_server(ofe::ObsServer& srv, ofe::ServerConfig scfg, int start_port) {
    std::string err;
    for (int i = 0; i < 40; ++i) {
        scfg.port = start_port + i;
        if (srv.start(scfg, err)) {
            return scfg.port;
        }
    }
    std::cerr << "Failed to bind test server: " << err << "\n";
    std::exit(1);
}

std::string read_file_all(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

} // namespace

int main() {
    using namespace ofe;

    // 1. Pure helper tests: parse_http_request_line, find_query_param, is_loopback_origin
    {
        HttpRequestLine rl{};
        CHECK(parse_http_request_line("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", rl));
        CHECK(rl.method == "GET" && rl.target == "/health" && rl.query.empty() && rl.version == "HTTP/1.1");

        CHECK(parse_http_request_line("POST /api/reactions/trigger?username=foo&name=hearts HTTP/1.0\n", rl));
        CHECK(rl.method == "POST" && rl.target == "/api/reactions/trigger" &&
              rl.query == "username=foo&name=hearts" && rl.version == "HTTP/1.0");

        CHECK(parse_http_request_line("OPTIONS * HTTP/1.1\r\n", rl));
        CHECK(rl.method == "OPTIONS" && rl.target == "*" && rl.query.empty() && rl.version == "HTTP/1.1");

        // Reject malformed lines, control chars, bad versions, and cross-line space scanning
        CHECK(!parse_http_request_line("", rl));
        CHECK(!parse_http_request_line("\r\n", rl));
        CHECK(!parse_http_request_line("GET /health\r\nHost: foo bar\r\n", rl));
        CHECK(!parse_http_request_line("get /health HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET health HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /health HTTP/2.0\r\n", rl));
        CHECK(!parse_http_request_line("GET /a /b HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\rpath HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\x01path HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\x7fpath HTTP/1.1\r\n", rl));
        const std::string with_nul = std::string("GET /a") + '\0' + "b HTTP/1.1\r\n";
        CHECK(!parse_http_request_line(with_nul, rl));

        // Exact '&'-delimited query parameter matching
        CHECK(find_query_param("username=foo&name=hearts", "name") == std::optional<std::string_view>("hearts"));
        CHECK(find_query_param("name=fireworks&other=1", "name") == std::optional<std::string_view>("fireworks"));
        CHECK(find_query_param("a=1&name=&b=2", "name") == std::optional<std::string_view>(""));
        CHECK(!find_query_param("foo_name=hearts", "name").has_value());
        CHECK(!find_query_param("name_foo=hearts", "name").has_value());
        CHECK(!find_query_param("", "name").has_value());
        CHECK(!find_query_param("name=hearts", "").has_value());

        // Loopback-only origin validation
        CHECK(is_loopback_origin("http://127.0.0.1"));
        CHECK(is_loopback_origin("http://127.0.0.1:8787"));
        CHECK(is_loopback_origin("http://localhost"));
        CHECK(is_loopback_origin("http://localhost:8080"));
        CHECK(is_loopback_origin("http://[::1]"));
        CHECK(is_loopback_origin("http://[::1]:65535"));
        CHECK(!is_loopback_origin(""));
        CHECK(!is_loopback_origin("null"));
        CHECK(!is_loopback_origin("https://localhost:8787"));
        CHECK(!is_loopback_origin("http://evil.example"));
        CHECK(!is_loopback_origin("http://127.0.0.1.evil.com"));
        CHECK(!is_loopback_origin("http://localhost.evil.com:8787"));
        CHECK(!is_loopback_origin("http://localhost:0"));
        CHECK(!is_loopback_origin("http://localhost:65536"));
        CHECK(!is_loopback_origin("http://localhost:"));
        CHECK(!is_loopback_origin("http://localhost:8787/path"));
        CHECK(!is_loopback_origin("http://localhost:8787\r\nX-Evil: 1"));
    }

    // 2. Port validation in start()
    {
        ObsServer srv;
        ServerConfig bad{};
        std::string err;
        bad.port = 0;
        CHECK(!srv.start(bad, err) && !err.empty());
        bad.port = -5;
        CHECK(!srv.start(bad, err) && !err.empty());
        bad.port = 65536;
        CHECK(!srv.start(bad, err) && !err.empty());
    }

    // 3. HTTP framing (split packets, 400, 431), methods (OPTIONS, POST, GET, HEAD), security headers & CORS
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        scfg.reactions_enabled = true;
        const int port = start_test_server(srv, scfg, 19100);

        // Split-packet request across multiple TCP writes
        {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            const char* parts[] = {"GET /hea", "lth HTTP", "/1.1\r\nHost: 127.0.0.1\r\n", "\r\n"};
            for (const char* p : parts) {
                CHECK(::send(fd, p, std::strlen(p), MSG_NOSIGNAL) == static_cast<ssize_t>(std::strlen(p)));
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::string resp;
            char buf[2048];
            while (true) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                resp.append(buf, static_cast<size_t>(n));
            }
            ::close(fd);
            CHECK(resp.find("200 OK") != std::string::npos);
            CHECK(resp.find("X-Content-Type-Options: nosniff") != std::string::npos);
            CHECK(resp.find("Vary: Origin") != std::string::npos);
            CHECK(resp.find("Access-Control-Allow-Origin:") == std::string::npos);
        }

        // Malformed request -> 400
        {
            const std::string r1 = raw_http_request(port, "GET /health HTTP/9.9\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(r1.find("400 Bad Request") != std::string::npos);
            const std::string r2 = raw_http_request(port, "GET /bad\x01 HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(r2.find("400 Bad Request") != std::string::npos);
        }

        // Oversized headers (> 8 KiB) -> 431
        {
            std::string huge = "GET /health HTTP/1.1\r\nX-Pad: ";
            huge.append(9000, 'a');
            huge += "\r\n\r\n";
            const std::string r431 = raw_http_request(port, huge);
            CHECK(r431.find("431 Request Header Fields Too Large") != std::string::npos);
        }

        // CORS loopback reflection vs evil origin rejection
        {
            const std::string ok_cors = http_request(port, "GET", "/health", "Origin: http://localhost:8787\r\n");
            CHECK(ok_cors.find("200 OK") != std::string::npos);
            CHECK(ok_cors.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
            CHECK(ok_cors.find("Vary: Origin\r\n") != std::string::npos);

            const std::string ipv6_cors = http_request(port, "GET", "/health", "Origin: http://[::1]:8787\r\n");
            CHECK(ipv6_cors.find("Access-Control-Allow-Origin: http://[::1]:8787\r\n") != std::string::npos);

            const std::string bad_cors = http_request(port, "GET", "/health", "Origin: https://evil.example\r\n");
            CHECK(bad_cors.find("200 OK") != std::string::npos);
            CHECK(bad_cors.find("Access-Control-Allow-Origin:") == std::string::npos);
        }

        // OPTIONS preflight returns 204 with zero side effects
        {
            const std::string opt = http_request(port, "OPTIONS", "/api/calibrate", "Origin: http://127.0.0.1:8787\r\n");
            CHECK(opt.find("204 No Content") != std::string::npos);
            CHECK(opt.find("Allow: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt.find("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt.find("Access-Control-Allow-Origin: http://127.0.0.1:8787\r\n") != std::string::npos);
            CHECK(!srv.take_calibrate_request());
        }

        // Mutating endpoints require POST (GET -> 405 Allow: POST, zero side effects)
        {
            const std::string m1 = http_request(port, "GET", "/api/framing/reset");
            CHECK(m1.find("405 Method Not Allowed") != std::string::npos);
            CHECK(m1.find("Allow: POST\r\n") != std::string::npos);
            CHECK(!srv.take_framing_reset_request());

            const std::string m2 = http_request(port, "GET", "/api/calibrate");
            CHECK(m2.find("405 Method Not Allowed") != std::string::npos);
            CHECK(m2.find("Allow: POST\r\n") != std::string::npos);
            CHECK(!srv.take_calibrate_request());

            const std::string m3 = http_request(port, "GET", "/api/calibrate/reset");
            CHECK(m3.find("405 Method Not Allowed") != std::string::npos);
            CHECK(m3.find("Allow: POST\r\n") != std::string::npos);
            CHECK(!srv.take_calibrate_reset_request());

            const std::string m4 = http_request(port, "GET", "/api/reactions/trigger?name=hearts");
            CHECK(m4.find("405 Method Not Allowed") != std::string::npos);
            CHECK(m4.find("Allow: POST\r\n") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            // Exact query param matching on POST /api/reactions/trigger
            const std::string bad_param = http_request(port, "POST", "/api/reactions/trigger?foo_name=hearts");
            CHECK(bad_param.find("400 Bad Request") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            const std::string good_param = http_request(port, "POST", "/api/reactions/trigger?username=foo&name=hearts");
            CHECK(good_param.find("200 OK") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::Hearts);
        }

        // Non-streaming read routes allow GET and body-less HEAD, reject POST
        {
            const std::string post_health = http_request(port, "POST", "/health");
            CHECK(post_health.find("405 Method Not Allowed") != std::string::npos);

            const std::string head_health = http_request(port, "HEAD", "/health");
            CHECK(head_health.find("200 OK") != std::string::npos);
            const size_t sep = head_health.find("\r\n\r\n");
            CHECK(sep != std::string::npos);
            CHECK(sep + 4 == head_health.size()); // zero body bytes

            const std::string head_cam = http_request(port, "HEAD", "/camera");
            CHECK(head_cam.find("200 OK") != std::string::npos);
            const size_t csep = head_cam.find("\r\n\r\n");
            CHECK(csep != std::string::npos && csep + 4 == head_cam.size());
        }

        // Streaming routes reject HEAD/POST without spawning MJPEG or SSE
        {
            const std::string hv = http_request(port, "HEAD", "/video");
            CHECK(hv.find("405 Method Not Allowed") != std::string::npos);
            CHECK(hv.find("Allow: GET\r\n") != std::string::npos);
            const size_t vsep = hv.find("\r\n\r\n");
            CHECK(vsep != std::string::npos && vsep + 4 == hv.size());
            CHECK(srv.video_client_count() == 0);
            CHECK(!srv.wants_video_frame());

            const std::string hsse = http_request(port, "HEAD", "/api/emotion/events");
            CHECK(hsse.find("405 Method Not Allowed") != std::string::npos);
            CHECK(hsse.find("Allow: GET\r\n") != std::string::npos);
            CHECK(srv.sse_client_count() == 0);
        }

        // Cross-Origin-Resource-Policy: same-site on /snapshot.jpg and /video
        {
            const std::string snap503 = http_request(port, "GET", "/snapshot.jpg");
            CHECK(snap503.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);

            int vfd = connect_local(port);
            CHECK(vfd >= 0);
            const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://localhost:8787\r\n\r\n";
            CHECK(::send(vfd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            std::string vhdr;
            char vbuf[1024];
            const ssize_t vn = ::recv(vfd, vbuf, sizeof(vbuf), 0);
            CHECK(vn > 0);
            vhdr.assign(vbuf, static_cast<size_t>(vn));
            CHECK(vhdr.find("200 OK") != std::string::npos);
            CHECK(vhdr.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(vhdr.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(vhdr.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
            ::close(vfd);
        }

        // Head-of-line blocking immunity: idle TCP preconnect + /snapshot.jpg wait must NOT block /health
        {
            int idle1 = connect_local(port);
            int idle2 = connect_local(port);
            CHECK(idle1 >= 0 && idle2 >= 0);

            std::thread snap_waiter([&]() {
                (void)http_request(port, "GET", "/snapshot.jpg");
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(30));

            const auto t0 = std::chrono::steady_clock::now();
            const std::string health = http_request(port, "GET", "/health");
            const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count();
            CHECK(health.find("200 OK") != std::string::npos);
            CHECK(dt_ms < 250);

            snap_waiter.join();

            // Server stop must wake immediately even while idle preconnects are open
            const auto s0 = std::chrono::steady_clock::now();
            srv.stop();
            const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - s0)
                                     .count();
            CHECK(stop_ms < 400);
            ::close(idle1);
            ::close(idle2);
        }
    }

    // 4. SSE initial snapshot, live publish, idle disconnect pruning, and stalled EAGAIN eviction
    {
        ObsServer srv;
        ServerConfig scfg;
        const int port = start_test_server(srv, scfg, 19150);

        int sfd = connect_local(port);
        CHECK(sfd >= 0);
        const std::string req = "GET /api/emotion/events HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://localhost:8787\r\n\r\n";
        CHECK(::send(sfd, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size()));

        std::string first_chunk;
        char buf[2048];
        for (int i = 0; i < 10 && first_chunk.find("\n\n") == std::string::npos; ++i) {
            const ssize_t n = ::recv(sfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            first_chunk.append(buf, static_cast<size_t>(n));
        }
        CHECK(first_chunk.find("text/event-stream") != std::string::npos);
        CHECK(first_chunk.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
        CHECK(first_chunk.find("data: {") != std::string::npos);
        for (int i = 0; i < 40 && srv.sse_client_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.sse_client_count() == 1);

        EmotionState st{};
        st.enabled = true;
        st.visible = true;
        st.emotion = "Happiness";
        st.emoji = "😄";
        st.confidence = 0.92f;
        srv.publish_emotion(st);

        std::string second_chunk;
        for (int i = 0; i < 10 && second_chunk.find("\n\n") == std::string::npos; ++i) {
            const ssize_t n = ::recv(sfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            second_chunk.append(buf, static_cast<size_t>(n));
        }
        CHECK(second_chunk.find("\"emotion\":\"Happiness\"") != std::string::npos);

        // Close client with no further publishes -> periodic accept_loop pruning must clean it up
        ::close(sfd);
        for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(srv.sse_client_count() == 0);

        // Stalled client that stops reading must be evicted after bounded EAGAIN stalls
        int stalled = connect_local(port);
        CHECK(stalled >= 0);
        int small_rcv = 4096;
        ::setsockopt(stalled, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof(small_rcv));
        CHECK(::send(stalled, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size()));
        for (int i = 0; i < 40 && srv.sse_client_count() == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.sse_client_count() == 1);

        // Flood broadcasts with large emotion state strings until kernel send buffer fills and stalls evict it
        EmotionState flood = st;
        flood.emotion = std::string(1024, 'H');
        for (int i = 0; i < 4000 && srv.sse_client_count() > 0; ++i) {
            flood.confidence = 0.5f + 0.0001f * static_cast<float>(i % 1000);
            srv.publish_emotion(flood);
        }
        CHECK(srv.sse_client_count() == 0);
        ::close(stalled);

        srv.stop();
    }

    // 5. MJPEG max-client 503 + rapid start/stop restart race stress
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.camera_enabled = true;
        const int port = start_test_server(srv, scfg, 19200);

        std::vector<int> clients;
        const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        for (int i = 0; i < 12; ++i) {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            CHECK(::send(fd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            clients.push_back(fd);
        }
        for (int i = 0; i < 50 && srv.video_client_count() < 12; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.video_client_count() == 12);

        // 13th client must get 503 Service Unavailable without deadlock
        const std::string r503 = http_request(port, "GET", "/video");
        CHECK(r503.find("503 Service Unavailable") != std::string::npos);

        // Concurrent video publish during stop()
        std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
        srv.publish_video(fake_jpg);
        srv.stop();
        for (int fd : clients) ::close(fd);
        CHECK(srv.video_client_count() == 0);

        // Rapid start/stop cycles (verifies clean FD close ordering and jpeg_seq_ reset)
        for (int iter = 0; iter < 10; ++iter) {
            const int p = start_test_server(srv, scfg, 19250 + iter);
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

    // 6. write_svg_file() (--out-svg): symlink safety (CWE-59/377), 0644 mode, and restart reset
    {
        char dir_tmpl[] = "/tmp/obs_smartcam_svg_test_XXXXXX";
        char* dir_cstr = ::mkdtemp(dir_tmpl);
        CHECK(dir_cstr != nullptr);
        const std::string dir(dir_cstr);
        const std::string victim = dir + "/victim.txt";
        const std::string out_svg = dir + "/emotion.svg";
        const std::string predictable_tmp = out_svg + ".tmp";

        {
            std::ofstream ofs(victim, std::ios::binary | std::ios::trunc);
            ofs << "UNTOUCHED";
        }
        CHECK(::symlink(victim.c_str(), predictable_tmp.c_str()) == 0);
        CHECK(::symlink(victim.c_str(), out_svg.c_str()) == 0);

        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.out_svg_path = out_svg;
        (void)start_test_server(srv, scfg, 19300);

        // Victim file MUST NOT have been modified via either symlink
        CHECK(read_file_all(victim) == "UNTOUCHED");

        // out_svg must now be a regular file with mode 0644
        struct stat st{};
        CHECK(::lstat(out_svg.c_str(), &st) == 0);
        CHECK(S_ISREG(st.st_mode));
        CHECK((st.st_mode & 0777) == 0644);
        CHECK(read_file_all(out_svg).find("<svg") != std::string::npos);

        // No stray staging temp files left behind
        DIR* dp = ::opendir(dir.c_str());
        CHECK(dp != nullptr);
        while (dirent* ent = ::readdir(dp)) {
            const std::string name(ent->d_name);
            CHECK(name.rfind(".obs_smartcam_svg_", 0) != 0);
        }
        ::closedir(dp);

        // Delete out_svg, restart server -> last_svg_emotion_ reset guarantees rewrite
        CHECK(::unlink(out_svg.c_str()) == 0);
        srv.stop();
        (void)start_test_server(srv, scfg, 19310);
        CHECK(::lstat(out_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode));

        EmotionState happy{};
        happy.enabled = true;
        happy.visible = true;
        happy.emotion = "Happiness";
        srv.publish_emotion(happy);
        CHECK(read_file_all(out_svg).find("<svg") != std::string::npos);

        srv.stop();

        // Cleanup temp dir
        ::unlink(out_svg.c_str());
        ::unlink(predictable_tmp.c_str());
        ::unlink(victim.c_str());
        ::rmdir(dir.c_str());
    }

    // 7. Embedded OBS web overlay security, lifecycle, and strict decoupling contracts
    {
        ObsServer srv;
        ServerConfig scfg;
        const int port = start_test_server(srv, scfg, 19330);

        const std::string react_html = http_request(port, "GET", "/reactions");
        CHECK(react_html.find("200 OK") != std::string::npos);
        CHECK(react_html.find("tid < lastTriggerId") != std::string::npos);
        CHECK(react_html.find("effects.length = 0;") != std::string::npos);
        CHECK(react_html.find("es !== src") != std::string::npos);
        CHECK(react_html.find("if (debugMode) {\n    const PREVIEW") != std::string::npos);

        const std::string mask_html = http_request(port, "GET", "/mask");
        CHECK(mask_html.find("200 OK") != std::string::npos);
        CHECK(mask_html.find("document.addEventListener(\"pointerleave\"") != std::string::npos);
        CHECK(mask_html.find("window.addEventListener(\"blur\"") != std::string::npos);
        CHECK(mask_html.find("connectFrameSse") != std::string::npos);
        CHECK(mask_html.find("connectEmoSse") != std::string::npos);
        CHECK(mask_html.find("getParticleGlowSprite") != std::string::npos);
        CHECK(mask_html.find("Number.isFinite") != std::string::npos);
        CHECK(mask_html.find("canSpawn") != std::string::npos);

        const std::string cam_html = http_request(port, "GET", "/camera");
        CHECK(cam_html.find("200 OK") != std::string::npos);
        CHECK(cam_html.find("/api/emotion/events") == std::string::npos);
        CHECK(cam_html.find("getParticleGlowSprite") != std::string::npos);
        CHECK(cam_html.find("Number.isFinite") != std::string::npos);
        CHECK(cam_html.find("resetMotionInput") != std::string::npos);
        CHECK(cam_html.find("es !== src") != std::string::npos);

        const std::string emo_html = http_request(port, "GET", "/emotion");
        CHECK(emo_html.find("200 OK") != std::string::npos);
        CHECK(emo_html.find("new DOMParser()") != std::string::npos);
        CHECK(emo_html.find("replaceChildren(document.importNode") != std::string::npos);
        CHECK(emo_html.find("innerHTML") == std::string::npos);
        CHECK(emo_html.find("EMOTION_SET.has(name)") != std::string::npos);
        CHECK(emo_html.find("es !== src") != std::string::npos);

        srv.stop();
    }

    std::cout << "All ObsServer concurrency, HTTP/SSE/CORS, and SVG security tests passed!\n";
    return 0;
}
