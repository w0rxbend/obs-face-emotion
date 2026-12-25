#include "app_config.hpp"

#include "features/format_utils.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cmath>
#include <iostream>
#include <netinet/in.h>
#include <sys/stat.h>
#include <thread>

namespace ofe {

void print_cli_help(const char* argv0) {
    const char* prog = (argv0 != nullptr && argv0[0] != '\0') ? argv0 : "obs-smartcam";
    std::cout << "obs-smartcam — AI Auto-Framing Camera, Hand Gesture Reactions & Emotion Overlays for OBS (C++ / ncnn Vulkan)\n\n"
              << "Usage:\n"
              << "  " << prog << " [options]\n\n"
              << "Modules (all enabled by default and run simultaneously on one camera):\n"
              << "      --emotion / --no-emotion     Enable or disable emotion recognition & /emotion overlay\n"
              << "      --camera  / --no-camera      Enable or disable /camera & /video auto-framed camera stream\n"
              << "      --reactions / --no-reactions Enable or disable Apple-style hand gesture /reactions overlay\n"
              << "      --auto-frame / --no-auto-frame\n"
              << "                                   Enable or disable dynamic face-tracking crop/zoom on /camera\n\n"
              << "Device Selection:\n"
              << "  -l, --list-devices            List available V4L2 video capture devices and exit\n"
              << "  -d, --device <idx|/dev/...>   Select camera by index (0, 1, ...) or path (/dev/video1)\n"
              << "                                If omitted in a terminal, prompts interactively\n"
              << "      --width <px>              Capture width (default: 1280)\n"
              << "      --height <px>             Capture height (default: 720)\n"
              << "      --fps <n>                 Capture FPS (default: 30)\n"
              << "      --face-model <name>       Face detector: scrfd_10g_kps (default, best accuracy & 5-pt landmarks),\n"
              << "                                scrfd_2.5g_kps (fast), or retinaface_320 (ultra-light)\n"
              << "      --face-size <px>          SCRFD detector input long-edge size (default: 480; 640 for distant faces)\n"
              << "      --face-conf <0..1>        Face detector confidence threshold (default: 0.45)\n"
              << "      --image <file.jpg>        Run once on a JPEG image instead of a camera\n\n"
              << "Face-Tracking & Auto-Framing (/camera, /video):\n"
              << "      --frame-aspect <w:h>      Target crop aspect: auto, 16:9, 4:3, 1:1, 9:16 (default: auto)\n"
              << "      --frame-size <WxH>        Output stream resolution, e.g. 1280x720 or 720x720 (default: auto)\n"
              << "      --frame-fill <0.12..0.85> Desired face height ratio in frame (default: 0.34)\n"
              << "      --frame-headroom <0.18..0.65> Vertical face anchor from top (default: 0.42)\n"
              << "      --frame-min-zoom <1..6>   Minimum digital zoom (default: 1.0)\n"
              << "      --frame-max-zoom <1..6>   Maximum digital zoom (default: 2.4)\n"
              << "      --frame-smooth <sec>      Gimbal spring pan time constant in seconds (default: 0.45)\n"
              << "      --frame-deadzone <0..0.35> Soft anti-jitter deadzone radius (default: 0.045)\n"
              << "      --frame-lost-ms <ms>      Hold crop after face disappears before zooming out (default: 2000)\n"
              << "      --jpeg-quality <30..98>   MJPEG stream compression quality (default: 85)\n\n"
              << "Hand Gesture Reactions (/reactions):\n"
              << "      --reaction-hold-ms <ms>   Gesture steady hold time before triggering (default: 750)\n"
              << "      --reaction-cooldown-ms <ms> Cooldown between triggers (default: 4000)\n"
              << "      --hand-conf <0..1>        BlazePalm detection confidence threshold (default: 0.42)\n"
              << "      --hand-skip <n>           Run hand detection every N frames (default: 1)\n\n"
              << "Emotion Overlay (/emotion and /):\n"
              << "  -m, --model <name>            Emotion model: enet_b0_8_best_vgaf (default, best accuracy)\n"
              << "                                or mbf_va_mtl (fastest + Valence/Arousal)\n"
              << "  -t, --threshold <0..1>        Probability threshold to trigger emoji (default: 0.65)\n"
              << "      --hysteresis <0..1>       Release hysteresis below threshold (default: 0.10)\n"
              << "      --hold-ms <ms>            Minimum emoji display duration (default: 1500)\n"
              << "      --smooth <0..0.95>        EMA probability smoothing (default: 0.45)\n"
              << "      --emotions <csv>          Comma-separated trigger emotions (default: all non-Neutral)\n"
              << "                                Names: Anger,Contempt,Disgust,Fear,Happiness,Neutral,Sadness,Surprise,all\n"
              << "      --include-neutral         Also allow Neutral to trigger an emoji\n"
              << "      --calibrate               Calibrate resting neutral face at startup (fixes high-camera Anger bias)\n"
              << "      --calibrate-ms <ms>       Neutral calibration duration in ms (default: 2500)\n"
              << "      --neutral-bias <f>        Neutral logit prior after calibration (default: 2.5)\n"
              << "      --out-svg <path>          Optional atomic SVG file output (for OBS Image Source)\n\n"
              << "Server & Runtime:\n"
              << "      --host <ip>               HTTP/SSE/MJPEG bind IP (default: 127.0.0.1)\n"
              << "  -p, --port <port>             HTTP/SSE/MJPEG port (default: 8787)\n"
              << "      --models-dir <dir>        Directory with .ncnn.param/.bin files (auto-detected)\n"
              << "      --cpu                     Force CPU inference (disable Vulkan GPU)\n"
              << "      --threads <n>             CPU thread count (default: 8)\n"
              << "      --max-frames <n>          Stop after N frames (0 = unlimited)\n"
              << "  -q, --quiet                   Suppress live console status line\n"
              << "  -v, --version                 Show version and exit\n"
              << "  -h, --help                    Show this help\n";
}

bool parse_cli_args(int argc, char** argv, AppConfig& cfg, std::string& err) {
    cfg.threads = std::min(8, static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));

