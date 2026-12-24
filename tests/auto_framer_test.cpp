#include "app_config.hpp"
#include "capture/jpeg_encoder.hpp"
#include "features/auto_framer.hpp"
#include "server/obs_server.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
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

int connect_local(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    timeval tv{};
    tv.tv_sec = 2;
    tv.tv_usec = 0;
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

std::string http_request(int port, const std::string& method, const std::string& path) {
    int fd = connect_local(port);
    CHECK(fd >= 0);
    const std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(::send(fd, req.data(), req.size(), 0) == static_cast<ssize_t>(req.size()));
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

int start_test_server(ofe::ObsServer& srv, ofe::ServerConfig scfg, int start_port) {
    std::string err;
    for (int attempt = 0; attempt < 20; ++attempt) {
        scfg.port = start_port + attempt;
        if (srv.start(scfg, err)) {
            return scfg.port;
        }
    }
    CHECK(false && "Failed to bind test server");
    return -1;
}

} // namespace

int main() {
    using namespace ofe;

    // 1. CLI feature flags parsing
    {
        std::string err;
        AppConfig c1;
        char arg0[] = "obs-smartcam";
        char* argv1[] = {arg0};
        CHECK(parse_cli_args(1, argv1, c1, err));
        CHECK(c1.enable_emotion && c1.enable_camera && c1.framing.enabled);

        AppConfig c2;
        char no_emo[] = "--no-emotion";
        char* argv2[] = {arg0, no_emo};
        CHECK(parse_cli_args(2, argv2, c2, err));
        CHECK(!c2.enable_emotion && c2.enable_camera);

        AppConfig c3;
        char no_cam[] = "--no-camera";
        char* argv3[] = {arg0, no_cam};
        CHECK(parse_cli_args(2, argv3, c3, err));
        CHECK(c3.enable_emotion && !c3.enable_camera);

        AppConfig c4;
        char no_react[] = "--no-reactions";
        char* argv4[] = {arg0, no_emo, no_cam, no_react};
        CHECK(!parse_cli_args(4, argv4, c4, err));

        // Reactions-only mode is valid
        AppConfig c5;
        char* argv5[] = {arg0, no_emo, no_cam};
        CHECK(parse_cli_args(3, argv5, c5, err));
        CHECK(!c5.enable_emotion && !c5.enable_camera && c5.enable_reactions);
    }

    // 2. Parsers and output dimensions
    float ar = 0.0f;
    std::string err;
    CHECK(parse_aspect_ratio("auto", ar, err) && ar == 0.0f);
    CHECK(parse_aspect_ratio("16:9", ar, err) && std::abs(ar - 16.0f / 9.0f) < 1e-4f);
    CHECK(parse_aspect_ratio("1:1", ar, err) && std::abs(ar - 1.0f) < 1e-4f);
    CHECK(parse_aspect_ratio("9:16", ar, err) && std::abs(ar - 9.0f / 16.0f) < 1e-4f);
    CHECK(!parse_aspect_ratio("0:9", ar, err));
    CHECK(!parse_aspect_ratio("bogus", ar, err));

    int fw = 0, fh = 0;
    CHECK(parse_frame_size("auto", fw, fh, err) && fw == 0 && fh == 0);
    CHECK(parse_frame_size("720x720", fw, fh, err) && fw == 720 && fh == 720);
    CHECK(!parse_frame_size("10x10", fw, fh, err));
    CHECK(!parse_frame_size("1280", fw, fh, err));

    int ow = 0, oh = 0;
    compute_output_dimensions(1280, 720, 1.0f, 0, 0, ow, oh);
    CHECK(ow == 720 && oh == 720);
    compute_output_dimensions(1280, 720, 0.0f, 0, 0, ow, oh);
    CHECK(ow == 1280 && oh == 720);

    // 3. AutoFramer initial framing, headroom, zoom, and face_rel (with 5-point landmarks)
    AutoFrameConfig cfg;
    cfg.face_fill = 0.35f;
    cfg.headroom = 0.40f;
    cfg.min_zoom = 1.0f;
    cfg.max_zoom = 2.5f;
    cfg.smooth_tau_sec = 0.25f;
    cfg.deadzone = 0.05f;
    cfg.lost_hold_ms = 1000;
    AutoFramer framer(cfg);

    // 1280x720 source, face 100x140 (typical face aspect ratio ~0.71) with landmarks
    FaceBox center_face{};
    center_face.x1 = 590.0f;
    center_face.y1 = 250.0f;
    center_face.x2 = 690.0f;
    center_face.y2 = 390.0f;
    center_face.score = 0.98f;
    center_face.has_landmarks = true;
    center_face.landmarks = {{{618.0f, 300.0f}, {662.0f, 300.0f}, {640.0f, 326.0f}, {622.0f, 358.0f}, {658.0f, 358.0f}}};
    auto r0 = framer.update({center_face}, 1280, 720, 1000);
    CHECK(r0.tracked_face_index == 0);
    CHECK(r0.state.tracking);
    CHECK(!r0.state.holding);
    CHECK(std::abs(r0.crop_px.h - 400.0f) < 10.0f);
    CHECK(r0.state.zoom > 1.7f && r0.state.zoom < 1.9f);
    CHECK(r0.state.face_rel.valid);
    CHECK(std::abs(r0.state.face_rel.x - 0.50f) < 0.03f);
    CHECK(std::abs(r0.state.face_rel.y - 0.40f) < 0.03f);

    // 4. Anti-jitter deadzone: tiny 4px wobble must not shift crop
    FaceBox jitter_face = center_face;
    jitter_face.x1 += 4.0f;
    jitter_face.x2 += 4.0f;
    jitter_face.y1 += 2.0f;
    jitter_face.y2 += 2.0f;
    auto r_jit = framer.update({jitter_face}, 1280, 720, 1033);
    CHECK(std::abs(r_jit.crop_px.x - r0.crop_px.x) < 1e-4f);
    CHECK(std::abs(r_jit.crop_px.y - r0.crop_px.y) < 1e-4f);

    // 5. Smooth critically-damped pan tracking & border clamping (no velocity snap, no overshoot)
    FaceBox right_face{};
    right_face.x1 = 960.0f;
    right_face.y1 = 240.0f;
    right_face.x2 = 1060.0f;
    right_face.y2 = 380.0f;
    right_face.score = 0.97f;
    FramingResult r_step1 = framer.update({right_face}, 1280, 720, 1066);
    FramingResult r_step2 = framer.update({right_face}, 1280, 720, 1100);
    CHECK(r_step2.crop_px.x > r_step1.crop_px.x);
    CHECK(r_step2.crop_px.x + r_step2.crop_px.w <= 1280.01f);

    FramingResult r_conv = r_step2;
    for (int t = 1; t <= 80; ++t) {
        r_conv = framer.update({right_face}, 1280, 720, 1100 + t * 33);
    }
    CHECK(r_conv.crop_px.x >= 0.0f);
    CHECK(r_conv.crop_px.x + r_conv.crop_px.w <= 1280.01f);
    CHECK(r_conv.crop_px.x <= right_face.x1 && r_conv.crop_px.x + r_conv.crop_px.w >= right_face.x2);

    // 6. Multi-face continuity
    FaceBox bg_face{};
    bg_face.x1 = 100.0f;
    bg_face.y1 = 100.0f;
    bg_face.x2 = 140.0f;
    bg_face.y2 = 150.0f;
    bg_face.score = 0.99f;
    auto r_multi = framer.update({bg_face, right_face}, 1280, 720, 3800);
    CHECK(r_multi.tracked_face_index == 1);

    // 7. Face lost hold -> smooth critically-damped zoom out all the way to 1.00x
    auto r_hold = framer.update({}, 1280, 720, 4200);
    CHECK(r_hold.tracked_face_index == -1);
    CHECK(!r_hold.state.tracking);
    CHECK(r_hold.state.holding);
    CHECK(std::abs(r_hold.crop_px.x - r_multi.crop_px.x) < 1.0f);

    FramingResult r_wide = r_hold;
    for (int t = 1; t <= 120; ++t) {
        r_wide = framer.update({}, 1280, 720, 4900 + t * 33);
    }
    CHECK(!r_wide.state.holding);
    CHECK(r_wide.state.zoom < 1.01f);
    CHECK(r_wide.crop_px.w > 1270.0f);

    // 8. Disabled auto-frame mode returns full aspect-fitted crop at 1.0x
    AutoFrameConfig off_cfg;
    off_cfg.enabled = false;
    off_cfg.target_aspect = 1.0f;
    AutoFramer off_framer(off_cfg);
    auto r_off = off_framer.update({center_face}, 1280, 720, 100);
    CHECK(!r_off.state.auto_frame);
    CHECK(std::abs(r_off.crop_px.w - 720.0f) < 1.0f);
    CHECK(std::abs(r_off.crop_px.h - 720.0f) < 1.0f);
    CHECK(std::abs(r_off.crop_px.x - 280.0f) < 1.0f);

    // 9. crop_and_resize_rgb & JpegEncoder
    const int sw = 100, sh = 80;
    std::vector<uint8_t> src(sw * sh * 3, 0);
    for (int y = 0; y < sh; ++y) {
        for (int x = 0; x < sw; ++x) {
            uint8_t* p = &src[(y * sw + x) * 3];
            if (x >= 50 && y >= 40) {
                p[0] = 220;
                p[1] = 80;
                p[2] = 40;
            } else {
                p[0] = 10;
                p[1] = 20;
                p[2] = 30;
            }
        }
    }
    std::vector<uint8_t> dst(64 * 64 * 3, 0);
    crop_and_resize_rgb(src.data(), sw, sh, CropRect{52.0f, 42.0f, 46.0f, 36.0f}, dst.data(), 64, 64);
    for (int i = 0; i < 64 * 64; ++i) {
        CHECK(dst[i * 3 + 0] == 220);
        CHECK(dst[i * 3 + 1] == 80);
        CHECK(dst[i * 3 + 2] == 40);
    }

    JpegEncoder enc;
    std::vector<uint8_t> jpg;
    CHECK(enc.encode_rgb(dst.data(), 64, 64, 85, jpg, err));
    CHECK(jpg.size() > 100);
    CHECK(jpg[0] == 0xFF && jpg[1] == 0xD8);
    CHECK(jpg[jpg.size() - 2] == 0xFF && jpg[jpg.size() - 1] == 0xD9);

    // 10. ObsServer with BOTH modules enabled simultaneously
    {
        ObsServer server;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        const int port = start_test_server(server, scfg, 18791);

        server.publish_framing(r0.state);
        EmotionState emo;
        emo.enabled = true;
        emo.visible = true;
        emo.emotion = "Happiness";
        emo.emoji = "😄";
        emo.confidence = 0.91f;
        emo.face_box = r0.state.face;
        emo.framed_box = r0.state.face_rel;
        server.publish_emotion(emo);

        // Separate browser pages
        const std::string cam_html = http_request(port, "GET", "/camera");
        CHECK(cam_html.find("200 OK") != std::string::npos);
        CHECK(cam_html.find("OBS Auto-Framed Camera") != std::string::npos);
        CHECK(cam_html.find("/api/framing/events") != std::string::npos);
        CHECK(cam_html.find("/api/emotion/events") == std::string::npos);

        const std::string emo_html = http_request(port, "GET", "/emotion");
        CHECK(emo_html.find("200 OK") != std::string::npos);
        CHECK(emo_html.find("OBS Face Emotion Overlay") != std::string::npos);
        CHECK(emo_html.find("/api/emotion/events") != std::string::npos);

        // Separate state endpoints
        const std::string fstate = http_request(port, "GET", "/api/framing/state");
        CHECK(fstate.find("\"tracking\":true") != std::string::npos);
        CHECK(fstate.find("\"crop\":{") != std::string::npos);

        const std::string estate = http_request(port, "GET", "/api/emotion/state");
        CHECK(estate.find("\"emotion\":\"Happiness\"") != std::string::npos);
        CHECK(estate.find("\"framed_box\":{") != std::string::npos);

        const std::string status = http_request(port, "GET", "/api/status");
        CHECK(status.find("\"emotion\":true") != std::string::npos);
        CHECK(status.find("\"camera\":true") != std::string::npos);

        // Control endpoints
        CHECK(!server.take_framing_reset_request());
        CHECK(http_request(port, "POST", "/api/framing/reset").find("framing_reset") != std::string::npos);
        CHECK(server.take_framing_reset_request());

        // MJPEG stream + snapshot
        CHECK(!server.wants_video_frame());
        int vfd = connect_local(port);
        CHECK(vfd >= 0);
        const std::string vreq = "GET /video HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        CHECK(::send(vfd, vreq.data(), vreq.size(), 0) == static_cast<ssize_t>(vreq.size()));

        for (int i = 0; i < 40 && !server.wants_video_frame(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(server.wants_video_frame());
        CHECK(server.video_client_count() == 1);

        server.publish_video(jpg);

        std::string stream_data;
        char sbuf[4096];
        for (int i = 0; i < 20; ++i) {
            const ssize_t n = ::recv(vfd, sbuf, sizeof(sbuf), 0);
            if (n <= 0) break;
            stream_data.append(sbuf, static_cast<size_t>(n));
            if (stream_data.find("--frame\r\n") != std::string::npos &&
                stream_data.size() >= jpg.size() + 180) {
                break;
            }
        }
        CHECK(stream_data.find("multipart/x-mixed-replace; boundary=frame") != std::string::npos);
        CHECK(stream_data.find("Content-Type: image/jpeg") != std::string::npos);
        const std::string soi("\xFF\xD8", 2);
        const std::string eoi("\xFF\xD9", 2);
        CHECK(stream_data.find(soi) != std::string::npos);
        CHECK(stream_data.find(eoi) != std::string::npos);

        const std::string snap_resp = http_request(port, "GET", "/snapshot.jpg");
        CHECK(snap_resp.find("200 OK") != std::string::npos);
        CHECK(snap_resp.find("Content-Type: image/jpeg") != std::string::npos);

        server.stop();
        ::close(vfd);
        CHECK(server.video_client_count() == 0);
    }

    // 11. ObsServer with emotion DISABLED (--no-emotion): camera works, emotion cleanly reports disabled
    {
        ObsServer server;
        ServerConfig scfg;
        scfg.emotion_enabled = false;
        scfg.camera_enabled = true;
        scfg.auto_frame_enabled = true;
        const int port = start_test_server(server, scfg, 18820);

        const std::string status = http_request(port, "GET", "/api/status");
        CHECK(status.find("\"emotion\":false") != std::string::npos);
        CHECK(status.find("\"camera\":true") != std::string::npos);

        const std::string estate = http_request(port, "GET", "/api/emotion/state");
        CHECK(estate.find("\"enabled\":false") != std::string::npos);

        const std::string cal_resp = http_request(port, "POST", "/api/calibrate");
        CHECK(cal_resp.find("409 Conflict") != std::string::npos);

        server.stop();
    }

    // 12. ObsServer with camera DISABLED (--no-camera): video returns 503, emotion works
    {
        ObsServer server;
        ServerConfig scfg;
        scfg.emotion_enabled = true;
        scfg.camera_enabled = false;
        scfg.auto_frame_enabled = false;
        const int port = start_test_server(server, scfg, 18845);

        CHECK(http_request(port, "GET", "/video").find("503 Service Unavailable") != std::string::npos);
        CHECK(http_request(port, "GET", "/snapshot.jpg").find("503 Service Unavailable") != std::string::npos);
        CHECK(http_request(port, "POST", "/api/framing/reset").find("409 Conflict") != std::string::npos);
        CHECK(http_request(port, "GET", "/emotion").find("200 OK") != std::string::npos);

        server.stop();
    }

    // 13. Movement telemetry tracks directional face velocity and decays cleanly at rest
    {
        auto mk_face = [](float cx, float cy, float w, float h) {
            FaceBox f{};
            f.x1 = cx - w * 0.5f;
            f.y1 = cy - h * 0.5f;
            f.x2 = cx + w * 0.5f;
            f.y2 = cy + h * 0.5f;
            f.score = 0.95f;
            return f;
        };
        AutoFrameConfig cfg;
        AutoFramer framer(cfg);
        std::vector<FaceBox> faces = {mk_face(400.0f, 360.0f, 160.0f, 180.0f)};
        int64_t t = 1000;
        auto r0 = framer.update(faces, 1280, 720, t);
        CHECK(r0.state.motion_energy == 0.0f);

        // Move face briskly to the right over 300ms
        FramingResult last_move{};
        for (int i = 1; i <= 10; ++i) {
            t += 30;
            faces[0] = mk_face(400.0f + i * 32.0f, 360.0f, 160.0f, 180.0f);
            last_move = framer.update(faces, 1280, 720, t);
        }
        CHECK(last_move.state.motion_vx > 0.25f);
        CHECK(last_move.state.motion_energy > 0.30f);
        const std::string mjson = framing_state_to_json(last_move.state);
        CHECK(mjson.find("\"motion\":{") != std::string::npos);
        CHECK(mjson.find("\"energy\":") != std::string::npos);

        // Hold face steady for 1.5s -> motion decays toward zero
        FramingResult rested{};
        for (int i = 0; i < 50; ++i) {
            t += 30;
            rested = framer.update(faces, 1280, 720, t);
        }
        CHECK(std::abs(rested.state.motion_vx) < 0.05f);
        CHECK(rested.state.motion_energy < 0.05f);
    }

    std::cout << "All auto-framer, CLI, JPEG, and decoupled ObsServer tests passed!\n";
    return 0;
}
