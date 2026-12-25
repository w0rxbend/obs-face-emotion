#include "server/mjpeg_channel.hpp"
#include "server/obs_server.hpp"
#include "server/socket_io.hpp"
#include "server/sse_channel.hpp"
#include "server/svg_file_writer.hpp"
#include "server/web/emoji_svgs.hpp"
#include "test_http_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/tcp.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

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

bool has_svg_staging_files(const std::string& dir) {
    DIR* dp = ::opendir(dir.c_str());
    CHECK(dp != nullptr);
    bool found = false;
    while (dirent* ent = ::readdir(dp)) {
        const std::string name(ent->d_name);
        if (name.rfind(".obs_smartcam_svg_", 0) == 0) {
            found = true;
            break;
        }
    }
    ::closedir(dp);
    return found;
}

size_t count_open_fds() {
    DIR* dp = ::opendir("/proc/self/fd");
    CHECK(dp != nullptr);
    size_t count = 0;
    while (dirent* ent = ::readdir(dp)) {
        if (std::strcmp(ent->d_name, ".") != 0 && std::strcmp(ent->d_name, "..") != 0) {
            ++count;
        }
    }
    ::closedir(dp);
    return count;
}

size_t count_substring_occurrences(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

// Single-threaded RAII stderr pipe capture for verifying throttled diagnostics deterministically.
class ScopedStderrCapture {
public:
    ScopedStderrCapture() {
        std::fflush(stderr);
        CHECK(::pipe(pipe_fds_) == 0);
        saved_fd_ = ::dup(STDERR_FILENO);
        CHECK(saved_fd_ >= 0);
        CHECK(::dup2(pipe_fds_[1], STDERR_FILENO) == STDERR_FILENO);
    }

    ~ScopedStderrCapture() {
        restore();
        if (pipe_fds_[0] >= 0) ::close(pipe_fds_[0]);
    }

    std::string finish() {
        restore();
        std::string captured;
        char buf[1024];
        while (true) {
            const ssize_t n = ::read(pipe_fds_[0], buf, sizeof(buf));
            if (n > 0) {
                captured.append(buf, static_cast<size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                break;
            }
        }
        if (pipe_fds_[0] >= 0) {
            ::close(pipe_fds_[0]);
            pipe_fds_[0] = -1;
        }
        return captured;
    }

private:
    void restore() {
        if (saved_fd_ >= 0) {
            std::fflush(stderr);
            ::dup2(saved_fd_, STDERR_FILENO);
            ::close(saved_fd_);
            saved_fd_ = -1;
        }
        if (pipe_fds_[1] >= 0) {
            ::close(pipe_fds_[1]);
            pipe_fds_[1] = -1;
        }
    }

    int pipe_fds_[2] = {-1, -1};
    int saved_fd_ = -1;
};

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
        CHECK(!parse_http_request_line("GET * HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("POST * HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("HEAD * HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("DELETE * HTTP/1.1\r\n", rl));

        CHECK(parse_http_request_line("GET /mask?shape=blob&motion=1 HTTP/1.1\r\nHost: localhost\r\n\r\n", rl));
        CHECK(rl.method == "GET" && rl.target == "/mask" && rl.query == "shape=blob&motion=1");
        CHECK(parse_http_request_line("HEAD /emoji/Happiness.svg HTTP/1.0\n", rl));
        CHECK(rl.method == "HEAD" && rl.target == "/emoji/Happiness.svg" && rl.version == "HTTP/1.0");
        CHECK(parse_http_request_line("GET /?empty_q= HTTP/1.1", rl));
        CHECK(rl.target == "/" && rl.query == "empty_q=");

        // Reject malformed lines, control chars, bad versions, and cross-line space scanning
        CHECK(!parse_http_request_line("", rl));
        CHECK(!parse_http_request_line("\r\n", rl));
        CHECK(!parse_http_request_line("   ", rl));
        CHECK(!parse_http_request_line(" GET / HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET  / HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET / HTTP/1.1 extra\r\n", rl));
        CHECK(!parse_http_request_line("ABCDEFGHIJKLMNOPQ / HTTP/1.1\r\n", rl)); // method len > 16
        CHECK(!parse_http_request_line("GET /health\r\nHost: foo bar\r\n", rl));
        CHECK(!parse_http_request_line("get /health HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET health HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /health HTTP/2.0\r\n", rl));
        CHECK(!parse_http_request_line("GET /a /b HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\tpath HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\rpath HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\x01path HTTP/1.1\r\n", rl));
        CHECK(!parse_http_request_line("GET /bad\x7fpath HTTP/1.1\r\n", rl));
        const std::string with_nul = std::string("GET /a") + '\0' + "b HTTP/1.1\r\n";
        CHECK(!parse_http_request_line(with_nul, rl));

        // Strict HTTP header block framing validation (RFC 9110 / 9112)
        CHECK(validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n"));
        CHECK(validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
        CHECK(validate_http_header_block("GET /health HTTP/1.0\r\n"));
        CHECK(validate_http_header_block("GET /health HTTP/1.0\r\n\r\n"));
        CHECK(validate_http_header_block("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Tab: a\tb\r\n"));
        CHECK(validate_http_header_block("GET / HTTP/1.1\r\nX-!#$%&'*+-.^_`|~9: ok\r\n"));
        CHECK(!validate_http_header_block(""));
        CHECK(!validate_http_header_block("\r\n"));
        CHECK(!validate_http_header_block("\r\n\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\nHost: 127.0.0.1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\nX-A: 1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\rX-A: 1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\n\r\nHost: 127.0.0.1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n obs-fold\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\tobs-fold\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost : 127.0.0.1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nHost\t: 127.0.0.1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\n: empty-name\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nNoColonLine\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nBad(Name): 1\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nX-Ctl: a\x01" "b\r\n"));
        CHECK(!validate_http_header_block("GET /health HTTP/1.1\r\nX-Del: a\x7f" "b\r\n"));
        const std::string hdr_with_nul =
            std::string("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Nul: a") + '\0' + "b\r\n";
        CHECK(!validate_http_header_block(hdr_with_nul));

        // Exact '&'-delimited query parameter matching
        CHECK(find_query_param("username=foo&name=hearts", "name") == std::optional<std::string_view>("hearts"));
        CHECK(find_query_param("name=fireworks&other=1", "name") == std::optional<std::string_view>("fireworks"));
        CHECK(find_query_param("a=1&name=first&name=second", "name") == std::optional<std::string_view>("first"));
        CHECK(find_query_param("flag&name=lasers", "flag") == std::optional<std::string_view>(""));
        CHECK(find_query_param("flag&name=lasers", "name") == std::optional<std::string_view>("lasers"));
        CHECK(find_query_param("a=1&name=&b=2", "name") == std::optional<std::string_view>(""));
        CHECK(!find_query_param("foo_name=hearts", "name").has_value());
        CHECK(!find_query_param("name_foo=hearts", "name").has_value());
        CHECK(!find_query_param("", "name").has_value());
        CHECK(!find_query_param("name=hearts", "").has_value());

        // Loopback-only origin validation (case-insensitive RFC 3986 scheme & host)
        CHECK(is_loopback_origin("http://127.0.0.1"));
        CHECK(is_loopback_origin("http://127.0.0.1:1"));
        CHECK(is_loopback_origin("http://127.0.0.1:8787"));
        CHECK(is_loopback_origin("HTTP://127.0.0.1:8787"));
        CHECK(is_loopback_origin("http://localhost"));
        CHECK(is_loopback_origin("http://localhost:8080"));
        CHECK(is_loopback_origin("HtTp://LoCaLhOsT:8080"));
        CHECK(is_loopback_origin("HTTP://LOCALHOST"));
        CHECK(is_loopback_origin("http://[::1]"));
        CHECK(is_loopback_origin("http://[::1]:65535"));
        CHECK(is_loopback_origin("HTTP://[::1]:8787"));
        CHECK(!is_loopback_origin("HTTPS://LOCALHOST:8787"));
        CHECK(!is_loopback_origin(""));
        CHECK(!is_loopback_origin("null"));
        CHECK(!is_loopback_origin("https://localhost:8787"));
        CHECK(!is_loopback_origin("http://evil.example"));
        CHECK(!is_loopback_origin("http://127.0.0.1.evil.com"));
        CHECK(!is_loopback_origin("http://localhost.evil.com:8787"));
        CHECK(!is_loopback_origin("http://127.0.0.1:080"));
        CHECK(!is_loopback_origin("http://localhost:0"));
        CHECK(!is_loopback_origin("http://localhost:65536"));
        CHECK(!is_loopback_origin("http://localhost:"));
        CHECK(!is_loopback_origin("http://localhost:8787/"));
        CHECK(!is_loopback_origin("http://localhost:8787/path"));
        CHECK(!is_loopback_origin("http://localhost:8787\r\nX-Evil: 1"));

        // Host / Origin / Sec-Fetch-Site header extraction & validation helpers
        {
            const HostHeader h_none = extract_host_header("GET /health HTTP/1.1\r\nUser-Agent: test\r\n\r\n");
            CHECK(!h_none.present && !h_none.duplicate && h_none.value.empty());

            const HostHeader h_ok = extract_host_header("GET /health HTTP/1.1\r\nhOsT: \t 127.0.0.1:8787 \t\r\n\r\n");
            CHECK(h_ok.present && !h_ok.duplicate && h_ok.value == "127.0.0.1:8787");

            const HostHeader h_dup = extract_host_header(
                "GET /health HTTP/1.1\r\nHost: 127.0.0.1:8787\r\nHost: localhost:8787\r\n\r\n");
            CHECK(h_dup.present && h_dup.duplicate && h_dup.value.empty());

            const HostHeader h_space_before_colon =
                extract_host_header("GET /health HTTP/1.1\r\nHost : 127.0.0.1:8787\r\n\r\n");
            CHECK(!h_space_before_colon.present);

            // is_allowed_host on default loopback bind
            CHECK(is_allowed_host("127.0.0.1:8787", "127.0.0.1", 8787));
            CHECK(is_allowed_host("127.0.0.1", "127.0.0.1", 8787));
            CHECK(is_allowed_host("localhost:8787", "127.0.0.1", 8787));
            CHECK(is_allowed_host("LOCALHOST:8787", "127.0.0.1", 8787));
            CHECK(is_allowed_host("localhost", "127.0.0.1", 8787));
            CHECK(is_allowed_host("[::1]:8787", "127.0.0.1", 8787));
            CHECK(is_allowed_host("[::1]", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1:9999", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("localhost:9999", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("[::1]:9999", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("evil.example:8787", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("evil.example", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1.evil.com:8787", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1:", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1:0", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1:08787", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1:65536", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("127.0.0.1/path", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("user@127.0.0.1", "127.0.0.1", 8787));
            CHECK(!is_allowed_host("::1", "127.0.0.1", 8787));

            // is_allowed_host on custom LAN IP bind
            CHECK(is_allowed_host("192.168.1.50:8787", "192.168.1.50", 8787));
            CHECK(is_allowed_host("192.168.1.50", "192.168.1.50", 8787));
            CHECK(is_allowed_host("localhost:8787", "192.168.1.50", 8787));
            CHECK(!is_allowed_host("192.168.1.50:9999", "192.168.1.50", 8787));
            CHECK(!is_allowed_host("192.168.1.51:8787", "192.168.1.50", 8787));

            // is_allowed_host on wildcard 0.0.0.0 bind
            CHECK(is_allowed_host("192.168.1.50:8787", "0.0.0.0", 8787));
            CHECK(is_allowed_host("192.168.1.50", "0.0.0.0", 8787));
            CHECK(is_allowed_host("obs.lan:9000", "0.0.0.0", 8787));
            CHECK(is_allowed_host("[fe80::1]:8787", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("bad/host", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("user@host", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("host:0", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("host:99999", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("..bad", "0.0.0.0", 8787));
            CHECK(!is_allowed_host("[invalid]", "0.0.0.0", 8787));

            // extract_origin_header & extract_sec_fetch_site
            const OriginHeader o_none = extract_origin_header("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(!o_none.present && !o_none.ambiguous && o_none.value.empty());

            const OriginHeader o_one = extract_origin_header(
                "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin:  http://localhost:8787 \r\n\r\n");
            CHECK(o_one.present && !o_one.ambiguous && o_one.value == "http://localhost:8787");

            const OriginHeader o_dup = extract_origin_header(
                "GET / HTTP/1.1\r\nOrigin: http://localhost:8787\r\nOrigin: http://localhost:8787\r\n\r\n");
            CHECK(o_dup.present && o_dup.ambiguous && o_dup.value.empty());

            CHECK(extract_sec_fetch_site("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").empty());
            CHECK(extract_sec_fetch_site("GET / HTTP/1.1\r\nSec-Fetch-Site: Cross-Site\r\n\r\n") == "Cross-Site");
            CHECK(extract_sec_fetch_site(
                      "GET / HTTP/1.1\r\nSec-Fetch-Site: same-origin\r\nSec-Fetch-Site: cross-site\r\n\r\n") ==
                  "cross-site");
            CHECK(extract_sec_fetch_site(
                      "GET / HTTP/1.1\r\nSec-Fetch-Site: same-origin\r\nSec-Fetch-Site: same-site\r\n\r\n") ==
                  "cross-site");
            CHECK(!extract_sec_fetch_site("GET / HTTP/1.1\r\nSec-Fetch-Site: \r\n\r\n").empty());

            // is_allowed_origin_for_request (fail-closed W3C Fetch Metadata allowlist)
            ServerConfig local_cfg{};
            local_cfg.host = "127.0.0.1";
            local_cfg.port = 8787;
            CHECK(is_allowed_origin_for_request(o_none, "", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "same-origin", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "Same-Origin", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "same-site", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "SAME-SITE", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "none", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_none, "NONE", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_none, "cross-site", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_none, "CROSS-SITE", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_none, "same-origin, cross-site", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_none, "same-origin, same-site", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_none, "unknown-token", "127.0.0.1:8787", local_cfg));
            CHECK(is_allowed_origin_for_request(o_one, "same-origin", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_one, "Cross-Site", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(o_dup, "", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "null"}, "", "127.0.0.1:8787", local_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "http://evil.example"}, "",
                                                 "127.0.0.1:8787", local_cfg));

            ServerConfig lan_cfg{};
            lan_cfg.host = "192.168.1.50";
            lan_cfg.port = 8787;
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:8787"}, "",
                                                "192.168.1.50:8787", lan_cfg));
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "HTTP://192.168.1.50:8787"}, "",
                                                "192.168.1.50:8787", lan_cfg));
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50"}, "",
                                                "192.168.1.50", lan_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:9999"}, "",
                                                 "192.168.1.50:8787", lan_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "https://192.168.1.50:8787"}, "",
                                                 "192.168.1.50:8787", lan_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "HTTPS://192.168.1.50:8787"}, "",
                                                 "192.168.1.50:8787", lan_cfg));

            ServerConfig any_cfg{};
            any_cfg.host = "0.0.0.0";
            any_cfg.port = 8787;
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:8787"}, "",
                                                "192.168.1.50:8787", any_cfg));
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "HtTp://192.168.1.50:8787"}, "",
                                                "192.168.1.50:8787", any_cfg));
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:8787"}, "",
                                                "192.168.1.50:8787", "0.0.0.0", 8787));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "http://evil.example:8787"}, "",
                                                 "192.168.1.50:8787", any_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "http://evil.example"}, "", "", any_cfg));
        }
    }

    // 2. Port & bind-IP validation in start()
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

        ServerConfig bad_host{};
        bad_host.host = "not.an.ipv4";
        bad_host.port = 19500;
        CHECK(!srv.start(bad_host, err) && !err.empty());
    }

    // 3. HTTP framing (split packets, 400, 431), methods (OPTIONS, POST, GET, HEAD, DELETE, PUT),
    //    security headers, CORS, /emoji/*.svg, and /snapshot.jpg
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        scfg.reactions_enabled = true;
        const int port = start_test_server(srv, scfg, 19100);
        CHECK(srv.base_url() == "http://127.0.0.1:" + std::to_string(port) + "/");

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

        // Malformed request -> 400 (bad version, control char, empty \r\n\r\n, truncated half-closed,
        // bare LF, bare CR, obs-fold, whitespace before ':', CTL/NUL)
        {
            const std::string r1 = raw_http_request(port, "GET /health HTTP/9.9\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(r1.find("400 Bad Request") != std::string::npos);
            const std::string r2 = raw_http_request(port, "GET /bad\x01 HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(r2.find("400 Bad Request") != std::string::npos);
            const std::string r_empty = raw_http_request(port, "\r\n\r\n");
            CHECK(r_empty.find("400 Bad Request") != std::string::npos);
            const std::string r_trunc = raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1", true);
            CHECK(r_trunc.find("400 Bad Request") != std::string::npos);
            const std::string r_bare_lf_trunc =
                raw_http_request(port, "GET /health HTTP/1.1\nHost: 127.0.0.1\n\n", true);
            CHECK(r_bare_lf_trunc.find("400 Bad Request") != std::string::npos);
            const std::string r_bare_lf_req =
                raw_http_request(port, "GET /health HTTP/1.1\nHost: 127.0.0.1\r\n\r\n");
            CHECK(r_bare_lf_req.find("400 Bad Request") != std::string::npos);
            const std::string r_bare_lf_hdr =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\nX-Foo: bar\r\n\r\n");
            CHECK(r_bare_lf_hdr.find("400 Bad Request") != std::string::npos);
            const std::string r_bare_cr =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\rX-Smug: 1\r\n\r\n");
            CHECK(r_bare_cr.find("400 Bad Request") != std::string::npos);
            const std::string r_obs_sp =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n continued\r\n\r\n");
            CHECK(r_obs_sp.find("400 Bad Request") != std::string::npos);
            const std::string r_obs_tab =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\tcontinued\r\n\r\n");
            CHECK(r_obs_tab.find("400 Bad Request") != std::string::npos);
            const std::string r_ws_colon =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost : 127.0.0.1\r\n\r\n");
            CHECK(r_ws_colon.find("400 Bad Request") != std::string::npos);
            const std::string r_ctl =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Bad: a\x01" "b\r\n\r\n");
            CHECK(r_ctl.find("400 Bad Request") != std::string::npos);
            const std::string r_del =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Bad: a\x7f" "b\r\n\r\n");
            CHECK(r_del.find("400 Bad Request") != std::string::npos);
            const std::string r_nul = raw_http_request(
                port, std::string("GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Bad: a") + '\0' + "b\r\n\r\n");
            CHECK(r_nul.find("400 Bad Request") != std::string::npos);

            // HTAB (0x09) inside field values remains valid per RFC 9110
            const std::string r_htab_ok =
                raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Tab: a\tb\r\n\r\n");
            CHECK(r_htab_ok.find("200 OK") != std::string::npos);
        }

        // Exact 8192-byte vs 8193-byte HTTP header boundary -> 200 OK vs 431
        {
            const std::string prefix = "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Pad: ";
            const std::string suffix = "\r\n\r\n";
            const size_t pad_exact = 8192 - prefix.size() - suffix.size();
            const std::string exact_8192 = prefix + std::string(pad_exact, 'a') + suffix;
            CHECK(exact_8192.size() == 8192);
            CHECK(raw_http_request(port, exact_8192).find("200 OK") != std::string::npos);

            const std::string over_8193 = prefix + std::string(pad_exact + 1, 'a') + suffix;
            CHECK(over_8193.size() == 8193);
            CHECK(raw_http_request(port, over_8193).find("431 Request Header Fields Too Large") != std::string::npos);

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

            const std::string dup_cors = http_request(
                port, "GET", "/health", "Origin: http://localhost:8787\r\nOrigin: http://evil.example\r\n");
            CHECK(dup_cors.find("200 OK") != std::string::npos);
            CHECK(dup_cors.find("Access-Control-Allow-Origin:") == std::string::npos);
        }

        // OPTIONS preflight returns 204 with zero side effects
        {
            const std::string opt = http_request(port, "OPTIONS", "/api/calibrate", "Origin: http://127.0.0.1:8787\r\n");
            CHECK(opt.find("204 No Content") != std::string::npos);
            CHECK(opt.find("Allow: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt.find("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt.find("Access-Control-Allow-Origin: http://127.0.0.1:8787\r\n") != std::string::npos);
            CHECK(!srv.take_calibrate_request());

            const std::string opt_evil = http_request(port, "OPTIONS", "/api/calibrate/reset",
                                                      "Origin: https://evil.example\r\n");
            CHECK(opt_evil.find("204 No Content") != std::string::npos);
            CHECK(opt_evil.find("Access-Control-Allow-Origin:") == std::string::npos);
            CHECK(!srv.take_calibrate_reset_request());
        }

        // Mutating endpoints require POST (GET/HEAD/DELETE/PUT -> 405 Allow: POST, zero side effects)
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

            const std::string h_post = http_request(port, "HEAD", "/api/calibrate/reset");
            CHECK(h_post.find("405 Method Not Allowed") != std::string::npos);
            CHECK(!srv.take_calibrate_reset_request());

            // DELETE and PUT return 405 across read, streaming, and POST routes with zero side effects
            for (const char* meth : {"DELETE", "PUT"}) {
                for (const char* rp : {"/health", "/camera", "/emoji/Happiness.svg", "/snapshot.jpg"}) {
                    const std::string r = http_request(port, meth, rp);
                    CHECK(r.find("405 Method Not Allowed") != std::string::npos);
                    CHECK(r.find("Allow: GET, HEAD\r\n") != std::string::npos);
                }
                for (const char* sp : {"/video", "/api/emotion/events"}) {
                    const std::string r = http_request(port, meth, sp);
                    CHECK(r.find("405 Method Not Allowed") != std::string::npos);
                    CHECK(r.find("Allow: GET\r\n") != std::string::npos);
                }
                for (const char* pp : {"/api/calibrate", "/api/calibrate/reset", "/api/framing/reset",
                                       "/api/reactions/trigger?name=hearts"}) {
                    const std::string r = http_request(port, meth, pp);
                    CHECK(r.find("405 Method Not Allowed") != std::string::npos);
                    CHECK(r.find("Allow: POST\r\n") != std::string::npos);
                }
            }
            CHECK(!srv.take_calibrate_request());
            CHECK(!srv.take_calibrate_reset_request());
            CHECK(!srv.take_framing_reset_request());
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);
            CHECK(srv.video_client_count() == 0 && srv.sse_client_count() == 0);

            // POST /api/calibrate and /api/calibrate/reset latch once
            const std::string cal = http_request(port, "POST", "/api/calibrate");
            CHECK(cal.find("200 OK") != std::string::npos && cal.find("\"action\":\"calibrate\"") != std::string::npos);
            CHECK(srv.take_calibrate_request());
            CHECK(!srv.take_calibrate_request());

            const std::string cal_rst = http_request(port, "POST", "/api/calibrate/reset");
            CHECK(cal_rst.find("200 OK") != std::string::npos && cal_rst.find("\"action\":\"reset\"") != std::string::npos);
            CHECK(srv.take_calibrate_reset_request());
            CHECK(!srv.take_calibrate_reset_request());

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

            for (const char* path : {"/health", "/api/status", "/mask", "/camera", "/emotion",
                                     "/reactions", "/emoji/Happiness.svg", "/api/framing/state",
                                     "/api/emotion/state", "/api/reactions/state"}) {
                const std::string h = http_request(port, "HEAD", path);
                CHECK(h.find("200 OK") != std::string::npos);
                const size_t sep = h.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == h.size());
            }
        }

        // Streaming routes reject HEAD/POST without spawning MJPEG or SSE
        {
            for (const char* spath : {"/video", "/stream", "/camera.mjpg",
                                      "/api/emotion/events", "/api/framing/events",
                                      "/api/reactions/events", "/events"}) {
                const std::string h = http_request(port, "HEAD", spath);
                CHECK(h.find("405 Method Not Allowed") != std::string::npos);
                CHECK(h.find("Allow: GET\r\n") != std::string::npos);
                const size_t sep = h.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == h.size());
            }
            CHECK(srv.video_client_count() == 0);
            CHECK(!srv.wants_video_frame());
            CHECK(srv.sse_client_count() == 0);
        }

        // /emoji/<name>.svg for all 8 emotions + unknown fallback + 404 routes + CSP/XFO/Referrer/CORP headers
        {
            const std::string expected_page_csp =
                "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                "img-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; "
                "frame-ancestors 'self'\r\n";
            for (const char* page : {"/", "/emotion", "/camera", "/reactions", "/mask"}) {
                const std::string p = http_request(port, "HEAD", page);
                CHECK(p.find("200 OK") != std::string::npos);
                CHECK(p.find(expected_page_csp) != std::string::npos);
                CHECK(p.find("X-Frame-Options: SAMEORIGIN\r\n") != std::string::npos);
                CHECK(p.find("Referrer-Policy: no-referrer\r\n") != std::string::npos);
            }
            for (const char* state_path : {"/api/framing/state", "/api/reactions/state",
                                           "/api/emotion/state", "/api/state"}) {
                const std::string st_resp = http_request(port, "GET", state_path);
                CHECK(st_resp.find("200 OK") != std::string::npos);
                CHECK(st_resp.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            }
            for (const char* open_path : {"/health", "/api/status"}) {
                const std::string op_resp = http_request(port, "GET", open_path);
                CHECK(op_resp.find("200 OK") != std::string::npos);
                CHECK(op_resp.find("Cross-Origin-Resource-Policy:") == std::string::npos);
            }

            const std::string expected_svg_csp =
                "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
                "base-uri 'none'; form-action 'none'; frame-ancestors 'self'\r\n";
            for (const char* emo_name : kEmotionNames) {
                const std::string svg_resp = http_request(port, "GET", std::string("/emoji/") + emo_name + ".svg");
                CHECK(svg_resp.find("200 OK") != std::string::npos);
                CHECK(svg_resp.find("Content-Type: image/svg+xml") != std::string::npos);
                CHECK(svg_resp.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
                CHECK(svg_resp.find(expected_svg_csp) != std::string::npos);
                CHECK(svg_resp.find("X-Frame-Options: SAMEORIGIN\r\n") != std::string::npos);
                CHECK(svg_resp.find("Referrer-Policy: no-referrer\r\n") != std::string::npos);
                CHECK(svg_resp.find("Cross-Origin-Resource-Policy:") == std::string::npos);
                CHECK(svg_resp.find("<svg") != std::string::npos);
            }
            CHECK(http_request(port, "GET", "/emoji/UnknownMood.svg").find("<svg") != std::string::npos);
            CHECK(http_request(port, "GET", "/emoji/.svg").find("404 Not Found") != std::string::npos);
            CHECK(http_request(port, "GET", "/no-such-route").find("404 Not Found") != std::string::npos);
        }

        // Cross-Origin-Resource-Policy: same-site on /snapshot.jpg (GET + HEAD) and /video
        {
            const auto t0 = std::chrono::steady_clock::now();
            const std::string snap503 = http_request(port, "GET", "/snapshot.jpg");
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            CHECK(snap503.find("503 Service Unavailable") != std::string::npos);
            CHECK(snap503.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(snap503.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
            CHECK(ms >= 350);

            // HEAD /snapshot.jpg when no frame available -> 503 with zero body bytes & CORP
            const std::string head_snap503 = http_request(port, "HEAD", "/snapshot.jpg");
            CHECK(head_snap503.find("503 Service Unavailable") != std::string::npos);
            CHECK(head_snap503.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            const size_t h503_sep = head_snap503.find("\r\n\r\n");
            CHECK(h503_sep != std::string::npos && h503_sep + 4 == head_snap503.size());

            // HEAD /snapshot.jpg cross-origin -> immediate 403 with zero body bytes
            const std::string head_snap403 = http_request(port, "HEAD", "/snapshot.jpg",
                                                          "Origin: http://evil.example\r\n");
            CHECK(head_snap403.find("403 Forbidden") != std::string::npos);
            const size_t h403_sep = head_snap403.find("\r\n\r\n");
            CHECK(h403_sep != std::string::npos && h403_sep + 4 == head_snap403.size());

            // Empty publish_video({}) is a no-op and must not wake /snapshot.jpg with an empty frame
            {
                std::string snap_empty;
                std::thread waiter([&]() { snap_empty = http_request(port, "GET", "/snapshot.jpg"); });
                for (int i = 0; i < 40 && !srv.wants_video_frame(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                CHECK(srv.wants_video_frame());
                srv.publish_video({});
                waiter.join();
                CHECK(snap_empty.find("503 Service Unavailable") != std::string::npos);
                CHECK(!srv.wants_video_frame());
            }

            // GET /snapshot.jpg and HEAD /snapshot.jpg wake immediately when publish_video arrives
            const std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
            {
                std::string snap200;
                std::thread waiter([&]() { snap200 = http_request(port, "GET", "/snapshot.jpg"); });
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
            {
                std::string head_snap200;
                std::thread waiter([&]() { head_snap200 = http_request(port, "HEAD", "/snapshot.jpg"); });
                for (int i = 0; i < 40 && !srv.wants_video_frame(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                CHECK(srv.wants_video_frame());
                srv.publish_video(fake_jpg);
                waiter.join();
                CHECK(head_snap200.find("200 OK") != std::string::npos);
                CHECK(head_snap200.find("Content-Type: image/jpeg\r\n") != std::string::npos);
                CHECK(head_snap200.find("Content-Length: " + std::to_string(fake_jpg.size()) + "\r\n") !=
                      std::string::npos);
                CHECK(head_snap200.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                const size_t h200_sep = head_snap200.find("\r\n\r\n");
                CHECK(h200_sep != std::string::npos && h200_sep + 4 == head_snap200.size());
            }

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

    // 4. SSE initial snapshot, live broadcast across all 3 channels, idle disconnect pruning,
    //    32-client cap & attach eviction ordering, and stalled EAGAIN eviction
    {
        ObsServer srv;
        ServerConfig scfg;
        const int port = start_test_server(srv, scfg, 19150);

        auto open_sse = [&](const std::string& path) -> int {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            const std::string r = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://localhost:8787\r\n\r\n";
            CHECK(::send(fd, r.data(), r.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(r.size()));
            return fd;
        };

        int sfd = open_sse("/api/emotion/events");
        int frm_fd = open_sse("/api/framing/events");
        int rct_fd = open_sse("/api/reactions/events");

        const std::string first_chunk = recv_until_double_lf(sfd);
        CHECK(first_chunk.find("text/event-stream") != std::string::npos);
        CHECK(first_chunk.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
        CHECK(first_chunk.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
        CHECK(first_chunk.find("data: {") != std::string::npos);
        const std::string frm_init = recv_until_double_lf(frm_fd);
        CHECK(frm_init.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
        CHECK(frm_init.find("data: {") != std::string::npos);
        const std::string rct_init = recv_until_double_lf(rct_fd);
        CHECK(rct_init.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
        CHECK(rct_init.find("data: {") != std::string::npos);
        for (int i = 0; i < 40 && srv.sse_client_count() < 3; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(srv.sse_client_count() == 3);

        EmotionState st{};
        st.enabled = true;
        st.visible = true;
        st.emotion = "Happiness";
        st.emoji = "😄";
        st.confidence = 0.92f;
        srv.publish_emotion(st);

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

        CHECK(recv_until_double_lf(sfd).find("\"emotion\":\"Happiness\"") != std::string::npos);
        CHECK(recv_until_double_lf(frm_fd).find("\"zoom\":1.7500") != std::string::npos);
        CHECK(recv_until_double_lf(rct_fd).find("\"reaction\":\"confetti\"") != std::string::npos);

        // Close clients with no further publishes -> periodic accept_loop pruning must clean them up
        ::close(sfd);
        ::close(frm_fd);
        ::close(rct_fd);
        for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(srv.sse_client_count() == 0);

        // Attach eviction ordering at 32-client cap:
        // (a) 32 healthy clients + 33rd connects -> oldest (idx 0) is evicted (EOF), 33rd receives broadcast
        {
            std::vector<int> sse_fds;
            sse_fds.reserve(34);
            for (int i = 0; i < 32; ++i) {
                int fd = open_sse("/api/framing/events");
                CHECK(recv_until_double_lf(fd).find("text/event-stream") != std::string::npos);
                sse_fds.push_back(fd);
            }
            for (int i = 0; i < 40 && srv.sse_client_count() < 32; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.sse_client_count() == 32);

            int fd33 = open_sse("/api/framing/events");
            CHECK(recv_until_double_lf(fd33).find("text/event-stream") != std::string::npos);
            sse_fds.push_back(fd33);
            CHECK(srv.sse_client_count() == 32);

            // Oldest client (sse_fds[0]) must have been evicted (recv returns 0 EOF)
            char eof_buf[64];
            const ssize_t ev = ::recv(sse_fds[0], eof_buf, sizeof(eof_buf), 0);
            CHECK(ev == 0);

            // Newest client (fd33) and second-oldest (sse_fds[1]) still receive live broadcast
            FramingState f_ev{};
            f_ev.zoom = 2.25f;
            srv.publish_framing(f_ev);
            CHECK(recv_until_double_lf(fd33).find("\"zoom\":2.2500") != std::string::npos);
            CHECK(recv_until_double_lf(sse_fds[1]).find("\"zoom\":2.2500") != std::string::npos);

            // (b) Close a middle dead slot (sse_fds[5]) BEFORE 34th attaches -> dead slot is pruned
            //     instead of evicting healthy oldest (sse_fds[1])!
            ::close(sse_fds[5]);
            sse_fds[5] = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));

            int fd34 = open_sse("/api/framing/events");
            CHECK(recv_until_double_lf(fd34).find("text/event-stream") != std::string::npos);
            sse_fds.push_back(fd34);
            CHECK(srv.sse_client_count() == 32);

            FramingState f_keep{};
            f_keep.zoom = 2.75f;
            srv.publish_framing(f_keep);
            CHECK(recv_until_double_lf(sse_fds[1]).find("\"zoom\":2.7500") != std::string::npos);
            CHECK(recv_until_double_lf(fd34).find("\"zoom\":2.7500") != std::string::npos);

            for (int fd : sse_fds) {
                if (fd >= 0) ::close(fd);
            }
            for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            CHECK(srv.sse_client_count() == 0);
        }

        // Stalled client that stops reading must be evicted after bounded EAGAIN stalls
        int stalled = connect_local(port);
        CHECK(stalled >= 0);
        int small_rcv = 4096;
        ::setsockopt(stalled, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof(small_rcv));
        const std::string req = "GET /api/emotion/events HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://localhost:8787\r\n\r\n";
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

        // 13th client on /video or /stream must get 503 Service Unavailable with CORP without deadlock
        const std::string r503 = http_request(port, "GET", "/video");
        CHECK(r503.find("503 Service Unavailable") != std::string::npos);
        CHECK(r503.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
        const std::string r503_stream = http_request(port, "GET", "/stream");
        CHECK(r503_stream.find("503 Service Unavailable") != std::string::npos);
        CHECK(r503_stream.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);

        // Publish a frame and verify scatter-gather MJPEG part framing on client 0
        std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
        srv.publish_video(fake_jpg);
        {
            std::string received;
            char buf[1024];
            const std::string expected_part =
                "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: 8\r\n\r\n" +
                std::string(reinterpret_cast<const char*>(fake_jpg.data()), fake_jpg.size()) + "\r\n";
            for (int i = 0; i < 16 && received.find(expected_part) == std::string::npos; ++i) {
                const ssize_t n = ::recv(clients[0], buf, sizeof(buf), 0);
                if (n <= 0) break;
                received.append(buf, static_cast<size_t>(n));
            }
            CHECK(received.find("200 OK") != std::string::npos);
            CHECK(received.find(expected_part) != std::string::npos);
        }

        // Live MJPEG disconnect reaping WITHOUT stopping server:
        // closing all 12 clients must drop count to 0, clear wants_video_frame(), release latest_jpeg_,
        // reject stale /snapshot.jpg with 503, and allow a new /video client with 200 OK.
        for (int fd : clients) ::close(fd);
        clients.clear();
        for (int i = 0; i < 60 && (srv.video_client_count() > 0 || srv.wants_video_frame()); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK(srv.video_client_count() == 0);
        CHECK(!srv.wants_video_frame());

        // Stale-frame rejection on /snapshot.jpg after MJPEG disconnect
        const std::string stale_snap = http_request(port, "GET", "/snapshot.jpg");
        CHECK(stale_snap.find("503 Service Unavailable") != std::string::npos);
        CHECK(!srv.wants_video_frame());

        // Idle publish_video() freshness window: fresh (<500ms) serves 200 OK, stale (>500ms) expires to 503
        {
            srv.publish_video(fake_jpg);
            const std::string fresh_snap = http_request(port, "GET", "/snapshot.jpg");
            CHECK(fresh_snap.find("200 OK") != std::string::npos);
            CHECK(fresh_snap.find("Content-Type: image/jpeg\r\n") != std::string::npos);

            srv.publish_video(fake_jpg);
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            const std::string expired_snap = http_request(port, "GET", "/snapshot.jpg");
            CHECK(expired_snap.find("503 Service Unavailable") != std::string::npos);
        }

        // New /video client succeeds with 200 OK after live slot reaping
        {
            int fresh_fd = connect_local(port);
            CHECK(fresh_fd >= 0);
            CHECK(::send(fresh_fd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            char hbuf[1024];
            const ssize_t hn = ::recv(fresh_fd, hbuf, sizeof(hbuf), 0);
            CHECK(hn > 0);
            const std::string fresh_hdr(hbuf, static_cast<size_t>(hn));
            CHECK(fresh_hdr.find("200 OK") != std::string::npos);
            CHECK(fresh_hdr.find("multipart/x-mixed-replace") != std::string::npos);
            srv.publish_video(fake_jpg);
            srv.stop();
            ::close(fresh_fd);
            // publish_video() while stopped must be ignored and not leak into next start
            srv.publish_video(fake_jpg);
        }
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

    // 6b. Unwritable-dir --out-svg retry (must NOT cache last_svg_emotion_ on failure) + hidden SVG update
    {
        char dir_tmpl[] = "/tmp/obs_smartcam_srv_svg_XXXXXX";
        char* dir_cstr = ::mkdtemp(dir_tmpl);
        CHECK(dir_cstr != nullptr);
        const std::string base_dir(dir_cstr);
        const std::string sub_dir = base_dir + "/delayed";
        const std::string out_svg = sub_dir + "/current.svg";

        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.out_svg_path = out_svg;
        (void)start_test_server(srv, scfg, 19315);
        CHECK(!std::filesystem::exists(out_svg));

        EmotionState happy{};
        happy.enabled = true;
        happy.visible = true;
        happy.emotion = "Happiness";
        srv.publish_emotion(happy);
        CHECK(!std::filesystem::exists(out_svg));

        std::error_code ec;
        CHECK(std::filesystem::create_directories(sub_dir, ec));
        const std::string victim = base_dir + "/victim.txt";
        {
            std::ofstream ofs(victim, std::ios::binary | std::ios::trunc);
            ofs << "SACRED";
        }
        CHECK(::symlink(victim.c_str(), out_svg.c_str()) == 0);
        CHECK(::symlink(victim.c_str(), (out_svg + ".tmp").c_str()) == 0);

        // Retry publishing the EXACT SAME Happiness state -> MUST succeed now
        srv.publish_emotion(happy);
        CHECK(read_file_all(victim) == "SACRED");
        struct stat st{};
        CHECK(::lstat(out_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode));
        CHECK((st.st_mode & 0777) == 0644);
        const std::string happy_svg = read_file_all(out_svg);
        CHECK(happy_svg.find("<svg") != std::string::npos);

        EmotionState hidden{};
        hidden.enabled = true;
        hidden.visible = false;
        srv.publish_emotion(hidden);
        const std::string hidden_svg = read_file_all(out_svg);
        CHECK(hidden_svg.find("<svg") != std::string::npos && hidden_svg != happy_svg);

        srv.stop();
        std::filesystem::remove_all(base_dir, ec);
    }

    // 6c. Existing-directory --out-svg fails fast without creating staging temp files
    {
        char dir_tmpl[] = "/tmp/obs_smartcam_svg_dir_XXXXXX";
        char* dir_cstr = ::mkdtemp(dir_tmpl);
        CHECK(dir_cstr != nullptr);
        const std::string base_dir(dir_cstr);
        const std::string existing_dir = base_dir + "/as_dir.svg";
        std::error_code ec;
        CHECK(std::filesystem::create_directory(existing_dir, ec));

        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.out_svg_path = existing_dir;
        (void)start_test_server(srv, scfg, 19320);

        EmotionState happy{};
        happy.enabled = true;
        happy.visible = true;
        happy.emotion = "Happiness";
        for (int i = 0; i < 5; ++i) {
            srv.publish_emotion(happy);
        }

        struct stat st{};
        CHECK(::lstat(existing_dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
        for (const std::string& check_dir : {base_dir, existing_dir}) {
            DIR* dp = ::opendir(check_dir.c_str());
            CHECK(dp != nullptr);
            while (dirent* ent = ::readdir(dp)) {
                const std::string name(ent->d_name);
                CHECK(name.rfind(".obs_smartcam_svg_", 0) != 0);
            }
            ::closedir(dp);
        }

        srv.stop();
        std::filesystem::remove_all(base_dir, ec);
    }

    // 7. Embedded OBS web overlay security, lifecycle, and strict decoupling contracts
    {
        ObsServer srv;
        ServerConfig scfg;
        const int port = start_test_server(srv, scfg, 19330);

        const std::string react_html = http_request(port, "GET", "/reactions");
        CHECK(react_html.find("200 OK") != std::string::npos);
        CHECK(react_html.find("tid < lastTriggerId") != std::string::npos);
        CHECK(react_html.find("typeof st.trigger_id !== \"number\" || !Number.isFinite(st.trigger_id)") !=
              std::string::npos);
        CHECK(react_html.find("b.prevDt") != std::string::npos);
        CHECK(react_html.find("Math.pow(0.91, dt * 60)") != std::string::npos);
        CHECK(react_html.find("effects.length = 0;") != std::string::npos);
        CHECK(react_html.find("es !== src") != std::string::npos);
        CHECK(react_html.find("if (debugMode) {\n    const PREVIEW") != std::string::npos);
        CHECK(react_html.find("if (e.ctrlKey || e.metaKey || e.altKey) return;") != std::string::npos);
        CHECK(react_html.find("Number.isFinite(st.progress) ? clamp(st.progress, 0, 1) : 0") != std::string::npos);
        CHECK(react_html.find("window.addEventListener(\"online\"") != std::string::npos);
        CHECK(react_html.find("} else {\n      retryDelayMs = 500;\n      resize();\n      connect();\n      startLoop();") !=
              std::string::npos);
        CHECK(react_html.find("if (!Number.isFinite(dtFromStart) || dtFromStart < 0 || dtFromStart >= 0.34) return 0;") !=
              std::string::npos);
        CHECK(react_html.find("Math.pow(Math.max(0, 1 - (dtFromStart - 0.145) / 0.195), 2.2) * 0.96") !=
              std::string::npos);
        CHECK(react_html.find("if (Number.isFinite(fl) && fl > lightningGlow) lightningGlow = fl;") !=
              std::string::npos);
        {
            const std::string fl_guard = "if (!Number.isFinite(fl) || fl <= 0.02) continue;";
            const size_t first_fl = react_html.find(fl_guard);
            CHECK(first_fl != std::string::npos);
            CHECK(react_html.find(fl_guard, first_fl + fl_guard.size()) != std::string::npos);
        }
        CHECK(react_html.find("Math.max(0, r - ctx.lineWidth * 0.35)") != std::string::npos);
        CHECK(react_html.find("if (r <= 0.5) return;") != std::string::npos);
        CHECK(react_html.find("function draw(now) {\n    rafId = null;") != std::string::npos);
        CHECK(react_html.find("const prevAlpha = c.globalAlpha;") != std::string::npos);
        CHECK(react_html.find("c.globalAlpha = prevAlpha;") != std::string::npos);
        CHECK(react_html.find("if (!ev || !ev.persisted) destroyed = true;") != std::string::npos);
        CHECK(react_html.find("window.addEventListener(\"pageshow\"") != std::string::npos);
        CHECK(react_html.find("beforeunload") == std::string::npos);
        CHECK(react_html.find("Number.isFinite(anchor.x) && Number.isFinite(anchor.y)") != std::string::npos);
        CHECK(react_html.find("canvas.width = Math.max(1, Math.floor(W * DPR));") != std::string::npos);
        CHECK(react_html.find("canvas.height = Math.max(1, Math.floor(H * DPR));") != std::string::npos);
        CHECK(react_html.find("retryDelayMs = 500;\n      resize();\n      connect();") != std::string::npos);
        CHECK(react_html.find("{ nx: 0, ny: 0,") != std::string::npos);
        CHECK(react_html.find("{ nx: 1, ny: 0.44,") != std::string::npos);
        CHECK(react_html.find("b.ox = b.nx * W;") != std::string::npos);
        CHECK(react_html.find("b.oy = b.ny * H;") != std::string::npos);
        CHECK(react_html.find("em.nx === 0 ? 4 : em.nx * W - 4") != std::string::npos);
        CHECK(react_html.find("em.ny === 0 ? 4 : em.ny * H") != std::string::npos);

        const std::string mask_html = http_request(port, "GET", "/mask");
        CHECK(mask_html.find("200 OK") != std::string::npos);
        CHECK(mask_html.find("text/html") != std::string::npos);
        CHECK(mask_html.find("/api/framing/events") != std::string::npos);
        CHECK(mask_html.find("baseRadiusFor(") != std::string::npos);
        CHECK(mask_html.find("mode === \"mask\" && featherPx > 0") != std::string::npos);
        CHECK(mask_html.find("document.documentElement.addEventListener(\"pointerleave\"") != std::string::npos);
        CHECK(mask_html.find("document.addEventListener(\"mouseleave\"") != std::string::npos);
        CHECK(mask_html.find("let lastHudText = \"\";") != std::string::npos);
        CHECK(mask_html.find("if (hudText !== lastHudText)") != std::string::npos);
        CHECK(mask_html.find("window.addEventListener(\"blur\"") != std::string::npos);
        CHECK(mask_html.find("connectFrameSse") != std::string::npos);
        CHECK(mask_html.find("connectEmoSse") != std::string::npos);
        CHECK(mask_html.find("getParticleGlowSprite") != std::string::npos);
        CHECK(mask_html.find("Number.isFinite") != std::string::npos);
        CHECK(mask_html.find("canSpawn") != std::string::npos);
        CHECK(mask_html.find("if (e.ctrlKey || e.metaKey || e.altKey) return;") != std::string::npos);
        CHECK(mask_html.find("!phys.pointerActive && phys.lastMotionTs > 0 && now - phys.lastMotionTs > 450") !=
              std::string::npos);
        CHECK(mask_html.find("now - phys.lastMotionTs > 1000") != std::string::npos);
        CHECK(mask_html.find("Number.isFinite(st.face.x) && Number.isFinite(st.face.y)") != std::string::npos);
        CHECK(mask_html.find("st.ts ||") == std::string::npos);
        CHECK(mask_html.find("phys.rawVx = -phys.rawVx;") != std::string::npos);
        CHECK(mask_html.find("shadowColor") == std::string::npos);
        CHECK(mask_html.find("fxCtx.shadowBlur = 0;") != std::string::npos);
        CHECK(mask_html.find("ctx.shadowBlur = 0;") != std::string::npos);
        CHECK(mask_html.find("window.addEventListener(\"online\"") != std::string::npos);
        CHECK(mask_html.find("frameDelayMs = 500;\n      emoDelayMs = 500;") != std::string::npos);
        CHECK(mask_html.find("function draw(now) {\n    rafId = null;") != std::string::npos);
        CHECK(mask_html.find("function resetPhysicsState()") != std::string::npos);
        CHECK(mask_html.find("function drawFireTongues(targetCtx, pts, r0, t, act, speed, pal)") != std::string::npos);
        CHECK(mask_html.find("function updateAndDrawParticles(targetCtx, pts, r0, dt, t, act, pal, isWhiteMask, canSpawn = true)") !=
              std::string::npos);
        CHECK(mask_html.find("if (!ev || !ev.persisted) destroyed = true;") != std::string::npos);
        CHECK(mask_html.find("window.addEventListener(\"pageshow\"") != std::string::npos);
        CHECK(mask_html.find("beforeunload") == std::string::npos);
        CHECK(mask_html.find("parseFloat(") == std::string::npos);
        CHECK(mask_html.find("const v = Number(s);") != std::string::npos);
        CHECK(mask_html.find("emoDelayMs = 500;\n      resize();\n      connectSse();") != std::string::npos);
        CHECK(mask_html.find("const defaultPalette = style === \"fluid\" ? \"blue\" : \"fire\";") != std::string::npos);
        CHECK(mask_html.find("(params.get(\"palette\") || \"\").trim().toLowerCase()") != std::string::npos);
        CHECK(mask_html.find("if (!PALETTE_KEYS.includes(paletteKey)) paletteKey = defaultPalette;") !=
              std::string::npos);
        CHECK(mask_html.find("function clearPointer() {\n    if (!phys.pointerActive) return;") !=
              std::string::npos);
        CHECK(mask_html.find("function clearCanvases() {\n    ctx.clearRect(0, 0, w, h);\n    if (fxCanvas.width > 0 && fxCanvas.height > 0) {") !=
              std::string::npos);
        CHECK(mask_html.find("particles.length = 0;\n      clearCanvases();\n      clearPointer();") !=
              std::string::npos);
        CHECK(mask_html.find("particles.length = 0;\n    clearCanvases();\n    clearPointer();") !=
              std::string::npos);
        CHECK(mask_html.find("} else {\n      frameDelayMs = 500;\n      emoDelayMs = 500;\n      resize();\n      connectSse();\n      startLoop();") !=
              std::string::npos);
        CHECK(mask_html.find("for (let k = 0; k < count; k++) {\n      const i = Math.floor((k * pts.length) / count);\n      const p = pts[i];") !=
              std::string::npos);
        CHECK(mask_html.find("i += step") == std::string::npos);

        for (const char* cam_path : {"/camera", "/frame", "/cam"}) {
            const std::string cam_html = http_request(port, "GET", cam_path);
            CHECK(cam_html.find("200 OK") != std::string::npos);
            CHECK(cam_html.find("/api/emotion/events") == std::string::npos);
            CHECK(cam_html.find("getParticleGlowSprite") != std::string::npos);
            CHECK(cam_html.find("Number.isFinite") != std::string::npos);
            CHECK(cam_html.find("resetMotionInput") != std::string::npos);
            CHECK(cam_html.find("es !== src") != std::string::npos);
            CHECK(cam_html.find("streamGen") != std::string::npos);
            CHECK(cam_html.find("expectedSrc") != std::string::npos);
            CHECK(cam_html.find("cam.src = \"\";") != std::string::npos);
            CHECK(cam_html.find("sseHadError") != std::string::npos);
            CHECK(cam_html.find("if (e.ctrlKey || e.metaKey || e.altKey) return;") != std::string::npos);
            CHECK(cam_html.find("needsFramingData()") != std::string::npos);
            CHECK(cam_html.find("needsFramingSse") == std::string::npos);
            CHECK(cam_html.find("if (!needsFramingData()) return;") != std::string::npos);
            CHECK(cam_html.find("onstalled") == std::string::npos);
            CHECK(cam_html.find("if (streamTimer !== null) return;") != std::string::npos);
            CHECK(cam_html.find("phys.lastMotionTs > 0 && now - phys.lastMotionTs > 450") != std::string::npos);
            CHECK(cam_html.find("now - phys.lastMotionTs > 1000") != std::string::npos);
            CHECK(cam_html.find("Number.isFinite(st.face.x) && Number.isFinite(st.face.y)") != std::string::npos);
            CHECK(cam_html.find("st.ts ||") == std::string::npos);
            CHECK(cam_html.find("phys.rawVx = -phys.rawVx;") != std::string::npos);
            CHECK(cam_html.find("shadowColor") == std::string::npos);
            CHECK(cam_html.find("frontCtx.shadowBlur = 0;") != std::string::npos);
            CHECK(cam_html.find("function drawDynamicMask(now) {\n    fxRaf = null;") != std::string::npos);
            CHECK(cam_html.find("let cameraEnabled = true;") != std::string::npos);
            CHECK(cam_html.find("let sawCameraStatus = false;") != std::string::npos);
            CHECK(cam_html.find("miniCtx.clearRect(0, 0, minimap.width, minimap.height);") != std::string::npos);
            CHECK(cam_html.find("function resetPhysicsState()") != std::string::npos);
            CHECK(cam_html.find("const canvasPts = showBorder ? new Array(steps) : null;") != std::string::npos);
            CHECK(cam_html.find("if (!ev || !ev.persisted) destroyed = true;") != std::string::npos);
            CHECK(cam_html.find("window.addEventListener(\"pageshow\"") != std::string::npos);
            CHECK(cam_html.find("beforeunload") == std::string::npos);
            CHECK(cam_html.find("parseFloat(") == std::string::npos);
            CHECK(cam_html.find("const v = Number(s);") != std::string::npos);
            CHECK(cam_html.find("clamp(parseNum(radiusParam, 24), 0, 4096)") != std::string::npos);
            CHECK(cam_html.find("clamp(parseNum(radiusParam, 0), 0, 4096)") != std::string::npos);
            CHECK(cam_html.find("clamp(parseNum(blobRadiusParam, defaultRadius), 0.20, 0.49)") != std::string::npos);
            CHECK(cam_html.find("startStream(true);\n      sseHadError = false;") != std::string::npos);
            CHECK(cam_html.find("sseDelayMs = 500;\n      resizeFx();\n      startStream();") != std::string::npos);
            CHECK(cam_html.find("const defaultPalette = shape === \"fluid\" ? \"blue\" : \"fire\";") !=
                  std::string::npos);
            CHECK(cam_html.find("(params.get(\"palette\") || \"\").trim().toLowerCase()") != std::string::npos);
            CHECK(cam_html.find("if (!PALETTE_KEYS.includes(paletteKey)) paletteKey = defaultPalette;") !=
                  std::string::npos);
            CHECK(cam_html.find("typeof st.zoom === \"number\" && Number.isFinite(st.zoom)") != std::string::npos);
            CHECK(cam_html.find("st.motion && typeof st.motion.energy === \"number\" && Number.isFinite(st.motion.energy)") !=
                  std::string::npos);
            CHECK(cam_html.find("Number.isFinite(st.face.w)") != std::string::npos);
            CHECK(cam_html.find("Number.isFinite(st.face.h)") != std::string::npos);
            CHECK(cam_html.find("Number.isFinite(st.crop.x)") != std::string::npos);
            CHECK(cam_html.find("Number.isFinite(st.crop.h)") != std::string::npos);
            CHECK(cam_html.find("function clearFxCanvases() {\n    if (cw > 0 && ch > 0) {\n      backCtx.clearRect(0, 0, cw, ch);\n      frontCtx.clearRect(0, 0, cw, ch);") !=
                  std::string::npos);
            CHECK(cam_html.find("particles.length = 0;\n      clearFxCanvases();\n      resetPhysicsState();") !=
                  std::string::npos);
            CHECK(cam_html.find("particles.length = 0;\n    clearFxCanvases();\n    resetPhysicsState();") !=
                  std::string::npos);
            CHECK(cam_html.find("} else {\n      streamDelayMs = 500;\n      sseDelayMs = 500;\n      resizeFx();\n      startStream();\n      startDynamicMask();") !=
                  std::string::npos);
            CHECK(cam_html.find("for (let k = 0; k < count; k++) {\n      const i = Math.floor((k * pts.length) / count);\n      const p = pts[i];") !=
                  std::string::npos);
            CHECK(cam_html.find("i += step") == std::string::npos);
        }

        const std::string emo_html = http_request(port, "GET", "/emotion");
        CHECK(emo_html.find("200 OK") != std::string::npos);
        CHECK(emo_html.find("new DOMParser()") != std::string::npos);
        CHECK(emo_html.find("replaceChildren(document.importNode") != std::string::npos);
        CHECK(emo_html.find("innerHTML") == std::string::npos);
        CHECK(emo_html.find("EMOTION_SET.has(name)") != std::string::npos);
        CHECK(emo_html.find("SAFE_SVG_TAGS") != std::string::npos);
        CHECK(emo_html.find("renderedEmotion") != std::string::npos);
        CHECK(emo_html.find("animation-play-state: paused !important;") != std::string::npos);
        CHECK(emo_html.find("animation: aura-switch-flare 340ms ease-out both;") != std::string::npos);
        CHECK(emo_html.find("es !== src") != std::string::npos);
        CHECK(emo_html.find("if (e.ctrlKey || e.metaKey || e.altKey) return;") != std::string::npos);
        CHECK(emo_html.find("SVG_RETRY_COOLDOWN_MS = 2000") != std::string::npos);
        CHECK(emo_html.find("svgFailedUntil.clear()") != std::string::npos);
        CHECK(emo_html.find("emojiWrap.classList.add(\"unicode\")") != std::string::npos);
        CHECK(emo_html.find("emojiWrap.classList.remove(\"unicode\")") != std::string::npos);
        CHECK(emo_html.find("if (!unicodeMode && !document.hidden)") != std::string::npos);
        CHECK(emo_html.find("cancelPositionRaf()") != std::string::npos);
        CHECK(emo_html.find("Number.isFinite(trackBox.x)") != std::string::npos);
        CHECK(emo_html.find("Number.isFinite(trackBox.h)") != std::string::npos);
        CHECK(emo_html.find("window.addEventListener(\"online\"") != std::string::npos);
        CHECK(emo_html.find("} else {\n      retryDelayMs = 500;\n      connect();") != std::string::npos);
        CHECK(emo_html.find("@font-face\\b") != std::string::npos);
        CHECK(emo_html.find("image-set\\s*\\(") != std::string::npos);
        CHECK(emo_html.find("src\\s*\\(") != std::string::npos);
        CHECK(emo_html.find("if (el.namespaceURI !== SVG_NS) return null;") != std::string::npos);
        CHECK(emo_html.find("attrLocal.startsWith(\"on\")") != std::string::npos);
        CHECK(emo_html.find("/[\\\\]|url\\s*\\(|image-set\\s*\\(/i.test(attrVal)") != std::string::npos);
        CHECK(emo_html.find("if (destroyed || document.hidden || !badge.classList.contains(\"visible\")) return;\n          positionRafId = requestAnimationFrame") !=
              std::string::npos);
        CHECK(emo_html.find("if (!ev || !ev.persisted) destroyed = true;") != std::string::npos);
        CHECK(emo_html.find("window.addEventListener(\"pageshow\"") != std::string::npos);
        CHECK(emo_html.find("beforeunload") == std::string::npos);
        CHECK(emo_html.find("let pendingSvgEmotion = \"\";") != std::string::npos);
        CHECK(emo_html.find("if (pendingSvgEmotion === emo) return;") != std::string::npos);
        CHECK(emo_html.find("currentEmotion === emo && renderedEmotion !== emo && root") != std::string::npos);
        CHECK(emo_html.find("typeof st.emotion === \"string\" && st.emotion ? st.emotion : \"Neutral\"") !=
              std::string::npos);
        CHECK(emo_html.find("EMOTION_SET.has(emo) ? UNICODE_EMOJI[emo] : \"\"") != std::string::npos);
        CHECK(emo_html.find("typeof fallbackEmoji === \"string\" && fallbackEmoji") != std::string::npos);
        CHECK(emo_html.find("typeof st.valence === \"number\" && Number.isFinite(st.valence)") != std::string::npos);
        CHECK(emo_html.find("typeof st.arousal === \"number\" && Number.isFinite(st.arousal)") != std::string::npos);

        srv.stop();
    }

    // 8. DNS-rebinding Host validation, CSRF / cross-site resource-slot 403, graceful teardown,
    //    cancellable stalled-peer shutdown, and SSE dirty resync
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        scfg.reactions_enabled = true;
        const int port = start_test_server(srv, scfg, 19350);

        // Missing Host on HTTP/1.1 -> 400; missing Host on HTTP/1.0 -> 200
        CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nConnection: close\r\n\r\n")
                  .find("400 Bad Request") != std::string::npos);
        CHECK(raw_http_request(port, "GET /health HTTP/1.0\r\n\r\n")
                  .find("200 OK") != std::string::npos);

        // Duplicate Host -> 400 (HTTP/1.1 and HTTP/1.0)
        CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nHost: localhost\r\n\r\n")
                  .find("400 Bad Request") != std::string::npos);
        CHECK(raw_http_request(port, "GET /health HTTP/1.0\r\nHost: 127.0.0.1\r\nHost: 127.0.0.1\r\n\r\n")
                  .find("400 Bad Request") != std::string::npos);

        // DNS-rebinding Host mismatch / wrong port -> 403 Forbidden with zero side effects
        CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: evil.example\r\n\r\n")
                  .find("403 Forbidden") != std::string::npos);
        CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1:9999\r\n\r\n")
                  .find("403 Forbidden") != std::string::npos);
        CHECK(raw_http_request(port, "POST /api/calibrate HTTP/1.1\r\nHost: evil.example\r\n\r\n")
                  .find("403 Forbidden") != std::string::npos);
        CHECK(!srv.take_calibrate_request());

        // Matching Host:port -> 200 OK
        CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n\r\n")
                  .find("200 OK") != std::string::npos);

        // Cross-origin CSRF protection on all 4 POST /api/* endpoints (evil Origin, Sec-Fetch-Site: cross-site, duplicate Origin)
        const char* post_endpoints[] = {
            "/api/calibrate",
            "/api/calibrate/reset",
            "/api/framing/reset",
            "/api/reactions/trigger?name=hearts",
        };
        const char* forbidden_headers[] = {
            "Origin: http://evil.example\r\n",
            "Sec-Fetch-Site: Cross-Site\r\n",
            "Sec-Fetch-Site: same-origin, cross-site\r\n",
            "Sec-Fetch-Site: unknown-site\r\n",
            "Sec-Fetch-Site: same-origin\r\nSec-Fetch-Site: same-site\r\n",
            "Sec-Fetch-Site: \r\n",
            "Origin: http://localhost:8787\r\nOrigin: http://localhost:8787\r\n",
            "Origin: null\r\n",
        };
        for (const char* ep : post_endpoints) {
            for (const char* hdr : forbidden_headers) {
                const std::string r = http_request(port, "POST", ep, hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            }
        }
        CHECK(!srv.take_calibrate_request());
        CHECK(!srv.take_calibrate_reset_request());
        CHECK(!srv.take_framing_reset_request());
        CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

        // Positive Fetch Metadata allowlist checks (same-site and none)
        CHECK(http_request(port, "POST", "/api/calibrate", "Sec-Fetch-Site: same-site\r\n")
                  .find("200 OK") != std::string::npos);
        CHECK(srv.take_calibrate_request());
        CHECK(http_request(port, "POST", "/api/calibrate", "Sec-Fetch-Site: none\r\n")
                  .find("200 OK") != std::string::npos);
        CHECK(srv.take_calibrate_request());

        // Cross-site resource-slot protection on /video, /stream, /camera.mjpg, /snapshot.jpg, and all SSE routes
        for (const char* vpath : {"/video", "/stream", "/camera.mjpg"}) {
            for (const char* hdr : forbidden_headers) {
                const std::string r = http_request(port, "GET", vpath, hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            }
        }
        CHECK(srv.video_client_count() == 0);
        CHECK(!srv.wants_video_frame());

        {
            const auto t0 = std::chrono::steady_clock::now();
            const std::string r_snap_origin = http_request(port, "GET", "/snapshot.jpg", "Origin: http://evil.example\r\n");
            const std::string r_snap_sfs = http_request(port, "GET", "/snapshot.jpg", "Sec-Fetch-Site: CROSS-SITE\r\n");
            const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count();
            CHECK(r_snap_origin.find("403 Forbidden") != std::string::npos);
            CHECK(r_snap_origin.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            CHECK(r_snap_sfs.find("403 Forbidden") != std::string::npos);
            CHECK(dt_ms < 250); // Must reject immediately without waiting 500ms on video_cv_
            CHECK(!srv.wants_video_frame());
        }

        for (const char* sse_path : {"/api/emotion/events", "/events", "/api/framing/events", "/api/reactions/events"}) {
            for (const char* hdr : forbidden_headers) {
                const std::string r = http_request(port, "GET", sse_path, hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(r.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            }
        }
        CHECK(srv.sse_client_count() == 0);

        // Cross-origin read hardening on state endpoints (GET + bodyless HEAD -> 403 + CORP),
        // while /health and /api/status remain open for local health probes.
        for (const char* state_path : {"/api/framing/state", "/api/reactions/state",
                                       "/api/emotion/state", "/api/state"}) {
            for (const char* hdr : forbidden_headers) {
                const std::string r = http_request(port, "GET", state_path, hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(r.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            }
            const std::string rh = http_request(port, "HEAD", state_path, "Origin: http://evil.example\r\n");
            CHECK(rh.find("403 Forbidden") != std::string::npos);
            CHECK(rh.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            const size_t rh_sep = rh.find("\r\n\r\n");
            CHECK(rh_sep != std::string::npos && rh_sep + 4 == rh.size());
        }
        for (const char* open_path : {"/health", "/api/status"}) {
            const std::string r1 = http_request(port, "GET", open_path, "Origin: http://evil.example\r\n");
            CHECK(r1.find("200 OK") != std::string::npos);
            CHECK(r1.find("Access-Control-Allow-Origin:") == std::string::npos);
            const std::string r2 = http_request(port, "GET", open_path, "Sec-Fetch-Site: cross-site\r\n");
            CHECK(r2.find("200 OK") != std::string::npos);
        }

        // Graceful HTTP teardown (RFC 9112 §9.6): POST with unread >4 KiB (8192B) body receives clean 200 OK without ECONNRESET
        {
            std::string body(8192, 'x');
            std::string req = "POST /api/calibrate HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 8192\r\n"
                              "Connection: close\r\n\r\n" +
                              body;
            int recv_err = -1;
            const std::string resp = raw_http_request(port, req, false, &recv_err);
            CHECK(recv_err == 0); // Clean TCP FIN EOF, never ECONNRESET
            CHECK(resp.find("200 OK") != std::string::npos);
            CHECK(resp.find("\"action\":\"calibrate\"") != std::string::npos);
            CHECK(srv.take_calibrate_request());
        }

        // SSE dirty resync after transient backpressure (recovers latest state without a new publish)
        {
            int sfd = connect_local(port);
            CHECK(sfd >= 0);
            int small_rcv = 4096;
            ::setsockopt(sfd, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof(small_rcv));
            const std::string sreq = "GET /api/emotion/events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(::send(sfd, sreq.data(), sreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(sreq.size()));
            for (int i = 0; i < 40 && srv.sse_client_count() == 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.sse_client_count() == 1);

            EmotionState fill{};
            fill.enabled = true;
            fill.visible = true;
            fill.emotion = std::string(1024, 'R');
            int prev_avail = -1;
            int plateau = 0;
            for (int i = 0; i < 2000 && plateau < 3; ++i) {
                fill.confidence = 0.1f + 0.0001f * static_cast<float>(i % 500);
                srv.publish_emotion(fill);
                int avail = 0;
                ::ioctl(sfd, FIONREAD, &avail);
                if (avail > 0 && avail == prev_avail) {
                    ++plateau;
                } else {
                    plateau = 0;
                    prev_avail = avail;
                }
            }
            CHECK(srv.sse_client_count() == 1);

            EmotionState final_st{};
            final_st.enabled = true;
            final_st.visible = true;
            final_st.emotion = "FINAL_RESYNC_STATE";
            final_st.confidence = 0.99f;
            srv.publish_emotion(final_st);
            CHECK(srv.sse_client_count() == 1);

            // Drain socket across maintenance ticks with zero further publishes -> dirty resync delivers FINAL_RESYNC_STATE
            timeval tv{0, 100000};
            ::setsockopt(sfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            std::string received;
            char buf[8192];
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
            while (std::chrono::steady_clock::now() < deadline &&
                   received.find("FINAL_RESYNC_STATE") == std::string::npos) {
                const ssize_t n = ::recv(sfd, buf, sizeof(buf), 0);
                if (n > 0) {
                    received.append(buf, static_cast<size_t>(n));
                }
            }
            CHECK(received.find("FINAL_RESYNC_STATE") != std::string::npos);
            ::close(sfd);
        }

        // Cancellable shutdown with stalled MJPEG client & waiting /snapshot.jpg caller
        {
            int stalled_mjpeg = connect_local(port);
            CHECK(stalled_mjpeg >= 0);
            int small_rcv = 4096;
            ::setsockopt(stalled_mjpeg, SOL_SOCKET, SO_RCVBUF, &small_rcv, sizeof(small_rcv));
            const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(::send(stalled_mjpeg, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            for (int i = 0; i < 40 && srv.video_client_count() == 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.video_client_count() == 1);

            // Flood large frames so MJPEG worker blocks in POLLOUT
            std::vector<uint8_t> big_jpg(64 * 1024, 0xAB);
            for (int i = 0; i < 32; ++i) {
                srv.publish_video(big_jpg);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }

            std::thread snap_waiter([&]() {
                (void)http_request(port, "GET", "/snapshot.jpg");
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(20));

            const auto s0 = std::chrono::steady_clock::now();
            srv.stop();
            const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - s0)
                                     .count();
            CHECK(stop_ms < 500); // Wakes immediately via wake_fd_ instead of blocking 2000ms
            snap_waiter.join();
            ::close(stalled_mjpeg);
        }
    }

    // 9. Wildcard 0.0.0.0 LAN compatibility & 409 Conflict for disabled reactions / emotion / camera
    {
        // Live server bound to 0.0.0.0 accepts LAN Host headers & matching Origin, rejects mismatched Origin / bad Host
        ObsServer lan_srv;
        ServerConfig lan_cfg;
        lan_cfg.host = "0.0.0.0";
        lan_cfg.emotion_enabled = true;
        lan_cfg.camera_enabled = true;
        lan_cfg.reactions_enabled = true;
        const int lan_port = start_test_server(lan_srv, lan_cfg, 19410);

        const std::string lan_host = "192.168.1.50:" + std::to_string(lan_port);
        CHECK(raw_http_request(lan_port, "GET /health HTTP/1.1\r\nHost: " + lan_host + "\r\nConnection: close\r\n\r\n")
                  .find("200 OK") != std::string::npos);
        CHECK(raw_http_request(lan_port, "GET /health HTTP/1.1\r\nHost: obs.lan:" + std::to_string(lan_port) +
                                             "\r\nConnection: close\r\n\r\n")
                  .find("200 OK") != std::string::npos);
        CHECK(raw_http_request(lan_port, "GET /health HTTP/1.1\r\nHost: bad/host\r\nConnection: close\r\n\r\n")
                  .find("403 Forbidden") != std::string::npos);

        const std::string lan_post_ok = raw_http_request(
            lan_port, "POST /api/calibrate HTTP/1.1\r\nHost: " + lan_host + "\r\nOrigin: http://" + lan_host +
                          "\r\nConnection: close\r\n\r\n");
        CHECK(lan_post_ok.find("200 OK") != std::string::npos);
        CHECK(lan_srv.take_calibrate_request());

        const std::string lan_post_bad = raw_http_request(
            lan_port, "POST /api/calibrate HTTP/1.1\r\nHost: " + lan_host +
                          "\r\nOrigin: http://evil.example:" + std::to_string(lan_port) +
                          "\r\nConnection: close\r\n\r\n");
        CHECK(lan_post_bad.find("403 Forbidden") != std::string::npos);
        CHECK(!lan_srv.take_calibrate_request());
        lan_srv.stop();

        // 409 Conflict for disabled reactions, disabled emotion, and disabled camera
        ObsServer dis_srv;
        ServerConfig dis_cfg;
        dis_cfg.emotion_enabled = false;
        dis_cfg.camera_enabled = false;
        dis_cfg.auto_frame_enabled = false;
        dis_cfg.reactions_enabled = false;
        const int dis_port = start_test_server(dis_srv, dis_cfg, 19460);

        const std::string r_react = http_request(dis_port, "POST", "/api/reactions/trigger?name=hearts");
        CHECK(r_react.find("409 Conflict") != std::string::npos);
        CHECK(r_react.find("\"reactions_disabled\"") != std::string::npos);
        CHECK(dis_srv.take_manual_reaction_request() == ReactionKind::None);

        const std::string r_cal = http_request(dis_port, "POST", "/api/calibrate");
        CHECK(r_cal.find("409 Conflict") != std::string::npos);
        CHECK(r_cal.find("\"emotion_disabled\"") != std::string::npos);
        CHECK(!dis_srv.take_calibrate_request());

        const std::string r_cal_rst = http_request(dis_port, "POST", "/api/calibrate/reset");
        CHECK(r_cal_rst.find("409 Conflict") != std::string::npos);
        CHECK(r_cal_rst.find("\"emotion_disabled\"") != std::string::npos);
        CHECK(!dis_srv.take_calibrate_reset_request());

        const std::string r_frm_rst = http_request(dis_port, "POST", "/api/framing/reset");
        CHECK(r_frm_rst.find("409 Conflict") != std::string::npos);
        CHECK(r_frm_rst.find("\"camera_disabled\"") != std::string::npos);
        CHECK(!dis_srv.take_framing_reset_request());

        CHECK(http_request(dis_port, "GET", "/video").find("503 Service Unavailable") != std::string::npos);
        CHECK(http_request(dis_port, "GET", "/snapshot.jpg").find("503 Service Unavailable") != std::string::npos);
        CHECK(http_request(dis_port, "HEAD", "/snapshot.jpg").find("503 Service Unavailable") != std::string::npos);
        dis_srv.stop();
    }

    // 10. B07 regression & coverage expansion:
    //     (a) SvgFileWriter direct socket-free unit tests (FIFO EINVAL without unlink, symlink safety, 2-failure backoff & recovery)
    //     (b) Concurrent /snapshot.jpg waiters sharing one publish_video() wakeup + post-stop publish rejection
    //     (c) SSE attach delta delivery + legacy /events live broadcast + already-disconnected incoming peer at 32-client cap
    //     (d) HTTP accept-queue saturation (>36 simultaneous idle sockets) + clean FD closure + immediate /health recovery
    //     (e) Live OPTIONS *, /emoji/../../../etc/passwd.svg traversal & /emoji/Happiness.svg?v=1 query stripping,
    //         /api/reactions/trigger missing/empty/duplicate/mixed-case name params
    //     (f) Positive same-origin/same-site/none checks on state endpoints (with CORP)
    {
        // (a) SvgFileWriter direct socket-free unit tests
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_svg_unit_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            std::error_code ec;

            EmotionState happy{};
            happy.enabled = true;
            happy.visible = true;
            happy.emotion = "Happiness";

            EmotionState surprise{};
            surprise.enabled = true;
            surprise.visible = true;
            surprise.emotion = "Surprise";

            EmotionState hidden{};
            hidden.enabled = true;
            hidden.visible = false;

            // Empty path is a safe no-op
            SvgFileWriter writer;
            writer.reset("");
            writer.write(happy);

            // FIFO target fails with EINVAL without unlinking or replacing the FIFO and without staging temp files
            const std::string fifo_path = base_dir + "/target.fifo";
            CHECK(::mkfifo(fifo_path.c_str(), 0600) == 0);
            writer.reset(fifo_path);
            writer.write(happy);
            writer.write(surprise);
            struct stat st{};
            CHECK(::lstat(fifo_path.c_str(), &st) == 0 && S_ISFIFO(st.st_mode));
            {
                DIR* dp = ::opendir(base_dir.c_str());
                CHECK(dp != nullptr);
                while (dirent* ent = ::readdir(dp)) {
                    CHECK(std::string(ent->d_name).rfind(".obs_smartcam_svg_", 0) != 0);
                }
                ::closedir(dp);
            }

            // Symlink safety + 0644 permissions + dedup + reset() rewrite
            const std::string victim = base_dir + "/victim.txt";
            const std::string out_svg = base_dir + "/out.svg";
            {
                std::ofstream ofs(victim, std::ios::binary | std::ios::trunc);
                ofs << "KEEP_INTACT";
            }
            CHECK(::symlink(victim.c_str(), out_svg.c_str()) == 0);
            CHECK(::symlink(victim.c_str(), (out_svg + ".tmp").c_str()) == 0);

            writer.reset(out_svg);
            writer.write(happy);
            CHECK(read_file_all(victim) == "KEEP_INTACT");
            CHECK(::lstat(out_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode));
            CHECK((st.st_mode & 0777) == 0644);
            const std::string happy_body = read_file_all(out_svg);
            CHECK(happy_body.find("<svg") != std::string::npos);

            // Dedup: deleting out_svg and writing the same Happiness key does not rewrite until key changes or reset()
            CHECK(::unlink(out_svg.c_str()) == 0);
            writer.write(happy);
            CHECK(!std::filesystem::exists(out_svg));
            writer.write(hidden);
            CHECK(std::filesystem::exists(out_svg));
            CHECK(read_file_all(out_svg) != happy_body);

            // Single failure (fail_streak_ == 1) allows immediate retry without waiting 1s
            const std::string retry1_dir = base_dir + "/retry1";
            const std::string retry1_svg = retry1_dir + "/e.svg";
            writer.reset(retry1_svg);
            writer.write(happy); // failure #1
            CHECK(!std::filesystem::exists(retry1_svg));
            CHECK(std::filesystem::create_directory(retry1_dir, ec));
            writer.write(happy); // immediate retry succeeds
            CHECK(std::filesystem::exists(retry1_svg));
            CHECK(read_file_all(retry1_svg).find("<svg") != std::string::npos);

            // 2-failure backoff: 2 consecutive failures on same key suppress writes for 1s, then recover (injected clock)
            const std::string bo_dir = base_dir + "/backoff";
            const std::string bo_svg = bo_dir + "/e.svg";
            const auto bo_t0 = std::chrono::steady_clock::time_point(std::chrono::seconds(500));
            writer.reset(bo_svg);
            writer.write(happy, bo_t0);                                    // failure #1 (fail_streak_ = 1)
            writer.write(happy, bo_t0 + std::chrono::milliseconds(10));    // failure #2 (fail_streak_ = 2, activates 1s backoff)
            CHECK(std::filesystem::create_directory(bo_dir, ec));
            writer.write(happy, bo_t0 + std::chrono::milliseconds(500));   // suppressed during <1s backoff window
            CHECK(!std::filesystem::exists(bo_svg));
            writer.write(happy, bo_t0 + std::chrono::milliseconds(1010));  // backoff elapsed -> recovers and writes cleanly
            CHECK(::lstat(bo_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0644);
            CHECK(read_file_all(bo_svg).find("<svg") != std::string::npos);

            std::filesystem::remove_all(base_dir, ec);
        }

        // (b) Concurrent /snapshot.jpg waiters sharing ONE publish_video() wakeup + post-stop publish rejection
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.camera_enabled = true;
            const int port = start_test_server(srv, scfg, 19510);

            const std::vector<uint8_t> shared_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x42, 0x43, 0xFF, 0xD9};
            const std::string expected_body(reinterpret_cast<const char*>(shared_jpg.data()), shared_jpg.size());

            // Launch 3 concurrent /snapshot.jpg waiters (within 4-worker pool) so all park on video_cv_
            std::string resps[3];
            std::thread waiters[3];
            for (int i = 0; i < 3; ++i) {
                waiters[i] = std::thread([&, i]() {
                    resps[i] = http_request(port, "GET", "/snapshot.jpg");
                });
            }
            for (int i = 0; i < 50 && !srv.wants_video_frame(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.wants_video_frame());
            // Give all 3 worker threads time to enter video_cv_.wait_for before single wakeup
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            srv.publish_video(shared_jpg);

            for (auto& t : waiters) t.join();
            for (int i = 0; i < 3; ++i) {
                CHECK(resps[i].find("200 OK") != std::string::npos);
                CHECK(resps[i].find("Content-Type: image/jpeg\r\n") != std::string::npos);
                const size_t sep = resps[i].find("\r\n\r\n");
                CHECK(sep != std::string::npos && resps[i].substr(sep + 4) == expected_body);
            }
            CHECK(!srv.wants_video_frame());

            // Idle latest_jpeg_ was released once all waiters completed -> next snapshot without publish times out to 503
            CHECK(http_request(port, "GET", "/snapshot.jpg").find("503 Service Unavailable") != std::string::npos);

            // Post-stop publish_video() must be rejected and never leak into a subsequent start()
            srv.stop();
            srv.publish_video(shared_jpg);
            const int port2 = start_test_server(srv, scfg, 19530);
            CHECK(http_request(port2, "GET", "/snapshot.jpg").find("503 Service Unavailable") != std::string::npos);
            srv.stop();
        }

        // (c) SSE attach delta delivery + legacy /events live broadcast +
        //     already-disconnected incoming peer not evicting healthy client at 32-client cap
        {
            ObsServer srv;
            ServerConfig scfg;
            const int port = start_test_server(srv, scfg, 19560);

            auto open_sse = [&](const std::string& path) -> int {
                int fd = connect_local(port);
                CHECK(fd >= 0);
                const std::string r = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                CHECK(::send(fd, r.data(), r.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(r.size()));
                return fd;
            };

            // Legacy /events live broadcast
            {
                int leg_fd = open_sse("/events");
                const std::string init = recv_until_double_lf(leg_fd);
                CHECK(init.find("200 OK") != std::string::npos);
                CHECK(init.find("text/event-stream") != std::string::npos);
                CHECK(init.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(init.find("data: {") != std::string::npos);

                EmotionState emo{};
                emo.enabled = true;
                emo.visible = true;
                emo.emotion = "LEGACY_EVENTS_OK";
                emo.confidence = 0.88f;
                srv.publish_emotion(emo);

                const std::string live = recv_until_double_lf(leg_fd);
                CHECK(live.find("\"emotion\":\"LEGACY_EVENTS_OK\"") != std::string::npos);
                ::close(leg_fd);
                for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                CHECK(srv.sse_client_count() == 0);
            }

            // SSE attach delta delivery: state mutates while attach() is mid-send of large initial snapshot;
            // client must receive BOTH the initial snapshot AND the delta state with zero further publishes.
            {
                EmotionState huge_init{};
                huge_init.enabled = true;
                huge_init.visible = true;
                huge_init.emotion = std::string(6 * 1024 * 1024, 'A');
                huge_init.confidence = 0.50f;
                srv.publish_emotion(huge_init);

                // Set small SO_RCVBUF BEFORE connect() so TCP advertises a tiny initial window and
                // attach()'s send_all_cancellable() deterministically pauses mid-send (> tcp_wmem max).
                int dfd = ::socket(AF_INET, SOCK_STREAM, 0);
                CHECK(dfd >= 0);
                int tiny_rcv = 4096;
                ::setsockopt(dfd, SOL_SOCKET, SO_RCVBUF, &tiny_rcv, sizeof(tiny_rcv));
                timeval tv_init{2, 0};
                ::setsockopt(dfd, SOL_SOCKET, SO_RCVTIMEO, &tv_init, sizeof(tv_init));
                ::setsockopt(dfd, SOL_SOCKET, SO_SNDTIMEO, &tv_init, sizeof(tv_init));
                sockaddr_in daddr{};
                daddr.sin_family = AF_INET;
                daddr.sin_port = htons(static_cast<uint16_t>(port));
                ::inet_pton(AF_INET, "127.0.0.1", &daddr.sin_addr);
                CHECK(::connect(dfd, reinterpret_cast<sockaddr*>(&daddr), sizeof(daddr)) == 0);

                const std::string req = "GET /api/emotion/events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                CHECK(::send(dfd, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size()));

                // Wait until initial bytes arrive in kernel buffer while attach() is still mid-send (count == 0)
                int avail = 0;
                for (int i = 0; i < 100 && avail == 0; ++i) {
                    ::ioctl(dfd, FIONREAD, &avail);
                    if (avail == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                CHECK(avail > 0);
                CHECK(srv.sse_client_count() == 0);

                EmotionState delta_st{};
                delta_st.enabled = true;
                delta_st.visible = true;
                delta_st.emotion = "ATTACH_DELTA_OK";
                delta_st.confidence = 0.97f;
                srv.publish_emotion(delta_st);

                // Drain quickly (with enlarged SO_RCVBUF + TCP_QUICKACK) and zero further publishes:
                // must receive both initial huge payload AND ATTACH_DELTA_OK from attach()'s delta branch.
                int big_rcv = 2 * 1024 * 1024;
                ::setsockopt(dfd, SOL_SOCKET, SO_RCVBUF, &big_rcv, sizeof(big_rcv));
                timeval tv{0, 200000};
                ::setsockopt(dfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                std::string window;
                std::vector<char> buf(65536);
                bool saw_init = false;
                bool found_delta = false;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
                while (std::chrono::steady_clock::now() < deadline && !found_delta) {
                    int qa = 1;
                    ::setsockopt(dfd, IPPROTO_TCP, TCP_QUICKACK, &qa, sizeof(qa));
                    const ssize_t n = ::recv(dfd, buf.data(), buf.size(), 0);
                    if (n > 0) {
                        window.append(buf.data(), static_cast<size_t>(n));
                        if (!saw_init && window.find("AAAAAAAAAAAAAAAA") != std::string::npos) {
                            saw_init = true;
                        }
                        if (window.find("\"emotion\":\"ATTACH_DELTA_OK\"") != std::string::npos) {
                            found_delta = true;
                        }
                        if (window.size() > 128) {
                            window.erase(0, window.size() - 128);
                        }
                    } else if (n == 0) {
                        break;
                    }
                }
                CHECK(saw_init);
                CHECK(found_delta);
                ::close(dfd);
                for (int i = 0; i < 40 && srv.sse_client_count() > 0; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                CHECK(srv.sse_client_count() == 0);
            }

            // Already-disconnected incoming peer must NOT evict healthy oldest client at 32-client cap
            {
                std::vector<int> healthy;
                healthy.reserve(32);
                for (int i = 0; i < 32; ++i) {
                    int fd = open_sse("/api/framing/events");
                    CHECK(recv_until_double_lf(fd).find("text/event-stream") != std::string::npos);
                    healthy.push_back(fd);
                }
                for (int i = 0; i < 40 && srv.sse_client_count() < 32; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                CHECK(srv.sse_client_count() == 32);

                // 33rd incoming peer sends request then immediately closes write half (FIN) before attach completes
                int dead_in = connect_local(port);
                CHECK(dead_in >= 0);
                const std::string req = "GET /api/framing/events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                CHECK(::send(dead_in, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size()));
                CHECK(::shutdown(dead_in, SHUT_WR) == 0);

                // Wait until server rejects and closes dead_in (EOF on recv)
                char drain[1024];
                while (::recv(dead_in, drain, sizeof(drain), 0) > 0) {
                }
                ::close(dead_in);

                CHECK(srv.sse_client_count() == 32);
                // Oldest healthy client (healthy[0]) must still be alive and receive the next broadcast!
                FramingState f_check{};
                f_check.zoom = 1.88f;
                srv.publish_framing(f_check);
                CHECK(recv_until_double_lf(healthy[0]).find("\"zoom\":1.8800") != std::string::npos);
                CHECK(recv_until_double_lf(healthy[31]).find("\"zoom\":1.8800") != std::string::npos);

                for (int fd : healthy) ::close(fd);
            }

            srv.stop();
        }

        // (d) HTTP accept-queue saturation (>40 simultaneous idle sockets) -> clean FD closure & /health recovery
        {
            ObsServer srv;
            ServerConfig scfg;
            const int port = start_test_server(srv, scfg, 19610);

            constexpr int kTotalIdle = 48; // exceeds 8 workers + 32 queue = 40
            std::vector<int> idle_fds;
            idle_fds.reserve(kTotalIdle);
            for (int i = 0; i < kTotalIdle; ++i) {
                int fd = connect_local(port, 1);
                if (fd >= 0) {
                    idle_fds.push_back(fd);
                }
            }
            CHECK(idle_fds.size() >= 44);

            // Wait briefly for accept_loop to accept and close overflow sockets beyond 36
            int closed_overflow = 0;
            const auto poll_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (std::chrono::steady_clock::now() < poll_deadline && closed_overflow == 0) {
                for (int fd : idle_fds) {
                    pollfd pfd{fd, POLLIN | POLLHUP | POLLERR, 0};
                    if (::poll(&pfd, 1, 0) > 0) {
                        char b = 0;
                        const ssize_t n = ::recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
                        if (n == 0 || (pfd.revents & (POLLHUP | POLLERR))) {
                            ++closed_overflow;
                        }
                    }
                }
                if (closed_overflow == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
            CHECK(closed_overflow >= 1);

            // Close all idle sockets -> workers drain immediately and /health recovers right away
            for (int fd : idle_fds) ::close(fd);
            idle_fds.clear();

            const auto t0 = std::chrono::steady_clock::now();
            const std::string health = http_request(port, "GET", "/health");
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0)
                                .count();
            CHECK(health.find("200 OK") != std::string::npos);
            CHECK(ms < 500);
            srv.stop();
        }

        // (e) Live OPTIONS *, /emoji traversal & query stripping, /api/reactions/trigger query edge cases,
        //     and (f) positive same-origin/same-site/none checks on state endpoints
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19660);

            // Live OPTIONS *
            const std::string opt_star = raw_http_request(
                port, "OPTIONS * HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: http://127.0.0.1:8787\r\nConnection: close\r\n\r\n");
            CHECK(opt_star.find("204 No Content") != std::string::npos);
            CHECK(opt_star.find("Allow: GET, POST, OPTIONS\r\n") != std::string::npos);
            CHECK(opt_star.find("Access-Control-Allow-Origin: http://127.0.0.1:8787\r\n") != std::string::npos);

            // /emoji/../../../etc/passwd.svg path traversal stays strictly in-memory (fallback empty SVG, zero FS access)
            const std::string trav = http_request(port, "GET", "/emoji/../../../etc/passwd.svg");
            CHECK(trav.find("200 OK") != std::string::npos);
            CHECK(trav.find("Content-Type: image/svg+xml") != std::string::npos);
            CHECK(trav.find("Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; "
                            "base-uri 'none'; form-action 'none'; frame-ancestors 'self'\r\n") !=
                  std::string::npos);
            CHECK(trav.find("X-Frame-Options: SAMEORIGIN\r\n") != std::string::npos);
            CHECK(trav.find("Referrer-Policy: no-referrer\r\n") != std::string::npos);
            CHECK(trav.find("Cross-Origin-Resource-Policy:") == std::string::npos);
            CHECK(trav.find("root:") == std::string::npos);
            CHECK(trav.find("/bin/") == std::string::npos);
            const size_t trav_sep = trav.find("\r\n\r\n");
            CHECK(trav_sep != std::string::npos);
            CHECK(trav.substr(trav_sep + 4) ==
                  R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128"></svg>)");

            // /emoji/Happiness.svg?v=1 strips query string cleanly and returns exact Happiness SVG
            const std::string hap_plain = http_request(port, "GET", "/emoji/Happiness.svg");
            const std::string hap_query = http_request(port, "GET", "/emoji/Happiness.svg?v=1");
            const size_t p_sep = hap_plain.find("\r\n\r\n");
            const size_t q_sep = hap_query.find("\r\n\r\n");
            CHECK(hap_query.find("200 OK") != std::string::npos);
            CHECK(p_sep != std::string::npos && q_sep != std::string::npos);
            CHECK(hap_query.substr(q_sep + 4) == hap_plain.substr(p_sep + 4));
            CHECK(hap_query.find("hap-bg") != std::string::npos);

            // /api/reactions/trigger missing, empty, duplicate, and mixed-case name params
            CHECK(http_request(port, "POST", "/api/reactions/trigger")
                      .find("400 Bad Request") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            CHECK(http_request(port, "POST", "/api/reactions/trigger?name=")
                      .find("400 Bad Request") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            CHECK(http_request(port, "POST", "/api/reactions/trigger?name=&name=hearts")
                      .find("400 Bad Request") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            const std::string dup_ok = http_request(port, "POST", "/api/reactions/trigger?name=lasers&name=hearts");
            CHECK(dup_ok.find("200 OK") != std::string::npos);
            CHECK(dup_ok.find("\"reaction\":\"lasers\"") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::Lasers);

            const std::string mixed_ok = http_request(port, "POST", "/api/reactions/trigger?name=FiReWoRkS");
            CHECK(mixed_ok.find("200 OK") != std::string::npos);
            CHECK(mixed_ok.find("\"reaction\":\"fireworks\"") != std::string::npos);
            CHECK(srv.take_manual_reaction_request() == ReactionKind::Fireworks);

            // Positive same-origin/same-site/none enforcement on all 4 state endpoints (with CORP)
            for (const char* sp : {"/api/framing/state", "/api/reactions/state",
                                   "/api/emotion/state", "/api/state"}) {
                for (const char* ok_hdr : {"Origin: http://localhost:8787\r\nSec-Fetch-Site: same-origin\r\n",
                                           "Sec-Fetch-Site: same-site\r\n",
                                           "Sec-Fetch-Site: none\r\n"}) {
                    const std::string r = http_request(port, "GET", sp, ok_hdr);
                    CHECK(r.find("200 OK") != std::string::npos);
                    CHECK(r.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                }
            }

            srv.stop();
        }
    }

    // 11. B05 regression tests:
    //     (a) ScopedFd and SseChannel::~SseChannel() RAII FD cleanup
    //     (b) /snapshot.jpg unconditional 500ms freshness window even with active MJPEG client
    //     (c) ObsServer::start() bind atomicity & publish_emotion() running_ guard
    //     (d) No ACAO reflection on 400/403/cross-site OPTIONS, CORP on all POST API responses,
    //         non-OPTIONS asterisk-form 400, and case-insensitive RFC 3986 loopback Origin
    {
        // (a) ScopedFd move/reset/release and SseChannel::~SseChannel() RAII cleanup
        {
            ScopedFd empty_fd;
            CHECK(!empty_fd.valid() && empty_fd.get() == -1);

            int pfd[2]{-1, -1};
            CHECK(::pipe(pfd) == 0);
            const int rfd = pfd[0];
            const int wfd = pfd[1];
            {
                ScopedFd a(rfd);
                CHECK(a.valid() && a.get() == rfd);
                a.reset(rfd); // self-reset must not close
                CHECK(::fcntl(rfd, F_GETFD) != -1);

                ScopedFd b(std::move(a));
                CHECK(!a.valid() && b.get() == rfd);

                ScopedFd c(wfd);
                c = std::move(b); // closes wfd, takes rfd
                CHECK(::fcntl(wfd, F_GETFD) == -1 && errno == EBADF);
                CHECK(c.get() == rfd && !b.valid());
            }
            CHECK(::fcntl(rfd, F_GETFD) == -1 && errno == EBADF);

            // SseChannel::~SseChannel() closes attached client FDs without explicit close_all()
            int sp[2]{-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            std::atomic<bool> running{true};
            {
                SseChannel ch;
                ch.reset(R"({"ok":true})");
                CHECK(ch.attach(sp[0], "", -1, running));
                CHECK(ch.client_count() == 1);
                const std::string init = recv_until_double_lf(sp[1]);
                CHECK(init.find("data: {\"ok\":true}") != std::string::npos);
            }
            // Destructor must have closed sp[0] -> peer sees immediate EOF
            timeval tv{1, 0};
            ::setsockopt(sp[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            char eof_buf[32];
            CHECK(::recv(sp[1], eof_buf, sizeof(eof_buf), 0) == 0);
            ::close(sp[1]);
        }

        // (b) /snapshot.jpg unconditional 500ms freshness window even with active MJPEG client
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.camera_enabled = true;
            const int port = start_test_server(srv, scfg, 19710);

            int vfd = connect_local(port);
            CHECK(vfd >= 0);
            const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(::send(vfd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size()));
            for (int i = 0; i < 40 && srv.video_client_count() == 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.video_client_count() == 1);

            const std::vector<uint8_t> frame1 = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x11, 0xFF, 0xD9};
            srv.publish_video(frame1);

            // Fresh frame (<500ms) while MJPEG active -> 200 OK
            const std::string fresh = http_request(port, "GET", "/snapshot.jpg");
            CHECK(fresh.find("200 OK") != std::string::npos);

            // Stall camera >500ms while MJPEG client stays connected -> /snapshot.jpg MUST NOT serve frozen frame
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
            CHECK(srv.video_client_count() == 1);
            const std::string stalled = http_request(port, "GET", "/snapshot.jpg");
            CHECK(stalled.find("503 Service Unavailable") != std::string::npos);

            // Concurrent sibling snapshot waiters on a stale frame both wake on a fresh publish
            const std::vector<uint8_t> frame2 = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x22, 0xFF, 0xD9};
            const std::string frame2_body(reinterpret_cast<const char*>(frame2.data()), frame2.size());
            std::string snap_a;
            std::string snap_b;
            std::thread ta([&]() { snap_a = http_request(port, "GET", "/snapshot.jpg"); });
            std::thread tb([&]() { snap_b = http_request(port, "GET", "/snapshot.jpg"); });
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            srv.publish_video(frame2);
            ta.join();
            tb.join();
            CHECK(snap_a.find("200 OK") != std::string::npos && snap_a.find(frame2_body) != std::string::npos);
            CHECK(snap_b.find("200 OK") != std::string::npos && snap_b.find(frame2_body) != std::string::npos);

            srv.stop();
            ::close(vfd);
        }

        // (c) ObsServer::start() bind atomicity & publish_emotion() running_ guard
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_bind_atom_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            const std::string failed_svg = base_dir + "/should_not_exist.svg";
            const std::string live_svg = base_dir + "/live.svg";
            std::error_code ec;

            ObsServer blocker;
            ServerConfig bcfg;
            const int busy_port = start_test_server(blocker, bcfg, 19750);

            ObsServer srv;
            const std::string orig_url = srv.base_url();
            std::string err;

            // Invalid port / IP / occupied port must not mutate cfg_ or touch out_svg_path
            ServerConfig bad_port{};
            bad_port.port = 0;
            bad_port.out_svg_path = failed_svg;
            CHECK(!srv.start(bad_port, err) && !err.empty());
            CHECK(srv.base_url() == orig_url);
            CHECK(!std::filesystem::exists(failed_svg));

            ServerConfig bad_ip{};
            bad_ip.host = "999.999.999.999";
            bad_ip.port = 19760;
            bad_ip.out_svg_path = failed_svg;
            CHECK(!srv.start(bad_ip, err) && !err.empty());
            CHECK(srv.base_url() == orig_url);
            CHECK(!std::filesystem::exists(failed_svg));

            ServerConfig busy_cfg{};
            busy_cfg.host = "127.0.0.1";
            busy_cfg.port = busy_port;
            busy_cfg.out_svg_path = failed_svg;
            CHECK(!srv.start(busy_cfg, err) && !err.empty());
            CHECK(srv.base_url() == orig_url);
            CHECK(!std::filesystem::exists(failed_svg));

            EmotionState happy{};
            happy.enabled = true;
            happy.visible = true;
            happy.emotion = "Happiness";
            srv.publish_emotion(happy);
            CHECK(!std::filesystem::exists(failed_svg));

            // Calling start() with invalid port on a running server must not tear down the live server
            ServerConfig live_cfg{};
            live_cfg.emotion_enabled = true;
            live_cfg.out_svg_path = live_svg;
            const int live_port = start_test_server(srv, live_cfg, 19770);
            CHECK(std::filesystem::exists(live_svg));
            CHECK(!srv.start(bad_port, err));
            CHECK(http_request(live_port, "GET", "/health").find("200 OK") != std::string::npos);

            // After stop(), publish_emotion() must NOT write to out_svg_path
            srv.stop();
            CHECK(::unlink(live_svg.c_str()) == 0);
            EmotionState surprise{};
            surprise.enabled = true;
            surprise.visible = true;
            surprise.emotion = "Surprise";
            srv.publish_emotion(surprise);
            CHECK(!std::filesystem::exists(live_svg));

            blocker.stop();
            std::filesystem::remove_all(base_dir, ec);
        }

        // (d) CORS reflection omission on 400/403/cross-site OPTIONS, CORP on all POST API responses,
        //     non-OPTIONS asterisk-form 400, and case-insensitive RFC 3986 loopback Origin
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19810);

            // Cross-site request WITH loopback Origin must NOT reflect ACAO on 403 and MUST include CORP
            const std::string spoof_hdr = "Origin: http://localhost:8787\r\nSec-Fetch-Site: cross-site\r\n";
            for (const char* get_path : {"/video", "/snapshot.jpg", "/api/emotion/events", "/api/emotion/state"}) {
                const std::string r = http_request(port, "GET", get_path, spoof_hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find("Access-Control-Allow-Origin:") == std::string::npos);
                CHECK(r.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            }
            for (const char* post_path : {"/api/calibrate", "/api/calibrate/reset",
                                          "/api/framing/reset", "/api/reactions/trigger?name=hearts"}) {
                const std::string r = http_request(port, "POST", post_path, spoof_hdr);
                CHECK(r.find("403 Forbidden") != std::string::npos);
                CHECK(r.find("Access-Control-Allow-Origin:") == std::string::npos);
                CHECK(r.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            }

            // Host-validation 400/403 must NOT reflect ACAO even when loopback Origin is sent
            const std::string h400_missing = raw_http_request(
                port, "GET /health HTTP/1.1\r\nOrigin: http://localhost:8787\r\nConnection: close\r\n\r\n");
            CHECK(h400_missing.find("400 Bad Request") != std::string::npos);
            CHECK(h400_missing.find("Access-Control-Allow-Origin:") == std::string::npos);

            const std::string h400_dup = raw_http_request(
                port, "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nHost: localhost\r\n"
                      "Origin: http://localhost:8787\r\nConnection: close\r\n\r\n");
            CHECK(h400_dup.find("400 Bad Request") != std::string::npos);
            CHECK(h400_dup.find("Access-Control-Allow-Origin:") == std::string::npos);

            const std::string h403_evil = raw_http_request(
                port, "GET /health HTTP/1.1\r\nHost: evil.example\r\n"
                      "Origin: http://localhost:8787\r\nConnection: close\r\n\r\n");
            CHECK(h403_evil.find("403 Forbidden") != std::string::npos);
            CHECK(h403_evil.find("Access-Control-Allow-Origin:") == std::string::npos);

            // OPTIONS with cross-site Sec-Fetch-Site must NOT reflect ACAO even for loopback Origin
            const std::string opt_xsite = http_request(port, "OPTIONS", "/api/calibrate", spoof_hdr);
            CHECK(opt_xsite.find("204 No Content") != std::string::npos);
            CHECK(opt_xsite.find("Access-Control-Allow-Origin:") == std::string::npos);

            const std::string opt_ok = http_request(
                port, "OPTIONS", "/api/calibrate",
                "Origin: http://127.0.0.1:8787\r\nSec-Fetch-Site: same-origin\r\n");
            CHECK(opt_ok.find("204 No Content") != std::string::npos);
            CHECK(opt_ok.find("Access-Control-Allow-Origin: http://127.0.0.1:8787\r\n") != std::string::npos);

            // CORP on all POST API responses (200, 400, 405), while /health & /api/status remain CORP-free
            for (const char* post_path : {"/api/calibrate", "/api/calibrate/reset",
                                          "/api/framing/reset", "/api/reactions/trigger?name=hearts"}) {
                const std::string r200 = http_request(port, "POST", post_path);
                CHECK(r200.find("200 OK") != std::string::npos);
                CHECK(r200.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);

                const std::string r405 = http_request(port, "GET", post_path);
                CHECK(r405.find("405 Method Not Allowed") != std::string::npos);
                CHECK(r405.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            }
            const std::string r400_react = http_request(port, "POST", "/api/reactions/trigger?name=nope");
            CHECK(r400_react.find("400 Bad Request") != std::string::npos);
            CHECK(r400_react.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);

            CHECK(http_request(port, "GET", "/health").find("Cross-Origin-Resource-Policy:") == std::string::npos);
            CHECK(http_request(port, "GET", "/api/status").find("Cross-Origin-Resource-Policy:") == std::string::npos);

            // Non-OPTIONS asterisk-form targets return 400 Bad Request; OPTIONS * stays 204
            CHECK(raw_http_request(port, "GET * HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")
                      .find("400 Bad Request") != std::string::npos);
            CHECK(raw_http_request(port, "POST * HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")
                      .find("400 Bad Request") != std::string::npos);
            CHECK(raw_http_request(port, "OPTIONS * HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")
                      .find("204 No Content") != std::string::npos);

            // Case-insensitive RFC 3986 loopback Origin accepted on POST and reflected
            for (const char* upper_orig : {"HTTP://LOCALHOST:8787", "http://LOCALHOST", "HTTP://127.0.0.1"}) {
                const std::string hdr = std::string("Origin: ") + upper_orig + "\r\n";
                const std::string upper_origin = http_request(port, "POST", "/api/calibrate", hdr);
                CHECK(upper_origin.find("200 OK") != std::string::npos);
                CHECK(upper_origin.find(std::string("Access-Control-Allow-Origin: ") + upper_orig + "\r\n") !=
                      std::string::npos);
                CHECK(srv.take_calibrate_request());
            }

            srv.stop();

            // CORP on 409 Conflict responses when features are disabled
            ObsServer dis_srv;
            ServerConfig dcfg;
            dcfg.emotion_enabled = false;
            dcfg.camera_enabled = false;
            dcfg.reactions_enabled = false;
            const int dis_port = start_test_server(dis_srv, dcfg, 19840);
            for (const char* post_path : {"/api/calibrate", "/api/calibrate/reset",
                                          "/api/framing/reset", "/api/reactions/trigger?name=hearts"}) {
                const std::string r409 = http_request(dis_port, "POST", post_path);
                CHECK(r409.find("409 Conflict") != std::string::npos);
                CHECK(r409.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            }
            dis_srv.stop();
        }
    }

    // 12. R10-03 & B05/B06 regressions:
    //     (a) Direct deterministic socketpair(AF_UNIX, SOCK_STREAM, 0, fds) unit tests for SseChannel
    //     (b) Body-less HEAD error responses (400 malformed/missing/dup Host, 403 bad Host, 404, 503 --no-camera)
    //     (c) Preserved route aliases (.html pages, live /camera.mjpg, live /api/state)
    //     (d) Explicit EADDRINUSE start() failure preserving existing --out-svg file + clean stop()
    //     (e) Bounded (~200 ms) multi-producer/multi-client concurrency stress test + clean stop()
    {
        // (a) Direct deterministic socketpair unit tests for SseChannel
        {
            auto make_constrained_pair = [](int sp[2], int& out_sndbuf) {
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
                int small_buf = 4096;
                ::setsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf));
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));
                socklen_t optlen = sizeof(out_sndbuf);
                out_sndbuf = 4096;
                ::getsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &out_sndbuf, &optlen);
                timeval tv{1, 0};
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            };

            auto drain_nonblock = [](int fd, std::string& out) {
                char buf[4096];
                while (true) {
                    const ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
                    if (n > 0) {
                        out.append(buf, static_cast<size_t>(n));
                        continue;
                    }
                    break;
                }
            };

            // (a1) kMaxSsePendingBytes (>64 KiB) overflow eviction on single oversized partial-write frame
            {
                int sp[2]{-1, -1};
                int sndbuf = 0;
                make_constrained_pair(sp, sndbuf);
                std::atomic<bool> running{true};
                SseChannel ch;
                ch.reset(R"({"step":0})");
                CHECK(ch.attach(sp[0], "", -1, running));
                CHECK(ch.client_count() == 1);
                CHECK(recv_until_double_lf(sp[1]).find("\"step\":0") != std::string::npos);

                // Single 512 KiB publish guarantees partial write (sent > 0) with rem > 64 KiB -> immediate eviction
                const std::string huge_json =
                    std::string(R"({"blob":")") + std::string(512 * 1024, 'P') + "\"}";
                ch.publish(huge_json);
                CHECK(ch.client_count() == 0);

                // Peer receives partial data followed by clean EOF (channel closed sp[0])
                std::string partial;
                char buf[8192];
                ssize_t last_n = -1;
                while ((last_n = ::recv(sp[1], buf, sizeof(buf), 0)) > 0) {
                    partial.append(buf, static_cast<size_t>(last_n));
                }
                CHECK(last_n == 0);
                CHECK(!partial.empty() && partial.size() < huge_json.size());
                ::close(sp[1]);
            }

            // (a2) Partial-write pending_offset drain + dirty resync
            {
                int sp[2]{-1, -1};
                int sndbuf = 0;
                make_constrained_pair(sp, sndbuf);
                std::atomic<bool> running{true};
                SseChannel ch;
                ch.reset(R"({"init":1})");
                CHECK(ch.attach(sp[0], "", -1, running));
                CHECK(ch.client_count() == 1);
                CHECK(recv_until_double_lf(sp[1]).find("\"init\":1") != std::string::npos);

                // Pick payload <= 48 KiB (< 64 KiB kMaxSsePendingBytes) large enough to force partial write into pending_
                const size_t body_len = std::clamp<size_t>(static_cast<size_t>(sndbuf) + 4096, 8192, 48 * 1024);
                size_t total_published = 0;
                int avail = 0;
                for (int i = 0; i < 8; ++i) {
                    const std::string msg =
                        std::string(R"({"k":)") + std::to_string(i) + R"(,"d":")" + std::string(body_len, 'M') + "\"}";
                    total_published += msg.size() + 8; // "data: " + msg + "\n\n"
                    ch.publish(msg);
                    CHECK(ch.client_count() == 1);
                    avail = 0;
                    ::ioctl(sp[1], FIONREAD, &avail);
                    if (static_cast<size_t>(avail) < total_published) {
                        break; // partial write landed in c.pending with rem <= 64 KiB
                    }
                }
                CHECK(static_cast<size_t>(avail) < total_published);

                // Publish resync state while pending_ is non-empty -> sets dirty=true without dropping client
                ch.publish(R"({"resync":"PARTIAL_RESYNC_OK"})");
                CHECK(ch.client_count() == 1);

                // Read 512 bytes and prune -> advances pending_offset partially without completing yet
                std::string received;
                char small_chunk[512];
                const ssize_t r1 = ::recv(sp[1], small_chunk, sizeof(small_chunk), MSG_DONTWAIT);
                CHECK(r1 > 0);
                received.append(small_chunk, static_cast<size_t>(r1));
                ch.prune_disconnected();
                CHECK(ch.client_count() == 1);

                // Iteratively drain + prune_disconnected() until pending_ finishes and dirty resync arrives
                for (int step = 0; step < 64 && received.find("\"resync\":\"PARTIAL_RESYNC_OK\"") == std::string::npos;
                     ++step) {
                    drain_nonblock(sp[1], received);
                    ch.prune_disconnected();
                    drain_nonblock(sp[1], received);
                }
                CHECK(ch.client_count() == 1);
                CHECK(received.find("\"resync\":\"PARTIAL_RESYNC_OK\"") != std::string::npos);
                ch.close_all();
                ::close(sp[1]);
            }

            // (a3) kMaxSseStalls (16) eviction on sustained EAGAIN with small frames
            {
                int sp[2]{-1, -1};
                int sndbuf = 0;
                make_constrained_pair(sp, sndbuf);
                std::atomic<bool> running{true};
                SseChannel ch;
                ch.reset(R"({"s":0})");
                CHECK(ch.attach(sp[0], "", -1, running));
                CHECK(ch.client_count() == 1);
                CHECK(recv_until_double_lf(sp[1]).find("\"s\":0") != std::string::npos);

                // Do not read from sp[1]: fill buffer then trigger 16 consecutive EAGAIN stalls
                const std::string pad(256, 'S');
                int stalls_observed = 0;
                int prev_avail = -1;
                for (int i = 0; i < 1000 && ch.client_count() > 0; ++i) {
                    ch.publish(std::string(R"({"n":)") + std::to_string(i) + R"(,"p":")" + pad + "\"}");
                    int avail = 0;
                    ::ioctl(sp[1], FIONREAD, &avail);
                    if (avail == prev_avail) {
                        ++stalls_observed;
                    } else {
                        prev_avail = avail;
                    }
                }
                CHECK(ch.client_count() == 0);
                CHECK(stalls_observed >= 1 && stalls_observed <= 20);

                // Drain buffered data and verify clean EOF from eviction
                char buf[4096];
                ssize_t n = 0;
                while ((n = ::recv(sp[1], buf, sizeof(buf), 0)) > 0) {
                }
                CHECK(n == 0);
                ::close(sp[1]);
            }

            // (a4) Direct socketpair attach() delta delivery while initial snapshot send is paused
            {
                int sp[2]{-1, -1};
                int sndbuf = 0;
                make_constrained_pair(sp, sndbuf);
                std::atomic<bool> running{true};
                SseChannel ch;
                ch.reset(std::string(R"({"init":")") + std::string(128 * 1024, 'I') + "\"}");

                std::atomic<bool> attach_ok{false};
                std::thread attacher([&]() {
                    attach_ok.store(ch.attach(sp[0], "http://localhost:8787", -1, running));
                });

                int avail = 0;
                for (int i = 0; i < 100 && avail == 0; ++i) {
                    ::ioctl(sp[1], FIONREAD, &avail);
                    if (avail == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                CHECK(avail > 0);
                CHECK(ch.client_count() == 0);

                ch.publish(R"({"delta":"SOCKETPAIR_DELTA_OK"})");

                std::string stream;
                char buf[16384];
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
                while (std::chrono::steady_clock::now() < deadline &&
                       stream.find("\"delta\":\"SOCKETPAIR_DELTA_OK\"") == std::string::npos) {
                    const ssize_t n = ::recv(sp[1], buf, sizeof(buf), MSG_DONTWAIT);
                    if (n > 0) {
                        stream.append(buf, static_cast<size_t>(n));
                    } else {
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                }
                attacher.join();
                CHECK(attach_ok.load());
                CHECK(ch.client_count() == 1);
                CHECK(stream.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
                CHECK(stream.find("IIIIIIIIIIIIIIII") != std::string::npos);
                CHECK(stream.find("data: {\"delta\":\"SOCKETPAIR_DELTA_OK\"}\n\n") != std::string::npos);

                // (a5) Post-close_all() rejection & reset() recovery
                ch.close_all();
                CHECK(ch.client_count() == 0);
                ::close(sp[1]);

                int sp2[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp2) == 0);
                CHECK(!ch.attach(sp2[0], "", -1, running));
                CHECK(ch.client_count() == 0);
                ::close(sp2[0]);
                ::close(sp2[1]);

                // reset() re-opens the channel for fresh clients
                ch.reset(R"({"reopened":true})");
                int sp3[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp3) == 0);
                CHECK(ch.attach(sp3[0], "", -1, running));
                CHECK(ch.client_count() == 1);
                CHECK(recv_until_double_lf(sp3[1]).find("\"reopened\":true") != std::string::npos);
                ch.close_all();
                ::close(sp3[1]);
            }
        }

        // (b) Body-less HEAD error responses (400 malformed/missing/dup Host, 403 bad Host, 404, 503 --no-camera)
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19860);

            auto check_bodyless_head = [](const std::string& resp, const char* expected_status) {
                CHECK(resp.find(expected_status) != std::string::npos);
                const size_t sep = resp.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == resp.size());
            };

            check_bodyless_head(
                raw_http_request(port, "HEAD /health HTTP/1.1\r\nHost: 127.0.0.1\r\nBad : header\r\n\r\n"),
                "400 Bad Request");
            check_bodyless_head(
                raw_http_request(port, "HEAD /health HTTP/1.1\r\nConnection: close\r\n\r\n"),
                "400 Bad Request");
            check_bodyless_head(
                raw_http_request(port, "HEAD /health HTTP/1.1\r\nHost: 127.0.0.1\r\nHost: localhost\r\n"
                                       "Connection: close\r\n\r\n"),
                "400 Bad Request");
            check_bodyless_head(
                raw_http_request(port, "HEAD /health HTTP/1.1\r\nHost: evil.example\r\nConnection: close\r\n\r\n"),
                "403 Forbidden");
            check_bodyless_head(
                http_request(port, "HEAD", "/no-such-route"),
                "404 Not Found");
            srv.stop();

            ObsServer nocam_srv;
            ServerConfig ncfg;
            ncfg.camera_enabled = false;
            ncfg.emotion_enabled = true;
            const int nocam_port = start_test_server(nocam_srv, ncfg, 19880);
            check_bodyless_head(http_request(nocam_port, "HEAD", "/snapshot.jpg"), "503 Service Unavailable");
            nocam_srv.stop();
        }

        // (c) Preserved route aliases (.html pages, live /camera.mjpg, live /api/state)
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.auto_frame_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19900);

            struct HtmlAlias {
                const char* path;
                const char* marker;
            };
            const HtmlAlias aliases[] = {
                {"/emotion.html", "OBS Face Emotion Overlay"},
                {"/index.html", "OBS Face Emotion Overlay"},
                {"/camera.html", "OBS Auto-Framed Camera"},
                {"/reactions.html", "OBS Gesture Reactions"},
                {"/mask.html", "/api/framing/events"},
            };
            for (const auto& a : aliases) {
                const std::string g = http_request(port, "GET", a.path);
                CHECK(g.find("200 OK") != std::string::npos);
                CHECK(g.find("text/html") != std::string::npos);
                CHECK(g.find(a.marker) != std::string::npos);
                CHECK(g.find("beforeunload") == std::string::npos);
                if (std::string(a.path) == "/camera.html") {
                    CHECK(g.find("/api/emotion/events") == std::string::npos);
                }
                const std::string h = http_request(port, "HEAD", a.path);
                CHECK(h.find("200 OK") != std::string::npos);
                const size_t sep = h.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == h.size());
            }

            // Live /api/state alias reflects published EmotionState with CORP
            EmotionState emo{};
            emo.enabled = true;
            emo.visible = true;
            emo.emotion = "Surprise";
            emo.emoji = "😲";
            emo.confidence = 0.94f;
            srv.publish_emotion(emo);
            const std::string live_state = http_request(port, "GET", "/api/state");
            CHECK(live_state.find("200 OK") != std::string::npos);
            CHECK(live_state.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(live_state.find("\"emotion\":\"Surprise\"") != std::string::npos);

            // Live /camera.mjpg alias streams multipart JPEG frames with CORP
            int mfd = connect_local(port);
            CHECK(mfd >= 0);
            const std::string mreq = "GET /camera.mjpg HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            CHECK(::send(mfd, mreq.data(), mreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(mreq.size()));
            for (int i = 0; i < 40 && srv.video_client_count() == 0; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(srv.video_client_count() == 1);
            const std::vector<uint8_t> mjpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x55, 0xFF, 0xD9};
            srv.publish_video(mjpg);
            const std::string expected_part =
                "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: 9\r\n\r\n" +
                std::string(reinterpret_cast<const char*>(mjpg.data()), mjpg.size()) + "\r\n";
            std::string mrecv;
            char mbuf[1024];
            for (int i = 0; i < 16 && mrecv.find(expected_part) == std::string::npos; ++i) {
                const ssize_t n = ::recv(mfd, mbuf, sizeof(mbuf), 0);
                if (n <= 0) break;
                mrecv.append(mbuf, static_cast<size_t>(n));
            }
            CHECK(mrecv.find("200 OK") != std::string::npos);
            CHECK(mrecv.find("multipart/x-mixed-replace; boundary=frame") != std::string::npos);
            CHECK(mrecv.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(mrecv.find(expected_part) != std::string::npos);
            ::close(mfd);
            srv.stop();
        }

        // (d) Explicit EADDRINUSE start() failure verifying false return, preserved existing --out-svg file, and clean stop()
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_eaddrinuse_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            const std::string existing_svg = base_dir + "/existing.svg";
            const std::string sentinel = R"(<svg id="preserved">EXISTING_CONTENT</svg>)";
            {
                std::ofstream ofs(existing_svg, std::ios::binary | std::ios::trunc);
                ofs << sentinel;
            }

            ObsServer blocker;
            ServerConfig bcfg;
            const int occupied_port = start_test_server(blocker, bcfg, 19930);

            ObsServer srv;
            ServerConfig ecfg;
            ecfg.host = "127.0.0.1";
            ecfg.port = occupied_port;
            ecfg.emotion_enabled = true;
            ecfg.out_svg_path = existing_svg;
            std::string err;
            CHECK(!srv.start(ecfg, err));
            CHECK(!err.empty() && err.find("bind(") != std::string::npos);
            CHECK(read_file_all(existing_svg) == sentinel);
            srv.stop();
            CHECK(read_file_all(existing_svg) == sentinel);

            blocker.stop();
            std::error_code ec;
            std::filesystem::remove_all(base_dir, ec);
        }

        // (e) Bounded (~200 ms) multi-producer / multi-client concurrency stress test + clean stop()
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.auto_frame_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19960);

            std::atomic<bool> stop_stress{false};
            const std::vector<uint8_t> frame_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x33, 0x44, 0xFF, 0xD9};

            std::thread prod_state([&]() {
                uint64_t seq = 0;
                while (!stop_stress.load(std::memory_order_relaxed)) {
                    EmotionState e{};
                    e.enabled = true;
                    e.visible = (seq % 2 == 0);
                    e.emotion = "Happiness";
                    e.emoji = "😄";
                    e.confidence = 0.85f;
                    e.seq = seq;
                    srv.publish_emotion(e);

                    FramingState f{};
                    f.tracking = true;
                    f.zoom = 1.0f + 0.01f * static_cast<float>(seq % 50);
                    srv.publish_framing(f);

                    ReactionState r{};
                    r.enabled = true;
                    r.active = (seq % 3 == 0);
                    r.reaction = ReactionKind::Hearts;
                    r.reaction_id = "hearts";
                    r.trigger_id = seq;
                    srv.publish_reaction(r);

                    ++seq;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            });

            std::thread prod_video([&]() {
                while (!stop_stress.load(std::memory_order_relaxed)) {
                    srv.publish_video(frame_jpg);
                    (void)srv.take_calibrate_request();
                    (void)srv.take_calibrate_reset_request();
                    (void)srv.take_framing_reset_request();
                    (void)srv.take_manual_reaction_request();
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
            });

            std::thread http_client([&]() {
                const char* get_paths[] = {"/health", "/api/status", "/api/emotion/state",
                                           "/api/framing/state", "/api/reactions/state", "/snapshot.jpg"};
                size_t idx = 0;
                while (!stop_stress.load(std::memory_order_relaxed)) {
                    const std::string resp = http_request(port, "GET", get_paths[idx % 6]);
                    CHECK(resp.find("200 OK") != std::string::npos ||
                          resp.find("503 Service Unavailable") != std::string::npos);
                    if (idx % 3 == 0) {
                        const std::string pr = http_request(port, "POST", "/api/framing/reset");
                        CHECK(pr.find("200 OK") != std::string::npos);
                    }
                    ++idx;
                }
            });

            std::thread stream_client([&]() {
                const char* sse_paths[] = {"/api/emotion/events", "/api/framing/events", "/api/reactions/events"};
                size_t idx = 0;
                while (!stop_stress.load(std::memory_order_relaxed)) {
                    int sfd = connect_local(port, 1);
                    if (sfd >= 0) {
                        const std::string req =
                            std::string("GET ") + sse_paths[idx % 3] + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                        if (::send(sfd, req.data(), req.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(req.size())) {
                            char buf[1024];
                            (void)::recv(sfd, buf, sizeof(buf), 0);
                        }
                        ::close(sfd);
                    }
                    int vfd = connect_local(port, 1);
                    if (vfd >= 0) {
                        const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                        if (::send(vfd, vreq.data(), vreq.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(vreq.size())) {
                            char buf[1024];
                            (void)::recv(vfd, buf, sizeof(buf), 0);
                        }
                        ::close(vfd);
                    }
                    ++idx;
                }
            });

            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            stop_stress.store(true, std::memory_order_relaxed);
            http_client.join();
            stream_client.join();
            prod_state.join();
            prod_video.join();

            const auto s0 = std::chrono::steady_clock::now();
            srv.stop();
            const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - s0)
                                     .count();
            CHECK(stop_ms < 1000);
            CHECK(srv.video_client_count() == 0);
            CHECK(srv.sse_client_count() == 0);
        }
    }

    // 13. Batch B5 regressions:
    //     (a) Deterministic socketpair + eventfd unit tests for all 5 socket_io functions
    //     (b) Deterministic socketpair unit tests for MjpegChannel
    //     (c) Cross-site loopback-Origin ACAO omission on 405/404/open routes & CORP on protected GET 405s
    //     (d) Live-server EADDRINUSE preservation when rebinding to a busy different port (+ free & same-port rebind)
    //     (e) Body-less HEAD 431, mid-header EOF 400, HEAD * HTTP/1.1 400, and 500ms first-byte idle timeout
    {
        // (a) Deterministic socketpair + eventfd tests for all 5 socket_io functions
        {
            // (a1) Negative FD & nullptr guards
            std::atomic<bool> running{true};
            const SendContext ok_ctx{-1, running, std::chrono::steady_clock::now() + std::chrono::seconds(1)};
            CHECK(peer_disconnected(-1));
            CHECK(!send_iov_all_until(-1, nullptr, 0, ok_ctx));
            CHECK(!send_iov_all_until(-1, nullptr, 1, ok_ctx));
            CHECK(!send_all_until(-1, "", ok_ctx));
            CHECK(!send_all_until(-1, "abc", ok_ctx));
            CHECK(!send_all_cancellable(-1, "abc", -1, running));
            graceful_close_http_socket(-1, running);

            int sp[2]{-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            CHECK(!send_iov_all_until(sp[0], nullptr, 1, ok_ctx));
            CHECK(send_iov_all_until(sp[0], nullptr, 0, ok_ctx));
            CHECK(send_all_until(sp[0], "", ok_ctx));
            ::close(sp[0]);
            ::close(sp[1]);

            // (a2) Multi-iovec partial writes + leading/middle/trailing zero-length iovecs
            {
                int pair[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
                int small_buf = 4096;
                ::setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf));
                ::setsockopt(pair[1], SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));

                std::string p1(24 * 1024, 'A');
                std::string p2(24 * 1024, 'B');
                std::string p3(16 * 1024, 'C');
                const std::string expected = p1 + p2 + p3;

                std::string got;
                got.reserve(expected.size());
                std::thread reader([&]() {
                    char buf[2048];
                    while (got.size() < expected.size()) {
                        const ssize_t n = ::recv(pair[1], buf, sizeof(buf), 0);
                        if (n <= 0) break;
                        got.append(buf, static_cast<size_t>(n));
                    }
                });

                iovec iovs[6]{
                    {nullptr, 0},
                    {p1.data(), p1.size()},
                    {nullptr, 0},
                    {p2.data(), p2.size()},
                    {p3.data(), p3.size()},
                    {nullptr, 0},
                };
                // Also exercises rem_ms clamping with a huge deadline (> INT_MAX ms)
                const SendContext huge_ctx{
                    -1, running, std::chrono::steady_clock::now() + std::chrono::hours(24LL * 365 * 100)};
                CHECK(send_iov_all_until(pair[0], iovs, 6, huge_ctx));
                ::shutdown(pair[0], SHUT_WR);
                reader.join();
                CHECK(got == expected);
                ::close(pair[0]);
                ::close(pair[1]);
            }

            // (a3) wake_fd cancellation (eventfd POLLIN), wake_fd error (POLLNVAL), vs deadline expiry
            {
                int pair[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
                int small_buf = 4096;
                ::setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf));
                ::setsockopt(pair[1], SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));

                // Fill socket buffer until EAGAIN
                const std::string fill_chunk(4096, 'F');
                while (::send(pair[0], fill_chunk.data(), fill_chunk.size(), MSG_NOSIGNAL | MSG_DONTWAIT) > 0) {
                }

                // Eventfd wake_fd cancellation must abort promptly (far before 5s timeout)
                int efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
                CHECK(efd >= 0);
                std::thread waker([&]() {
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    const uint64_t one = 1;
                    CHECK(::write(efd, &one, sizeof(one)) == static_cast<ssize_t>(sizeof(one)));
                });
                const auto t0 = std::chrono::steady_clock::now();
                CHECK(!send_all_cancellable(pair[0], "blocked", efd, running, std::chrono::milliseconds(5000)));
                const auto cancel_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - t0)
                                           .count();
                waker.join();
                CHECK(cancel_ms < 500);

                // Closed wake_fd triggers POLLNVAL -> must fail closed immediately without spinning
                const int invalid_wake_fd = efd;
                ::close(efd);
                const auto t_nval = std::chrono::steady_clock::now();
                CHECK(!send_all_cancellable(pair[0], "blocked", invalid_wake_fd, running,
                                            std::chrono::milliseconds(5000)));
                const auto nval_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - t_nval)
                                         .count();
                CHECK(nval_ms < 250);

                // Deadline expiry with unsignaled wake_fd -> fails after ~60ms
                int efd2 = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
                CHECK(efd2 >= 0);
                const auto t_exp = std::chrono::steady_clock::now();
                CHECK(!send_all_cancellable(pair[0], "blocked", efd2, running, std::chrono::milliseconds(60)));
                const auto exp_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - t_exp)
                                        .count();
                CHECK(exp_ms >= 45 && exp_ms < 500);
                ::close(efd2);
                ::close(pair[0]);
                ::close(pair[1]);
            }

            // (a4) peer_disconnected(): MSG_PEEK non-destructive unread data vs SHUT_WR vs close
            {
                int pair[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
                CHECK(!peer_disconnected(pair[0]));

                const char msg[] = "peek-safe";
                CHECK(::send(pair[1], msg, sizeof(msg) - 1, MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(sizeof(msg) - 1));
                CHECK(!peer_disconnected(pair[0]));

                // Verify MSG_PEEK did not consume any unread bytes
                char verify[32]{};
                const ssize_t rn = ::recv(pair[0], verify, sizeof(verify), MSG_DONTWAIT);
                CHECK(rn == static_cast<ssize_t>(sizeof(msg) - 1));
                CHECK(std::string_view(verify, static_cast<size_t>(rn)) == "peek-safe");

                // Peer SHUT_WR -> peer_disconnected returns true
                CHECK(::shutdown(pair[1], SHUT_WR) == 0);
                CHECK(peer_disconnected(pair[0]));
                ::close(pair[0]);
                ::close(pair[1]);
            }

            // (a5) graceful_close_http_socket(): SHUT_WR EOF + 16 KiB drain cap + running=false no-op
            {
                int pair[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
                int big_buf = 64 * 1024;
                ::setsockopt(pair[0], SOL_SOCKET, SO_RCVBUF, &big_buf, sizeof(big_buf));
                ::setsockopt(pair[1], SOL_SOCKET, SO_SNDBUF, &big_buf, sizeof(big_buf));

                // running=false must be a safe no-op (does not SHUT_WR or drain)
                std::atomic<bool> stopped{false};
                const std::string payload(24 * 1024, 'D');
                CHECK(::send(pair[1], payload.data(), payload.size(), MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(payload.size()));
                graceful_close_http_socket(pair[0], stopped);
                int avail_before = 0;
                ::ioctl(pair[0], FIONREAD, &avail_before);
                CHECK(avail_before == 24 * 1024);

                // running=true signals SHUT_WR to peer and drains at most 16 KiB
                graceful_close_http_socket(pair[0], running);
                char eof_buf = 0;
                CHECK(::recv(pair[1], &eof_buf, 1, MSG_DONTWAIT) == 0);

                int avail_after = 0;
                ::ioctl(pair[0], FIONREAD, &avail_after);
                CHECK(avail_after == 8 * 1024);
                ::close(pair[0]);
                ::close(pair[1]);
            }
        }

        // (b) Deterministic socketpair unit tests for MjpegChannel
        {
            // (b1) Scatter-gather framing, loopback ACAO vs empty origin, and idle-frame reclamation on disconnect
            {
                MjpegChannel ch;
                ch.reset();
                CHECK(!ch.wants_frame());
                CHECK(ch.client_count() == 0);
                CHECK(ch.attach_stream(-1, "") == MjpegChannel::AttachResult::Failed);

                int sp[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
                timeval tv{1, 0};
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

                CHECK(ch.attach_stream(sp[0], "http://localhost:8787") == MjpegChannel::AttachResult::Attached);
                CHECK(ch.client_count() == 1);
                CHECK(ch.wants_frame());

                // Read HTTP response headers
                std::string stream_data;
                char buf[2048];
                while (stream_data.find("\r\n\r\n") == std::string::npos) {
                    const ssize_t n = ::recv(sp[1], buf, sizeof(buf), 0);
                    CHECK(n > 0);
                    stream_data.append(buf, static_cast<size_t>(n));
                }
                CHECK(stream_data.find("200 OK") != std::string::npos);
                CHECK(stream_data.find("multipart/x-mixed-replace; boundary=frame") != std::string::npos);
                CHECK(stream_data.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(stream_data.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);

                // Publish two frames and verify exact scatter-gather multipart framing
                const std::vector<uint8_t> jpg1 = {0xFF, 0xD8, 0x11, 0x22, 0xFF, 0xD9};
                const std::vector<uint8_t> jpg2 = {0xFF, 0xD8, 0x33, 0x44, 0x55, 0xFF, 0xD9};
                const std::string exp1 =
                    "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: 6\r\n\r\n" +
                    std::string(reinterpret_cast<const char*>(jpg1.data()), jpg1.size()) + "\r\n";
                const std::string exp2 =
                    "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: 7\r\n\r\n" +
                    std::string(reinterpret_cast<const char*>(jpg2.data()), jpg2.size()) + "\r\n";

                ch.publish(jpg1);
                for (int i = 0; i < 32 && stream_data.find(exp1) == std::string::npos; ++i) {
                    const ssize_t n = ::recv(sp[1], buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    stream_data.append(buf, static_cast<size_t>(n));
                }
                CHECK(stream_data.find(exp1) != std::string::npos);

                ch.publish(jpg2);
                for (int i = 0; i < 32 && stream_data.find(exp2) == std::string::npos; ++i) {
                    const ssize_t n = ::recv(sp[1], buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    stream_data.append(buf, static_cast<size_t>(n));
                }
                CHECK(stream_data.find(exp2) != std::string::npos);

                // Disconnect last client -> ScopeExit reclaims idle frame immediately
                ::close(sp[1]);
                for (int i = 0; i < 40 && ch.client_count() > 0; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
                CHECK(ch.client_count() == 0);
                ch.reap_finished();
                CHECK(!ch.wants_frame());
                // Even though jpg2 was published <500ms ago, last-client disconnect cleared latest_jpeg_
                CHECK(ch.wait_snapshot(std::chrono::milliseconds(40)) == nullptr);
                ch.close_all();
            }

            // (b2) Stalled-peer wake_fd cancellation
            {
                MjpegChannel ch;
                ch.reset();
                int sp[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
                int small_buf = 4096;
                ::setsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf));
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));

                int efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
                CHECK(efd >= 0);

                CHECK(ch.attach_stream(sp[0], "", efd) == MjpegChannel::AttachResult::Attached);
                CHECK(ch.client_count() == 1);

                // Publish oversized frame without reading from sp[1] -> client_loop blocks in send_iov_all_until
                std::vector<uint8_t> big_jpg(256 * 1024, 0xAB);
                ch.publish(big_jpg);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                CHECK(ch.client_count() == 1);

                // Signal wake_fd -> stalled client exits immediately (far below 2000ms timeout)
                const auto t0 = std::chrono::steady_clock::now();
                const uint64_t one = 1;
                CHECK(::write(efd, &one, sizeof(one)) == static_cast<ssize_t>(sizeof(one)));
                for (int i = 0; i < 50 && ch.client_count() > 0; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - t0)
                                       .count();
                CHECK(ch.client_count() == 0);
                CHECK(dt_ms < 500);
                ch.reap_finished();
                ch.close_all();
                ::close(efd);
                ::close(sp[1]);
            }

            // (b3) Snapshot freshness, concurrent sibling waiter races, idle-frame reclamation,
            //      client cap (12), and close_all() / reset() lifecycle
            {
                MjpegChannel ch;
                ch.reset();

                // Idle publish -> first wait_snapshot() reuses fresh frame & clears it, second times out
                const std::vector<uint8_t> f_idle = {0xFF, 0xD8, 0x01, 0xFF, 0xD9};
                ch.publish(f_idle);
                auto s1 = ch.wait_snapshot(std::chrono::milliseconds(50));
                CHECK(s1 != nullptr && *s1 == f_idle);
                CHECK(ch.wait_snapshot(std::chrono::milliseconds(40)) == nullptr);

                // Idle publish -> stale after >500ms -> reap_finished() reclaims it
                ch.publish(f_idle);
                std::this_thread::sleep_for(std::chrono::milliseconds(530));
                ch.reap_finished();
                CHECK(ch.wait_snapshot(std::chrono::milliseconds(40)) == nullptr);

                // Concurrent sibling waiters race on a single publish
                std::shared_ptr<const std::vector<uint8_t>> w1;
                std::shared_ptr<const std::vector<uint8_t>> w2;
                std::atomic<int> entered{0};
                std::thread t1([&]() {
                    entered.fetch_add(1, std::memory_order_release);
                    w1 = ch.wait_snapshot(std::chrono::milliseconds(500));
                });
                std::thread t2([&]() {
                    entered.fetch_add(1, std::memory_order_release);
                    w2 = ch.wait_snapshot(std::chrono::milliseconds(500));
                });
                for (int i = 0; i < 40 && (entered.load(std::memory_order_acquire) < 2 || !ch.wants_frame()); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                CHECK(ch.wants_frame());
                const std::vector<uint8_t> f_race = {0xFF, 0xD8, 0x77, 0x88, 0xFF, 0xD9};
                ch.publish(f_race);
                t1.join();
                t2.join();
                CHECK(w1 != nullptr && *w1 == f_race);
                CHECK(w2 != nullptr && *w2 == f_race);
                CHECK(!ch.wants_frame());

                // close_all() immediately unblocks an in-flight wait_snapshot() and rejects attach_stream()
                std::shared_ptr<const std::vector<uint8_t>> w_closed;
                const auto tc0 = std::chrono::steady_clock::now();
                std::thread t_wait([&]() { w_closed = ch.wait_snapshot(std::chrono::milliseconds(2000)); });
                for (int i = 0; i < 40 && !ch.wants_frame(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                ch.close_all();
                t_wait.join();
                const auto close_wake_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now() - tc0)
                                               .count();
                CHECK(w_closed == nullptr);
                CHECK(close_wake_ms < 500);

                int sp_rej[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp_rej) == 0);
                CHECK(ch.attach_stream(sp_rej[0], "") == MjpegChannel::AttachResult::Closed);
                ::close(sp_rej[0]);
                ::close(sp_rej[1]);

                // reset() reopens and enforces 12-client cap
                ch.reset();
                std::vector<int> peer_fds;
                peer_fds.reserve(12);
                for (int i = 0; i < 12; ++i) {
                    int p[2]{-1, -1};
                    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0);
                    CHECK(ch.attach_stream(p[0], "") == MjpegChannel::AttachResult::Attached);
                    peer_fds.push_back(p[1]);
                }
                CHECK(ch.client_count() == 12);
                int extra[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, extra) == 0);
                CHECK(ch.attach_stream(extra[0], "") == MjpegChannel::AttachResult::TooManyClients);
                ::close(extra[0]);
                ::close(extra[1]);

                ch.close_all();
                CHECK(ch.client_count() == 0);
                for (int pfd : peer_fds) ::close(pfd);
            }
        }

        // (c) Cross-site loopback-Origin ACAO omission on 405/404/open routes & CORP on protected GET 405s
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.auto_frame_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 19980);

            const std::string xsite_hdr = "Origin: http://localhost:8787\r\nSec-Fetch-Site: cross-site\r\n";
            const std::string same_hdr = "Origin: http://localhost:8787\r\nSec-Fetch-Site: same-origin\r\n";

            // Open GET routes + pages + emoji: cross-site loopback Origin MUST omit ACAO, same-origin MUST reflect
            for (const char* open_path : {"/health", "/api/status", "/", "/camera", "/emotion",
                                          "/reactions", "/mask", "/emoji/Happiness.svg"}) {
                const std::string rx = http_request(port, "GET", open_path, xsite_hdr);
                CHECK(rx.find("200 OK") != std::string::npos);
                CHECK(rx.find("Access-Control-Allow-Origin:") == std::string::npos);

                const std::string rs = http_request(port, "GET", open_path, same_hdr);
                CHECK(rs.find("200 OK") != std::string::npos);
                CHECK(rs.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);

                // 405 on open routes also omits ACAO under cross-site
                const std::string r405x = http_request(port, "POST", open_path, xsite_hdr);
                CHECK(r405x.find("405 Method Not Allowed") != std::string::npos);
                CHECK(r405x.find("Access-Control-Allow-Origin:") == std::string::npos);
                CHECK(r405x.find("Cross-Origin-Resource-Policy:") == std::string::npos);
            }

            // 404 omits ACAO under cross-site, reflects under same-origin
            {
                const std::string r404x = http_request(port, "GET", "/does-not-exist", xsite_hdr);
                CHECK(r404x.find("404 Not Found") != std::string::npos);
                CHECK(r404x.find("Access-Control-Allow-Origin:") == std::string::npos);

                const std::string r404s = http_request(port, "GET", "/does-not-exist", same_hdr);
                CHECK(r404s.find("404 Not Found") != std::string::npos);
                CHECK(r404s.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
            }

            // All CORP-protected GET routes MUST emit CORP on 405 and omit ACAO under cross-site
            for (const char* prot_get : {"/video", "/stream", "/camera.mjpg", "/snapshot.jpg",
                                         "/api/emotion/events", "/api/framing/events",
                                         "/api/reactions/events", "/events",
                                         "/api/emotion/state", "/api/framing/state",
                                         "/api/reactions/state", "/api/state"}) {
                const std::string r405x = http_request(port, "POST", prot_get, xsite_hdr);
                CHECK(r405x.find("405 Method Not Allowed") != std::string::npos);
                CHECK(r405x.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(r405x.find("Access-Control-Allow-Origin:") == std::string::npos);

                const std::string r405s = http_request(port, "POST", prot_get, same_hdr);
                CHECK(r405s.find("405 Method Not Allowed") != std::string::npos);
                CHECK(r405s.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                CHECK(r405s.find("Access-Control-Allow-Origin: http://localhost:8787\r\n") != std::string::npos);
            }
            srv.stop();
        }

        // (d) Live-server EADDRINUSE preservation when rebinding to a busy different port,
        //     plus successful rebind to a free different port and exact same-port restart
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_rebind_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            const std::string live_svg = base_dir + "/live.svg";
            const std::string failed_svg = base_dir + "/failed.svg";

            ObsServer blocker;
            ServerConfig bcfg;
            const int busy_port = start_test_server(blocker, bcfg, 20010);

            ObsServer srv;
            ServerConfig live_cfg;
            live_cfg.emotion_enabled = true;
            live_cfg.out_svg_path = live_svg;
            const int live_port = start_test_server(srv, live_cfg, busy_port + 2);
            CHECK(std::filesystem::exists(live_svg));
            CHECK(http_request(live_port, "GET", "/health").find("200 OK") != std::string::npos);

            // Rebinding a running server to an occupied DIFFERENT port must fail and keep live_port serving!
            ServerConfig busy_rebind = live_cfg;
            busy_rebind.port = busy_port;
            busy_rebind.out_svg_path = failed_svg;
            std::string err;
            CHECK(!srv.start(busy_rebind, err));
            CHECK(err.find("bind(") != std::string::npos);
            CHECK(srv.base_url() == "http://127.0.0.1:" + std::to_string(live_port) + "/");
            CHECK(!std::filesystem::exists(failed_svg));
            CHECK(http_request(live_port, "GET", "/health").find("200 OK") != std::string::npos);

            // Rebinding to a DIFFERENT free port succeeds and cleanly transitions
            ServerConfig new_cfg = live_cfg;
            const int new_port = start_test_server(srv, new_cfg, live_port + 2);
            CHECK(new_port != live_port);
            CHECK(http_request(new_port, "GET", "/health").find("200 OK") != std::string::npos);

            // Restarting on the EXACT same running (host, port) succeeds cleanly
            new_cfg.port = new_port;
            CHECK(srv.start(new_cfg, err));
            CHECK(http_request(new_port, "GET", "/health").find("200 OK") != std::string::npos);

            srv.stop();
            blocker.stop();
            std::error_code ec;
            std::filesystem::remove_all(base_dir, ec);
        }

        // (e) Body-less HEAD 431, mid-header EOF 400, HEAD * HTTP/1.1 400, and 500ms first-byte idle timeout
        {
            ObsServer srv;
            ServerConfig scfg;
            const int port = start_test_server(srv, scfg, 20040);

            auto check_zero_body_head = [](const std::string& resp, const char* expected_status) {
                CHECK(resp.find(expected_status) != std::string::npos);
                const size_t sep = resp.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == resp.size());
            };

            // HEAD 431 (>8192 bytes) -> zero body
            std::string huge_head = "HEAD /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Pad: ";
            huge_head.append(9000, 'h');
            huge_head += "\r\n\r\n";
            check_zero_body_head(raw_http_request(port, huge_head), "431 Request Header Fields Too Large");

            // HEAD mid-header EOF -> 400 with zero body
            check_zero_body_head(
                raw_http_request(port, "HEAD /health HTTP/1.1\r\nHost: 127.0.0.1", true),
                "400 Bad Request");

            // HEAD * HTTP/1.1 -> 400 with zero body
            check_zero_body_head(
                raw_http_request(port, "HEAD * HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"),
                "400 Bad Request");

            // Non-HEAD prefix ("HEADS") still returns normal 400 body
            const std::string heads_bad =
                raw_http_request(port, "HEADS * HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            CHECK(heads_bad.find("400 Bad Request") != std::string::npos);
            CHECK(heads_bad.find("\r\n\r\nBad Request") != std::string::npos);

            // 500ms first-byte idle timeout closes idle socket promptly (<1200ms)
            {
                int idle_fd = connect_local(port);
                CHECK(idle_fd >= 0);
                const auto t0 = std::chrono::steady_clock::now();
                char b = 0;
                const ssize_t n = ::recv(idle_fd, &b, 1, 0);
                const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - t0)
                                         .count();
                CHECK(n == 0);
                CHECK(idle_ms >= 400 && idle_ms < 1200);
                ::close(idle_fd);
            }

            // Once first bytes arrive, total 2000ms deadline applies (>500ms pause between chunks succeeds)
            {
                int slow_fd = connect_local(port);
                CHECK(slow_fd >= 0);
                const char part1[] = "GET /hea";
                const char part2[] = "lth HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                CHECK(::send(slow_fd, part1, sizeof(part1) - 1, MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(sizeof(part1) - 1));
                std::this_thread::sleep_for(std::chrono::milliseconds(650));
                CHECK(::send(slow_fd, part2, sizeof(part2) - 1, MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(sizeof(part2) - 1));
                std::string resp;
                char buf[1024];
                while (true) {
                    const ssize_t n = ::recv(slow_fd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    resp.append(buf, static_cast<size_t>(n));
                }
                ::close(slow_fd);
                CHECK(resp.find("200 OK") != std::string::npos);
            }

            srv.stop();
        }
    }

    // 14. Batch B05 (Iteration 7) regressions:
    //     (a) Live 127.0.0.1:P <-> 0.0.0.0:P wildcard rebind + ephemeral-probe EADDRNOTAVAIL preservation
    //     (b) Socketpair SseChannel::attach() delta-delivery failure at cap 32 with zero healthy-slot eviction
    //     (c) Socketpair SseChannel::prune_disconnected() evicting a stalled pending-buffer client after kMaxSseStalls
    //     (d) 2000ms total-header slow-loris timeout closing incomplete header without blocking /health
    //     (e) HTTP/1.0 missing-Host + non-loopback Origin on a 0.0.0.0 server returning 403 Forbidden
    //     (f) Body-less HEAD 405 responses with Allow: POST and CORP across all 4 POST /api/* endpoints
    {
        // (a) Live 127.0.0.1:P <-> 0.0.0.0:P rebind + non-loopback EADDRNOTAVAIL probe preservation
        {
            ObsServer srv;
            ServerConfig cfg;
            cfg.host = "127.0.0.1";
            cfg.emotion_enabled = true;
            cfg.camera_enabled = true;
            cfg.reactions_enabled = true;
            const int port = start_test_server(srv, cfg, 20100);
            CHECK(srv.base_url() == "http://127.0.0.1:" + std::to_string(port) + "/");
            CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);

            // Live rebind 127.0.0.1:P -> 0.0.0.0:P on the same port succeeds without EADDRINUSE
            std::string err;
            cfg.host = "0.0.0.0";
            cfg.port = port;
            CHECK(srv.start(cfg, err));
            CHECK(srv.base_url() == "http://0.0.0.0:" + std::to_string(port) + "/");
            CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 192.168.1.50:" + std::to_string(port) +
                                             "\r\nConnection: close\r\n\r\n")
                      .find("200 OK") != std::string::npos);

            // Rebinding live 0.0.0.0:P -> unassignable non-loopback IP fails on ephemeral port-0 probe
            // without tearing down the running 0.0.0.0:P server
            ServerConfig bad_ip_cfg = cfg;
            bad_ip_cfg.host = "192.0.2.1";
            err.clear();
            CHECK(!srv.start(bad_ip_cfg, err));
            CHECK(err.find("bind(192.0.2.1:" + std::to_string(port) + ") failed:") != std::string::npos);
            CHECK(srv.base_url() == "http://0.0.0.0:" + std::to_string(port) + "/");
            CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 192.168.1.50:" + std::to_string(port) +
                                             "\r\nConnection: close\r\n\r\n")
                      .find("200 OK") != std::string::npos);

            // Live rebind 0.0.0.0:P -> 127.0.0.1:P on the same port succeeds and restores loopback Host policy
            cfg.host = "127.0.0.1";
            err.clear();
            CHECK(srv.start(cfg, err));
            CHECK(srv.base_url() == "http://127.0.0.1:" + std::to_string(port) + "/");
            CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);
            CHECK(raw_http_request(port, "GET /health HTTP/1.1\r\nHost: 192.168.1.50:" + std::to_string(port) +
                                             "\r\nConnection: close\r\n\r\n")
                      .find("403 Forbidden") != std::string::npos);

            srv.stop();
        }

        // (b) Socketpair SseChannel::attach() delta-delivery failure at cap 32 -> zero healthy-slot eviction
        {
            auto drain_nonblock = [](int fd) {
                char buf[16384];
                while (::recv(fd, buf, sizeof(buf), MSG_DONTWAIT) > 0) {
                }
            };

            std::atomic<bool> running{true};
            SseChannel ch;
            ch.reset(R"({"init":0})");

            std::vector<int> healthy_peers;
            healthy_peers.reserve(32);
            for (int i = 0; i < 32; ++i) {
                int sp[2]{-1, -1};
                CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
                int large_buf = 512 * 1024;
                ::setsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &large_buf, sizeof(large_buf));
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVBUF, &large_buf, sizeof(large_buf));
                timeval tv{1, 0};
                ::setsockopt(sp[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                CHECK(ch.attach(sp[0], "", -1, running));
                CHECK(recv_until_double_lf(sp[1]).find("\"init\":0") != std::string::npos);
                healthy_peers.push_back(sp[1]);
            }
            CHECK(ch.client_count() == 32);

            // Prepare a constrained 33rd socketpair so attach()'s initial send pauses mid-flight
            int sp33[2]{-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp33) == 0);
            int tiny_buf = 4096;
            ::setsockopt(sp33[0], SOL_SOCKET, SO_SNDBUF, &tiny_buf, sizeof(tiny_buf));
            ::setsockopt(sp33[1], SOL_SOCKET, SO_RCVBUF, &tiny_buf, sizeof(tiny_buf));

            // Publish a 24 KiB initial state (> tiny_buf, << healthy large_buf) and drain healthy peers
            ch.publish(std::string(R"({"init":")") + std::string(24 * 1024, 'I') + "\"}");
            CHECK(ch.client_count() == 32);
            for (int pfd : healthy_peers) {
                drain_nonblock(pfd);
            }

            std::atomic<bool> attach_ok{true};
            std::thread attacher([&]() {
                attach_ok.store(ch.attach(sp33[0], "", -1, running));
            });

            int avail = 0;
            for (int i = 0; i < 100 && avail == 0; ++i) {
                ::ioctl(sp33[1], FIONREAD, &avail);
                if (avail == 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            CHECK(avail > 0);
            CHECK(ch.client_count() == 32);

            // Mutate latest_json_ to a 200 KiB delta while attacher is paused mid-init; healthy peers absorb it cleanly
            ch.publish(std::string(R"({"delta":")") + std::string(200 * 1024, 'D') + "\"}");
            CHECK(ch.client_count() == 32);

            // Raise sp33's SO_SNDBUF to 32 KiB (64 KiB kernel cap) and read one 4 KiB chunk to wake POLLOUT:
            // remaining init finishes with >32 KiB free, so delta sends >0 bytes then hits EAGAIN with
            // rem > 64 KiB (kMaxSsePendingBytes) -> deterministic delta-delivery failure before eviction.
            int mid_buf = 32 * 1024;
            ::setsockopt(sp33[0], SOL_SOCKET, SO_SNDBUF, &mid_buf, sizeof(mid_buf));
            char wake_buf[4096];
            CHECK(::recv(sp33[1], wake_buf, sizeof(wake_buf), 0) > 0);

            attacher.join();
            CHECK(!attach_ok.load());
            ::close(sp33[0]);
            ::close(sp33[1]);

            // Zero healthy slots were evicted: all 32 receive the next broadcast
            CHECK(ch.client_count() == 32);
            for (int pfd : healthy_peers) {
                drain_nonblock(pfd);
            }
            ch.publish(R"({"verify":"ALL_32_PRESERVED"})");
            for (int pfd : healthy_peers) {
                CHECK(recv_until_double_lf(pfd).find("\"verify\":\"ALL_32_PRESERVED\"") != std::string::npos);
            }
            ch.close_all();
            for (int pfd : healthy_peers) {
                ::close(pfd);
            }
        }

        // (c) Socketpair SseChannel::prune_disconnected() evicting stalled pending-buffer client after kMaxSseStalls
        {
            int sp[2]{-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            int small_buf = 4096;
            ::setsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &small_buf, sizeof(small_buf));
            ::setsockopt(sp[1], SOL_SOCKET, SO_RCVBUF, &small_buf, sizeof(small_buf));
            int sndbuf = 4096;
            socklen_t optlen = sizeof(sndbuf);
            ::getsockopt(sp[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, &optlen);
            timeval tv{1, 0};
            ::setsockopt(sp[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            std::atomic<bool> running{true};
            SseChannel ch;
            ch.reset(R"({"p":0})");
            CHECK(ch.attach(sp[0], "", -1, running));
            CHECK(ch.client_count() == 1);
            CHECK(recv_until_double_lf(sp[1]).find("\"p\":0") != std::string::npos);

            // Force a partial write into Client::pending (rem <= 64 KiB, stall_count == 1) without reading sp[1]
            const size_t body_len = std::clamp<size_t>(static_cast<size_t>(sndbuf) + 4096, 8192, 48 * 1024);
            size_t total_published = 0;
            int avail = 0;
            for (int i = 0; i < 8; ++i) {
                const std::string msg =
                    std::string(R"({"i":)") + std::to_string(i) + R"(,"d":")" + std::string(body_len, 'P') + "\"}";
                total_published += msg.size() + 8;
                ch.publish(msg);
                CHECK(ch.client_count() == 1);
                avail = 0;
                ::ioctl(sp[1], FIONREAD, &avail);
                if (static_cast<size_t>(avail) < total_published) {
                    break;
                }
            }
            CHECK(static_cast<size_t>(avail) < total_published);

            // With stall_count already 1 from the initial EAGAIN, 14 prune ticks (stall_count 2..15) keep the client,
            // and the 15th prune tick (stall_count == kMaxSseStalls == 16) evicts it.
            for (int tick = 0; tick < 14; ++tick) {
                ch.prune_disconnected();
                CHECK(ch.client_count() == 1);
            }
            ch.prune_disconnected();
            CHECK(ch.client_count() == 0);

            char drain[4096];
            ssize_t n = 0;
            while ((n = ::recv(sp[1], drain, sizeof(drain), 0)) > 0) {
            }
            CHECK(n == 0);
            ::close(sp[1]);
        }

        // (d) 2000ms total-header slow-loris timeout closing incomplete header without blocking /health
        {
            ObsServer srv;
            ServerConfig scfg;
            const int port = start_test_server(srv, scfg, 20140);

            int slow_fd = connect_local(port, 4);
            CHECK(slow_fd >= 0);
            const auto t0 = std::chrono::steady_clock::now();
            const char part1[] = "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Slow: a";
            CHECK(::send(slow_fd, part1, sizeof(part1) - 1, MSG_NOSIGNAL) ==
                  static_cast<ssize_t>(sizeof(part1) - 1));

            // /health responds immediately while slow_fd holds an incomplete header
            {
                const auto h0 = std::chrono::steady_clock::now();
                CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);
                const auto h_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - h0)
                                      .count();
                CHECK(h_ms < 250);
            }

            // Sleep past the 500ms first-byte timeout and trickle 1 more byte without terminating \r\n\r\n
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            const char trickle = 'b';
            CHECK(::send(slow_fd, &trickle, 1, MSG_NOSIGNAL) == 1);
            CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);

            // Server closes slow_fd cleanly at the 2000ms total-header deadline with zero response bytes
            char buf[64];
            const ssize_t n = ::recv(slow_fd, buf, sizeof(buf), 0);
            const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now() - t0)
                                      .count();
            CHECK(n == 0);
            CHECK(total_ms >= 1850 && total_ms < 3500);
            ::close(slow_fd);

            CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);
            srv.stop();
        }

        // (e) HTTP/1.0 missing-Host + non-loopback Origin on a 0.0.0.0 server returning 403 Forbidden
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.host = "0.0.0.0";
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 20180);

            const std::string bad_origin = "Origin: http://192.168.1.50:" + std::to_string(port) + "\r\n";

            const std::string post_resp = raw_http_request(
                port, "POST /api/calibrate HTTP/1.0\r\n" + bad_origin + "\r\n");
            CHECK(post_resp.find("403 Forbidden") != std::string::npos);
            CHECK(post_resp.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            CHECK(post_resp.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(post_resp.find("Access-Control-Allow-Origin:") == std::string::npos);
            CHECK(!srv.take_calibrate_request());

            const std::string state_resp = raw_http_request(
                port, "GET /api/emotion/state HTTP/1.0\r\n" + bad_origin + "\r\n");
            CHECK(state_resp.find("403 Forbidden") != std::string::npos);
            CHECK(state_resp.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            CHECK(state_resp.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(state_resp.find("Access-Control-Allow-Origin:") == std::string::npos);

            const std::string snap_resp = raw_http_request(
                port, "GET /snapshot.jpg HTTP/1.0\r\nOrigin: http://evil.example\r\n\r\n");
            CHECK(snap_resp.find("403 Forbidden") != std::string::npos);
            CHECK(snap_resp.find(R"({"ok":false,"error":"cross_origin_forbidden"})") != std::string::npos);
            CHECK(snap_resp.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
            CHECK(snap_resp.find("Access-Control-Allow-Origin:") == std::string::npos);

            srv.stop();
        }

        // (f) Body-less HEAD 405 responses with Allow: POST and CORP across all 4 POST /api/* endpoints
        {
            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 20220);

            for (const char* post_path : {"/api/calibrate", "/api/calibrate/reset",
                                          "/api/framing/reset", "/api/reactions/trigger?name=hearts"}) {
                const std::string h405 = http_request(port, "HEAD", post_path);
                CHECK(h405.find("405 Method Not Allowed") != std::string::npos);
                CHECK(h405.find("Allow: POST\r\n") != std::string::npos);
                CHECK(h405.find("Cross-Origin-Resource-Policy: same-site\r\n") != std::string::npos);
                const size_t sep = h405.find("\r\n\r\n");
                CHECK(sep != std::string::npos && sep + 4 == h405.size());
            }
            CHECK(!srv.take_calibrate_request());
            CHECK(!srv.take_calibrate_reset_request());
            CHECK(!srv.take_framing_reset_request());
            CHECK(srv.take_manual_reaction_request() == ReactionKind::None);

            srv.stop();
        }

        // (g) Shared wait_fd_until() POLLHUP/POLLIN/POLLOUT, cancellation, and deadline semantics
        {
            std::atomic<bool> running{true};
            const auto far_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);

            // Invalid fd -> ClosedOrError
            CHECK(wait_fd_until(-1, POLLIN, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::ClosedOrError);

            // running == false -> CancelledOrTimeout
            std::atomic<bool> stopped{false};
            int sp[2]{-1, -1};
            CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{-1, stopped, far_deadline}) ==
                  PollWaitStatus::CancelledOrTimeout);

            // Already-expired deadline -> CancelledOrTimeout
            const auto past = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{-1, running, past}) ==
                  PollWaitStatus::CancelledOrTimeout);

            // Short timeout on idle fd -> CancelledOrTimeout (tolerating Retry on timer slack/EINTR)
            const auto short_deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
            PollWaitStatus timeout_status = PollWaitStatus::Retry;
            for (int tries = 0; tries < 5 && timeout_status == PollWaitStatus::Retry; ++tries) {
                timeout_status = wait_fd_until(sp[0], POLLIN, SendContext{-1, running, short_deadline});
            }
            CHECK(timeout_status == PollWaitStatus::CancelledOrTimeout);

            // wake_fd cancellation -> CancelledOrTimeout
            ScopedFd wake(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
            CHECK(wake.valid());
            const uint64_t one = 1;
            CHECK(::write(wake.get(), &one, sizeof(one)) == static_cast<ssize_t>(sizeof(one)));
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{wake.get(), running, far_deadline}) ==
                  PollWaitStatus::CancelledOrTimeout);

            // Open writable socket reports POLLOUT Ready; peer write reports POLLIN Ready
            CHECK(wait_fd_until(sp[0], POLLOUT, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::Ready);
            const char ping = 'x';
            CHECK(::send(sp[1], &ping, 1, MSG_NOSIGNAL) == 1);
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::Ready);
            char pong = 0;
            CHECK(::recv(sp[0], &pong, 1, MSG_DONTWAIT) == 1 && pong == 'x');

            // POLLHUP semantics: write buffered bytes then close peer;
            // POLLIN must return Ready so recv() drains buffered bytes before EOF,
            // while POLLOUT must treat POLLHUP as ClosedOrError.
            const char msg[] = "buffered";
            CHECK(::send(sp[1], msg, sizeof(msg) - 1, MSG_NOSIGNAL) ==
                  static_cast<ssize_t>(sizeof(msg) - 1));
            ::close(sp[1]);
            sp[1] = -1;

            CHECK(wait_fd_until(sp[0], POLLOUT, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::ClosedOrError);
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::Ready);

            char drain[32]{};
            const ssize_t n = ::recv(sp[0], drain, sizeof(drain), MSG_DONTWAIT);
            CHECK(n == static_cast<ssize_t>(sizeof(msg) - 1));
            CHECK(std::string_view(drain, static_cast<size_t>(n)) == "buffered");
            // After draining, POLLIN on closed peer still returns Ready so recv() sees EOF (0)
            CHECK(wait_fd_until(sp[0], POLLIN, SendContext{-1, running, far_deadline}) ==
                  PollWaitStatus::Ready);
            CHECK(::recv(sp[0], drain, sizeof(drain), MSG_DONTWAIT) == 0);
            ::close(sp[0]);
        }

        // (h) Centralized CORS/CORP header helpers in http_protocol.hpp
        {
            CHECK(kNoSniffHeader == "X-Content-Type-Options: nosniff\r\n");
            CHECK(kCorpSameSite == "Cross-Origin-Resource-Policy: same-site\r\n");
            CHECK(kVaryOriginHeader == "Vary: Origin\r\n");

            std::string hdr = "Vary: Origin\r\n";
            append_loopback_cors_header(hdr, "http://127.0.0.1:8787");
            CHECK(hdr == "Vary: Origin\r\nAccess-Control-Allow-Origin: http://127.0.0.1:8787\r\n");

            hdr.clear();
            append_loopback_cors_header(hdr, "http://localhost:8787");
            CHECK(hdr == "Access-Control-Allow-Origin: http://localhost:8787\r\n");

            hdr.clear();
            append_loopback_cors_header(hdr, "HTTP://LOCALHOST:8787");
            CHECK(hdr == "Access-Control-Allow-Origin: HTTP://LOCALHOST:8787\r\n");

            hdr.clear();
            append_loopback_cors_header(hdr, "http://[::1]:9000");
            CHECK(hdr == "Access-Control-Allow-Origin: http://[::1]:9000\r\n");

            hdr.clear();
            append_loopback_cors_header(hdr, "http://evil.example");
            append_loopback_cors_header(hdr, "https://localhost:8787");
            append_loopback_cors_header(hdr, "http://localhost:8787\r\nX-Inject: 1");
            append_loopback_cors_header(hdr, "http://192.168.1.10:8787");
            append_loopback_cors_header(hdr, "");
            CHECK(hdr.empty());
        }

        // (i) SvgFileWriter::write() injectable steady_clock seam for deterministic retry-backoff
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_svg_clock_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            const std::string sub_dir = base_dir + "/deferred";
            const std::string out_svg = sub_dir + "/emotion.svg";

            SvgFileWriter writer;
            writer.reset(out_svg);

            EmotionState happy{};
            happy.enabled = true;
            happy.visible = true;
            happy.emotion = "Happiness";

            const auto t0 = std::chrono::steady_clock::time_point(std::chrono::seconds(100));
            // 1st failure (fail_streak = 1)
            writer.write(happy, t0);
            CHECK(!std::filesystem::exists(out_svg));
            // 2nd failure (fail_streak = 2 -> enters 1s retry backoff)
            writer.write(happy, t0 + std::chrono::milliseconds(100));
            CHECK(!std::filesystem::exists(out_svg));

            // Make destination directory valid now, but stay inside the 1s backoff window
            std::error_code ec;
            CHECK(std::filesystem::create_directories(sub_dir, ec));
            writer.write(happy, t0 + std::chrono::milliseconds(500));
            CHECK(!std::filesystem::exists(out_svg));

            // Advance synthetic clock past 1s backoff -> atomic write succeeds deterministically
            writer.write(happy, t0 + std::chrono::milliseconds(1100));
            CHECK(std::filesystem::exists(out_svg));
            CHECK(read_file_all(out_svg).find("<svg") != std::string::npos);

            std::filesystem::remove_all(base_dir, ec);
        }

        // (j) Aligned SSE publisher lifecycle & feature guards (emotion/reactions/framing)
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_pub_guard_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            const std::string out_svg = base_dir + "/disabled.svg";

            ObsServer srv;
            ServerConfig scfg;
            scfg.camera_enabled = false;
            scfg.emotion_enabled = false;
            scfg.reactions_enabled = false;
            scfg.out_svg_path = out_svg;
            const int port = start_test_server(srv, scfg, 20260);

            // Disabled emotion publisher must return early (neither SSE state nor SVG written)
            EmotionState emo{};
            emo.enabled = true;
            emo.visible = true;
            emo.emotion = "Happiness";
            emo.confidence = 0.99f;
            srv.publish_emotion(emo);
            CHECK(!std::filesystem::exists(out_svg));
            for (const char* emo_route : {"/api/emotion/state", "/api/state"}) {
                const std::string emo_state = http_request(port, "GET", emo_route);
                CHECK(emo_state.find("\"enabled\":false") != std::string::npos);
                CHECK(emo_state.find("\"Happiness\"") == std::string::npos);
            }

            // Disabled reactions publisher must return early
            ReactionState react{};
            react.enabled = true;
            react.active = true;
            react.reaction = ReactionKind::Fireworks;
            react.reaction_id = "fireworks";
            react.trigger_id = 42;
            srv.publish_reaction(react);
            const std::string react_state = http_request(port, "GET", "/api/reactions/state");
            CHECK(react_state.find("\"enabled\":false") != std::string::npos);
            CHECK(react_state.find("\"fireworks\"") == std::string::npos);

            // Framing publisher must STILL work under --no-camera (preserves /mask motion telemetry)
            FramingState frm{};
            frm.camera_enabled = false;
            frm.auto_frame = false;
            frm.motion_energy = 0.625f;
            srv.publish_framing(frm);
            const std::string frm_state = http_request(port, "GET", "/api/framing/state");
            CHECK(frm_state.find("0.625") != std::string::npos);

            // After stop(), all publishers must return early without crashing or writing SVG
            srv.stop();
            CHECK(!srv.wants_video_frame());
            srv.publish_emotion(emo);
            srv.publish_framing(frm);
            srv.publish_reaction(react);
            srv.publish_video({0xFF, 0xD8, 0xFF, 0xD9});
            CHECK(!std::filesystem::exists(out_svg));

            std::error_code ec;
            std::filesystem::remove_all(base_dir, ec);
        }
    }

    // 15. Batch B07 (R10-02, R05-01, R10-03, R10-04):
    //     (a) Fast (<1ms), deterministic, TSan-safe direct SvgFileWriter unit tests
    //     (b) Deterministic >40-connection burst saturation: overflow drop, recovery, stop() drain, zero FD leaks
    {
        // (a) Direct SvgFileWriter unit tests using injected steady_clock timestamps
        {
            char dir_tmpl[] = "/tmp/obs_smartcam_svg_unit_XXXXXX";
            char* dir_cstr = ::mkdtemp(dir_tmpl);
            CHECK(dir_cstr != nullptr);
            const std::string base_dir(dir_cstr);
            std::error_code ec;

            EmotionState happy{};
            happy.enabled = true;
            happy.visible = true;
            happy.emotion = "Happiness";

            EmotionState surprise{};
            surprise.enabled = true;
            surprise.visible = true;
            surprise.emotion = "Surprise";

            const auto t0 = std::chrono::steady_clock::time_point(std::chrono::seconds(1000));

            // (a1) 2-failure retry backoff suppression + exact 1s post-backoff recovery
            {
                const std::string sub = base_dir + "/recover";
                const std::string out_svg = sub + "/emotion.svg";
                SvgFileWriter writer;
                writer.reset(out_svg);

                writer.write(happy, t0);                                // fail #1 (streak=1)
                writer.write(happy, t0 + std::chrono::milliseconds(50)); // fail #2 (streak=2, backoff until +1050ms)
                CHECK(!std::filesystem::exists(out_svg));

                CHECK(std::filesystem::create_directories(sub, ec));
                writer.write(happy, t0 + std::chrono::milliseconds(500));  // suppressed
                writer.write(happy, t0 + std::chrono::milliseconds(1049)); // 999ms < 1000ms -> still suppressed
                CHECK(!std::filesystem::exists(out_svg));

                writer.write(happy, t0 + std::chrono::milliseconds(1050)); // exact 1000ms boundary -> recovers!
                CHECK(std::filesystem::exists(out_svg));
                CHECK(read_file_all(out_svg) == emotion_svg("Happiness"));
                struct stat st{};
                CHECK(::lstat(out_svg.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0644);
                CHECK(!has_svg_staging_files(sub));
            }

            // (a2) Emotion-key change bypasses 2-failure retry backoff immediately
            {
                const std::string sub = base_dir + "/bypass";
                const std::string out_svg = sub + "/emotion.svg";
                SvgFileWriter writer;
                writer.reset(out_svg);

                writer.write(happy, t0);                                 // fail #1
                writer.write(happy, t0 + std::chrono::milliseconds(100)); // fail #2 -> backoff active until +1100ms
                CHECK(std::filesystem::create_directories(sub, ec));

                writer.write(happy, t0 + std::chrono::milliseconds(300)); // same key suppressed
                CHECK(!std::filesystem::exists(out_svg));

                writer.write(surprise, t0 + std::chrono::milliseconds(350)); // different key bypasses backoff!
                CHECK(std::filesystem::exists(out_svg));
                CHECK(read_file_all(out_svg) == emotion_svg("Surprise"));
                CHECK(!has_svg_staging_files(sub));
            }

            // (a3) 5s warning-interval throttle and post-recovery warning reset
            {
                const std::string sub = base_dir + "/warn_throttle";
                const std::string out_svg = sub + "/emotion.svg";
                SvgFileWriter writer;
                writer.reset(out_svg);

                std::string captured_err;
                {
                    ScopedStderrCapture cap;
                    writer.write(happy, t0);                                    // warn #1 (warn_active=true, last_warn=t0)
                    writer.write(happy, t0 + std::chrono::milliseconds(100));   // throttled (< 5s)
                    writer.write(surprise, t0 + std::chrono::milliseconds(4999)); // key change bypasses backoff, but 4999ms < 5s -> throttled
                    writer.write(happy, t0 + std::chrono::milliseconds(5000));  // exact 5s boundary -> warn #2
                    writer.write(surprise, t0 + std::chrono::milliseconds(9999)); // 4999ms since warn #2 -> throttled

                    // Recover via valid directory -> resets warn_active_, then trigger a new failure only 50ms later
                    CHECK(std::filesystem::create_directories(sub, ec));
                    writer.write(happy, t0 + std::chrono::milliseconds(10050)); // succeeds, resets warn_active_
                    CHECK(read_file_all(out_svg) == emotion_svg("Happiness"));

                    // Replace target with a directory so next key fails immediately -> warn #3 even though < 5s since warn #2
                    CHECK(std::filesystem::remove(out_svg, ec));
                    CHECK(std::filesystem::create_directory(out_svg, ec));
                    writer.write(surprise, t0 + std::chrono::milliseconds(10100)); // warn #3!
                    captured_err = cap.finish();
                }
                CHECK(count_substring_occurrences(
                          captured_err, "[obs-smartcam] Warning: failed to write --out-svg") == 3);
                CHECK(!has_svg_staging_files(sub));
            }

            // (a4) FIFO and /dev/null rejection without blocking or modifying targets
            {
                const std::string fifo_path = base_dir + "/named_pipe.svg";
                CHECK(::mkfifo(fifo_path.c_str(), 0644) == 0);

                SvgFileWriter writer;
                std::string captured_err;
                {
                    ScopedStderrCapture cap;
                    writer.reset(fifo_path);
                    writer.write(happy, t0);
                    writer.reset("/dev/null");
                    writer.write(happy, t0 + std::chrono::seconds(10));
                    captured_err = cap.finish();
                }
                CHECK(count_substring_occurrences(
                          captured_err, "[obs-smartcam] Warning: failed to write --out-svg") == 2);

                struct stat fifo_st{};
                CHECK(::lstat(fifo_path.c_str(), &fifo_st) == 0 && S_ISFIFO(fifo_st.st_mode));
                struct stat null_st{};
                CHECK(::lstat("/dev/null", &null_st) == 0 && S_ISCHR(null_st.st_mode));
                CHECK(!has_svg_staging_files(base_dir));
            }

            // (a5) ENOTDIR and ELOOP rejection leaving zero staging temp files
            {
                const std::string not_a_dir = base_dir + "/plain_file";
                {
                    std::ofstream ofs(not_a_dir, std::ios::binary | std::ios::trunc);
                    ofs << "NOT_A_DIR";
                }
                const std::string enotdir_target = not_a_dir + "/emotion.svg";

                const std::string loop_a = base_dir + "/loop_a";
                const std::string loop_b = base_dir + "/loop_b";
                CHECK(::symlink(loop_b.c_str(), loop_a.c_str()) == 0);
                CHECK(::symlink(loop_a.c_str(), loop_b.c_str()) == 0);
                const std::string eloop_target = loop_a + "/emotion.svg";

                SvgFileWriter writer;
                writer.reset(enotdir_target);
                writer.write(happy, t0);
                CHECK(read_file_all(not_a_dir) == "NOT_A_DIR");

                writer.reset(eloop_target);
                writer.write(happy, t0 + std::chrono::seconds(10));
                struct stat la_st{};
                struct stat lb_st{};
                CHECK(::lstat(loop_a.c_str(), &la_st) == 0 && S_ISLNK(la_st.st_mode));
                CHECK(::lstat(loop_b.c_str(), &lb_st) == 0 && S_ISLNK(lb_st.st_mode));
                CHECK(!has_svg_staging_files(base_dir));
            }

            // (a6) enabled=false && visible=true writes empty SVG output (emotion_svg(""))
            {
                const std::string out_svg = base_dir + "/disabled_visible.svg";
                SvgFileWriter writer;
                writer.reset(out_svg);

                EmotionState dis_vis{};
                dis_vis.enabled = false;
                dis_vis.visible = true;
                dis_vis.emotion = "Happiness";

                writer.write(dis_vis, t0);
                CHECK(std::filesystem::exists(out_svg));
                const std::string empty_svg = read_file_all(out_svg);
                CHECK(empty_svg == emotion_svg(""));
                CHECK(empty_svg != emotion_svg("Happiness"));

                // Transition Happiness -> (enabled=false && visible=true) overwrites with empty SVG
                writer.write(happy, t0 + std::chrono::milliseconds(10));
                CHECK(read_file_all(out_svg) == emotion_svg("Happiness"));
                writer.write(dis_vis, t0 + std::chrono::milliseconds(20));
                CHECK(read_file_all(out_svg) == emotion_svg(""));
                CHECK(!has_svg_staging_files(base_dir));
            }

            // (a7) Concurrent write() / reset() stress (TSan-safe, zero staging temp files)
            {
                const std::string conc_dir = base_dir + "/concurrent";
                CHECK(std::filesystem::create_directories(conc_dir, ec));
                const std::string path_a = conc_dir + "/a.svg";
                const std::string path_b = conc_dir + "/b.svg";

                SvgFileWriter writer;
                writer.reset(path_a);

                std::vector<std::thread> threads;
                threads.reserve(6);
                for (int w = 0; w < 4; ++w) {
                    threads.emplace_back([&, w]() {
                        for (int i = 0; i < 40; ++i) {
                            EmotionState st{};
                            st.enabled = ((i + w) % 5 != 0);
                            st.visible = ((i + w) % 3 != 0);
                            st.emotion = kEmotionNames[static_cast<size_t>((i + w) % kNumEmotions)];
                            writer.write(st, t0 + std::chrono::milliseconds(i * 10 + w));
                        }
                    });
                }
                for (int r = 0; r < 2; ++r) {
                    threads.emplace_back([&, r]() {
                        for (int i = 0; i < 30; ++i) {
                            if ((i + r) % 3 == 0) {
                                writer.reset(path_a);
                            } else if ((i + r) % 3 == 1) {
                                writer.reset(path_b);
                            } else {
                                writer.reset("");
                            }
                        }
                    });
                }
                for (auto& th : threads) {
                    th.join();
                }

                writer.reset(path_a);
                writer.write(happy, t0 + std::chrono::seconds(20));
                CHECK(read_file_all(path_a) == emotion_svg("Happiness"));
                CHECK(!has_svg_staging_files(conc_dir));
            }

            std::filesystem::remove_all(base_dir, ec);
        }

        // (b) Deterministic >40-connection burst saturation: worker-queue overflow drop,
        //     post-burst recovery, and stop() queue drain with zero FD/ASan leaks
        {
            const size_t fds_before = count_open_fds();

            ObsServer srv;
            ServerConfig scfg;
            scfg.emotion_enabled = true;
            scfg.camera_enabled = true;
            scfg.reactions_enabled = true;
            const int port = start_test_server(srv, scfg, 20300);

            constexpr size_t kPinWorkers = 8;
            constexpr size_t kBurstClients = 48; // 8 pinned + 48 burst = 56 > 40 (8 workers + 32 queue)
            const std::string partial_req = "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n";
            const std::string full_req =
                "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";

            // Pin all 8 HTTP worker threads in read_http_request() (2000ms total-header deadline)
            std::vector<int> blockers;
            blockers.reserve(kPinWorkers);
            for (size_t i = 0; i < kPinWorkers; ++i) {
                const int fd = connect_local(port, 3);
                CHECK(fd >= 0);
                CHECK(::send(fd, partial_req.data(), partial_req.size(), MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(partial_req.size()));
                blockers.push_back(fd);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));

            // Launch 48 burst connections while all 8 workers are pinned (>32 queue capacity -> overflow drop)
            std::vector<int> burst_fds;
            burst_fds.reserve(kBurstClients);
            for (size_t i = 0; i < kBurstClients; ++i) {
                const int fd = connect_local(port, 3);
                CHECK(fd >= 0);
                // Ignore EPIPE/ECONNRESET here because overflow drops close the peer immediately
                (void)::send(fd, full_req.data(), full_req.size(), MSG_NOSIGNAL);
                burst_fds.push_back(fd);
            }

            // Wait deterministically for accept_loop to accept and close overflow sockets while workers stay pinned
            size_t dropped_early = 0;
            for (int iter = 0; iter < 50 && dropped_early < 12; ++iter) {
                std::vector<pollfd> pfds(burst_fds.size());
                for (size_t i = 0; i < burst_fds.size(); ++i) {
                    pfds[i] = {burst_fds[i], POLLIN, 0};
                }
                (void)::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 10);
                dropped_early = 0;
                for (const auto& p : pfds) {
                    if ((p.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                        ++dropped_early;
                    }
                }
            }
            CHECK(dropped_early >= 8);

            // Release the 8 pinned workers -> all 8 blockers complete with 200 OK
            for (int fd : blockers) {
                const char end_hdr[] = "\r\n";
                CHECK(::send(fd, end_hdr, 2, MSG_NOSIGNAL) == 2);
            }
            for (int fd : blockers) {
                std::string resp;
                char buf[1024];
                while (true) {
                    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                    if (n > 0) {
                        resp.append(buf, static_cast<size_t>(n));
                    } else if (n < 0 && errno == EINTR) {
                        continue;
                    } else {
                        break;
                    }
                }
                ::close(fd);
                CHECK(resp.find("200 OK") != std::string::npos);
            }
            blockers.clear();

            // Drain all 48 burst connections: queued ones got 200 OK, overflow ones closed cleanly with 0 bytes
            size_t burst_ok = 0;
            size_t burst_dropped = 0;
            for (int fd : burst_fds) {
                std::string resp;
                char buf[1024];
                while (true) {
                    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                    if (n > 0) {
                        resp.append(buf, static_cast<size_t>(n));
                    } else if (n < 0 && errno == EINTR) {
                        continue;
                    } else {
                        break;
                    }
                }
                ::close(fd);
                if (resp.empty()) {
                    ++burst_dropped;
                } else {
                    CHECK(resp.find("200 OK") != std::string::npos);
                    ++burst_ok;
                }
            }
            burst_fds.clear();
            CHECK(burst_ok + burst_dropped == kBurstClients);
            CHECK(burst_dropped >= 8);
            CHECK(burst_ok >= 24);

            // Server recovers cleanly after saturation burst
            for (int i = 0; i < 4; ++i) {
                CHECK(http_request(port, "GET", "/health").find("200 OK") != std::string::npos);
            }

            // stop() queue drain: pin 8 workers, enqueue 24 pending clients, then stop() immediately
            for (size_t i = 0; i < kPinWorkers; ++i) {
                const int fd = connect_local(port, 3);
                CHECK(fd >= 0);
                CHECK(::send(fd, partial_req.data(), partial_req.size(), MSG_NOSIGNAL) ==
                      static_cast<ssize_t>(partial_req.size()));
                blockers.push_back(fd);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));

            constexpr size_t kDrainClients = 24;
            std::vector<int> drain_fds;
            drain_fds.reserve(kDrainClients);
            for (size_t i = 0; i < kDrainClients; ++i) {
                const int fd = connect_local(port, 3);
                CHECK(fd >= 0);
                (void)::send(fd, full_req.data(), full_req.size(), MSG_NOSIGNAL);
                drain_fds.push_back(fd);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));

            const auto s0 = std::chrono::steady_clock::now();
            srv.stop();
            const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - s0)
                                     .count();
            CHECK(stop_ms < 1000);

            auto close_after_eof = [](const std::vector<int>& fds) {
                char buf[256];
                for (int fd : fds) {
                    while (true) {
                        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                        if (n > 0) continue;
                        if (n < 0 && errno == EINTR) continue;
                        break;
                    }
                    ::close(fd);
                }
            };
            close_after_eof(blockers);
            close_after_eof(drain_fds);

            CHECK(count_open_fds() == fds_before);
        }
    }

    std::cout << "All ObsServer concurrency, HTTP/SSE/CORS, and SVG security tests passed!\n";
    return 0;
}
