#include "app_config.hpp"

#include <algorithm>
#include <iostream>
#include <thread>

namespace ofe {

void print_cli_help(const char* argv0) {
    std::cout << "obs-smartcam — AI Auto-Framing Camera, Hand Gesture Reactions & Emotion Overlays for OBS (C++ / ncnn Vulkan)\n\n"
              << "Usage:\n"
              << "  " << argv0 << " [options]\n\n"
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

        try {
            std::string val;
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
                if (!need_val(a, cfg.device)) return false;
            } else if (a == "--image") {
                if (!need_val(a, cfg.image_path)) return false;
            } else if (a == "--models-dir") {
                if (!need_val(a, cfg.models_dir)) return false;
            } else if (a == "-m" || a == "--model") {
                if (!need_val(a, cfg.emotion_model)) return false;
            } else if (a == "-t" || a == "--threshold") {
                if (!need_val(a, val)) return false;
                cfg.trigger.threshold = std::stof(val);
            } else if (a == "--hysteresis") {
                if (!need_val(a, val)) return false;
                cfg.trigger.hysteresis = std::stof(val);
            } else if (a == "--hold-ms") {
                if (!need_val(a, val)) return false;
                cfg.trigger.hold_ms = std::stoll(val);
            } else if (a == "--smooth") {
                if (!need_val(a, val)) return false;
                cfg.trigger.smooth_alpha = std::stof(val);
            } else if (a == "--emotions") {
                if (!need_val(a, emotions_csv)) return false;
            } else if (a == "--include-neutral") {
                include_neutral = true;
            } else if (a == "--calibrate") {
                cfg.calibrate = true;
            } else if (a == "--calibrate-ms") {
                if (!need_val(a, val)) return false;
                cfg.calibrate_ms = std::stoll(val);
                cfg.calibrate = true;
            } else if (a == "--neutral-bias") {
                if (!need_val(a, val)) return false;
                cfg.neutral_bias = std::stof(val);
            } else if (a == "--face-model") {
                if (!need_val(a, cfg.face_model)) return false;
            } else if (a == "--face-size") {
                if (!need_val(a, val)) return false;
                cfg.face_input_size = std::stoi(val);
            } else if (a == "--face-conf") {
                if (!need_val(a, val)) return false;
                cfg.face_conf = std::stof(val);
            } else if (a == "--frame-aspect") {
                if (!need_val(a, frame_aspect)) return false;
            } else if (a == "--frame-size") {
                if (!need_val(a, frame_size)) return false;
            } else if (a == "--frame-fill") {
                if (!need_val(a, val)) return false;
                cfg.framing.face_fill = std::stof(val);
            } else if (a == "--frame-headroom") {
                if (!need_val(a, val)) return false;
                cfg.framing.headroom = std::stof(val);
            } else if (a == "--frame-min-zoom") {
                if (!need_val(a, val)) return false;
                cfg.framing.min_zoom = std::stof(val);
            } else if (a == "--frame-max-zoom") {
                if (!need_val(a, val)) return false;
                cfg.framing.max_zoom = std::stof(val);
            } else if (a == "--frame-smooth") {
                if (!need_val(a, val)) return false;
                cfg.framing.smooth_tau_sec = std::stof(val);
            } else if (a == "--frame-deadzone") {
                if (!need_val(a, val)) return false;
                cfg.framing.deadzone = std::stof(val);
            } else if (a == "--frame-lost-ms") {
                if (!need_val(a, val)) return false;
                cfg.framing.lost_hold_ms = std::stoll(val);
            } else if (a == "--jpeg-quality") {
                if (!need_val(a, val)) return false;
                cfg.jpeg_quality = std::stoi(val);
            } else if (a == "--reaction-hold-ms") {
                if (!need_val(a, val)) return false;
                cfg.reactions.hold_ms = std::stoll(val);
            } else if (a == "--reaction-cooldown-ms") {
                if (!need_val(a, val)) return false;
                cfg.reactions.cooldown_ms = std::stoll(val);
            } else if (a == "--hand-conf") {
                if (!need_val(a, val)) return false;
                cfg.hand_conf = std::stof(val);
            } else if (a == "--hand-skip") {
                if (!need_val(a, val)) return false;
                cfg.hand_skip = std::max(1, std::stoi(val));
            } else if (a == "--host") {
                if (!need_val(a, cfg.host)) return false;
            } else if (a == "-p" || a == "--port") {
                if (!need_val(a, val)) return false;
                cfg.port = std::stoi(val);
            } else if (a == "--out-svg") {
                if (!need_val(a, cfg.out_svg)) return false;
            } else if (a == "--width") {
                if (!need_val(a, val)) return false;
                cfg.width = std::stoi(val);
            } else if (a == "--height") {
                if (!need_val(a, val)) return false;
                cfg.height = std::stoi(val);
            } else if (a == "--fps") {
                if (!need_val(a, val)) return false;
                cfg.fps = std::stoi(val);
            } else if (a == "--cpu") {
                cfg.use_vulkan = false;
            } else if (a == "--threads") {
                if (!need_val(a, val)) return false;
                cfg.threads = std::stoi(val);
            } else if (a == "--max-frames") {
                if (!need_val(a, val)) return false;
                cfg.max_frames = std::stoi(val);
            } else if (a == "-q" || a == "--quiet") {
                cfg.quiet = true;
            } else {
                err = "Unknown option: " + a + " (use --help)";
                return false;
            }
        } catch (...) {
            err = "Invalid numeric value for " + a;
            return false;
        }
    }

    if (cfg.list_devices) {
        return true;
    }

    if (!cfg.enable_emotion && !cfg.enable_camera && !cfg.enable_reactions) {
        err = "Cannot disable all modules (--no-emotion --no-camera --no-reactions)";
        return false;
    }

    if (include_neutral) {
        cfg.trigger.enabled[5] = true;
    }
    if (!emotions_csv.empty()) {
        if (!parse_emotion_list(emotions_csv, cfg.trigger.enabled, err)) {
            return false;
        }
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

    if (!parse_aspect_ratio(frame_aspect, cfg.framing.target_aspect, err)) {
        return false;
    }
    if (!parse_frame_size(frame_size, cfg.req_frame_width, cfg.req_frame_height, err)) {
        return false;
    }
    if (cfg.req_frame_width > 0 && cfg.req_frame_height > 0 && cfg.framing.target_aspect <= 0.0f) {
        cfg.framing.target_aspect = static_cast<float>(cfg.req_frame_width) / static_cast<float>(cfg.req_frame_height);
    }

    return true;
}

} // namespace ofe
