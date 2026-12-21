#include "emotion.hpp"
#include "obs_overlay_server.hpp"
#include "retinaface.hpp"
#include "trigger.hpp"
#include "v4l2_camera.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true);
}

int64_t steady_now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Options {
    bool list_devices = false;
    std::string device;
    std::string image_path;
    std::string models_dir;
    std::string emotion_model = "enet_b0_8_best_vgaf";
    float threshold = 0.65f;
    float hysteresis = 0.10f;
    float smooth = 0.45f;
    int64_t hold_ms = 1500;
    float face_conf = 0.45f;
    std::string emotions_csv;
    bool include_neutral = false;
    bool calibrate = false;
    int64_t calibrate_ms = 2500;
    float neutral_bias = 2.5f;
    std::string host = "127.0.0.1";
    int port = 8787;
    std::string out_svg;
    int width = 1280;
    int height = 720;
    int fps = 30;
    bool use_vulkan = true;
    int threads = 8;
    int max_frames = 0;
    bool quiet = false;
};

void print_help(const char* argv0) {
    std::cout << "obs-face-emotion — Real-time Face Emotion Emoji Overlay for OBS (C++ / ncnn Vulkan)\n\n"
              << "Usage:\n"
              << "  " << argv0 << " [options]\n\n"
              << "Device Selection:\n"
              << "  -l, --list-devices          List available V4L2 video capture devices and exit\n"
              << "  -d, --device <idx|/dev/...> Select camera by index (0, 1, ...) or path (/dev/video1)\n"
              << "                              If omitted in a terminal, prompts interactively\n"
              << "      --width <px>            Capture width (default: 1280)\n"
              << "      --height <px>           Capture height (default: 720)\n"
              << "      --fps <n>               Capture FPS (default: 30)\n"
              << "      --image <file.jpg>      Run once on a JPEG image instead of a camera\n\n"
              << "Emotion & Trigger Settings:\n"
              << "  -m, --model <name>          Emotion model: enet_b0_8_best_vgaf (default, best accuracy)\n"
              << "                              or mbf_va_mtl (fastest + Valence/Arousal)\n"
              << "  -t, --threshold <0..1>      Probability threshold to trigger emoji (default: 0.65)\n"
              << "      --hysteresis <0..1>     Release hysteresis below threshold (default: 0.10)\n"
              << "      --hold-ms <ms>          Minimum emoji display duration (default: 1500)\n"
              << "      --smooth <0..0.95>      EMA probability smoothing (default: 0.45)\n"
              << "      --emotions <csv>        Comma-separated trigger emotions (default: all non-Neutral)\n"
              << "                              Names: Anger,Contempt,Disgust,Fear,Happiness,Neutral,Sadness,Surprise,all\n"
              << "      --include-neutral       Also allow Neutral to trigger an emoji\n"
              << "      --calibrate             Calibrate resting neutral face at startup (fixes high-camera Anger bias)\n"
              << "      --calibrate-ms <ms>     Neutral calibration duration in ms (default: 2500)\n"
              << "      --neutral-bias <f>      Neutral logit prior after calibration (default: 2.5)\n"
              << "      --face-conf <0..1>      RetinaFace confidence threshold (default: 0.45)\n\n"
              << "OBS Output:\n"
              << "      --host <ip>             Overlay HTTP/SSE bind IP (default: 127.0.0.1)\n"
              << "  -p, --port <port>           Overlay HTTP/SSE port (default: 8787)\n"
              << "      --out-svg <path>        Optional atomic SVG file output (for OBS Image Source)\n\n"
              << "Runtime:\n"
              << "      --models-dir <dir>      Directory with .ncnn.param/.bin files (auto-detected)\n"
              << "      --cpu                   Force CPU inference (disable Vulkan GPU)\n"
              << "      --threads <n>           CPU thread count (default: 8)\n"
              << "      --max-frames <n>        Stop after N frames (0 = unlimited)\n"
              << "  -q, --quiet                 Suppress live console status line\n"
              << "  -v, --version               Show version and exit\n"
              << "  -h, --help                  Show this help\n";
}