    std::string emotions_csv;
    bool has_emotions_arg = false;
    bool include_neutral = false;
    std::string frame_aspect = "auto";
    std::string frame_size = "auto";

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need_val = [&](const std::string& flag, std::string& out) -> bool {
            if (i + 1 >= argc) {
                err = "Missing value for " + flag;
                return false;
            }
            out = argv[++i];
            return true;
        };
        auto need_non_empty_val = [&](const std::string& flag, std::string& out) -> bool {
            std::string val;
            if (!need_val(flag, val)) return false;
            if (val.empty()) {
                err = "Empty value for " + flag;
                return false;
            }
            out = std::move(val);
            return true;
        };
        auto parse_int_arg = [&](const std::string& flag, int& target) -> bool {
            std::string val;
            if (!need_val(flag, val)) return false;
            if (!parse_strict_int(val, target)) {
                err = "Invalid integer value for " + flag + ": '" + val + "'";
                return false;
            }
            return true;
        };
        auto parse_i64_arg = [&](const std::string& flag, int64_t& target) -> bool {
            std::string val;
            if (!need_val(flag, val)) return false;
            if (!parse_strict_int64(val, target)) {
                err = "Invalid integer value for " + flag + ": '" + val + "'";
                return false;
            }
            return true;
        };
        auto parse_float_arg = [&](const std::string& flag, float& target) -> bool {
            std::string val;
            if (!need_val(flag, val)) return false;
            if (!parse_strict_float(val, target)) {
                err = "Invalid numeric value for " + flag + ": '" + val + "'";
                return false;
            }
            return true;
        };

