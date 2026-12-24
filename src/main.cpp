#include "app_config.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/video_worker.hpp"
#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/gesture_reactions.hpp"
#include "server/obs_server.hpp"
#include "vision/embedded_models.hpp"
#include "vision/emotion.hpp"
#include "vision/face_detector.hpp"
#include "vision/hand_detector.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true);
}

int64_t steady_now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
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
        if (fs::exists(c / "scrfd_10g_kps.ncnn.param") ||
            fs::exists(c / "scrfd_2.5g_kps.ncnn.param") ||
            fs::exists(c / "RetinaFace_mobile320.ncnn.param")) {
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

bool select_device(const ofe::AppConfig& cfg, const std::vector<ofe::VideoDeviceInfo>& devs,
                   std::string& chosen_path, std::string& err) {
    if (devs.empty()) {
        err = "No V4L2 video capture devices found under /dev/video*";
        return false;
    }
    if (!cfg.device.empty()) {
        if (cfg.device.rfind("/dev/", 0) == 0) {
            chosen_path = cfg.device;
            return true;
        }
        try {
            const int idx = std::stoi(cfg.device);
            for (const auto& d : devs) {
                if (d.index == idx) {
                    chosen_path = d.path;
                    return true;
                }
            }
            err = "Device index out of range: " + cfg.device;
            return false;
        } catch (...) {
            err = "Invalid --device argument: " + cfg.device;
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

// Normalize SCRFD face box into an MTCNN/RetinaFace-compatible ROI for EmotiEffLib emotion models
// (prevents SCRFD's narrower/lower box from clipping eyebrows or horizontally stretching 224x224 input).
void compute_emotion_roi(const ofe::FaceBox& f, bool is_scrfd, int frame_w, int frame_h,
                         int& rx1, int& ry1, int& rx2, int& ry2) {
    float x1 = f.x1;
    float y1 = f.y1;
    float x2 = f.x2;
    float y2 = f.y2;
    if (is_scrfd) {
        const float cx = (x1 + x2) * 0.5f;
        const float w = std::max(1.0f, x2 - x1);
        const float h = std::max(1.0f, y2 - y1);
        y1 -= 0.03f * h;
        y2 -= 0.04f * h;
        const float adj_h = std::max(1.0f, y2 - y1);
        const float adj_w = std::max(w * 1.04f, adj_h * 0.78f);
        x1 = cx - adj_w * 0.5f;
        x2 = cx + adj_w * 0.5f;
    }
    rx1 = std::clamp(static_cast<int>(std::lround(x1)), 0, std::max(0, frame_w - 1));
    ry1 = std::clamp(static_cast<int>(std::lround(y1)), 0, std::max(0, frame_h - 1));
    rx2 = std::clamp(static_cast<int>(std::lround(x2)), rx1 + 1, std::max(1, frame_w));
    ry2 = std::clamp(static_cast<int>(std::lround(y2)), ry1 + 1, std::max(1, frame_h));
}

int run_single_image(const ofe::AppConfig& cfg,
                     ofe::FaceDetector* detector,
                     ofe::EmotionClassifier* classifier,
                     ofe::HandDetector* hand_detector) {
    ofe::FrameRGB frame;
    std::string err;
    if (!ofe::load_jpeg_file(cfg.image_path, frame, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    if (detector) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto faces = detector->detect_rgb(frame.data.data(), frame.width, frame.height, cfg.face_conf);
        const auto t1 = std::chrono::steady_clock::now();

        if (faces.empty()) {
            std::cout << "No face detected in " << cfg.image_path << "\n";
        } else {
            ofe::AutoFramer framer(cfg.framing);
            const auto framing = framer.update(faces, frame.width, frame.height, 0);
            const auto& f = faces[framing.tracked_face_index >= 0 ? framing.tracked_face_index : 0];
            const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

            std::cout << std::fixed << std::setprecision(2)
                      << "Face @ (" << static_cast<int>(f.x1) << " " << static_cast<int>(f.y1)
                      << " " << static_cast<int>(f.x2) << " " << static_cast<int>(f.y2)
                      << ") score=" << std::setprecision(4) << f.score;

            double emo_ms = 0.0;
            if (classifier) {
                int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
                const bool is_scrfd = (detector->model_name() != "RetinaFace_mobile320");
                compute_emotion_roi(f, is_scrfd, frame.width, frame.height, rx1, ry1, rx2, ry2);
                const auto pred = classifier->predict_roi_rgb(
                    frame.data.data(), frame.width, frame.height, rx1, ry1, rx2, ry2);
                const auto t2 = std::chrono::steady_clock::now();
                emo_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
                std::cout << " | " << ofe::kEmotionNames[pred.top_index] << " "
                          << ofe::kEmotionEmojis[pred.top_index] << " (" << std::setprecision(1)
                          << (pred.top_confidence * 100.0f) << "%)";
                if (pred.has_va) {
                    std::cout << std::setprecision(2) << " V=" << pred.valence << " A=" << pred.arousal;
                }
            }

            if (cfg.enable_camera) {
                std::cout << std::setprecision(2)
                          << " | crop=(" << static_cast<int>(framing.crop_px.x) << "," << static_cast<int>(framing.crop_px.y)
                          << " " << static_cast<int>(framing.crop_px.w) << "x" << static_cast<int>(framing.crop_px.h)
                          << " " << framing.state.zoom << "x)";
            }

            std::cout << std::setprecision(2) << " | det=" << det_ms << "ms";
            if (classifier) {
                std::cout << " emo=" << emo_ms << "ms total=" << (det_ms + emo_ms) << "ms";
            }
            std::cout << "\n";
        }
    }

    if (hand_detector) {
        const auto th0 = std::chrono::steady_clock::now();
        const auto hands = hand_detector->detect_rgb(
            frame.data.data(), frame.width, frame.height, cfg.hand_conf, 2);
        const auto th1 = std::chrono::steady_clock::now();
        const double hand_ms = std::chrono::duration<double, std::milli>(th1 - th0).count();
        std::cout << std::fixed << std::setprecision(2)
                  << "Hands detected: " << hands.size()
                  << " | candidate=" << ofe::reaction_id_str(ofe::detect_reaction_candidate(hands))
                  << " | hand=" << hand_ms << "ms\n";
        for (size_t i = 0; i < hands.size(); ++i) {
            const auto& h = hands[i];
            std::cout << "  hand[" << i << "] palm=" << h.palm_score
                      << " score=" << h.landmark_score
                      << " pose=" << ofe::hand_pose_name(ofe::classify_hand_pose(h))
                      << " wrist=(" << h.points[0].x << "," << h.points[0].y << ")"
                      << " thumb=(" << h.points[4].x << "," << h.points[4].y << ")"
                      << " idx=(" << h.points[8].x << "," << h.points[8].y << ")"
                      << " mid=(" << h.points[12].x << "," << h.points[12].y << ")"
                      << " pnk=(" << h.points[20].x << "," << h.points[20].y << ")\n";
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    ofe::AppConfig cfg;
    std::string err;
    if (!ofe::parse_cli_args(argc, argv, cfg, err)) {
        std::cerr << "Error: " << err << "\n";
        return 2;
    }

    if (cfg.show_help) {
        ofe::print_cli_help(argv[0]);
        return 0;
    }
    if (cfg.show_version) {
#ifndef SMARTCAM_VERSION
#define SMARTCAM_VERSION "0.2.0"
#endif
        std::cout << "obs-smartcam " << SMARTCAM_VERSION;
        const size_t n_emb = ofe::embedded_model_count();
        if (n_emb > 0) {
            std::cout << " (self-contained, " << n_emb << " embedded models)";
        }
        std::cout << "\n";
        return 0;
    }
    if (cfg.list_devices) {
        print_devices(ofe::list_video_devices());
        return 0;
    }

    const bool force_external_models = !cfg.models_dir.empty();
    const std::string models_dir = find_models_dir(argv[0], cfg.models_dir);

    const bool need_face = cfg.enable_camera || cfg.enable_emotion;
    std::unique_ptr<ofe::FaceDetector> detector;
    if (need_face) {
        namespace fs = std::filesystem;
        detector = std::make_unique<ofe::FaceDetector>();
        ofe::FaceModelKind active_kind = cfg.face_model_kind;
        std::string active_name = cfg.face_model;

        const ofe::EmbeddedModelData* emb = force_external_models ? nullptr : ofe::find_embedded_model(active_name);
        if (emb) {
            if (!detector->load_from_memory(active_kind,
                                            reinterpret_cast<const char*>(emb->param_data),
                                            emb->bin_data, emb->bin_size,
                                            cfg.use_vulkan, cfg.threads, err, cfg.face_input_size)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        } else {
            if (!fs::exists(fs::path(models_dir) / (active_name + ".ncnn.param")) &&
                active_kind != ofe::FaceModelKind::RetinaFace320 &&
                fs::exists(fs::path(models_dir) / "RetinaFace_mobile320.ncnn.param")) {
                std::cerr << "Warning: " << active_name << " not found in " << models_dir
                          << ", falling back to RetinaFace_mobile320\n";
                active_kind = ofe::FaceModelKind::RetinaFace320;
                active_name = "RetinaFace_mobile320";
            }
            if (!detector->load(active_kind,
                                models_dir + "/" + active_name + ".ncnn.param",
                                models_dir + "/" + active_name + ".ncnn.bin",
                                cfg.use_vulkan, cfg.threads, err, cfg.face_input_size)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        }
    }

    std::unique_ptr<ofe::EmotionClassifier> classifier;
    if (cfg.enable_emotion) {
        classifier = std::make_unique<ofe::EmotionClassifier>();
        const ofe::EmbeddedModelData* emb = force_external_models ? nullptr : ofe::find_embedded_model(cfg.emotion_model);
        if (emb) {
            if (!classifier->load_from_memory(cfg.emotion_model_kind,
                                              reinterpret_cast<const char*>(emb->param_data),
                                              emb->bin_data, emb->bin_size,
                                              cfg.use_vulkan, cfg.threads, err)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        } else {
            if (!classifier->load(cfg.emotion_model_kind,
                                  models_dir + "/" + cfg.emotion_model + ".ncnn.param",
                                  models_dir + "/" + cfg.emotion_model + ".ncnn.bin",
                                  cfg.use_vulkan, cfg.threads, err)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        }
    }

    std::unique_ptr<ofe::HandDetector> hand_detector;
    bool reactions_active = cfg.enable_reactions;
    if (reactions_active) {
        namespace fs = std::filesystem;
        const ofe::EmbeddedModelData* palm_emb = force_external_models ? nullptr : ofe::find_embedded_model("palm_full");
        const ofe::EmbeddedModelData* hand_emb = force_external_models ? nullptr : ofe::find_embedded_model("hand_full");
        if (palm_emb && hand_emb) {
            hand_detector = std::make_unique<ofe::HandDetector>();
            if (!hand_detector->load_from_memory(reinterpret_cast<const char*>(palm_emb->param_data),
                                                 palm_emb->bin_data, palm_emb->bin_size,
                                                 reinterpret_cast<const char*>(hand_emb->param_data),
                                                 hand_emb->bin_data, hand_emb->bin_size,
                                                 cfg.use_vulkan, cfg.threads, err)) {
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        } else {
            const std::string palm_p = models_dir + "/palm_full.ncnn.param";
            const std::string palm_b = models_dir + "/palm_full.ncnn.bin";
            const std::string hand_p = models_dir + "/hand_full.ncnn.param";
            const std::string hand_b = models_dir + "/hand_full.ncnn.bin";
            if (fs::exists(palm_p) && fs::exists(palm_b) && fs::exists(hand_p) && fs::exists(hand_b)) {
                hand_detector = std::make_unique<ofe::HandDetector>();
                if (!hand_detector->load(palm_p, palm_b, hand_p, hand_b,
                                         cfg.use_vulkan, cfg.threads, err)) {
                    std::cerr << "Error: " << err << "\n";
                    return 1;
                }
            } else {
                std::cerr << "Warning: hand gesture models (palm_full/hand_full) not found in "
                          << models_dir << " — disabling reactions module\n";
                reactions_active = false;
            }
        }
    }

    std::cout << "Loaded models : ";
    bool printed_any = false;
    if (detector) {
        std::cout << detector->backend_label();
        printed_any = true;
    }
    if (classifier) {
        std::cout << (printed_any ? " + " : "") << classifier->backend_label();
        printed_any = true;
    }
    if (hand_detector) {
        std::cout << (printed_any ? " + " : "") << hand_detector->backend_label();
    }
    std::cout << "\n";

    if (!cfg.image_path.empty()) {
        return run_single_image(cfg, detector.get(), classifier.get(), hand_detector.get());
    }

    const auto devices = ofe::list_video_devices();
    std::string device_path;
    if (!select_device(cfg, devices, device_path, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    ofe::V4L2Camera camera;
    if (!camera.open(device_path, cfg.width, cfg.height, cfg.fps, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    ofe::ServerConfig scfg;
    scfg.host = cfg.host;
    scfg.port = cfg.port;
    scfg.out_svg_path = cfg.out_svg;
    scfg.emotion_enabled = cfg.enable_emotion;
    scfg.camera_enabled = cfg.enable_camera;
    scfg.auto_frame_enabled = cfg.framing.enabled;
    scfg.reactions_enabled = reactions_active;

    ofe::ObsServer server;
    if (!server.start(scfg, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    int out_w = 0;
    int out_h = 0;
    if (cfg.enable_camera) {
        ofe::compute_output_dimensions(camera.width(), camera.height(), cfg.framing.target_aspect,
                                       cfg.req_frame_width, cfg.req_frame_height, out_w, out_h);
    }

    std::cout << "Camera opened : " << device_path << " (" << camera.width() << "x" << camera.height()
              << " @ " << camera.fps() << " FPS, " << camera.pixel_format() << ")\n";
    if (cfg.enable_camera) {
        std::cout << "Camera module : ON | auto-frame=" << (cfg.framing.enabled ? "ON" : "OFF")
                  << " (" << out_w << "x" << out_h << ", fill=" << static_cast<int>(cfg.framing.face_fill * 100)
                  << "%, zoom=" << cfg.framing.min_zoom << "x.." << cfg.framing.max_zoom
                  << "x, q=" << cfg.jpeg_quality << ")\n";
    } else {
        std::cout << "Camera module : OFF (--no-camera)\n";
    }
    if (cfg.enable_emotion) {
        std::cout << "Emotion module: ON | threshold=" << static_cast<int>(cfg.trigger.threshold * 100) << "%"
                  << " hysteresis=" << static_cast<int>(cfg.trigger.hysteresis * 100) << "%"
                  << " hold=" << cfg.trigger.hold_ms << "ms smooth=" << cfg.trigger.smooth_alpha << "\n";
    } else {
        std::cout << "Emotion module: OFF (--no-emotion)\n";
    }
    if (reactions_active) {
        std::cout << "Reactions mod : ON | hold=" << cfg.reactions.hold_ms << "ms cooldown="
                  << cfg.reactions.cooldown_ms << "ms hand_skip=" << cfg.hand_skip << "\n";
    } else {
        std::cout << "Reactions mod : OFF\n";
    }

    std::cout << "OBS Browser Source URLs:\n";
    if (cfg.enable_camera) {
        std::cout << "  Auto-framed cam : " << server.base_url() << "camera?mirror=1\n"
                  << "    (options: ?shape=circle|rounded|fluid | ?fit=contain | ?debug=1)\n"
                  << "  Raw MJPEG feed  : " << server.base_url() << "video  (snapshot: "
                  << server.base_url() << "snapshot.jpg)\n";
    }
    if (cfg.enable_emotion) {
        std::cout << "  Emotion overlay : " << server.base_url() << "emotion\n"
                  << "    (options: ?label=1 | ?track=1&framed=1&mirror=1 | ?debug=1&label=1; alias: "
                  << server.base_url() << ")\n";
    }
    if (reactions_active) {
        std::cout << "  Reactions fx    : " << server.base_url() << "reactions?mirror=1\n"
                  << "    (options: ?debug=1 -> keys 1-8 preview | POST /api/reactions/trigger?name=fireworks)\n";
    }
    std::cout << "  Fluid mask      : " << server.base_url() << "mask\n";
    if (cfg.enable_emotion && !cfg.out_svg.empty()) {
        std::cout << "OBS Image SVG : " << cfg.out_svg << "\n";
    }
    if (cfg.enable_emotion && cfg.calibrate) {
        std::cout << "Calibration   : starting neutral calibration (" << cfg.calibrate_ms
                  << "ms) — look relaxed at your screen...\n";
    }
    std::cout << "Press Ctrl+C to stop.\n";

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    ofe::AutoFramer auto_framer(cfg.framing);
    ofe::EmotionTrigger trigger(cfg.trigger);
    ofe::ReactionTrigger reaction_trigger(cfg.reactions);
    ofe::NeutralCalibrator calibrator(cfg.calibrate_ms, cfg.neutral_bias);
    if (cfg.enable_emotion && cfg.calibrate) {
        calibrator.start(steady_now_ms());
    }

    ofe::FrameRGB frame;
    ofe::AsyncVideoWorker video_worker;
    if (cfg.enable_camera) {
        video_worker.start(&server, out_w, out_h, cfg.jpeg_quality);
    }

    int frame_count = 0;
    double det_ms_ema = 0.0;
    double emo_ms_ema = 0.0;
    double hand_ms_ema = 0.0;
    // Lightweight 32x18 grid frame-motion meter (detects hand waves, body movement, nods
    // in <0.05 ms/frame to drive reactive fluid/flame/fireball masks even when face is still).
    struct FrameMotionMeter {
        enum : int { kGW = 32, kGH = 18 };
        std::array<float, kGW * kGH> prev{};
        bool initialized = false;
        float smooth_energy = 0.0f;
        float prev_cx = 0.5f;
        float prev_cy = 0.5f;
        bool has_centroid = false;
        float smooth_vx = 0.0f;
        float smooth_vy = 0.0f;
        int64_t last_ms = 0;

        void update(const uint8_t* rgb, int w, int h, int64_t now_ms,
                    float& out_energy, float& out_vx, float& out_vy) {
            if (!rgb || w < kGW || h < kGH) {
                out_energy = 0.0f;
                out_vx = 0.0f;
                out_vy = 0.0f;
                return;
            }
            const float dt = initialized
                                 ? std::clamp(static_cast<float>(now_ms - last_ms) * 0.001f, 0.005f, 0.25f)
                                 : 0.033f;
            float diff_sum = 0.0f;
            float cx_num = 0.0f;
            float cy_num = 0.0f;
            float w_sum = 0.0f;
            for (int gy = 0; gy < kGH; ++gy) {
                const int sy = (gy * h + h / 2) / kGH;
                const uint8_t* row = rgb + static_cast<size_t>(sy) * static_cast<size_t>(w) * 3;
                for (int gx = 0; gx < kGW; ++gx) {
                    const int sx = (gx * w + w / 2) / kGW;
                    const uint8_t* p = row + static_cast<size_t>(sx) * 3;
                    const float luma = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) * (1.0f / 255.0f);
                    const int idx = gy * kGW + gx;
                    if (initialized) {
                        const float d = std::abs(luma - prev[idx]);
                        // Gate out low-level webcam sensor noise
                        const float gated = std::max(0.0f, d - 0.038f);
                        diff_sum += gated;
                        if (gated > 0.0f) {
                            cx_num += (static_cast<float>(gx) + 0.5f) / static_cast<float>(kGW) * gated;
                            cy_num += (static_cast<float>(gy) + 0.5f) / static_cast<float>(kGH) * gated;
                            w_sum += gated;
                        }
                    }
                    prev[idx] = luma;
                }
            }
            const float mean_diff = diff_sum / static_cast<float>(kGW * kGH);
            const float raw_e = initialized ? std::clamp(std::tanh(mean_diff * 24.0f), 0.0f, 1.0f) : 0.0f;
            const float a_e = 1.0f - std::exp(-dt / (raw_e > smooth_energy ? 0.055f : 0.26f));
            smooth_energy += (raw_e - smooth_energy) * a_e;

            if (initialized && w_sum > 0.15f) {
                const float cx = cx_num / w_sum;
                const float cy = cy_num / w_sum;
                if (has_centroid) {
                    const float rvx = std::tanh(((cx - prev_cx) / dt) * 0.9f);
                    const float rvy = std::tanh(((cy - prev_cy) / dt) * 0.9f);
                    const float av = 1.0f - std::exp(-dt / 0.10f);
                    smooth_vx += (rvx - smooth_vx) * av;
                    smooth_vy += (rvy - smooth_vy) * av;
                }
                prev_cx = cx;
                prev_cy = cy;
                has_centroid = true;
            } else {
                const float dec = std::exp(-dt / 0.20f);
                smooth_vx *= dec;
                smooth_vy *= dec;
                if (smooth_energy < 0.03f) has_centroid = false;
            }

            initialized = true;
            last_ms = now_ms;
            out_energy = smooth_energy;
            out_vx = smooth_vx;
            out_vy = smooth_vy;
        }
    } frame_motion;

    int64_t last_print_ms = 0;
    ofe::ReactionState last_reaction_state{};

    while (!g_stop.load()) {
        const int64_t poll_ms = steady_now_ms();
        if (cfg.enable_emotion && server.take_calibrate_request()) {
            calibrator.start(poll_ms);
            if (!cfg.quiet) {
                std::cout << "\nRecalibrating neutral baseline (" << cfg.calibrate_ms
                          << "ms) — look relaxed at your screen...\n";
            }
        }
        if (cfg.enable_emotion && server.take_calibrate_reset_request()) {
            calibrator.reset();
            if (!cfg.quiet) {
                std::cout << "\nNeutral calibration reset.\n";
            }
        }
        if (cfg.enable_camera && server.take_framing_reset_request()) {
            auto_framer.reset();
            if (!cfg.quiet) {
                std::cout << "\nAuto-framing reset.\n";
            }
        }
        if (reactions_active) {
            const auto manual_rk = server.take_manual_reaction_request();
            if (manual_rk != ofe::ReactionKind::None) {
                last_reaction_state = reaction_trigger.trigger_manual(manual_rk, poll_ms);
                server.publish_reaction(last_reaction_state);
            }
        }

        std::string gerr;
        if (!camera.grab_rgb(frame, 500, gerr)) {
            continue;
        }

        const auto t0 = std::chrono::steady_clock::now();
        std::vector<ofe::FaceBox> faces;
        if (detector) {
            faces = detector->detect_rgb(frame.data.data(), frame.width, frame.height, cfg.face_conf);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const int64_t now_ms = steady_now_ms();

        // 1. Face tracking, auto-framing & motion telemetry
        float body_motion_energy = 0.0f;
        float body_motion_vx = 0.0f;
        float body_motion_vy = 0.0f;
        frame_motion.update(frame.data.data(), frame.width, frame.height, now_ms,
                            body_motion_energy, body_motion_vx, body_motion_vy);

        ofe::FramingResult framing{};
        if (detector) {
            framing = auto_framer.update(faces, frame.width, frame.height, now_ms);
            framing.state.camera_enabled = cfg.enable_camera;
            framing.state.motion_energy = std::clamp(
                std::max(framing.state.motion_energy, body_motion_energy), 0.0f, 1.0f);
            if (std::hypot(framing.state.motion_vx, framing.state.motion_vy) < 0.08f &&
                body_motion_energy > 0.12f) {
                framing.state.motion_vx = std::clamp(body_motion_vx * body_motion_energy, -1.0f, 1.0f);
                framing.state.motion_vy = std::clamp(body_motion_vy * body_motion_energy, -1.0f, 1.0f);
            }
            server.publish_framing(framing.state);
            if (cfg.enable_camera && server.wants_video_frame()) {
                video_worker.submit(frame.data, frame.width, frame.height, framing.crop_px);
            }
        } else {
            ofe::FramingState mstate{};
            mstate.camera_enabled = cfg.enable_camera;
            mstate.auto_frame = false;
            mstate.motion_vx = body_motion_vx;
            mstate.motion_vy = body_motion_vy;
            mstate.motion_energy = body_motion_energy;
            mstate.timestamp_ms = now_ms;
            server.publish_framing(mstate);
        }

        // 2. Optional emotion recognition & overlay
        double emo_ms = 0.0;
        ofe::EmotionState emo_state{};
        if (cfg.enable_emotion && classifier && detector) {
            if (framing.tracked_face_index >= 0) {
                const auto& f = faces[framing.tracked_face_index];
                int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
                const bool is_scrfd = (detector->model_name() != "RetinaFace_mobile320");
                compute_emotion_roi(f, is_scrfd, frame.width, frame.height, rx1, ry1, rx2, ry2);
                auto pred = classifier->predict_roi_rgb(
                    frame.data.data(), frame.width, frame.height, rx1, ry1, rx2, ry2);
                const auto t2 = std::chrono::steady_clock::now();
                emo_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();

                if (calibrator.is_calibrating()) {
                    const bool finished = calibrator.feed_sample(pred, now_ms);
                    emo_state = trigger.update_no_face(now_ms);
                    emo_state.calibrating = !finished;
                    emo_state.face_box = framing.state.face;
                    emo_state.framed_box = framing.state.face_rel;
                    if (finished && !cfg.quiet) {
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
                    emo_state = trigger.update(pred, framing.state.face, now_ms);
                    emo_state.framed_box = framing.state.face_rel;
                    emo_state.calibrating = false;
                }
            } else {
                emo_state = trigger.update_no_face(now_ms);
                emo_state.calibrating = calibrator.is_calibrating();
            }
            server.publish_emotion(emo_state);
        }

        // 3. Optional hand gesture reactions (runs every cfg.hand_skip frames for low overhead)
        double hand_ms = 0.0;
        if (reactions_active && hand_detector && (frame_count % cfg.hand_skip == 0)) {
            const auto th0 = std::chrono::steady_clock::now();
            const auto hands = hand_detector->detect_rgb(
                frame.data.data(), frame.width, frame.height, cfg.hand_conf, 2);
            const auto th1 = std::chrono::steady_clock::now();
            hand_ms = std::chrono::duration<double, std::milli>(th1 - th0).count();
            last_reaction_state = reaction_trigger.update(hands, frame.width, frame.height, now_ms);
            server.publish_reaction(last_reaction_state);
        }

        const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        det_ms_ema = (det_ms_ema == 0.0) ? det_ms : (0.85 * det_ms_ema + 0.15 * det_ms);
        emo_ms_ema = (emo_ms_ema == 0.0) ? emo_ms : (0.85 * emo_ms_ema + 0.15 * emo_ms);
        if (hand_ms > 0.0) {
            hand_ms_ema = (hand_ms_ema == 0.0) ? hand_ms : (0.85 * hand_ms_ema + 0.15 * hand_ms);
        }
        ++frame_count;

        if (!cfg.quiet && (now_ms - last_print_ms >= 200)) {
            last_print_ms = now_ms;
            const double total_ms = std::max(0.01, det_ms_ema + emo_ms_ema + hand_ms_ema / cfg.hand_skip);
            std::printf("\r[frame %5d]", frame_count);
            if (detector) std::printf(" det=%.1fms", det_ms_ema);
            if (cfg.enable_emotion) std::printf(" emo=%.1fms", emo_ms_ema);
            if (reactions_active) std::printf(" hand=%.1fms", hand_ms_ema);
            std::printf(" (%.0f FPS)", 1000.0 / total_ms);
            if (cfg.enable_camera) {
                std::printf(" | cam=%d zoom=%.2fx", server.video_client_count(), framing.state.zoom);
            }
            if (reactions_active) {
                std::printf(" | h=%d %s", last_reaction_state.hands_detected,
                            last_reaction_state.active ? last_reaction_state.reaction_id.c_str()
                                                       : last_reaction_state.candidate_id.c_str());
            }
            if (cfg.enable_emotion) {
                std::string status_txt = "hidden";
                if (emo_state.calibrating) {
                    status_txt = "CALIBRATING (" + std::to_string(calibrator.sample_count()) + ")";
                } else if (emo_state.visible) {
                    status_txt = emo_state.emotion + " " + emo_state.emoji + " " +
                                 std::to_string(static_cast<int>(emo_state.confidence * 100)) + "%";
                }
                std::printf(" | emo: %-18s", status_txt.c_str());
            }
            std::printf("   ");
            std::fflush(stdout);
        }

        if (cfg.max_frames > 0 && frame_count >= cfg.max_frames) {
            break;
        }
    }

    if (!cfg.quiet) std::cout << "\n";
    video_worker.stop();
    server.stop();
    camera.close();
    return 0;
}