std::string find_models_dir(const char* argv0, const std::string& cli_dir) {
    namespace fs = std::filesystem;
    if (!cli_dir.empty()) return cli_dir;
    std::vector<fs::path> candidates;
    std::error_code ec;
    fs::path exe = fs::canonical("/proc/self/exe", ec);
    if (!ec) {
        candidates.push_back(exe.parent_path() / "models");
        candidates.push_back(exe.parent_path().parent_path() / "models");
    } else if (argv0) {
        candidates.push_back(fs::path(argv0).parent_path() / "models");
    }
    candidates.emplace_back("models");
    for (const auto& c : candidates) {
        if (fs::exists(c / "RetinaFace_mobile320.ncnn.param")) {
            return c.string();
        }
    }
    return "models";
}

void print_devices(const std::vector<ofe::VideoDeviceInfo>& devs) {
    if (devs.empty()) {
        std::cout << "No V4L2 video capture devices found.\n";
        return;
    }
    std::cout << "Available video capture devices:\n";
    for (const auto& d : devs) {
        std::cout << "  [" << d.index << "] " << d.path << " — " << d.name << " (";
        for (size_t i = 0; i < d.formats.size(); ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << d.formats[i];
        }
        std::cout << ") [" << d.bus_info << "]\n";
    }
}