        if (a == "-h" || a == "--help") {
            cfg.show_help = true;
            return true;
        } else if (a == "-v" || a == "--version") {
            cfg.show_version = true;
            return true;
        } else if (a == "-l" || a == "--list-devices") {
            cfg.list_devices = true;
        } else if (a == "--emotion") {
            cfg.enable_emotion = true;
        } else if (a == "--no-emotion") {
            cfg.enable_emotion = false;
        } else if (a == "--camera") {
            cfg.enable_camera = true;
        } else if (a == "--no-camera") {
            cfg.enable_camera = false;
        } else if (a == "--reactions") {
            cfg.enable_reactions = true;
        } else if (a == "--no-reactions") {
            cfg.enable_reactions = false;
        } else if (a == "--auto-frame") {
            cfg.framing.enabled = true;
        } else if (a == "--no-auto-frame") {
            cfg.framing.enabled = false;
        } else if (a == "-d" || a == "--device") {
            if (!need_non_empty_val(a, cfg.device)) return false;
        } else if (a == "--image") {
            if (!need_non_empty_val(a, cfg.image_path)) return false;
        } else if (a == "--models-dir") {
            if (!need_non_empty_val(a, cfg.models_dir)) return false;
        } else if (a == "-m" || a == "--model") {
            if (!need_val(a, cfg.emotion_model)) return false;
        } else if (a == "-t" || a == "--threshold") {
            if (!parse_float_arg(a, cfg.trigger.threshold)) return false;
        } else if (a == "--hysteresis") {
            if (!parse_float_arg(a, cfg.trigger.hysteresis)) return false;
        } else if (a == "--hold-ms") {
            if (!parse_i64_arg(a, cfg.trigger.hold_ms)) return false;
        } else if (a == "--smooth") {
            if (!parse_float_arg(a, cfg.trigger.smooth_alpha)) return false;
        } else if (a == "--emotions") {
            if (!need_val(a, emotions_csv)) return false;
            has_emotions_arg = true;
        } else if (a == "--include-neutral") {
            include_neutral = true;
        } else if (a == "--calibrate") {
            cfg.calibrate = true;
        } else if (a == "--calibrate-ms") {
            if (!parse_i64_arg(a, cfg.calibrate_ms)) return false;
            cfg.calibrate = true;
        } else if (a == "--neutral-bias") {
            if (!parse_float_arg(a, cfg.neutral_bias)) return false;
        } else if (a == "--face-model") {
            if (!need_val(a, cfg.face_model)) return false;
        } else if (a == "--face-size") {
            if (!parse_int_arg(a, cfg.face_input_size)) return false;
        } else if (a == "--face-conf") {
            if (!parse_float_arg(a, cfg.face_conf)) return false;
        } else if (a == "--frame-aspect") {
            if (!need_val(a, frame_aspect)) return false;
        } else if (a == "--frame-size") {
            if (!need_val(a, frame_size)) return false;
        } else if (a == "--frame-fill") {
            if (!parse_float_arg(a, cfg.framing.face_fill)) return false;
        } else if (a == "--frame-headroom") {
            if (!parse_float_arg(a, cfg.framing.headroom)) return false;
        } else if (a == "--frame-min-zoom") {
            if (!parse_float_arg(a, cfg.framing.min_zoom)) return false;
        } else if (a == "--frame-max-zoom") {
            if (!parse_float_arg(a, cfg.framing.max_zoom)) return false;
        } else if (a == "--frame-smooth") {
            if (!parse_float_arg(a, cfg.framing.smooth_tau_sec)) return false;
        } else if (a == "--frame-deadzone") {
            if (!parse_float_arg(a, cfg.framing.deadzone)) return false;
        } else if (a == "--frame-lost-ms") {
            if (!parse_i64_arg(a, cfg.framing.lost_hold_ms)) return false;
        } else if (a == "--jpeg-quality") {
            if (!parse_int_arg(a, cfg.jpeg_quality)) return false;
        } else if (a == "--reaction-hold-ms") {
            if (!parse_i64_arg(a, cfg.reactions.hold_ms)) return false;
        } else if (a == "--reaction-cooldown-ms") {
            if (!parse_i64_arg(a, cfg.reactions.cooldown_ms)) return false;
        } else if (a == "--hand-conf") {
            if (!parse_float_arg(a, cfg.hand_conf)) return false;
        } else if (a == "--hand-skip") {
            if (!parse_int_arg(a, cfg.hand_skip)) return false;
        } else if (a == "--host") {
            if (!need_val(a, cfg.host)) return false;
        } else if (a == "-p" || a == "--port") {
            if (!parse_int_arg(a, cfg.port)) return false;
        } else if (a == "--out-svg") {
            if (!need_non_empty_val(a, cfg.out_svg)) return false;
        } else if (a == "--width") {
            if (!parse_int_arg(a, cfg.width)) return false;
        } else if (a == "--height") {
            if (!parse_int_arg(a, cfg.height)) return false;
        } else if (a == "--fps") {
            if (!parse_int_arg(a, cfg.fps)) return false;
        } else if (a == "--cpu") {
            cfg.use_vulkan = false;
        } else if (a == "--threads") {
            if (!parse_int_arg(a, cfg.threads)) return false;
        } else if (a == "--max-frames") {
            if (!parse_int_arg(a, cfg.max_frames)) return false;
        } else if (a == "-q" || a == "--quiet") {
            cfg.quiet = true;
        } else {
            err = "Unknown option: " + a + " (use --help)";
            return false;
        }
    }

    if (cfg.list_devices) {
        return true;
    }

    if (has_emotions_arg) {
        if (!parse_emotion_list(emotions_csv, cfg.trigger.enabled, err)) {
            return false;
        }
    }
    if (include_neutral) {
        cfg.trigger.enabled[5] = true;
    }

    if (!parse_aspect_ratio(frame_aspect, cfg.framing.target_aspect, err)) {
        return false;
    }
    if (!parse_frame_size(frame_size, cfg.req_frame_width, cfg.req_frame_height, err)) {
        return false;
    }
    if (cfg.req_frame_width > 0 && cfg.req_frame_height > 0 && cfg.framing.target_aspect <= 0.0f) {
        const float derived_aspect =
            static_cast<float>(cfg.req_frame_width) / static_cast<float>(cfg.req_frame_height);
        if (!std::isfinite(derived_aspect) || derived_aspect < 0.2f || derived_aspect > 5.0f) {
            err = "Derived aspect ratio from --frame-size is out of supported range [0.2, 5.0]: " + frame_size;
            return false;
        }
        cfg.framing.target_aspect = derived_aspect;
    }

    return validate_app_config(cfg, err);
}

