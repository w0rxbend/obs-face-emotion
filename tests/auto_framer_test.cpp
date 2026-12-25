#include "capture/jpeg_encoder.hpp"
#include "capture/video_worker.hpp"
#include "features/auto_framer.hpp"
#include "features/frame_motion.hpp"
#include "server/obs_server.hpp"
#include "test_http_helpers.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

int main() {
    using namespace ofe;

    // 1. Parsers and output dimensions
    float ar = 0.0f;
    std::string err;
    CHECK(parse_aspect_ratio("auto", ar, err) && ar == 0.0f);
    CHECK(parse_aspect_ratio("16:9", ar, err) && std::abs(ar - 16.0f / 9.0f) < 1e-4f);
    CHECK(parse_aspect_ratio("1:1", ar, err) && std::abs(ar - 1.0f) < 1e-4f);
    CHECK(parse_aspect_ratio("9:16", ar, err) && std::abs(ar - 9.0f / 16.0f) < 1e-4f);
    CHECK(parse_aspect_ratio("0.2", ar, err) && std::abs(ar - 0.2f) < 1e-5f);
    CHECK(parse_aspect_ratio("5.0", ar, err) && std::abs(ar - 5.0f) < 1e-5f);
    CHECK(!parse_aspect_ratio("0.19", ar, err));
    CHECK(!parse_aspect_ratio("5.01", ar, err));
    CHECK(!parse_aspect_ratio("0:9", ar, err));
    CHECK(!parse_aspect_ratio("bogus", ar, err));
    CHECK(!parse_aspect_ratio("inf:inf", ar, err));
    CHECK(!parse_aspect_ratio("nan", ar, err));
    CHECK(!parse_aspect_ratio("16:9abc", ar, err));
    CHECK(!parse_aspect_ratio("1.5x", ar, err));

    int fw = 0, fh = 0;
    CHECK(parse_frame_size("auto", fw, fh, err) && fw == 0 && fh == 0);
    CHECK(parse_frame_size("720x720", fw, fh, err) && fw == 720 && fh == 720);
    CHECK(!parse_frame_size("10x10", fw, fh, err));
    CHECK(!parse_frame_size("1280", fw, fh, err));
    CHECK(!parse_frame_size("1280x720px", fw, fh, err));
    CHECK(!parse_frame_size("1280x720x2", fw, fh, err));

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

    // 14. OneEuroFilter, AutoFramer numerical safety, motion decay & disappearance, resolution change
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
        auto s_static = meter.update(f2.data(), 128, 72, 1100);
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

        // Backwards timestamp guard, null/undersized input safety, and exact 32x18 grid boundary
        auto s_back = meter.update(make_blob(128, 72, 48, 44, 28, 20).data(), 128, 72, 6000);
        CHECK(std::abs(s_back.vy - s_up.vy) < 1e-4f);
        auto s_null = meter.update(nullptr, 128, 72, 6100);
        CHECK(s_null.energy == 0.0f && s_null.vx == 0.0f && s_null.vy == 0.0f);
        std::vector<uint8_t> tiny_rgb(16 * 16 * 3, 255);
        auto s_tiny = meter.update(tiny_rgb.data(), 16, 16, 6133);
        CHECK(s_tiny.energy == 0.0f && s_tiny.vx == 0.0f && s_tiny.vy == 0.0f);

        // Exact 32x18 boundary: 31x18 and 32x17 rejected; 32x18 accepted and measures motion
        meter.reset();
        std::vector<uint8_t> b31x18(31 * 18 * 3, 240);
        std::vector<uint8_t> b32x17(32 * 17 * 3, 240);
        auto s_31x18 = meter.update(b31x18.data(), 31, 18, 7000);
        CHECK(s_31x18.energy == 0.0f && s_31x18.vx == 0.0f && s_31x18.vy == 0.0f);
        auto s_32x17 = meter.update(b32x17.data(), 32, 17, 7033);
        CHECK(s_32x17.energy == 0.0f && s_32x17.vx == 0.0f && s_32x17.vy == 0.0f);

        auto g0 = make_blob(32, 18, 2, 4, 8, 10);
        auto g1 = make_blob(32, 18, 12, 4, 8, 10);
        auto g2 = make_blob(32, 18, 22, 4, 8, 10);
        CHECK(meter.update(g0.data(), 32, 18, 7100).energy == 0.0f);
        auto s_32_1 = meter.update(g1.data(), 32, 18, 7133);
        auto s_32_2 = meter.update(g2.data(), 32, 18, 7166);
        CHECK(s_32_1.energy > 0.1f);
        CHECK(s_32_2.energy > 0.1f && s_32_2.vx > 0.15f);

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

    // 21. Core numeric/UBSan hardening: compute_max_crop aspect clamping, lost_hold_ms overflow safety,
    //     pre-filter reset before ±18% clamp, face_dt vs frame dt, portrait width spike rejection,
    //     FrameMotionMeter backwards timestamp preservation, and smoothstep01 / blend_frame_motion
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();

        // compute_output_dimensions safely handles NaN/Inf/extreme aspect ratios & src_w <= 0
        int ow2 = 0, oh2 = 0;
        compute_output_dimensions(1280, 720, kNaN, 0, 0, ow2, oh2);
        CHECK(ow2 == 1280 && oh2 == 720);
        compute_output_dimensions(1280, 720, kInf, 0, 0, ow2, oh2);
        CHECK(ow2 == 1280 && oh2 == 720);
        compute_output_dimensions(1280, 720, 0.2f, 0, 0, ow2, oh2);
        CHECK(ow2 == 144 && oh2 == 720);
        compute_output_dimensions(1280, 720, 5.0f, 0, 0, ow2, oh2);
        CHECK(ow2 == 1280 && oh2 == 256);
        compute_output_dimensions(1280, 720, 1e-9f, 0, 0, ow2, oh2);
        CHECK(ow2 >= 64 && oh2 == 720 && ow2 == 144); // clamped to ar=0.2 -> 720*0.2=144
        compute_output_dimensions(1280, 720, 1e9f, 0, 0, ow2, oh2);
        CHECK(ow2 == 1280 && oh2 == 256); // clamped to ar=5.0 -> 1280/5=256
        compute_output_dimensions(0, -10, 1.0f, 0, 0, ow2, oh2);
        CHECK(ow2 == 64 && oh2 == 64);

        // AutoFramer handles +Inf / 0.2 / 5.0 / out-of-range aspect ratios cleanly
        for (float test_ar : {kInf, 0.05f, 0.2f, 5.0f, 20.0f}) {
            AutoFrameConfig acfg;
            acfg.target_aspect = test_ar;
            AutoFramer af(acfg);
            if (!std::isfinite(test_ar)) {
                CHECK(af.config().target_aspect == 0.0f);
            } else {
                CHECK(af.config().target_aspect >= 0.2f && af.config().target_aspect <= 5.0f);
            }
            auto ra = af.update({center_face}, 1280, 720, 1000);
            CHECK(std::isfinite(ra.crop_px.x) && std::isfinite(ra.crop_px.y));
            CHECK(std::isfinite(ra.crop_px.w) && std::isfinite(ra.crop_px.h));
            CHECK(ra.crop_px.x >= 0.0f && ra.crop_px.y >= 0.0f);
            CHECK(ra.crop_px.x + ra.crop_px.w <= 1280.01f);
            CHECK(ra.crop_px.y + ra.crop_px.h <= 720.01f);
            CHECK(std::isfinite(ra.state.zoom) && ra.state.zoom >= 0.99f);
        }

        // src_w <= 0 / src_h <= 0 safety in AutoFramer::update (both enabled & disabled)
        for (bool en : {true, false}) {
            AutoFrameConfig zcfg;
            zcfg.enabled = en;
            AutoFramer zf(zcfg);
            auto rz0 = zf.update({center_face}, 0, 720, 1000);
            auto rz1 = zf.update({center_face}, -100, -50, 1033);
            for (const auto& rz : {rz0, rz1}) {
                CHECK(std::isfinite(rz.crop_px.x) && std::isfinite(rz.crop_px.y));
                CHECK(std::isfinite(rz.crop_px.w) && std::isfinite(rz.crop_px.h));
                CHECK(std::isfinite(rz.state.x) && std::isfinite(rz.state.y));
                CHECK(std::isfinite(rz.state.w) && std::isfinite(rz.state.h));
                CHECK(std::isfinite(rz.state.zoom));
                CHECK(std::isfinite(rz.state.motion_energy));
            }
        }

        // Mid-tracking resolution change (1280x720 -> 640x480 -> 1920x1080) resets filters cleanly
        {
            AutoFrameConfig rcfg;
            AutoFramer res_framer(rcfg);
            FaceBox f720{580.0f, 240.0f, 700.0f, 380.0f, 0.98f, false, {}};
            auto r1 = res_framer.update({f720}, 1280, 720, 1000);
            auto r2 = res_framer.update({f720}, 1280, 720, 1033);
            CHECK(r1.state.tracking && r2.state.tracking);

            FaceBox f480{260.0f, 160.0f, 360.0f, 280.0f, 0.98f, false, {}};
            auto r3 = res_framer.update({f480}, 640, 480, 1066);
            CHECK(r3.state.tracking);
            CHECK(r3.crop_px.x >= 0.0f && r3.crop_px.y >= 0.0f);
            CHECK(r3.crop_px.x + r3.crop_px.w <= 640.01f);
            CHECK(r3.crop_px.y + r3.crop_px.h <= 480.01f);
            CHECK(std::isfinite(r3.state.zoom) && r3.state.zoom >= 0.99f);
            CHECK(std::abs(r3.state.motion_vx) < 0.05f); // no fake velocity spike across res change

            FaceBox f1080{860.0f, 380.0f, 1060.0f, 620.0f, 0.98f, false, {}};
            auto r4 = res_framer.update({f1080}, 1920, 1080, 1100);
            CHECK(r4.state.tracking);
            CHECK(r4.crop_px.x >= 0.0f && r4.crop_px.y >= 0.0f);
            CHECK(r4.crop_px.x + r4.crop_px.w <= 1920.01f);
            CHECK(r4.crop_px.y + r4.crop_px.h <= 1080.01f);
        }

        // lost_hold_ms = INT64_MAX clamped to 600000 and no overflow when face never seen or near INT64_MAX
        AutoFrameConfig huge_lost;
        huge_lost.lost_hold_ms = std::numeric_limits<int64_t>::max();
        AutoFramer hf(huge_lost);
        CHECK(hf.config().lost_hold_ms == 600000);
        auto r_nof1 = hf.update({}, 1280, 720, 1000);
        auto r_nof2 = hf.update({}, 1280, 720, 1033);
        CHECK(!r_nof1.state.holding && !r_nof2.state.holding);
        const int64_t near_max = std::numeric_limits<int64_t>::max() - 100;
        auto r_nm1 = hf.update({center_face}, 1280, 720, near_max);
        auto r_nm2 = hf.update({}, 1280, 720, near_max + 33);
        CHECK(r_nm1.state.tracking && r_nm2.state.holding);

        // Long disappearance (> lost_hold_ms) resets pre-filters BEFORE ±18% scale clamp
        {
            AutoFrameConfig rcfg;
            rcfg.face_fill = 0.35f;
            rcfg.min_zoom = 1.0f;
            rcfg.max_zoom = 3.0f;
            rcfg.smooth_tau_sec = 0.05f;
            rcfg.deadzone = 0.0f;
            rcfg.lost_hold_ms = 500;
            AutoFramer rf(rcfg);

            // Start with small face (box 80x100)
            FaceBox small_f{600.0f, 300.0f, 680.0f, 400.0f, 0.98f, false, {}};
            rf.update({small_f}, 1280, 720, 1000);
            // Disappear for > 500ms while frames keep ticking at 30fps
            for (int t = 1033; t <= 1700; t += 33) {
                rf.update({}, 1280, 720, t);
            }
            // Reappear with 2.5x larger face (box 200x250); pre-filter reset must adopt full scale immediately
            // (not clamped to 1.18x of the stale small_f scale!).
            FaceBox big_f{540.0f, 235.0f, 740.0f, 485.0f, 0.98f, false, {}};
            auto r_re = rf.update({big_f}, 1280, 720, 1733);
            // Drive spring quickly toward target so crop reflects the un-clamped large scale
            for (int k = 1; k <= 30; ++k) {
                r_re = rf.update({big_f}, 1280, 720, 1733 + k * 33);
            }
            CHECK(r_re.crop_px.h > 650.0f);
        }

        // 500ms occlusion (<= lost_hold_ms) while frames tick at 33ms uses face_dt=0.50s (>= 0.15s),
        // so ±18% single-frame outlier clamp does NOT block accurate scale re-acquisition!
        {
            AutoFrameConfig scfg;
            scfg.face_fill = 0.35f;
            scfg.min_zoom = 1.0f;
            scfg.max_zoom = 3.0f;
            scfg.smooth_tau_sec = 0.05f;
            scfg.deadzone = 0.0f;
            scfg.lost_hold_ms = 2000;
            AutoFramer sf_occ(scfg);
            AutoFramer sf_cont(scfg);

            FaceBox small_f{600.0f, 300.0f, 680.0f, 400.0f, 0.98f, false, {}};
            FaceBox big_f{540.0f, 235.0f, 740.0f, 485.0f, 0.98f, false, {}};
            auto g0 = sf_occ.update({small_f}, 1280, 720, 1000);
            sf_cont.update({small_f}, 1280, 720, 1000);
            for (int k = 1; k <= 15; ++k) { // ~500ms occlusion
                sf_occ.update({}, 1280, 720, 1000 + k * 33);
                sf_cont.update({small_f}, 1280, 720, 1000 + k * 33);
            }
            // At t=1500, frame dt is 5ms for both, but sf_occ has face_dt=500ms (>= 150ms)
            // whereas sf_cont has face_dt=5ms (< 150ms, triggering ±18% clamp).
            auto r_occ = sf_occ.update({big_f}, 1280, 720, 1500);
            auto r_cont = sf_cont.update({big_f}, 1280, 720, 1500);
            // Advance a few frames to let spring track the re-acquired scale
            for (int k = 1; k <= 4; ++k) {
                r_occ = sf_occ.update({big_f}, 1280, 720, 1500 + k * 33);
                r_cont = sf_cont.update({big_f}, 1280, 720, 1500 + k * 33);
            }
            CHECK(r_occ.crop_px.h > g0.crop_px.h + 40.0f);
            CHECK(r_occ.crop_px.h > r_cont.crop_px.h + 15.0f);
        }

        // Portrait (9:16) width-constrained crop rejects single-frame box_w outlier spike
        {
            AutoFrameConfig pcfg;
            pcfg.target_aspect = 9.0f / 16.0f;
            pcfg.face_fill = 0.34f;
            pcfg.min_zoom = 1.0f;
            pcfg.max_zoom = 3.0f;
            pcfg.smooth_tau_sec = 0.10f;
            pcfg.deadzone = 0.0f;
            AutoFramer pf(pcfg);

            // Wide-ish face in 9:16 where width constraint dominates height
            FaceBox normal_f{570.0f, 290.0f, 710.0f, 410.0f, 0.98f, false, {}}; // w=140, h=120
            auto p0 = pf.update({normal_f}, 1280, 720, 1000);
            auto p1 = pf.update({normal_f}, 1280, 720, 1033);
            // Single-frame 2.5x box_w glitch
            FaceBox spike_f{465.0f, 290.0f, 815.0f, 410.0f, 0.98f, false, {}}; // w=350, h=120
            auto p_spike = pf.update({spike_f}, 1280, 720, 1066);
            // With width constraint routed through ±18% clamp + 1-Euro filter, single-frame crop_h jump is tiny
            CHECK(p_spike.crop_px.h - p1.crop_px.h < 25.0f);
            (void)p0;
        }

        // FrameMotionMeter backwards timestamp does NOT corrupt prev_ or last_ms_
        {
            FrameMotionMeter meter;
            std::vector<uint8_t> dark(128 * 72 * 3, 20);
            std::vector<uint8_t> bright(128 * 72 * 3, 240);

            (void)meter.update(dark.data(), 128, 72, 1000);
            auto s1 = meter.update(dark.data(), 128, 72, 1033);
            CHECK(s1.energy == 0.0f);

            // Out-of-order bright frame at earlier timestamp 990 must NOT overwrite prev_ (dark) or last_ms_ (1033)
            auto s_old = meter.update(bright.data(), 128, 72, 990);
            CHECK(s_old.energy == 0.0f);

            // Next normal frame is still dark at 1066 -> diff against preserved dark prev_ must be 0!
            auto s_next = meter.update(dark.data(), 128, 72, 1066);
            CHECK(s_next.energy == 0.0f);
        }

        // ofe::smoothstep01 & ofe::blend_frame_motion unit tests (including NaN/Inf safety)
        {
            CHECK(smoothstep01(0.0f, 1.0f, -0.5f) == 0.0f);
            CHECK(smoothstep01(0.0f, 1.0f, 0.0f) == 0.0f);
            CHECK(std::abs(smoothstep01(0.0f, 1.0f, 0.5f) - 0.5f) < 1e-6f);
            CHECK(smoothstep01(0.0f, 1.0f, 1.0f) == 1.0f);
            CHECK(smoothstep01(0.0f, 1.0f, 2.0f) == 1.0f);
            CHECK(smoothstep01(0.5f, 0.5f, 0.4f) == 0.0f);
            CHECK(smoothstep01(0.5f, 0.5f, 0.5f) == 1.0f);
            CHECK(smoothstep01(kNaN, 1.0f, 0.5f) == 0.0f);
            CHECK(smoothstep01(0.0f, 1.0f, kNaN) == 0.0f);

            // Body motion dominates when face is still
            FramingState st_still{};
            FrameMotionSample body_wave{0.8f, 0.75f, -0.25f};
            blend_frame_motion(st_still, body_wave);
            CHECK(std::abs(st_still.motion_energy - 0.8f) < 1e-5f);
            CHECK(std::abs(st_still.motion_vx - 0.6f) < 1e-5f);
            CHECK(std::abs(st_still.motion_vy - (-0.2f)) < 1e-5f);

            // Fast face motion dominates over body velocity
            FramingState st_face{};
            st_face.motion_energy = 0.5f;
            st_face.motion_vx = -0.6f;
            st_face.motion_vy = 0.0f;
            blend_frame_motion(st_face, body_wave);
            CHECK(std::abs(st_face.motion_energy - 0.8f) < 1e-5f);
            CHECK(std::abs(st_face.motion_vx - (-0.6f)) < 1e-5f);

            // Non-finite inputs are sanitized to finite clamped values
            FramingState st_nan{};
            st_nan.motion_energy = kNaN;
            st_nan.motion_vx = kInf;
            st_nan.motion_vy = -kInf;
            FrameMotionSample body_nan{kNaN, kInf, kNaN};
            blend_frame_motion(st_nan, body_nan);
            CHECK(std::isfinite(st_nan.motion_energy) && st_nan.motion_energy >= 0.0f && st_nan.motion_energy <= 1.0f);
            CHECK(std::isfinite(st_nan.motion_vx) && st_nan.motion_vx >= -1.0f && st_nan.motion_vx <= 1.0f);
            CHECK(std::isfinite(st_nan.motion_vy) && st_nan.motion_vy >= -1.0f && st_nan.motion_vy <= 1.0f);
        }
    }

    // 22. Batch B2-core boundary & UBSan tests: lost_hold_ms==0, extreme source auto-aspect,
    //     portrait 4K / 4096x3072 output dims, deadzone==0 zoom tracking, backwards timestamps,
    //     OneEuroFilter sanitization/overflow, FrameMotionMeter dup-ts/high-FPS/int64 spans
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();
        constexpr int64_t kI64Min = std::numeric_limits<int64_t>::min();
        constexpr int64_t kI64Max = std::numeric_limits<int64_t>::max();

        // (a) lost_hold_ms == 0 preserves 1-Euro smoothing & ±18% outlier clamp during continuous tracking,
        //     and still resets filters cleanly after face disappears and enters post-hold zoom-out
        {
            AutoFrameConfig zcfg;
            zcfg.face_fill = 0.35f;
            zcfg.min_zoom = 1.0f;
            zcfg.max_zoom = 3.0f;
            zcfg.smooth_tau_sec = 0.05f;
            zcfg.deadzone = 0.0f;
            zcfg.lost_hold_ms = 0;
            AutoFramer zf(zcfg);

            FaceBox base_f{590.0f, 290.0f, 690.0f, 410.0f, 0.98f, false, {}}; // 100x120
            auto z0 = zf.update({base_f}, 1280, 720, 1000);
            auto z1 = zf.update({base_f}, 1280, 720, 1033);
            // Single-frame 2.5x scale spike while continuously tracking -> damped by ±18% clamp + 1-Euro
            FaceBox spike_f{515.0f, 200.0f, 765.0f, 500.0f, 0.98f, false, {}}; // 250x300
            auto z_spike = zf.update({spike_f}, 1280, 720, 1066);
            CHECK(z_spike.crop_px.h - z1.crop_px.h < 40.0f);

            // Disappear for 1 frame -> enters post-hold zoom-out immediately (lost_hold_ms == 0)
            auto z_lost = zf.update({}, 1280, 720, 1100);
            CHECK(!z_lost.state.tracking && !z_lost.state.holding);

            // Reappear with large face -> face_lost_expired_ resets filters cleanly (no stale scale clamp)
            auto z_re = zf.update({spike_f}, 1280, 720, 1133);
            for (int k = 1; k <= 25; ++k) {
                z_re = zf.update({spike_f}, 1280, 720, 1133 + k * 33);
            }
            CHECK(z_re.crop_px.h > 680.0f);
            (void)z0;
        }

        // (b) Extreme source auto-aspect (100x1000 and 1280x100) preserves full source dimensions
        {
            struct ExtremeCase {
                int w;
                int h;
            };
            for (const auto& ec : {ExtremeCase{100, 1000}, ExtremeCase{1280, 100}}) {
                for (bool en : {false, true}) {
                    AutoFrameConfig ecfg;
                    ecfg.enabled = en;
                    ecfg.target_aspect = 0.0f; // auto
                    ecfg.min_zoom = 1.0f;
                    ecfg.max_zoom = 2.4f;
                    AutoFramer ef(ecfg);

                    auto r_full = ef.update({}, ec.w, ec.h, 1000);
                    CHECK(std::abs(r_full.crop_px.w - static_cast<float>(ec.w)) < 1e-2f);
                    CHECK(std::abs(r_full.crop_px.h - static_cast<float>(ec.h)) < 1e-2f);
                    CHECK(std::abs(r_full.state.zoom - 1.0f) < 1e-3f);

                    FaceBox fb{ec.w * 0.3f, ec.h * 0.3f, ec.w * 0.7f, ec.h * 0.7f, 0.95f, false, {}};
                    auto r_tr = ef.update({fb}, ec.w, ec.h, 1033);
                    CHECK(std::isfinite(r_tr.crop_px.x) && std::isfinite(r_tr.crop_px.y));
                    CHECK(std::isfinite(r_tr.crop_px.w) && std::isfinite(r_tr.crop_px.h));
                    CHECK(r_tr.crop_px.x >= 0.0f && r_tr.crop_px.y >= 0.0f);
                    CHECK(r_tr.crop_px.x + r_tr.crop_px.w <= static_cast<float>(ec.w) + 1e-2f);
                    CHECK(r_tr.crop_px.y + r_tr.crop_px.h <= static_cast<float>(ec.h) + 1e-2f);
                }
            }
        }

        // (c) compute_output_dimensions() uniform scaling for portrait 4K & >4K sources
        {
            int w = 0, h = 0;
            // Portrait 4K (2160x3840) scales uniformly to 1214x2160 preserving 9:16
            compute_output_dimensions(2160, 3840, 0.0f, 0, 0, w, h);
            CHECK(w == 1214 && h == 2160);
            CHECK(std::abs((static_cast<float>(w) / static_cast<float>(h)) - (2160.0f / 3840.0f)) < 0.01f);

            // 4096x3072 (4:3) scales uniformly to 2880x2160 preserving exact 4:3
            compute_output_dimensions(4096, 3072, 0.0f, 0, 0, w, h);
            CHECK(w == 2880 && h == 2160);

            // DCI 4K (4096x2160) scales uniformly to 3840x2024
            compute_output_dimensions(4096, 2160, 0.0f, 0, 0, w, h);
            CHECK(w == 3840 && h == 2024);

            // 8K 16:9 scales to 3840x2160
            compute_output_dimensions(7680, 4320, 16.0f / 9.0f, 0, 0, w, h);
            CHECK(w == 3840 && h == 2160);
        }

        // (d) --frame-deadzone 0 disables BOTH pan and zoom deadzones (tracks <6% zoom changes)
        {
            AutoFrameConfig dz0_cfg;
            dz0_cfg.face_fill = 0.35f;
            dz0_cfg.min_zoom = 1.0f;
            dz0_cfg.max_zoom = 2.5f;
            dz0_cfg.smooth_tau_sec = 0.12f;
            dz0_cfg.deadzone = 0.0f;

            AutoFrameConfig dz_def_cfg = dz0_cfg;
            dz_def_cfg.deadzone = 0.045f;

            AutoFramer f_dz0(dz0_cfg);
            AutoFramer f_def(dz_def_cfg);

            // Initial face 100x140 -> crop_h ~ 400px
            FaceBox f_init{590.0f, 250.0f, 690.0f, 390.0f, 0.98f, false, {}};
            auto r0_dz0 = f_dz0.update({f_init}, 1280, 720, 1000);
            auto r0_def = f_def.update({f_init}, 1280, 720, 1000);

            // Grow face by 3.5% (well below the old hardcoded 6% zoom deadzone)
            FaceBox f_grow{588.25f, 247.55f, 691.75f, 392.45f, 0.98f, false, {}};
            FramingResult r_dz0 = r0_dz0;
            FramingResult r_def = r0_def;
            for (int k = 1; k <= 40; ++k) {
                r_dz0 = f_dz0.update({f_grow}, 1280, 720, 1000 + k * 33);
                r_def = f_def.update({f_grow}, 1280, 720, 1000 + k * 33);
            }
            CHECK(r_dz0.crop_px.h > r0_dz0.crop_px.h + 8.0f);
            CHECK(std::abs(r_def.crop_px.h - r0_def.crop_px.h) < 1e-3f);
        }

        // (e) OneEuroFilter parameter sanitization and derivative/cutoff overflow safety
        {
            for (const auto& params : std::vector<std::array<float, 3>>{
                     {kNaN, kNaN, kNaN},
                     {kInf, kInf, kInf},
                     {-1.0f, -2.0f, -1.0f},
                     {0.0f, 0.0f, 0.0f},
                 }) {
                OneEuroFilter sf(params[0], params[1], params[2]);
                const float y0 = sf.filter(0.2f, 0.033f);
                const float y1 = sf.filter(0.8f, 0.033f);
                CHECK(std::isfinite(y0) && std::abs(y0 - 0.2f) < 1e-6f);
                CHECK(std::isfinite(y1) && y1 > 0.2f && y1 <= 0.8f);
            }

            // Extreme jump overflowing (x - x_hat_) / dt to +Inf must stay finite & recover cleanly
            OneEuroFilter ovf(0.55f, 2.5f, 1.0f);
            CHECK(std::isfinite(ovf.filter(-1e38f, 0.033f)));
            const float v_jump = ovf.filter(1e38f, 0.001f);
            CHECK(std::isfinite(v_jump));
            const float v_rec = ovf.filter(0.5f, 0.033f);
            CHECK(std::isfinite(v_rec) && std::abs(v_rec - 0.5f) < 1e-3f);
            const float v_next = ovf.filter(0.6f, 0.033f);
            CHECK(std::isfinite(v_next) && v_next > 0.5f && v_next <= 0.6f);

            // Finite dx with large beta overflowing cutoff = min_cutoff + beta * |dx_hat| to +Inf
            OneEuroFilter ovf_beta(0.55f, 1e4f, 1.0f);
            CHECK(std::isfinite(ovf_beta.filter(0.0f, 0.033f)));
            CHECK(std::isfinite(ovf_beta.filter(1e36f, 0.033f)));
            CHECK(std::isfinite(ovf_beta.filter(1.0f, 0.033f)));
        }

        // (f) AutoFramer backwards timestamps never rewind last_ms_, last_face_ms_, or motion_*_ms_/motion_prev_*
        {
            AutoFrameConfig bcfg;
            bcfg.deadzone = 0.0f;
            bcfg.smooth_tau_sec = 0.15f;
            AutoFramer bf(bcfg);

            auto mk = [](float cx) {
                return FaceBox{cx - 60.0f, 260.0f, cx + 60.0f, 400.0f, 0.96f, false, {}};
            };
            bf.update({mk(400.0f)}, 1280, 720, 1000);
            FramingResult r_fwd{};
            for (int i = 1; i <= 5; ++i) {
                r_fwd = bf.update({mk(400.0f + i * 35.0f)}, 1280, 720, 1000 + i * 33);
            }
            CHECK(r_fwd.state.motion_vx > 0.20f);
            const float saved_x = r_fwd.crop_px.x;
            const float saved_vx = r_fwd.state.motion_vx;

            // Inject out-of-order backwards timestamp with face on far left:
            // must NOT rewind timestamps, shift crop, or clobber motion_prev_*
            auto r_back = bf.update({mk(100.0f)}, 1280, 720, 900);
            CHECK(std::abs(r_back.crop_px.x - saved_x) < 1e-4f);
            CHECK(std::abs(r_back.state.motion_vx - saved_vx) < 1e-4f);

            // Also test backwards timestamp with empty face list
            auto r_back_empty = bf.update({}, 1280, 720, 950);
            CHECK(std::abs(r_back_empty.crop_px.x - saved_x) < 1e-4f);
            CHECK(r_back_empty.state.holding);

            // Next forward frame continues moving right cleanly with positive velocity
            auto r_next = bf.update({mk(610.0f)}, 1280, 720, 1198);
            CHECK(r_next.state.motion_vx > 0.20f);
            CHECK(r_next.crop_px.x >= saved_x);
        }

        // (g) FrameMotionMeter: duplicate-ts preserves prev_, high-FPS (>250 FPS) computes velocity,
        //     and wide signed int64 spans are UBSan-clean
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

            // Duplicate timestamp must NOT overwrite prev_
            FrameMotionMeter meter;
            std::vector<uint8_t> dark(128 * 72 * 3, 20);
            std::vector<uint8_t> bright(128 * 72 * 3, 240);
            (void)meter.update(dark.data(), 128, 72, 1000);
            auto d1 = meter.update(dark.data(), 128, 72, 1033);
            CHECK(d1.energy == 0.0f);
            auto d_dup = meter.update(bright.data(), 128, 72, 1033);
            CHECK(d_dup.energy == 0.0f);
            auto d_after = meter.update(dark.data(), 128, 72, 1066);
            CHECK(d_after.energy == 0.0f); // prev_ stayed dark, never clobbered by bright duplicate frame

            // High-FPS (500 FPS, 2ms intervals) must NOT starve velocity
            meter.reset();
            FrameMotionSample hi{};
            for (int step = 0; step <= 20; ++step) {
                auto frame = make_blob(128, 72, 8 + step * 4, 20, 24, 32);
                hi = meter.update(frame.data(), 128, 72, 2000 + step * 2);
            }
            CHECK(hi.energy > 0.1f);
            CHECK(hi.vx > 0.15f);

            // Wide signed int64 timestamp spans (INT64_MIN -> INT64_MAX -> INT64_MIN)
            meter.reset();
            auto w0 = meter.update(dark.data(), 128, 72, kI64Min);
            auto w1 = meter.update(bright.data(), 128, 72, kI64Max);
            auto w2 = meter.update(dark.data(), 128, 72, kI64Min);
            auto w3 = meter.update(bright.data(), 128, 72, kI64Max);
            for (const auto& ws : {w0, w1, w2, w3}) {
                CHECK(std::isfinite(ws.energy) && std::isfinite(ws.vx) && std::isfinite(ws.vy));
            }
        }

        // (h) AutoFramer wide signed int64 timestamp spans (enabled & disabled, face & empty)
        {
            for (bool en : {true, false}) {
                AutoFrameConfig wcfg;
                wcfg.enabled = en;
                AutoFramer wf(wcfg);
                auto r1 = wf.update({center_face}, 1280, 720, kI64Min);
                auto r2 = wf.update({center_face}, 1280, 720, kI64Max);
                auto r3 = wf.update({}, 1280, 720, kI64Min);
                auto r4 = wf.update({}, 1280, 720, kI64Max);
                for (const auto& r : {r1, r2, r3, r4}) {
                    CHECK(std::isfinite(r.crop_px.x) && std::isfinite(r.crop_px.w));
                    CHECK(std::isfinite(r.state.motion_vx) && std::isfinite(r.state.motion_energy));
                }
            }
        }

        // (i) OneEuroFilter::reset() zeroes x_hat_ & dx_hat_, AutoFramer high-FPS (>250 FPS)
        //     sub-4ms motion accumulation, duplicate-ts preservation, and post-reset backwards ts guard
        {
            OneEuroFilter rst_f;
            CHECK(std::abs(rst_f.filter(0.75f, 0.033f) - 0.75f) < 1e-6f);
            CHECK(rst_f.filter(0.95f, 0.033f) > 0.75f);
            rst_f.reset();
            CHECK(!rst_f.initialized());
            CHECK(rst_f.value() == 0.0f);

            // High-FPS (500 FPS, 2ms intervals) moving face accumulates displacement until >=4ms
            // instead of starving velocity or decaying motion to zero.
            auto mk = [](float cx) {
                return FaceBox{cx - 60.0f, 260.0f, cx + 60.0f, 400.0f, 0.96f, false, {}};
            };
            AutoFrameConfig hcfg;
            AutoFramer hf_fps(hcfg);
            FramingResult r_hi{};
            for (int step = 0; step <= 40; ++step) {
                r_hi = hf_fps.update({mk(300.0f + step * 8.0f)}, 1280, 720, 1000 + step * 2);
            }
            CHECK(r_hi.state.motion_vx > 0.25f);
            CHECK(r_hi.state.motion_energy > 0.30f);

            // Duplicate timestamp preserves motion state and motion_prev_* without decaying
            const float prev_vx = r_hi.state.motion_vx;
            const float prev_e = r_hi.state.motion_energy;
            auto r_dup = hf_fps.update({mk(300.0f + 40 * 8.0f)}, 1280, 720, 1000 + 40 * 2);
            CHECK(std::abs(r_dup.state.motion_vx - prev_vx) < 1e-6f);
            CHECK(std::abs(r_dup.state.motion_energy - prev_e) < 1e-6f);

            // Post-reset backwards timestamp cannot seed motion_prev_* with stale pre-reset coordinates
            AutoFramer r_back_framer(hcfg);
            r_back_framer.update({mk(200.0f)}, 1280, 720, 1000);
            r_back_framer.reset();
            // Out-of-order frame at t=990 (< last_ms_ == 1000) after reset:
            auto r_stale = r_back_framer.update({mk(1000.0f)}, 1280, 720, 990);
            CHECK(r_stale.state.motion_vx == 0.0f && r_stale.state.motion_energy == 0.0f);
            // Next forward frame at t=1033 with face at x=1000: MUST NOT emit a fake 200->1000 velocity spike!
            auto r_fresh = r_back_framer.update({mk(1000.0f)}, 1280, 720, 1033);
            CHECK(r_fresh.state.motion_vx == 0.0f && r_fresh.state.motion_energy == 0.0f);
        }
    }

    // 23. B07 coverage expansion: crop_and_resize_rgb bilinear/fractional/scale/1x1,
    //     AutoFramer::reset() deadzone unlock & no-face zoom-out, constructor clamps,
    //     huge finite FaceBox (+/-1e38f), and FrameMotionMeter diagonal motion + zero-snap decay
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();

        // (a) crop_and_resize_rgb: bilinear midpoint, gradient, fractional crop, upscale/downscale, and 1x1
        {
            // Bilinear 2x2 -> 1x1 exact midpoint average
            const uint8_t img2x2[2 * 2 * 3] = {
                0,   40,  100,   // (0,0)
                200, 80,  100,   // (1,0)
                0,   120, 200,   // (0,1)
                200, 160, 200,   // (1,1)
            };
            uint8_t mid1x1[3] = {0, 0, 0};
            crop_and_resize_rgb(img2x2, 2, 2, CropRect{0.0f, 0.0f, 2.0f, 2.0f}, mid1x1, 1, 1);
            CHECK(mid1x1[0] == 100 && mid1x1[1] == 100 && mid1x1[2] == 150);

            // 1x1 -> 1x1 and 1x1 -> 8x8 replication
            const uint8_t px1[3] = {42, 137, 219};
            uint8_t out1[3] = {0, 0, 0};
            crop_and_resize_rgb(px1, 1, 1, CropRect{0.0f, 0.0f, 1.0f, 1.0f}, out1, 1, 1);
            CHECK(out1[0] == 42 && out1[1] == 137 && out1[2] == 219);

            std::vector<uint8_t> out8x8(8 * 8 * 3, 0);
            crop_and_resize_rgb(px1, 1, 1, CropRect{0.0f, 0.0f, 1.0f, 1.0f}, out8x8.data(), 8, 8);
            for (int i = 0; i < 64; ++i) {
                CHECK(out8x8[i * 3 + 0] == 42 && out8x8[i * 3 + 1] == 137 && out8x8[i * 3 + 2] == 219);
            }

            // 8x8 -> 1x1 samples bilinear center average
            std::vector<uint8_t> grad8(8 * 8 * 3, 0);
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    uint8_t* p = &grad8[(y * 8 + x) * 3];
                    p[0] = static_cast<uint8_t>(x * 32);
                    p[1] = static_cast<uint8_t>(y * 32);
                    p[2] = 180;
                }
            }
            uint8_t center1[3] = {0, 0, 0};
            crop_and_resize_rgb(grad8.data(), 8, 8, CropRect{0.0f, 0.0f, 8.0f, 8.0f}, center1, 1, 1);
            // Center at sx = 3.5, sy = 3.5 -> avg(3*32, 4*32) = 112
            CHECK(std::abs(static_cast<int>(center1[0]) - 112) <= 1);
            CHECK(std::abs(static_cast<int>(center1[1]) - 112) <= 1);
            CHECK(center1[2] == 180);

            // Fractional crop (0.5px offset) on 4x4 linear ramp verifies sub-pixel interpolation
            std::vector<uint8_t> ramp4(4 * 4 * 3, 0);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    uint8_t* p = &ramp4[(y * 4 + x) * 3];
                    p[0] = static_cast<uint8_t>(x * 80); // 0, 80, 160, 240
                    p[1] = static_cast<uint8_t>(y * 80); // 0, 80, 160, 240
                    p[2] = 64;
                }
            }
            std::vector<uint8_t> frac_out(2 * 2 * 3, 0);
            // ox=0 -> sx = 0.5 + 0.5*1 - 0.5 = 0.5 (midpoint of 0 and 80 = 40)
            // ox=1 -> sx = 0.5 + 1.5*1 - 0.5 = 1.5 (midpoint of 80 and 160 = 120)
            crop_and_resize_rgb(ramp4.data(), 4, 4, CropRect{0.5f, 0.5f, 2.0f, 2.0f}, frac_out.data(), 2, 2);
            CHECK(std::abs(static_cast<int>(frac_out[0]) - 40) <= 1 &&
                  std::abs(static_cast<int>(frac_out[1]) - 40) <= 1 && frac_out[2] == 64);
            CHECK(std::abs(static_cast<int>(frac_out[3]) - 120) <= 1 &&
                  std::abs(static_cast<int>(frac_out[4]) - 40) <= 1);
            CHECK(std::abs(static_cast<int>(frac_out[6]) - 40) <= 1 &&
                  std::abs(static_cast<int>(frac_out[7]) - 120) <= 1);
            CHECK(std::abs(static_cast<int>(frac_out[9]) - 120) <= 1 &&
                  std::abs(static_cast<int>(frac_out[10]) - 120) <= 1);

            // Upscale 4x4 gradient -> 16x16 and downscale 16x16 -> 4x4 preserve monotonic gradient
            std::vector<uint8_t> up16(16 * 16 * 3, 0);
            crop_and_resize_rgb(ramp4.data(), 4, 4, CropRect{0.0f, 0.0f, 4.0f, 4.0f}, up16.data(), 16, 16);
            for (int y = 0; y < 16; ++y) {
                for (int x = 1; x < 16; ++x) {
                    const uint8_t prev_r = up16[(y * 16 + (x - 1)) * 3 + 0];
                    const uint8_t cur_r = up16[(y * 16 + x) * 3 + 0];
                    CHECK(cur_r >= prev_r);
                }
            }
            for (int y = 1; y < 16; ++y) {
                for (int x = 0; x < 16; ++x) {
                    const uint8_t prev_g = up16[((y - 1) * 16 + x) * 3 + 1];
                    const uint8_t cur_g = up16[(y * 16 + x) * 3 + 1];
                    CHECK(cur_g >= prev_g);
                }
            }
            CHECK(up16[0] == 0 && up16[(15 * 16 + 15) * 3 + 0] == 240);

            std::vector<uint8_t> down4(4 * 4 * 3, 0);
            crop_and_resize_rgb(up16.data(), 16, 16, CropRect{0.0f, 0.0f, 16.0f, 16.0f}, down4.data(), 4, 4);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    const uint8_t* orig = &ramp4[(y * 4 + x) * 3];
                    const uint8_t* rt = &down4[(y * 4 + x) * 3];
                    // Interior pixels match closely; outer boundary shifts by <= 5 due to half-pixel clamp on 4x upscale
                    const int tol = (x == 0 || x == 3 || y == 0 || y == 3) ? 6 : 2;
                    CHECK(std::abs(static_cast<int>(rt[0]) - static_cast<int>(orig[0])) <= tol);
                    CHECK(std::abs(static_cast<int>(rt[1]) - static_cast<int>(orig[1])) <= tol);
                    CHECK(rt[2] == 64);
                }
            }

            // Direct downscale of exact 16x16 analytical gradient -> 4x4 matches exact half-pixel samples
            std::vector<uint8_t> grad16(16 * 16 * 3, 0);
            for (int y = 0; y < 16; ++y) {
                for (int x = 0; x < 16; ++x) {
                    uint8_t* p = &grad16[(y * 16 + x) * 3];
                    p[0] = static_cast<uint8_t>(x * 16);
                    p[1] = static_cast<uint8_t>(y * 16);
                    p[2] = 99;
                }
            }
            crop_and_resize_rgb(grad16.data(), 16, 16, CropRect{0.0f, 0.0f, 16.0f, 16.0f}, down4.data(), 4, 4);
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    // ox -> sx = (ox + 0.5)*4 - 0.5 = 4*ox + 1.5 -> value = (4*ox + 1.5) * 16 = 64*ox + 24
                    const int exp_r = 64 * x + 24;
                    const int exp_g = 64 * y + 24;
                    const uint8_t* p = &down4[(y * 4 + x) * 3];
                    CHECK(std::abs(static_cast<int>(p[0]) - exp_r) <= 1);
                    CHECK(std::abs(static_cast<int>(p[1]) - exp_g) <= 1);
                    CHECK(p[2] == 99);
                }
            }
        }

        // (b) AutoFramer::reset() deadzone unlock & immediate no-face zoom-out
        {
            AutoFrameConfig rcfg;
            rcfg.face_fill = 0.35f;
            rcfg.min_zoom = 1.0f;
            rcfg.max_zoom = 2.5f;
            rcfg.smooth_tau_sec = 0.20f;
            rcfg.deadzone = 0.08f; // generous 8% deadzone
            rcfg.lost_hold_ms = 5000;
            AutoFramer rf(rcfg);

            FaceBox base_f{590.0f, 250.0f, 690.0f, 390.0f, 0.98f, false, {}};
            auto r_init = rf.update({base_f}, 1280, 720, 1000);
            CHECK(r_init.state.zoom > 1.6f);

            // Shift face by 20px (~2.8% of crop width, strictly inside 8% deadzone):
            // without reset(), crop must NOT move.
            FaceBox slight_shift = base_f;
            slight_shift.x1 += 20.0f;
            slight_shift.x2 += 20.0f;
            FramingResult r_locked = r_init;
            int64_t t = 1000;
            for (int k = 1; k <= 10; ++k) {
                t += 33;
                r_locked = rf.update({slight_shift}, 1280, 720, t);
            }
            CHECK(std::abs(r_locked.crop_px.x - r_init.crop_px.x) < 1e-4f);

            // Calling reset() unlocks deadzones (force_recenter_ = true), so the same in-deadzone shift DOES recenter!
            rf.reset();
            FramingResult r_unlocked = r_locked;
            for (int k = 1; k <= 40; ++k) {
                t += 33;
                r_unlocked = rf.update({slight_shift}, 1280, 720, t);
            }
            CHECK(r_unlocked.crop_px.x > r_init.crop_px.x + 12.0f);

            // Calling reset() followed immediately by no-face skips lost_hold_ms (5000ms) and zooms smoothly out to 1.0x
            rf.reset();
            t += 33;
            auto r_nf0 = rf.update({}, 1280, 720, t);
            CHECK(!r_nf0.state.tracking && !r_nf0.state.holding);
            FramingResult r_nf = r_nf0;
            for (int k = 1; k <= 120; ++k) {
                t += 33;
                r_nf = rf.update({}, 1280, 720, t);
            }
            CHECK(!r_nf.state.holding);
            CHECK(r_nf.state.zoom < 1.01f);
            CHECK(r_nf.crop_px.w > 1270.0f);
        }

        // (c) AutoFramer constructor clamps (low, high, inverted zoom, NaN defaults)
        {
            AutoFrameConfig lo;
            lo.target_aspect = -3.0f;
            lo.face_fill = 0.01f;
            lo.headroom = 0.01f;
            lo.min_zoom = 0.1f;
            lo.max_zoom = 0.2f;
            lo.smooth_tau_sec = 0.0f;
            lo.deadzone = -0.5f;
            lo.lost_hold_ms = -100;
            AutoFramer f_lo(lo);
            CHECK(f_lo.config().target_aspect == 0.0f);
            CHECK(std::abs(f_lo.config().face_fill - 0.12f) < 1e-6f);
            CHECK(std::abs(f_lo.config().headroom - 0.18f) < 1e-6f);
            CHECK(std::abs(f_lo.config().min_zoom - 1.0f) < 1e-6f);
            CHECK(std::abs(f_lo.config().max_zoom - 1.0f) < 1e-6f);
            CHECK(std::abs(f_lo.config().smooth_tau_sec - 0.05f) < 1e-6f);
            CHECK(f_lo.config().deadzone == 0.0f);
            CHECK(f_lo.config().lost_hold_ms == 0);

            AutoFrameConfig hi;
            hi.target_aspect = 12.0f;
            hi.face_fill = 2.0f;
            hi.headroom = 2.0f;
            hi.min_zoom = 9.0f;
            hi.max_zoom = 9.0f;
            hi.smooth_tau_sec = 9.0f;
            hi.deadzone = 1.5f;
            hi.lost_hold_ms = 9999999;
            AutoFramer f_hi(hi);
            CHECK(std::abs(f_hi.config().target_aspect - 5.0f) < 1e-6f);
            CHECK(std::abs(f_hi.config().face_fill - 0.85f) < 1e-6f);
            CHECK(std::abs(f_hi.config().headroom - 0.65f) < 1e-6f);
            CHECK(std::abs(f_hi.config().min_zoom - 6.0f) < 1e-6f);
            CHECK(std::abs(f_hi.config().max_zoom - 6.0f) < 1e-6f);
            CHECK(std::abs(f_hi.config().smooth_tau_sec - 3.0f) < 1e-6f);
            CHECK(std::abs(f_hi.config().deadzone - 0.35f) < 1e-6f);
            CHECK(f_hi.config().lost_hold_ms == 600000);

            AutoFrameConfig inv_z;
            inv_z.target_aspect = 0.05f;
            inv_z.min_zoom = 3.5f;
            inv_z.max_zoom = 2.0f;
            AutoFramer f_inv(inv_z);
            CHECK(std::abs(f_inv.config().target_aspect - 0.2f) < 1e-6f);
            CHECK(std::abs(f_inv.config().min_zoom - 3.5f) < 1e-6f);
            CHECK(std::abs(f_inv.config().max_zoom - 3.5f) < 1e-6f);

            AutoFrameConfig nan_c;
            nan_c.target_aspect = kNaN;
            nan_c.face_fill = kNaN;
            nan_c.headroom = kNaN;
            nan_c.min_zoom = kNaN;
            nan_c.max_zoom = kNaN;
            nan_c.smooth_tau_sec = kNaN;
            nan_c.deadzone = kNaN;
            AutoFramer f_nan(nan_c);
            CHECK(f_nan.config().target_aspect == 0.0f);
            CHECK(std::abs(f_nan.config().face_fill - 0.34f) < 1e-6f);
            CHECK(std::abs(f_nan.config().headroom - 0.42f) < 1e-6f);
            CHECK(std::abs(f_nan.config().min_zoom - 1.0f) < 1e-6f);
            CHECK(std::abs(f_nan.config().max_zoom - 2.4f) < 1e-6f);
            CHECK(std::abs(f_nan.config().smooth_tau_sec - 0.45f) < 1e-6f);
            CHECK(std::abs(f_nan.config().deadzone - 0.045f) < 1e-6f);
        }

        // (d) Huge finite FaceBox (+/-1e38f) and huge finite landmarks stay finite & bounded
        {
            AutoFramer huge_f;
            FaceBox huge_span{-1e38f, -1e38f, 1e38f, 1e38f, 0.99f, false, {}};
            auto r_span = huge_f.update({huge_span}, 1280, 720, 1000);
            CHECK(r_span.tracked_face_index == -1); // overflowing area skipped cleanly
            CHECK(std::isfinite(r_span.crop_px.x) && std::isfinite(r_span.crop_px.y));
            CHECK(std::isfinite(r_span.crop_px.w) && std::isfinite(r_span.crop_px.h));
            CHECK(std::isfinite(r_span.state.zoom) && std::isfinite(r_span.state.motion_energy));

            FaceBox huge_lm{-1e38f, -1e38f, 1e38f, 1e38f, 0.99f, true,
                            {{{1e38f, -1e38f}, {-1e38f, 1e38f}, {1e38f, 1e38f}, {-1e38f, -1e38f}, {0.0f, 0.0f}}}};
            auto r_mix = huge_f.update({huge_lm, center_face}, 1280, 720, 1033);
            CHECK(r_mix.tracked_face_index == 1);
            CHECK(std::isfinite(r_mix.crop_px.x) && std::isfinite(r_mix.crop_px.w));

            // Large finite FaceBox whose area is still finite stays clamped within source frame
            FaceBox large_fin{1e18f, 1e18f, 1.0001e18f, 1.0001e18f, 0.95f, false, {}};
            auto r_fin = huge_f.update({large_fin}, 1280, 720, 1066);
            CHECK(std::isfinite(r_fin.crop_px.x) && std::isfinite(r_fin.crop_px.y));
            CHECK(std::isfinite(r_fin.crop_px.w) && std::isfinite(r_fin.crop_px.h));
            CHECK(r_fin.crop_px.x >= 0.0f && r_fin.crop_px.y >= 0.0f);
            CHECK(r_fin.crop_px.x + r_fin.crop_px.w <= 1280.01f);
            CHECK(r_fin.crop_px.y + r_fin.crop_px.h <= 720.01f);
            CHECK(std::isfinite(r_fin.state.face_rel.x) && r_fin.state.face_rel.x >= 0.0f && r_fin.state.face_rel.x <= 1.0f);
            CHECK(std::isfinite(r_fin.state.motion_vx) && std::isfinite(r_fin.state.motion_vy));
            CHECK(std::isfinite(r_fin.state.motion_energy));
        }

        // (e) FrameMotionMeter diagonal motion + zero-snap decay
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

            // Diagonal down-right motion -> vx > 0 and vy > 0
            FrameMotionMeter dm;
            FrameMotionSample dr{};
            for (int step = 0; step < 5; ++step) {
                auto f = make_blob(128, 72, 10 + step * 16, 4 + step * 10, 24, 20);
                dr = dm.update(f.data(), 128, 72, 1000 + step * 33);
            }
            CHECK(dr.energy > 0.15f && dr.vx > 0.15f && dr.vy > 0.15f);

            // Zero-snap decay: sustained static frames decay energy, vx, vy all the way to exact 0.0f
            auto still_frame = make_blob(128, 72, 74, 44, 24, 20);
            FrameMotionSample decayed = dr;
            for (int k = 1; k <= 150; ++k) {
                decayed = dm.update(still_frame.data(), 128, 72, 1132 + k * 33);
            }
            CHECK(decayed.energy == 0.0f && decayed.vx == 0.0f && decayed.vy == 0.0f);

            // Diagonal up-left motion -> vx < 0 and vy < 0
            dm.reset();
            FrameMotionSample ul{};
            for (int step = 0; step < 5; ++step) {
                auto f = make_blob(128, 72, 84 - step * 16, 48 - step * 10, 24, 20);
                ul = dm.update(f.data(), 128, 72, 9000 + step * 33);
            }
            CHECK(ul.energy > 0.15f && ul.vx < -0.15f && ul.vy < -0.15f);
        }
    }

    std::cout << "All auto-framer, CLI, JPEG, and decoupled ObsServer tests passed!\n";
    return 0;
}
