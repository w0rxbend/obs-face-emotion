#include "server/obs_server.hpp"
#include "server/svg_file_writer.hpp"
#include "test_http_helpers.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/tcp.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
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

        // Loopback-only origin validation
        CHECK(is_loopback_origin("http://127.0.0.1"));
        CHECK(is_loopback_origin("http://127.0.0.1:1"));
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
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50"}, "",
                                                "192.168.1.50", lan_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:9999"}, "",
                                                 "192.168.1.50:8787", lan_cfg));
            CHECK(!is_allowed_origin_for_request(OriginHeader{true, false, "https://192.168.1.50:8787"}, "",
                                                 "192.168.1.50:8787", lan_cfg));

            ServerConfig any_cfg{};
            any_cfg.host = "0.0.0.0";
            any_cfg.port = 8787;
            CHECK(is_allowed_origin_for_request(OriginHeader{true, false, "http://192.168.1.50:8787"}, "",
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

            for (const char* emo_name : kEmotionNames) {
                const std::string svg_resp = http_request(port, "GET", std::string("/emoji/") + emo_name + ".svg");
                CHECK(svg_resp.find("200 OK") != std::string::npos);
                CHECK(svg_resp.find("Content-Type: image/svg+xml") != std::string::npos);
                CHECK(svg_resp.find("X-Content-Type-Options: nosniff\r\n") != std::string::npos);
                CHECK(svg_resp.find("Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n") !=
                      std::string::npos);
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
        CHECK(react_html.find("effects.length = 0;") != std::string::npos);
        CHECK(react_html.find("es !== src") != std::string::npos);
        CHECK(react_html.find("if (debugMode) {\n    const PREVIEW") != std::string::npos);
        CHECK(react_html.find("if (e.ctrlKey || e.metaKey || e.altKey) return;") != std::string::npos);
        CHECK(react_html.find("Number.isFinite(st.progress) ? clamp(st.progress, 0, 1) : 0") != std::string::npos);
        CHECK(react_html.find("window.addEventListener(\"online\"") != std::string::npos);
        CHECK(react_html.find("} else {\n      retryDelayMs = 500;\n      connect();") != std::string::npos);
        CHECK(react_html.find("Math.max(0, r - ctx.lineWidth * 0.35)") != std::string::npos);
        CHECK(react_html.find("if (r <= 0.5) return;") != std::string::npos);
        CHECK(react_html.find("function draw(now) {\n    rafId = null;") != std::string::npos);
        CHECK(react_html.find("const prevAlpha = c.globalAlpha;") != std::string::npos);
        CHECK(react_html.find("c.globalAlpha = prevAlpha;") != std::string::npos);
        CHECK(react_html.find("if (!ev || !ev.persisted) destroyed = true;") != std::string::npos);
        CHECK(react_html.find("window.addEventListener(\"pageshow\"") != std::string::npos);

        const std::string mask_html = http_request(port, "GET", "/mask");
        CHECK(mask_html.find("200 OK") != std::string::npos);
        CHECK(mask_html.find("text/html") != std::string::npos);
        CHECK(mask_html.find("/api/framing/events") != std::string::npos);
        CHECK(mask_html.find("baseRadiusFor(") != std::string::npos);
        CHECK(mask_html.find("mode === \"mask\" && featherPx > 0") != std::string::npos);
        CHECK(mask_html.find("document.addEventListener(\"pointerleave\"") != std::string::npos);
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

            // 2-failure backoff: 2 consecutive failures on same key suppress writes for 1s, then recover
            const std::string bo_dir = base_dir + "/backoff";
            const std::string bo_svg = bo_dir + "/e.svg";
            writer.reset(bo_svg);
            writer.write(happy); // failure #1 (fail_streak_ = 1)
            writer.write(happy); // failure #2 (fail_streak_ = 2, activates 1s backoff)
            CHECK(std::filesystem::create_directory(bo_dir, ec));
            writer.write(happy); // suppressed during <1s backoff window
            CHECK(!std::filesystem::exists(bo_svg));
            std::this_thread::sleep_for(std::chrono::milliseconds(1050));
            writer.write(happy); // backoff elapsed -> recovers and writes cleanly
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

        // (d) HTTP accept-queue saturation (>36 simultaneous idle sockets) -> clean FD closure & /health recovery
        {
            ObsServer srv;
            ServerConfig scfg;
            const int port = start_test_server(srv, scfg, 19610);

            constexpr int kTotalIdle = 44; // exceeds 4 workers + 32 queue = 36
            std::vector<int> idle_fds;
            idle_fds.reserve(kTotalIdle);
            for (int i = 0; i < kTotalIdle; ++i) {
                int fd = connect_local(port, 1);
                if (fd >= 0) {
                    idle_fds.push_back(fd);
                }
            }
            CHECK(idle_fds.size() >= 40);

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
            CHECK(trav.find("Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n") !=
                  std::string::npos);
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

    std::cout << "All ObsServer concurrency, HTTP/SSE/CORS, and SVG security tests passed!\n";
    return 0;
}