bool validate_app_config(AppConfig& cfg, std::string& err) {
    if (!cfg.enable_emotion && !cfg.enable_camera && !cfg.enable_reactions) {
        err = "Cannot disable all modules (--no-emotion --no-camera --no-reactions)";
        return false;
    }

    in_addr host_addr{};
    if (::inet_pton(AF_INET, cfg.host.c_str(), &host_addr) != 1) {
        err = "Invalid --host (expected IPv4 address, e.g. 127.0.0.1): '" + cfg.host + "'";
        return false;
    }

    if (!cfg.out_svg.empty()) {
        const bool is_dir_ref =
            cfg.out_svg.back() == '/' ||
            cfg.out_svg == "." || cfg.out_svg == ".." ||
            (cfg.out_svg.size() >= 2 && cfg.out_svg.compare(cfg.out_svg.size() - 2, 2, "/.") == 0) ||
            (cfg.out_svg.size() >= 3 && cfg.out_svg.compare(cfg.out_svg.size() - 3, 3, "/..") == 0);
        if (is_dir_ref) {
            err = "Invalid --out-svg path (must name a file, not a directory): '" + cfg.out_svg + "'";
            return false;
        }
        struct stat st{};
        if (::lstat(cfg.out_svg.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            err = "Invalid --out-svg path (target is an existing directory): '" + cfg.out_svg + "'";
            return false;
        }
    }

    if (cfg.port < 1 || cfg.port > 65535) {
        err = "Invalid --port (expected 1..65535)";
        return false;
    }
    if (cfg.width < 64 || cfg.width > 8192 || cfg.height < 64 || cfg.height > 8192) {
        err = "Invalid capture dimensions (--width and --height must be in 64..8192)";
        return false;
    }
    if (cfg.fps < 1 || cfg.fps > 1000) {
        err = "Invalid --fps (expected 1..1000)";
        return false;
    }
    if (cfg.threads < 1 || cfg.threads > 64) {
        err = "Invalid --threads (expected 1..64)";
        return false;
    }
    if (cfg.face_input_size < 64 || cfg.face_input_size > 4096) {
        err = "Invalid --face-size (expected 64..4096)";
        return false;
    }
    if (cfg.jpeg_quality < 30 || cfg.jpeg_quality > 98) {
        err = "Invalid --jpeg-quality (expected 30..98)";
        return false;
    }
    if (cfg.hand_skip < 1 || cfg.hand_skip > 1000) {
        err = "Invalid --hand-skip (expected 1..1000)";
        return false;
    }
    if (cfg.max_frames < 0) {
        err = "Invalid --max-frames (must be >= 0)";
        return false;
    }
    if (!(cfg.face_conf >= 0.0f && cfg.face_conf <= 1.0f)) {
        err = "Invalid --face-conf (expected 0..1)";
        return false;
    }
    if (!(cfg.hand_conf >= 0.0f && cfg.hand_conf <= 1.0f)) {
        err = "Invalid --hand-conf (expected 0..1)";
        return false;
    }
    if (!(cfg.trigger.threshold >= 0.0f && cfg.trigger.threshold <= 1.0f)) {
        err = "Invalid --threshold (expected 0..1)";
        return false;
    }
    if (!(cfg.trigger.hysteresis >= 0.0f && cfg.trigger.hysteresis <= 1.0f)) {
        err = "Invalid --hysteresis (expected 0..1)";
        return false;
    }
    if (!(cfg.trigger.smooth_alpha >= 0.0f && cfg.trigger.smooth_alpha <= 0.95f)) {
        err = "Invalid --smooth (expected 0..0.95)";
        return false;
    }
    if (cfg.trigger.hold_ms < 0 || cfg.trigger.hold_ms > 600000) {
        err = "Invalid --hold-ms (expected 0..600000)";
        return false;
    }
    if (cfg.calibrate_ms < 0 || cfg.calibrate_ms > 60000) {
        err = "Invalid --calibrate-ms (expected 0..60000)";
        return false;
    }
    if (!std::isfinite(cfg.neutral_bias) || cfg.neutral_bias < 0.0f) {
        err = "Invalid --neutral-bias (must be >= 0)";
        return false;
    }
    if (!std::isfinite(cfg.framing.target_aspect) ||
        (cfg.framing.target_aspect != 0.0f &&
         (cfg.framing.target_aspect < 0.2f || cfg.framing.target_aspect > 5.0f))) {
        err = "Invalid --frame-aspect (expected 0 for auto or 0.2..5.0)";
        return false;
    }
    if (cfg.req_frame_width != 0 || cfg.req_frame_height != 0) {
        if (cfg.req_frame_width < 64 || cfg.req_frame_width > 3840 ||
            cfg.req_frame_height < 64 || cfg.req_frame_height > 2160) {
            err = "Invalid --frame-size (expected 0x0 for auto or [64..3840]x[64..2160])";
            return false;
        }
        if (cfg.framing.target_aspect == 0.0f) {
            const float derived_aspect =
                static_cast<float>(cfg.req_frame_width) / static_cast<float>(cfg.req_frame_height);
            if (!std::isfinite(derived_aspect) || derived_aspect < 0.2f || derived_aspect > 5.0f) {
                err = "Derived aspect ratio from --frame-size is out of supported range [0.2, 5.0]";
                return false;
            }
        }
    }
    if (!(cfg.framing.face_fill >= 0.12f && cfg.framing.face_fill <= 0.85f)) {
        err = "Invalid --frame-fill (expected 0.12..0.85)";
        return false;
    }
    if (!(cfg.framing.headroom >= 0.18f && cfg.framing.headroom <= 0.65f)) {
        err = "Invalid --frame-headroom (expected 0.18..0.65)";
        return false;
    }
    if (!(cfg.framing.min_zoom >= 1.0f && cfg.framing.min_zoom <= 6.0f)) {
        err = "Invalid --frame-min-zoom (expected 1..6)";
        return false;
    }
    if (!(cfg.framing.max_zoom >= 1.0f && cfg.framing.max_zoom <= 6.0f)) {
        err = "Invalid --frame-max-zoom (expected 1..6)";
        return false;
    }
    if (cfg.framing.min_zoom > cfg.framing.max_zoom) {
        err = "Invalid zoom range (--frame-min-zoom must be <= --frame-max-zoom)";
        return false;
    }
    if (!std::isfinite(cfg.framing.smooth_tau_sec) || cfg.framing.smooth_tau_sec < 0.0f) {
        err = "Invalid --frame-smooth (must be >= 0)";
        return false;
    }
    if (!(cfg.framing.deadzone >= 0.0f && cfg.framing.deadzone <= 0.35f)) {
        err = "Invalid --frame-deadzone (expected 0..0.35)";
        return false;
    }
    if (cfg.framing.lost_hold_ms < 0 || cfg.framing.lost_hold_ms > 600000) {
        err = "Invalid --frame-lost-ms (expected 0..600000)";
        return false;
    }
    if (cfg.reactions.hold_ms < 0 || cfg.reactions.hold_ms > 600000) {
        err = "Invalid --reaction-hold-ms (expected 0..600000)";
        return false;
    }
    if (cfg.reactions.cooldown_ms < 0 || cfg.reactions.cooldown_ms > 600000) {
        err = "Invalid --reaction-cooldown-ms (expected 0..600000)";
        return false;
    }

    if (cfg.face_model == "scrfd_10g_kps" || cfg.face_model == "scrfd_10g") {
        cfg.face_model = "scrfd_10g_kps";
        cfg.face_model_kind = FaceModelKind::Scrfd10gKps;
    } else if (cfg.face_model == "scrfd_2.5g_kps" || cfg.face_model == "scrfd_2.5g") {
        cfg.face_model = "scrfd_2.5g_kps";
        cfg.face_model_kind = FaceModelKind::Scrfd2_5gKps;
    } else if (cfg.face_model == "retinaface_320" || cfg.face_model == "RetinaFace_mobile320") {
        cfg.face_model = "RetinaFace_mobile320";
        cfg.face_model_kind = FaceModelKind::RetinaFace320;
    } else {
        err = "Unsupported --face-model '" + cfg.face_model +
              "' (choose scrfd_10g_kps, scrfd_2.5g_kps, or retinaface_320)";
        return false;
    }

    if (cfg.emotion_model == "mbf_va_mtl") {
        cfg.emotion_model_kind = EmotionModelKind::MbfVaMtl;
    } else if (cfg.emotion_model == "enet_b0_8_best_vgaf") {
        cfg.emotion_model_kind = EmotionModelKind::EnetB0BestVgaf;
    } else {
        err = "Unsupported --model '" + cfg.emotion_model + "' (choose mbf_va_mtl or enet_b0_8_best_vgaf)";
        return false;
    }

    return true;
}

} // namespace ofe
