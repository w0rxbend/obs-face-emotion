#include "app_config.hpp"
#include "capture/jpeg_encoder.hpp"
#include "capture/video_worker.hpp"
#include "features/auto_framer.hpp"
#include "features/frame_motion.hpp"
#include "server/obs_server.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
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

    // 14. Strict CLI parsing & range validation
    {
        auto parse_vec = [](std::initializer_list<const char*> args, AppConfig& out, std::string& e) {
            std::vector<std::string> storage;
            storage.emplace_back("obs-smartcam");
            for (const char* a : args) storage.emplace_back(a);
            std::vector<char*> argv;
            for (auto& s : storage) argv.push_back(s.data());
            return parse_cli_args(static_cast<int>(argv.size()), argv.data(), out, e);
        };

        std::string cerr_msg;
        AppConfig c;

        // Trailing garbage and NaN/Inf rejected
        CHECK(!parse_vec({"--port", "8787abc"}, c, cerr_msg));
        CHECK(!parse_vec({"--threshold", "0.5x"}, c, cerr_msg));
        CHECK(!parse_vec({"--threshold", "nan"}, c, cerr_msg));
        CHECK(!parse_vec({"--face-conf", "inf"}, c, cerr_msg));
        CHECK(!parse_vec({"--hold-ms", "100ms"}, c, cerr_msg));

        // Out-of-range values rejected
        CHECK(!parse_vec({"--port", "0"}, c, cerr_msg));
        CHECK(!parse_vec({"--port", "65536"}, c, cerr_msg));
        CHECK(!parse_vec({"--width", "32"}, c, cerr_msg));
        CHECK(!parse_vec({"--height", "32"}, c, cerr_msg));
        CHECK(!parse_vec({"--fps", "0"}, c, cerr_msg));
        CHECK(!parse_vec({"--threads", "0"}, c, cerr_msg));
        CHECK(!parse_vec({"--face-size", "32"}, c, cerr_msg));
        CHECK(!parse_vec({"--jpeg-quality", "29"}, c, cerr_msg));
        CHECK(!parse_vec({"--jpeg-quality", "99"}, c, cerr_msg));
        CHECK(!parse_vec({"--smooth", "0.96"}, c, cerr_msg));
        CHECK(!parse_vec({"--hand-skip", "0"}, c, cerr_msg));
        CHECK(!parse_vec({"--max-frames", "-1"}, c, cerr_msg));
        CHECK(!parse_vec({"--frame-min-zoom", "3.0", "--frame-max-zoom", "2.0"}, c, cerr_msg));
        CHECK(!parse_vec({"--frame-size", "3840x64"}, c, cerr_msg));

        // Valid zero values and reversed min/max zoom order accepted
        AppConfig c_zero;
        CHECK(parse_vec({"--hold-ms", "0", "--calibrate-ms", "0", "--frame-lost-ms", "0",
                         "--reaction-hold-ms", "0", "--reaction-cooldown-ms", "0",
                         "--frame-deadzone", "0", "--hysteresis", "0", "--smooth", "0",
                         "--frame-smooth", "0", "--max-frames", "0", "--neutral-bias", "0",
                         "--frame-min-zoom", "3.0", "--frame-max-zoom", "4.0"},
                        c_zero, cerr_msg));

        // --emotions "" rejected, --emotions Happiness --include-neutral preserves Neutral
        AppConfig c_empty_emo;
        CHECK(!parse_vec({"--emotions", ""}, c_empty_emo, cerr_msg));

        AppConfig c_inc_neu;
        CHECK(parse_vec({"--emotions", "Happiness", "--include-neutral"}, c_inc_neu, cerr_msg));
        CHECK(c_inc_neu.trigger.enabled[4] && c_inc_neu.trigger.enabled[5] && !c_inc_neu.trigger.enabled[0]);

        // Strict parse_aspect_ratio & parse_frame_size reject NaN/Inf/trailing garbage
        float bad_ar = 0.0f;
        CHECK(!parse_aspect_ratio("inf:inf", bad_ar, cerr_msg));
        CHECK(!parse_aspect_ratio("nan", bad_ar, cerr_msg));
        CHECK(!parse_aspect_ratio("16:9abc", bad_ar, cerr_msg));
        CHECK(!parse_aspect_ratio("1.5x", bad_ar, cerr_msg));
        int bw = 0, bh = 0;
        CHECK(!parse_frame_size("1280x720px", bw, bh, cerr_msg));
        CHECK(!parse_frame_size("1280x720x2", bw, bh, cerr_msg));
    }

    // 15. OneEuroFilter, AutoFramer numerical safety, motion decay & disappearance, resolution change
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();

        // OneEuroFilter ignores non-finite inputs & duplicate dt <= 1e-5 returns x_hat_ unchanged
        OneEuroFilter filt;
        CHECK(filt.filter(kNaN, 0.033f) == 0.0f);
        CHECK(!filt.initialized());
        CHECK(std::abs(filt.filter(0.5f, 0.033f) - 0.5f) < 1e-6f);
        CHECK(std::abs(filt.filter(kNaN, 0.033f) - 0.5f) < 1e-6f);
        CHECK(std::abs(filt.filter(kInf, 0.033f) - 0.5f) < 1e-6f);
        CHECK(std::abs(filt.filter(0.9f, 0.0f) - 0.5f) < 1e-6f);
        CHECK(std::abs(filt.filter(0.9f, kNaN) - 0.5f) < 1e-6f);

        // AutoFramer sanitizes non-finite config and skips non-finite/degenerate FaceBoxes
        AutoFrameConfig nan_cfg;
        nan_cfg.target_aspect = kNaN;
        nan_cfg.face_fill = kNaN;
        nan_cfg.headroom = kInf;
        nan_cfg.min_zoom = kNaN;
        nan_cfg.max_zoom = kNaN;
        nan_cfg.smooth_tau_sec = kNaN;
        nan_cfg.deadzone = kNaN;
        AutoFramer safe_framer(nan_cfg);
        CHECK(safe_framer.config().target_aspect == 0.0f);

        FaceBox degen{};
        degen.x1 = 200.0f;
        degen.x2 = 200.0f;
        degen.y1 = 100.0f;
        degen.y2 = 200.0f;
        degen.score = 0.99f;
        FaceBox nan_lm = center_face;
        nan_lm.has_landmarks = true;
        nan_lm.landmarks[0].x = kNaN;
        auto r_bad = safe_framer.update({degen, nan_lm}, 1280, 720, 1000);
        CHECK(r_bad.tracked_face_index == -1);
        CHECK(std::isfinite(r_bad.crop_px.x) && std::isfinite(r_bad.crop_px.w));

        // Portrait aspect float32 rounding safety at min_zoom = 1.0
        AutoFrameConfig port_cfg;
        port_cfg.target_aspect = 9.0f / 16.0f;
        port_cfg.min_zoom = 1.0f;
        port_cfg.max_zoom = 1.0f;
        AutoFramer port_framer(port_cfg);
        auto r_port = port_framer.update({center_face}, 1280, 720, 1000);
        CHECK(std::isfinite(r_port.crop_px.x) && r_port.crop_px.x >= 0.0f);
        CHECK(r_port.crop_px.x + r_port.crop_px.w <= 1280.01f);

        // Motion disappearance/reappearance emits no velocity spike, and decay never freezes
        AutoFrameConfig mcfg;
        AutoFramer mframer(mcfg);
        FaceBox left_f{200.0f, 250.0f, 340.0f, 430.0f, 0.95f, false, {}};
        FaceBox right_f{900.0f, 250.0f, 1040.0f, 430.0f, 0.95f, false, {}};
        int64_t t = 1000;
        mframer.update({left_f}, 1280, 720, t);
        // Move briefly to build non-zero motion energy
        for (int i = 1; i <= 5; ++i) {
            t += 33;
            FaceBox mv{200.0f + i * 25.0f, 250.0f, 340.0f + i * 25.0f, 430.0f, 0.95f, false, {}};
            mframer.update({mv}, 1280, 720, t);
        }
        // Face disappears for >500ms: motion must decay all the way down (never freeze)
        FramingResult r_gone{};
        for (int i = 0; i < 40; ++i) {
            t += 33;
            r_gone = mframer.update({}, 1280, 720, t);
        }
        CHECK(r_gone.state.motion_energy < 0.02f);
        // Face reappears on far right: MUST NOT spike velocity!
        t += 33;
        auto r_reappear = mframer.update({right_f}, 1280, 720, t);
        CHECK(std::abs(r_reappear.state.motion_vx) < 0.05f);
        CHECK(r_reappear.state.motion_energy < 0.05f);

        // Non-finite CropRect in crop_and_resize_rgb and JSON sanitization
        std::vector<uint8_t> small_src(64 * 64 * 3, 100);
        std::vector<uint8_t> small_dst(32 * 32 * 3, 0);
        crop_and_resize_rgb(small_src.data(), 64, 64, CropRect{kNaN, kInf, kNaN, -kInf},
                            small_dst.data(), 32, 32);
        CHECK(small_dst[0] == 100);

        FramingState nan_fs{};
        nan_fs.zoom = kNaN;
        nan_fs.x = kInf;
        nan_fs.motion_vx = kNaN;
        nan_fs.face.x = kInf;
        const std::string fs_json = framing_state_to_json(nan_fs);
        CHECK(fs_json.find("nan") == std::string::npos);
        CHECK(fs_json.find("inf") == std::string::npos);
    }

    // 16. FrameMotionMeter unit tests
    {
        auto make_blob = [](int w, int h, int bx, int by, int bw, int bh) {
            std::vector<uint8_t> img(static_cast<size_t>(w) * static_cast<size_t>(h) * 3, 20);
            for (int y = by; y < std::min(h, by + bh); ++y) {
                for (int x = bx; x < std::min(w, bx + bw); ++x) {
                    uint8_t* p = &img[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3];
                    p[0] = 240;
                    p[1] = 240;
                    p[2] = 240;
                }
            }
            return img;
        };

        FrameMotionMeter meter;
        auto f0 = make_blob(128, 72, 16, 20, 24, 32);
        auto f1 = make_blob(128, 72, 32, 20, 24, 32);
        auto f2 = make_blob(128, 72, 48, 20, 24, 32);
        auto f3 = make_blob(128, 72, 64, 20, 24, 32);

        auto s0 = meter.update(f0.data(), 128, 72, 1000);
        CHECK(s0.energy == 0.0f && s0.vx == 0.0f && s0.vy == 0.0f);

        auto s1 = meter.update(f1.data(), 128, 72, 1033);
        CHECK(s1.energy > 0.1f);

        auto s2 = meter.update(f2.data(), 128, 72, 1066);
        CHECK(s2.energy > 0.2f && s2.vx > 0.15f);

        // Duplicate timestamp must NOT spike velocity (no 200x spike)
        auto s_dup = meter.update(f3.data(), 128, 72, 1066);
        CHECK(std::abs(s_dup.vx - s2.vx) < 1e-4f);

        // Static frame clears has_centroid immediately so a jump to far left does not spike negative vx
        auto s_static = meter.update(f3.data(), 128, 72, 1100);
        auto f_far_left = make_blob(128, 72, 4, 20, 24, 32);
        auto s_jump = meter.update(f_far_left.data(), 128, 72, 1133);
        CHECK(s_jump.vx >= 0.0f); // decayed previous vx, no sudden negative jump velocity
        (void)s_static;

        // Large stall (> 0.35s) clears centroid and decays without spiking
        auto s_stall = meter.update(f0.data(), 128, 72, 2000);
        CHECK(s_stall.energy < s_jump.energy);

        // Resolution change resets state cleanly
        auto f_small = make_blob(64, 36, 10, 10, 16, 16);
        auto s_res = meter.update(f_small.data(), 64, 36, 2033);
        CHECK(s_res.energy == 0.0f && s_res.vx == 0.0f && s_res.vy == 0.0f);

        // Static noise gate: luma changes < 0.038 (e.g. +/- 8 out of 255 = 0.031) produce 0 energy & 0 velocity
        meter.reset();
        std::vector<uint8_t> quiet_a(128 * 72 * 3, 100);
        std::vector<uint8_t> quiet_b(128 * 72 * 3, 108);
        (void)meter.update(quiet_a.data(), 128, 72, 3000);
        auto s_noise = meter.update(quiet_b.data(), 128, 72, 3033);
        CHECK(s_noise.energy == 0.0f && s_noise.vx == 0.0f && s_noise.vy == 0.0f);

        // Directional pan: left (vx < 0), down (vy > 0), up (vy < 0)
        meter.reset();
        (void)meter.update(make_blob(128, 72, 80, 20, 24, 32).data(), 128, 72, 4000);
        (void)meter.update(make_blob(128, 72, 60, 20, 24, 32).data(), 128, 72, 4033);
        auto s_left = meter.update(make_blob(128, 72, 40, 20, 24, 32).data(), 128, 72, 4066);
        CHECK(s_left.vx < -0.15f && s_left.energy > 0.1f);

        meter.reset();
        (void)meter.update(make_blob(128, 72, 48, 4, 28, 20).data(), 128, 72, 5000);
        (void)meter.update(make_blob(128, 72, 48, 22, 28, 20).data(), 128, 72, 5033);
        auto s_down = meter.update(make_blob(128, 72, 48, 40, 28, 20).data(), 128, 72, 5066);
        CHECK(s_down.vy > 0.15f && s_down.energy > 0.1f);

        meter.reset();
        (void)meter.update(make_blob(128, 72, 48, 44, 28, 20).data(), 128, 72, 6000);
        (void)meter.update(make_blob(128, 72, 48, 26, 28, 20).data(), 128, 72, 6033);
        auto s_up = meter.update(make_blob(128, 72, 48, 8, 28, 20).data(), 128, 72, 6066);
        CHECK(s_up.vy < -0.15f && s_up.energy > 0.1f);

        // Backwards timestamp guard & null/undersized input safety
        auto s_back = meter.update(make_blob(128, 72, 48, 44, 28, 20).data(), 128, 72, 6000);
        CHECK(std::abs(s_back.vy - s_up.vy) < 1e-4f);
        auto s_null = meter.update(nullptr, 128, 72, 6100);
        CHECK(s_null.energy == 0.0f && s_null.vx == 0.0f && s_null.vy == 0.0f);
        std::vector<uint8_t> tiny_rgb(16 * 16 * 3, 255);
        auto s_tiny = meter.update(tiny_rgb.data(), 16, 16, 6133);
        CHECK(s_tiny.energy == 0.0f && s_tiny.vx == 0.0f && s_tiny.vy == 0.0f);

        meter.reset();
    }

    // 17. Float32 rounding aspect ratios (1280x720 ar=2.09, 640x480 ar=2.13) & >350ms stalls in AutoFramer
    {
        struct AspectCase {
            int w;
            int h;
            float ar;
        };
        const AspectCase cases[] = {
            {1280, 720, 2.09f},
            {640, 480, 2.13f},
            {1280, 720, 2.39f},
            {640, 480, 0.5625f},
            {1920, 1080, 1.0f},
        };
        for (const auto& ac : cases) {
            for (bool enabled : {true, false}) {
                AutoFrameConfig c;
                c.enabled = enabled;
                c.target_aspect = ac.ar;
                c.min_zoom = 1.0f;
                c.max_zoom = 2.4f;
                AutoFramer f(c);
                FaceBox fb{ac.w * 0.4f, ac.h * 0.3f, ac.w * 0.55f, ac.h * 0.55f, 0.96f, false, {}};
                for (int step = 0; step < 5; ++step) {
                    auto r = f.update({fb}, ac.w, ac.h, 1000 + step * 33);
                    CHECK(std::isfinite(r.crop_px.x) && std::isfinite(r.crop_px.y));
                    CHECK(std::isfinite(r.crop_px.w) && std::isfinite(r.crop_px.h));
                    CHECK(r.crop_px.x >= 0.0f && r.crop_px.y >= 0.0f);
                    CHECK(r.crop_px.w > 0.0f && r.crop_px.h > 0.0f);
                    CHECK(r.crop_px.x + r.crop_px.w <= static_cast<float>(ac.w) + 1e-2f);
                    CHECK(r.crop_px.y + r.crop_px.h <= static_cast<float>(ac.h) + 1e-2f);
                    CHECK(std::isfinite(r.state.zoom) && r.state.zoom >= 0.99f);
                }
            }
            int cw = 0, ch = 0;
            compute_output_dimensions(ac.w, ac.h, ac.ar, 0, 0, cw, ch);
            CHECK(cw >= 64 && ch >= 64 && (cw % 2 == 0) && (ch % 2 == 0));
        }

        // >350ms stall while face is continuously present must decay motion (never spike!)
        AutoFrameConfig mcfg;
        AutoFramer stall_framer(mcfg);
        FaceBox f_left{200.0f, 250.0f, 340.0f, 430.0f, 0.95f, false, {}};
        FaceBox f_right{920.0f, 250.0f, 1060.0f, 430.0f, 0.95f, false, {}};
        int64_t t = 1000;
        stall_framer.update({f_left}, 1280, 720, t);
        FramingResult before_stall{};
        for (int i = 1; i <= 6; ++i) {
            t += 33;
            FaceBox mv{200.0f + i * 24.0f, 250.0f, 340.0f + i * 24.0f, 430.0f, 0.95f, false, {}};
            before_stall = stall_framer.update({mv}, 1280, 720, t);
        }
        CHECK(before_stall.state.motion_energy > 0.15f);

        // Stall for 500ms (> 350ms) and jump face to far right -> must decay, not spike!
        t += 500;
        auto after_stall = stall_framer.update({f_right}, 1280, 720, t);
        CHECK(after_stall.state.motion_energy < before_stall.state.motion_energy);
        CHECK(after_stall.state.motion_vx < before_stall.state.motion_vx + 1e-4f);

        // Multi-second (3.5s) disappearance and reappearance resets pre-filters & produces zero velocity spike
        FramingResult gone{};
        for (int i = 0; i < 105; ++i) {
            t += 33;
            gone = stall_framer.update({}, 1280, 720, t);
        }
        CHECK(gone.state.motion_energy == 0.0f);
        CHECK(gone.state.motion_vx == 0.0f && gone.state.motion_vy == 0.0f);
        t += 33;
        auto reappear = stall_framer.update({f_left}, 1280, 720, t);
        CHECK(reappear.tracked_face_index == 0);
        CHECK(std::abs(reappear.state.motion_vx) < 1e-3f && reappear.state.motion_energy < 1e-3f);

        // AutoFramer::reset() zeroes motion & unlocks deadzones
        stall_framer.reset();
        t += 33;
        auto post_reset = stall_framer.update({f_right}, 1280, 720, t);
        CHECK(post_reset.tracked_face_index == 0);
        CHECK(post_reset.state.motion_energy == 0.0f);
    }

    // 18. OneEuroFilter, degenerate FaceBox/CropRect, and crop_and_resize_rgb edge cases
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();

        OneEuroFilter oe(0.55f, 2.5f, 1.0f);
        CHECK(oe.filter(0.25f, 0.0f) == 0.25f);
        CHECK(oe.initialized());
        CHECK(oe.filter(kNaN, 0.033f) == 0.25f);  // NaN x ignored
        CHECK(oe.filter(0.99f, kNaN) == 0.25f);   // NaN dt ignored
        CHECK(oe.filter(0.99f, -0.05f) == 0.25f); // negative dt ignored
        CHECK(oe.filter(0.99f, 1e-6f) == 0.25f);  // dt <= 1e-5 ignored
        CHECK(oe.filter(0.99f, kInf) == 0.25f);   // +Inf dt ignored
        CHECK(oe.filter(0.99f, -kInf) == 0.25f);  // -Inf dt ignored
        CHECK(oe.filter(-kInf, 0.033f) == 0.25f); // -Inf x ignored
        const float stepped = oe.filter(0.75f, 0.033f);
        CHECK(stepped > 0.25f && stepped < 0.75f);
        oe.reset();
        CHECK(!oe.initialized());
        CHECK(oe.filter(0.80f, 0.033f) == 0.80f);

        // Mixed valid + invalid FaceBoxes (NaN, Inf, inverted, negative score): selects the valid one!
        AutoFramer f;
        FaceBox inv_box{300.0f, 200.0f, 250.0f, 250.0f, 0.99f, false, {}};
        FaceBox nan_box{kNaN, 200.0f, 300.0f, 300.0f, 0.99f, false, {}};
        FaceBox neg_score{200.0f, 200.0f, 300.0f, 300.0f, -0.1f, false, {}};
        FaceBox inf_box{kInf, 200.0f, 300.0f, 300.0f, 0.99f, false, {}};
        FaceBox good_box{500.0f, 250.0f, 620.0f, 390.0f, 0.80f, false, {}};
        auto r_mix = f.update({inv_box, nan_box, neg_score, inf_box, good_box}, 1280, 720, 1000);
        CHECK(r_mix.tracked_face_index == 4);

        // crop_and_resize_rgb: null/zero dims, negative/zero/oversized CropRect, and exact 1:1 fast path
        std::vector<uint8_t> srgb(64 * 48 * 3, 77);
        std::vector<uint8_t> drgb(64 * 48 * 3, 0);
        crop_and_resize_rgb(nullptr, 64, 48, CropRect{0, 0, 64, 48}, drgb.data(), 64, 48);
        crop_and_resize_rgb(srgb.data(), 64, 48, CropRect{0, 0, 64, 48}, nullptr, 64, 48);
        crop_and_resize_rgb(srgb.data(), 0, 48, CropRect{0, 0, 64, 48}, drgb.data(), 64, 48);
        crop_and_resize_rgb(srgb.data(), 64, 48, CropRect{0, 0, 64, 48}, drgb.data(), 64, 0);
        CHECK(drgb[0] == 0);

        // Exact 1:1 fast path copies every byte verbatim
        for (size_t i = 0; i < srgb.size(); ++i) srgb[i] = static_cast<uint8_t>(i & 0xFF);
        crop_and_resize_rgb(srgb.data(), 64, 48, CropRect{0.0f, 0.0f, 64.0f, 48.0f}, drgb.data(), 64, 48);
        CHECK(drgb == srgb);

        // Degenerate zero/negative/oversized CropRect clamps safely without UB
        std::vector<uint8_t> small_out(16 * 16 * 3, 0);
        std::fill(srgb.begin(), srgb.end(), 123);
        crop_and_resize_rgb(srgb.data(), 64, 48, CropRect{-100.0f, -50.0f, 0.0f, -10.0f}, small_out.data(), 16, 16);
        CHECK(small_out[0] == 123);
        crop_and_resize_rgb(srgb.data(), 64, 48, CropRect{999.0f, 999.0f, 5000.0f, 5000.0f}, small_out.data(), 16, 16);
        CHECK(small_out[0] == 123);
    }

    // 19. AsyncVideoWorker rapid start/submit/stop cycles & undersized buffer rejection
    {
        ObsServer srv;
        ServerConfig scfg;
        scfg.camera_enabled = true;
        scfg.emotion_enabled = false;
        scfg.reactions_enabled = false;
        const int port = start_test_server(srv, scfg, 18865);

        AsyncVideoWorker worker;
        CHECK(!worker.start(nullptr, 64, 48, 85));
        CHECK(!worker.start(&srv, 0, 48, 85));
        CHECK(!worker.start(&srv, 64, -1, 85));
        CHECK(!worker.start(&srv, -8, -8, 85));
        CHECK(!worker.is_running());

        std::vector<uint8_t> valid_rgb(64 * 48 * 3, 160);
        std::vector<uint8_t> undersized_rgb(64 * 48 * 3 - 1, 90);
        // Submit while stopped is a no-op
        worker.submit(valid_rgb, 64, 48, CropRect{0, 0, 64, 48});

        CHECK(worker.start(&srv, 64, 48, 85));
        CHECK(worker.is_running());
        // Undersized buffer & invalid dims safely rejected (must never read OOB under ASan)
        worker.submit(undersized_rgb, 64, 48, CropRect{0, 0, 64, 48});
        worker.submit(valid_rgb, 0, 48, CropRect{0, 0, 64, 48});
        worker.submit(valid_rgb, 64, -4, CropRect{0, 0, 64, 48});
        // Valid frame encodes and publishes JPEG to /snapshot.jpg
        worker.submit(valid_rgb, 64, 48, CropRect{0, 0, 64, 48});
        bool snap_ok = false;
        for (int i = 0; i < 40; ++i) {
            const std::string resp = http_request(port, "GET", "/snapshot.jpg");
            if (resp.find("200 OK") != std::string::npos &&
                resp.find("Content-Type: image/jpeg") != std::string::npos) {
                snap_ok = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(snap_ok);
        CHECK(worker.encode_error_count() == 0);

        // Rapid start/submit/stop cycles
        for (int iter = 0; iter < 30; ++iter) {
            CHECK(worker.start(&srv, 32, 24, 80));
            worker.submit(undersized_rgb, 64, 48, CropRect{0, 0, 64, 48});
            worker.submit(valid_rgb, 64, 48, CropRect{0, 0, 64, 48});
            worker.stop();
            CHECK(!worker.is_running());
        }
        srv.stop();
    }

    // 20. JpegEncoder edge cases (invalid dims, quality clamping, buffer grow & shrink reuse)
    {
        JpegEncoder enc;
        std::vector<uint8_t> out;
        std::string jerr;

        CHECK(!enc.encode_rgb(nullptr, 64, 48, 85, out, jerr));
        std::vector<uint8_t> buf16(16, 0);
        CHECK(!enc.encode_rgb(buf16.data(), 0, 48, 85, out, jerr));
        CHECK(!enc.encode_rgb(buf16.data(), 64, 0, 85, out, jerr));
        CHECK(!enc.encode_rgb(buf16.data(), -8, 48, 85, out, jerr));
        CHECK(!enc.encode_rgb(buf16.data(), 100000, 100000, 85, out, jerr));

        // Quality clamping (below 30 and above 98 both encode valid JPEG) + buffer grow & shrink reuse
        std::vector<uint8_t> small_rgb(32 * 24 * 3, 140);
        std::vector<uint8_t> large_rgb(320 * 240 * 3, 90);
        for (size_t i = 0; i < large_rgb.size(); ++i) {
            large_rgb[i] = static_cast<uint8_t>((i * 31) & 0xFF);
        }
        CHECK(enc.encode_rgb(small_rgb.data(), 32, 24, 1, out, jerr));
        CHECK(out.size() > 64 && out[0] == 0xFF && out[1] == 0xD8 &&
              out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9);
        const size_t q_low_sz = out.size();

        CHECK(enc.encode_rgb(large_rgb.data(), 320, 240, 100, out, jerr));
        CHECK(out.size() > q_low_sz && out[0] == 0xFF && out[1] == 0xD8 &&
              out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9);

        // Shrink back to small frame reusing grown buffer
        CHECK(enc.encode_rgb(small_rgb.data(), 32, 24, 98, out, jerr));
        CHECK(out.size() > 64 && out[0] == 0xFF && out[1] == 0xD8 &&
              out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9);
    }

    std::cout << "All auto-framer, CLI, JPEG, and decoupled ObsServer tests passed!\n";
    return 0;
}