bool select_device(const Options& opt, const std::vector<ofe::VideoDeviceInfo>& devs,
                   std::string& chosen_path, std::string& err) {
    if (devs.empty()) {
        err = "No V4L2 video capture devices found under /dev/video*";
        return false;
    }
    if (!opt.device.empty()) {
        if (opt.device.rfind("/dev/", 0) == 0) {
            chosen_path = opt.device;
            return true;
        }
        try {
            const int idx = std::stoi(opt.device);
            for (const auto& d : devs) {
                if (d.index == idx) {
                    chosen_path = d.path;
                    return true;
                }
            }
            err = "Device index out of range: " + opt.device;
            return false;
        } catch (...) {
            err = "Invalid --device argument: " + opt.device;
            return false;
        }
    }

    print_devices(devs);
    if (!::isatty(STDIN_FILENO)) {
        chosen_path = devs.front().path;
        std::cout << "Non-interactive stdin: auto-selected [0] " << chosen_path << "\n";
        return true;
    }

    std::cout << "Select device index [0]: " << std::flush;
    std::string line;
    if (!std::getline(std::cin, line) || line.empty()) {
        chosen_path = devs.front().path;
        return true;
    }
    try {
        const int idx = std::stoi(line);
        for (const auto& d : devs) {
            if (d.index == idx) {
                chosen_path = d.path;
                return true;
            }
        }
        err = "Invalid selection: " + line;
        return false;
    } catch (...) {
        err = "Invalid numeric selection: " + line;
        return false;
    }
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    opt.threads = std::min(8, static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto need_val = [&](const std::string& flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << flag << "\n";
                std::exit(2);
            }
            return argv[++i];
        };

        if (a == "-h" || a == "--help") {
            print_help(argv[0]);
            return 0;
        } else if (a == "-v" || a == "--version") {
#ifndef OFE_VERSION
#define OFE_VERSION "0.1.0"
#endif
            std::cout << "obs-face-emotion " << OFE_VERSION << "\n";
            return 0;
        } else if (a == "-l" || a == "--list-devices") {
            opt.list_devices = true;
        } else if (a == "-d" || a == "--device") {
            opt.device = need_val(a);
        } else if (a == "--image") {
            opt.image_path = need_val(a);
        } else if (a == "--models-dir") {
            opt.models_dir = need_val(a);
        } else if (a == "-m" || a == "--model") {
            opt.emotion_model = need_val(a);
        } else if (a == "-t" || a == "--threshold") {
            opt.threshold = std::stof(need_val(a));
        } else if (a == "--hysteresis") {
            opt.hysteresis = std::stof(need_val(a));
        } else if (a == "--hold-ms") {
            opt.hold_ms = std::stoll(need_val(a));
        } else if (a == "--smooth") {
            opt.smooth = std::stof(need_val(a));
        } else if (a == "--emotions") {
            opt.emotions_csv = need_val(a);
        } else if (a == "--include-neutral") {
            opt.include_neutral = true;
        } else if (a == "--calibrate") {
            opt.calibrate = true;
        } else if (a == "--calibrate-ms") {
            opt.calibrate_ms = std::stoll(need_val(a));
            opt.calibrate = true;
        } else if (a == "--neutral-bias") {
            opt.neutral_bias = std::stof(need_val(a));
        } else if (a == "--face-conf") {
            opt.face_conf = std::stof(need_val(a));
        } else if (a == "--host") {
            opt.host = need_val(a);
        } else if (a == "-p" || a == "--port") {
            opt.port = std::stoi(need_val(a));
        } else if (a == "--out-svg") {
            opt.out_svg = need_val(a);
        } else if (a == "--width") {
            opt.width = std::stoi(need_val(a));
        } else if (a == "--height") {
            opt.height = std::stoi(need_val(a));
        } else if (a == "--fps") {
            opt.fps = std::stoi(need_val(a));
        } else if (a == "--cpu") {
            opt.use_vulkan = false;
        } else if (a == "--threads") {
            opt.threads = std::stoi(need_val(a));
        } else if (a == "--max-frames") {
            opt.max_frames = std::stoi(need_val(a));
        } else if (a == "-q" || a == "--quiet") {
            opt.quiet = true;
        } else {
            std::cerr << "Unknown option: " << a << " (use --help)\n";
            return 2;
        }
    }

    if (opt.list_devices) {
        print_devices(ofe::list_video_devices());
        return 0;
    }

    ofe::TriggerConfig tcfg;
    tcfg.threshold = opt.threshold;
    tcfg.hysteresis = opt.hysteresis;
    tcfg.smooth_alpha = opt.smooth;
    tcfg.hold_ms = opt.hold_ms;
    if (opt.include_neutral) {
        tcfg.enabled[5] = true;
    }
    if (!opt.emotions_csv.empty()) {
        std::string perr;
        if (!ofe::parse_emotion_list(opt.emotions_csv, tcfg.enabled, perr)) {
            std::cerr << "Error: " << perr << "\n";
            return 2;
        }
    }

    ofe::EmotionModelKind model_kind;
    if (opt.emotion_model == "mbf_va_mtl") {
        model_kind = ofe::EmotionModelKind::MbfVaMtl;
    } else if (opt.emotion_model == "enet_b0_8_best_vgaf") {
        model_kind = ofe::EmotionModelKind::EnetB0BestVgaf;
    } else {
        std::cerr << "Error: unsupported --model '" << opt.emotion_model
                  << "' (choose mbf_va_mtl or enet_b0_8_best_vgaf)\n";
        return 2;
    }

    const std::string models_dir = find_models_dir(argv[0], opt.models_dir);
    std::string err;

    ofe::RetinaFaceDetector detector;
    if (!detector.load(models_dir + "/RetinaFace_mobile320.ncnn.param",
                       models_dir + "/RetinaFace_mobile320.ncnn.bin",
                       opt.use_vulkan, opt.threads, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    ofe::EmotionClassifier classifier;
    if (!classifier.load(model_kind,
                         models_dir + "/" + opt.emotion_model + ".ncnn.param",
                         models_dir + "/" + opt.emotion_model + ".ncnn.bin",
                         opt.use_vulkan, opt.threads, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    std::cout << "Loaded models: " << detector.backend_label()
              << " + " << classifier.backend_label() << "\n";

    // Single-image verification mode
    if (!opt.image_path.empty()) {
        ofe::FrameRGB frame;
        if (!ofe::load_jpeg_file(opt.image_path, frame, err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto faces = detector.detect_rgb(frame.data.data(), frame.width, frame.height, opt.face_conf);
        const auto t1 = std::chrono::steady_clock::now();

        if (faces.empty()) {
            std::cout << "No face detected in " << opt.image_path << "\n";
            return 0;
        }
        const auto& f = faces.front();
        const auto pred = classifier.predict_roi_rgb(
            frame.data.data(), frame.width, frame.height,
            static_cast<int>(f.x1), static_cast<int>(f.y1),
            static_cast<int>(f.x2), static_cast<int>(f.y2));
        const auto t2 = std::chrono::steady_clock::now();

        const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double emo_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
        std::cout << std::fixed << std::setprecision(2)
                  << "Face @ (" << static_cast<int>(f.x1) << " " << static_cast<int>(f.y1)
                  << " " << static_cast<int>(f.x2) << " " << static_cast<int>(f.y2)
                  << ") score=" << std::setprecision(4) << f.score
                  << " | " << ofe::kEmotionNames[pred.top_index] << " "
                  << ofe::kEmotionEmojis[pred.top_index] << " (" << std::setprecision(1)
                  << (pred.top_confidence * 100.0f) << "%)";
        if (pred.has_va) {
            std::cout << std::setprecision(2) << " V=" << pred.valence << " A=" << pred.arousal;
        }
        std::cout << " | det=" << det_ms << "ms emo=" << emo_ms << "ms total=" << (det_ms + emo_ms) << "ms\n";
        return 0;
    }

    // Select and open camera
    const auto devices = ofe::list_video_devices();
    std::string device_path;
    if (!select_device(opt, devices, device_path, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    ofe::V4L2Camera camera;
    if (!camera.open(device_path, opt.width, opt.height, opt.fps, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    ofe::ObsOverlayServer server;
    if (!server.start(opt.host, opt.port, opt.out_svg, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    std::cout << "Camera opened : " << device_path << " (" << camera.width() << "x" << camera.height()
              << " @ " << camera.fps() << " FPS, " << camera.pixel_format() << ")\n"
              << "Trigger       : threshold=" << static_cast<int>(tcfg.threshold * 100) << "%"
              << " hysteresis=" << static_cast<int>(tcfg.hysteresis * 100) << "%"
              << " hold=" << tcfg.hold_ms << "ms smooth=" << tcfg.smooth_alpha << "\n"
              << "OBS Browser Source URLs:\n"
              << "  Fixed overlay  : " << server.url() << "\n"
              << "  Face-tracked   : " << server.url() << "?track=1&mirror=1\n"
              << "  With label     : " << server.url() << "?label=1\n"
              << "  Debug preview  : " << server.url() << "?debug=1&label=1\n"
              << "Recalibrate live: curl -X POST " << server.url() << "api/calibrate\n";
    if (!opt.out_svg.empty()) {
        std::cout << "OBS Image SVG : " << opt.out_svg << "\n";
    }
    if (opt.calibrate) {
        std::cout << "Calibration   : starting neutral calibration (" << opt.calibrate_ms
                  << "ms) — look relaxed at your screen...\n";
    }
    std::cout << "Press Ctrl+C to stop.\n";

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    ofe::EmotionTrigger trigger(tcfg);
    ofe::NeutralCalibrator calibrator(opt.calibrate_ms, opt.neutral_bias);
    if (opt.calibrate) {
        calibrator.start(steady_now_ms());
    }
    ofe::FrameRGB frame;
    int frame_count = 0;
    double det_ms_ema = 0.0;
    double emo_ms_ema = 0.0;
    int64_t last_print_ms = 0;

    while (!g_stop.load()) {
        const int64_t poll_ms = steady_now_ms();
        if (server.take_calibrate_request()) {
            calibrator.start(poll_ms);
            if (!opt.quiet) {
                std::cout << "\nRecalibrating neutral baseline (" << opt.calibrate_ms
                          << "ms) — look relaxed at your screen...\n";
            }
        }
        if (server.take_calibrate_reset_request()) {
            calibrator.reset();
            if (!opt.quiet) {
                std::cout << "\nNeutral calibration reset.\n";
            }
        }

        std::string gerr;
        if (!camera.grab_rgb(frame, 500, gerr)) {
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto faces = detector.detect_rgb(frame.data.data(), frame.width, frame.height, opt.face_conf);
        const auto t1 = std::chrono::steady_clock::now();

        ofe::OverlayState st;
        double emo_ms = 0.0;
        const int64_t now_ms = steady_now_ms();
        if (!faces.empty()) {
            const auto& f = faces.front();
            auto pred = classifier.predict_roi_rgb(
                frame.data.data(), frame.width, frame.height,
                static_cast<int>(f.x1), static_cast<int>(f.y1),
                static_cast<int>(f.x2), static_cast<int>(f.y2));
            const auto t2 = std::chrono::steady_clock::now();
            emo_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();

            ofe::NormalizedBox box;
            box.valid = true;
            box.x = ((f.x1 + f.x2) * 0.5f) / static_cast<float>(frame.width);
            box.y = ((f.y1 + f.y2) * 0.5f) / static_cast<float>(frame.height);
            box.w = (f.x2 - f.x1) / static_cast<float>(frame.width);
            box.h = (f.y2 - f.y1) / static_cast<float>(frame.height);

            if (calibrator.is_calibrating()) {
                const bool finished = calibrator.feed_sample(pred, now_ms);
                st = trigger.update_no_face(now_ms);
                st.calibrating = !finished;
                st.face_box = box;
                if (finished && !opt.quiet) {
                    const auto& b = calibrator.baseline();
                    int max_idx = 0;
                    for (int i = 1; i < ofe::kNumEmotions; ++i) {
                        if (b[i] > b[max_idx]) max_idx = i;
                    }
                    std::cout << "\nCalibration complete (" << calibrator.sample_count()
                              << " samples, removed " << ofe::kEmotionNames[max_idx]
                              << " resting bias " << std::fixed << std::setprecision(2)
                              << b[max_idx] << ")\n";
                }
            } else {
                if (calibrator.is_calibrated()) {
                    pred = calibrator.apply(pred);
                }
                st = trigger.update(pred, box, now_ms);
                st.calibrating = false;
            }
        } else {
            st = trigger.update_no_face(now_ms);
            st.calibrating = calibrator.is_calibrating();
        }

        const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        det_ms_ema = (det_ms_ema == 0.0) ? det_ms : (0.85 * det_ms_ema + 0.15 * det_ms);
        emo_ms_ema = (emo_ms_ema == 0.0) ? emo_ms : (0.85 * emo_ms_ema + 0.15 * emo_ms);

        server.publish(st);
        ++frame_count;

        if (!opt.quiet && (now_ms - last_print_ms >= 200)) {
            last_print_ms = now_ms;
            const double total_ms = std::max(0.01, det_ms_ema + emo_ms_ema);
            std::string status_txt = "hidden";
            if (st.calibrating) {
                status_txt = "CALIBRATING (" + std::to_string(calibrator.sample_count()) + ")";
            } else if (st.visible) {
                status_txt = st.emotion + " " + st.emoji + " " + std::to_string(static_cast<int>(st.confidence * 100)) + "%";
            }
            std::printf("\r[frame %5d] det=%.1fms emo=%.1fms (%.0f model FPS) | OBS: %-22s",
                        frame_count, det_ms_ema, emo_ms_ema, 1000.0 / total_ms,
                        status_txt.c_str());
            std::fflush(stdout);
        }

        if (opt.max_frames > 0 && frame_count >= opt.max_frames) {
            break;
        }
    }

    if (!opt.quiet) std::cout << "\n";
    server.stop();
    camera.close();
    return 0;
}
