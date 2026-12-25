#include "app_config.hpp"
#include "capture/capture_health.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/video_worker.hpp"
#include "cli_runtime.hpp"
#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/frame_motion.hpp"
#include "features/gesture_reactions.hpp"
#include "server/obs_server.hpp"
#include "vision/embedded_models.hpp"
#include "vision/emotion.hpp"
#include "vision/face_detector.hpp"
#include "vision/hand_detector.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <poll.h>
#include <signal.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

static_assert(std::atomic<bool>::is_always_lock_free,
              "std::atomic<bool> must be always lock-free for async-signal-safe signal handling");
std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true, std::memory_order_relaxed);
}

bool stop_requested() {
    return g_stop.load(std::memory_order_relaxed);
}

// Temporarily mask SIGINT/SIGTERM while spawning worker threads so newly created
// threads inherit the blocked mask and stop signals deterministically wake the
// main thread's V4L2 poll().
class ScopedStopSignalMask {
public:
    ScopedStopSignalMask() {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        if (::pthread_sigmask(SIG_BLOCK, &mask, &prev_mask_) == 0) {
            active_ = true;
        }
    }

    ~ScopedStopSignalMask() {
        if (active_) {
            ::pthread_sigmask(SIG_SETMASK, &prev_mask_, nullptr);
        }
    }

    ScopedStopSignalMask(const ScopedStopSignalMask&) = delete;
    ScopedStopSignalMask& operator=(const ScopedStopSignalMask&) = delete;

private:
    sigset_t prev_mask_{};
    bool active_ = false;
};

void install_signal_handlers() {
    struct sigaction sa{};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    // Omit SA_RESTART so blocking stdin/poll calls return promptly on SIGINT/SIGTERM.
    sa.sa_flags = 0;
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);
}

void ignore_sigpipe() {
    struct sigaction sa{};
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    ::sigaction(SIGPIPE, &sa, nullptr);
}

int64_t steady_now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool sleep_interruptible_ms(int64_t duration_ms) {
    constexpr int64_t kSliceMs = 50;
    const int64_t deadline = steady_now_ms() + std::max<int64_t>(0, duration_ms);
    while (!stop_requested()) {
        const int64_t remaining = deadline - steady_now_ms();
        if (remaining <= 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(remaining, kSliceMs)));
    }
    return false;
}

ofe::InputWaitStatus wait_for_stdin_ready() {
    while (!stop_requested()) {
        pollfd pfd{};
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 100);
        if (pr > 0) {
            if ((pfd.revents & POLLNVAL) != 0 ||
                ((pfd.revents & POLLERR) != 0 && (pfd.revents & POLLIN) == 0)) {
                return ofe::InputWaitStatus::Error;
            }
            return ofe::InputWaitStatus::Ready;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return ofe::InputWaitStatus::Error;
        }
    }
    return ofe::InputWaitStatus::Interrupted;
}

bool select_live_device(const ofe::AppConfig& cfg, std::string& chosen_path, std::string& err) {
    ofe::DeviceSelectIO io{
        []() { return ofe::list_video_devices(); },
        []() { return ::isatty(STDIN_FILENO) != 0; },
        []() { return wait_for_stdin_ready(); },
        []() { return stop_requested(); },
        &std::cin,
        &std::cout,
    };
    return ofe::select_device(cfg.device, io, chosen_path, err);
}

struct LoadedModels {
    std::unique_ptr<ofe::FaceDetector> detector;
    std::unique_ptr<ofe::EmotionClassifier> classifier;
    std::unique_ptr<ofe::HandDetector> hand_detector;
    bool reactions_active = false;
};

template <typename ResolveModelsDir>
bool load_face_model(const ofe::AppConfig& cfg, const ResolveModelsDir& resolve_models_dir,
                     std::unique_ptr<ofe::FaceDetector>& detector, std::string& err) {
    namespace fs = std::filesystem;
    auto local_detector = std::make_unique<ofe::FaceDetector>();
    ofe::FaceModelKind active_kind = cfg.face_model_kind;
    std::string active_name = cfg.face_model;

    const ofe::EmbeddedModelData* emb =
        cfg.models_dir.empty() ? ofe::find_embedded_model(active_name) : nullptr;
    if (emb) {
        if (!local_detector->load_from_memory(active_kind, *emb,
                                              cfg.use_vulkan, cfg.threads, err, cfg.face_input_size)) {
            return false;
        }
        detector = std::move(local_detector);
        return true;
    }

    const std::string& models_dir = resolve_models_dir();
    const fs::path dir(models_dir);
    if (!ofe::model_pair_exists(dir, active_name) &&
        active_kind != ofe::FaceModelKind::RetinaFace320 &&
        ofe::model_pair_exists(dir, "RetinaFace_mobile320")) {
        std::cerr << "Warning: " << active_name << " not found in " << models_dir
                  << ", falling back to RetinaFace_mobile320\n";
        active_kind = ofe::FaceModelKind::RetinaFace320;
        active_name = "RetinaFace_mobile320";
    }
    if (!local_detector->load(active_kind,
                              (dir / (active_name + ".ncnn.param")).string(),
                              (dir / (active_name + ".ncnn.bin")).string(),
                              cfg.use_vulkan, cfg.threads, err, cfg.face_input_size)) {
        return false;
    }
    detector = std::move(local_detector);
    return true;
}

template <typename ResolveModelsDir>
bool load_emotion_model(const ofe::AppConfig& cfg, const ResolveModelsDir& resolve_models_dir,
                        std::unique_ptr<ofe::EmotionClassifier>& classifier, std::string& err) {
    namespace fs = std::filesystem;
    auto local_classifier = std::make_unique<ofe::EmotionClassifier>();
    const ofe::EmbeddedModelData* emb =
        cfg.models_dir.empty() ? ofe::find_embedded_model(cfg.emotion_model) : nullptr;
    if (emb) {
        if (!local_classifier->load_from_memory(cfg.emotion_model_kind, *emb,
                                                cfg.use_vulkan, cfg.threads, err)) {
            return false;
        }
        classifier = std::move(local_classifier);
        return true;
    }
    const std::string& models_dir = resolve_models_dir();
    const fs::path dir(models_dir);
    if (!local_classifier->load(cfg.emotion_model_kind,
                                (dir / (cfg.emotion_model + ".ncnn.param")).string(),
                                (dir / (cfg.emotion_model + ".ncnn.bin")).string(),
                                cfg.use_vulkan, cfg.threads, err)) {
        return false;
    }
    classifier = std::move(local_classifier);
    return true;
}

template <typename ResolveModelsDir>
bool load_hand_models(const ofe::AppConfig& cfg, const ResolveModelsDir& resolve_models_dir,
                      LoadedModels& models, std::string& err) {
    namespace fs = std::filesystem;
    const bool use_embedded = cfg.models_dir.empty();
    const ofe::EmbeddedModelData* palm_emb = use_embedded ? ofe::find_embedded_model("palm_full") : nullptr;
    const ofe::EmbeddedModelData* hand_emb = use_embedded ? ofe::find_embedded_model("hand_full") : nullptr;
    if (palm_emb && hand_emb) {
        auto local_hand = std::make_unique<ofe::HandDetector>();
        if (!local_hand->load_from_memory(*palm_emb, *hand_emb, cfg.use_vulkan, cfg.threads, err)) {
            return false;
        }
        models.hand_detector = std::move(local_hand);
        return true;
    }

    const std::string& models_dir = resolve_models_dir();
    const fs::path dir(models_dir);
    if (ofe::model_pair_exists(dir, "palm_full") && ofe::model_pair_exists(dir, "hand_full")) {
        auto local_hand = std::make_unique<ofe::HandDetector>();
        if (!local_hand->load((dir / "palm_full.ncnn.param").string(),
                              (dir / "palm_full.ncnn.bin").string(),
                              (dir / "hand_full.ncnn.param").string(),
                              (dir / "hand_full.ncnn.bin").string(),
                              cfg.use_vulkan, cfg.threads, err)) {
            return false;
        }
        models.hand_detector = std::move(local_hand);
        return true;
    }

    std::cerr << "Warning: hand gesture models (palm_full/hand_full) not found in "
              << models_dir << " — disabling reactions module\n";
    models.reactions_active = false;
    return true;
}

bool load_models(const ofe::AppConfig& cfg, const char* argv0,
                 LoadedModels& models, std::string& err) {
    std::string cached_models_dir;
    bool models_dir_resolved = false;
    auto resolve_models_dir = [&]() -> const std::string& {
        if (!models_dir_resolved) {
            cached_models_dir = ofe::find_models_dir(argv0, cfg.models_dir);
            models_dir_resolved = true;
        }
        return cached_models_dir;
    };
    const bool need_face = (cfg.enable_camera && cfg.framing.enabled) || cfg.enable_emotion;

    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }
    if (need_face) {
        bool ok = false;
        {
            ScopedStopSignalMask sig_mask;
            ok = load_face_model(cfg, resolve_models_dir, models.detector, err);
        }
        if (!ok) {
            return false;
        }
    }
    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }
    if (cfg.enable_emotion) {
        bool ok = false;
        {
            ScopedStopSignalMask sig_mask;
            ok = load_emotion_model(cfg, resolve_models_dir, models.classifier, err);
        }
        if (!ok) {
            return false;
        }
    }
    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }

    models.reactions_active = cfg.enable_reactions;
    if (models.reactions_active) {
        bool ok = false;
        {
            ScopedStopSignalMask sig_mask;
            ok = load_hand_models(cfg, resolve_models_dir, models, err);
        }
        if (!ok) {
            return false;
        }
    }
    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }

    if (!cfg.enable_camera && !cfg.enable_emotion && !models.reactions_active) {
        err = "No active modules remaining after model loading (hand gesture models unavailable)";
        return false;
    }
    return true;
}

void print_loaded_models(const LoadedModels& models) {
    std::cout << "Loaded models : ";
    bool printed_any = false;
    if (models.detector) {
        std::cout << models.detector->backend_label();
        printed_any = true;
    }
    if (models.classifier) {
        std::cout << (printed_any ? " + " : "") << models.classifier->backend_label();
        printed_any = true;
    }
    if (models.hand_detector) {
        std::cout << (printed_any ? " + " : "") << models.hand_detector->backend_label();
        printed_any = true;
    }
    if (!printed_any) {
        std::cout << "none (camera passthrough)";
    }
    std::cout << "\n" << std::flush;
}

struct StartupBannerInfo {
    std::string device_path;
    int out_w = 0;
    int out_h = 0;
    bool reactions_active = false;
    ofe::AutoFrameConfig framing{};
    ofe::TriggerConfig trigger{};
    ofe::ReactionConfig reactions{};
    int64_t calibrate_ms = 0;
};

void print_startup_banner(const ofe::AppConfig& cfg,
                          const StartupBannerInfo& info,
                          const ofe::V4L2Camera& camera,
                          const ofe::ObsServer& server) {
    std::cout << "Camera opened : " << info.device_path << " (" << camera.width() << "x" << camera.height()
              << " @ " << camera.fps() << " FPS, " << camera.pixel_format() << ")\n";
    if (cfg.enable_camera) {
        std::cout << "Camera module : ON | auto-frame=" << (info.framing.enabled ? "ON" : "OFF")
                  << " (" << info.out_w << "x" << info.out_h << ", fill="
                  << std::lround(info.framing.face_fill * 100.0f)
                  << "%, zoom=" << info.framing.min_zoom << "x.." << info.framing.max_zoom
                  << "x, q=" << cfg.jpeg_quality << ")\n";
    } else {
        std::cout << "Camera module : OFF (--no-camera)\n";
    }
    if (cfg.enable_emotion) {
        std::cout << "Emotion module: ON | threshold=" << std::lround(info.trigger.threshold * 100.0f) << "%"
                  << " hysteresis=" << std::lround(info.trigger.hysteresis * 100.0f) << "%"
                  << " hold=" << info.trigger.hold_ms << "ms smooth=" << info.trigger.smooth_alpha << "\n";
    } else {
        std::cout << "Emotion module: OFF (--no-emotion)\n";
    }
    if (info.reactions_active) {
        std::cout << "Reactions mod : ON | hold=" << info.reactions.hold_ms << "ms cooldown="
                  << info.reactions.cooldown_ms << "ms hand_skip=" << cfg.hand_skip << "\n";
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
    if (info.reactions_active) {
        std::cout << "  Reactions fx    : " << server.base_url() << "reactions?mirror=1\n"
                  << "    (options: ?debug=1 -> keys 1-8 preview | POST /api/reactions/trigger?name=fireworks)\n";
    }
    std::cout << "  Fluid mask      : " << server.base_url() << "mask\n";
    if (cfg.enable_emotion && !cfg.out_svg.empty()) {
        std::cout << "OBS Image SVG : " << cfg.out_svg << "\n";
    }
    if (cfg.enable_emotion && cfg.calibrate) {
        std::cout << "Calibration   : starting neutral calibration (" << info.calibrate_ms
                  << "ms) — look relaxed at your screen...\n";
    }
    std::cout << "Press Ctrl+C to stop.\n" << std::flush;
}

struct LiveStatus {
    uint64_t frame_count = 0;
    bool has_detector = false;
    bool reactions_active = false;
    double det_ms_ema = 0.0;
    double emo_ms_ema = 0.0;
    double hand_ms_ema = 0.0;
    int video_clients = 0;
    float zoom = 1.0f;
    int calibration_samples = 0;
    const ofe::EmotionState* emo_state = nullptr;
    const ofe::ReactionState* reaction_state = nullptr;
};

void print_live_status(const ofe::AppConfig& cfg, const LiveStatus& st) {
    std::printf("\r[frame %5" PRIu64 "]", st.frame_count);
    if (st.has_detector) std::printf(" det=%.1fms", st.det_ms_ema);
    if (cfg.enable_emotion) std::printf(" emo=%.1fms", st.emo_ms_ema);
    if (st.reactions_active) std::printf(" hand=%.1fms", st.hand_ms_ema);
    if (st.has_detector || cfg.enable_emotion || st.reactions_active) {
        const double total_ms = std::max(0.01, st.det_ms_ema + st.emo_ms_ema + st.hand_ms_ema / cfg.hand_skip);
        std::printf(" (%.0f FPS)", 1000.0 / total_ms);
    } else {
        std::printf(" passthrough");
    }
    if (cfg.enable_camera) {
        std::printf(" | cam=%d zoom=%.2fx", st.video_clients, st.zoom);
    }
    if (st.reactions_active && st.reaction_state) {
        std::printf(" | h=%d %-11s", st.reaction_state->hands_detected,
                    st.reaction_state->active ? st.reaction_state->reaction_id.c_str()
                                              : st.reaction_state->candidate_id.c_str());
    }
    if (cfg.enable_emotion && st.emo_state) {
        char status_buf[64];
        if (st.emo_state->calibrating) {
            std::snprintf(status_buf, sizeof(status_buf), "CALIBRATING (%d)", st.calibration_samples);
        } else if (st.emo_state->visible) {
            std::snprintf(status_buf, sizeof(status_buf), "%s %s %d%%",
                          st.emo_state->emotion.c_str(),
                          st.emo_state->emoji.c_str(),
                          static_cast<int>(st.emo_state->confidence * 100));
        } else {
            std::snprintf(status_buf, sizeof(status_buf), "hidden");
        }
        std::printf(" | emo: %-18s", status_buf);
    }
    std::printf("   ");
    std::fflush(stdout);
}

bool is_scrfd_detector(const ofe::FaceDetector& detector) {
    return detector.model_name() != "RetinaFace_mobile320";
}

struct SingleImageFaceReport {
    const ofe::FaceBox& face;
    const ofe::FramingResult& framing;
    const ofe::EmotionPrediction* emotion = nullptr;
    double det_ms = 0.0;
    double emo_ms = 0.0;
};

void print_single_image_face_report(const ofe::AppConfig& cfg,
                                    const SingleImageFaceReport& report) {
    const auto& f = report.face;
    std::cout << std::fixed << std::setprecision(2)
              << "Face @ (" << static_cast<int>(f.x1) << " " << static_cast<int>(f.y1)
              << " " << static_cast<int>(f.x2) << " " << static_cast<int>(f.y2)
              << ") score=" << std::setprecision(4) << f.score;
    if (report.emotion != nullptr) {
        const int emo_idx = ofe::sanitize_emotion_index(report.emotion->top_index);
        std::cout << " | " << ofe::kEmotionNames[emo_idx] << " "
                  << ofe::kEmotionEmojis[emo_idx] << " (" << std::setprecision(1)
                  << (report.emotion->top_confidence * 100.0f) << "%)";
        if (report.emotion->has_va) {
            std::cout << std::setprecision(2)
                      << " V=" << report.emotion->valence << " A=" << report.emotion->arousal;
        }
    }

    if (cfg.enable_camera) {
        std::cout << std::setprecision(2)
                  << " | crop=(" << static_cast<int>(report.framing.crop_px.x) << ","
                  << static_cast<int>(report.framing.crop_px.y) << " "
                  << static_cast<int>(report.framing.crop_px.w) << "x"
                  << static_cast<int>(report.framing.crop_px.h) << " "
                  << report.framing.state.zoom << "x)";
    }

    std::cout << std::setprecision(2) << " | det=" << report.det_ms << "ms";
    if (report.emotion != nullptr) {
        std::cout << " emo=" << report.emo_ms << "ms total=" << (report.det_ms + report.emo_ms) << "ms";
    }
    std::cout << "\n";
}

bool run_single_image_face_and_emotion(const ofe::AppConfig& cfg,
                                       const ofe::FrameRGB& frame,
                                       const LoadedModels& models) {
    if (!models.detector) {
        return true;
    }
    if (stop_requested()) {
        return false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const auto faces = models.detector->detect_rgb(
        frame.data.data(), frame.width, frame.height, cfg.face_conf);
    const auto t1 = std::chrono::steady_clock::now();
    if (stop_requested()) {
        return false;
    }

    ofe::AutoFrameConfig effective_framing = cfg.framing;
    effective_framing.enabled = cfg.enable_camera && cfg.framing.enabled;
    ofe::AutoFramer framer(effective_framing);
    const auto framing = framer.update(faces, frame.width, frame.height, 0);

    if (framing.tracked_face_index < 0 ||
        static_cast<size_t>(framing.tracked_face_index) >= faces.size()) {
        std::cout << "No face detected in " << cfg.image_path << "\n";
        return true;
    }

    const auto& face = faces[static_cast<size_t>(framing.tracked_face_index)];
    const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double emo_ms = 0.0;
    ofe::EmotionPrediction pred{};
    if (models.classifier) {
        if (stop_requested()) {
            return false;
        }
        int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
        ofe::compute_emotion_roi(
            face, is_scrfd_detector(*models.detector), frame.width, frame.height, rx1, ry1, rx2, ry2);
        const auto t_emo0 = std::chrono::steady_clock::now();
        pred = models.classifier->predict_roi_rgb(
            frame.data.data(), frame.width, frame.height, rx1, ry1, rx2, ry2);
        const auto t_emo1 = std::chrono::steady_clock::now();
        emo_ms = std::chrono::duration<double, std::milli>(t_emo1 - t_emo0).count();
        if (stop_requested()) {
            return false;
        }
    }

    print_single_image_face_report(
        cfg,
        SingleImageFaceReport{face, framing, models.classifier ? &pred : nullptr, det_ms, emo_ms});
    return true;
}

void run_single_image_hands(const ofe::AppConfig& cfg,
                            const ofe::FrameRGB& frame,
                            const LoadedModels& models) {
    if (!models.hand_detector || stop_requested()) {
        return;
    }

    const auto th0 = std::chrono::steady_clock::now();
    const auto hands = models.hand_detector->detect_rgb(
        frame.data.data(), frame.width, frame.height, cfg.hand_conf, 2);
    const auto th1 = std::chrono::steady_clock::now();
    if (stop_requested()) {
        return;
    }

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

int run_single_image(const ofe::AppConfig& cfg,
                     const ofe::FrameRGB& frame,
                     const LoadedModels& models) {
    if (!run_single_image_face_and_emotion(cfg, frame, models) || stop_requested()) {
        return 0;
    }
    run_single_image_hands(cfg, frame, models);
    return 0;
}

enum class CaptureAction {
    Retry,
    Reconnected,
    Stopped,
    FatalExit,
};

struct GrabFailure {
    const std::string& error;
    int64_t elapsed_ms = 0;
};

struct LiveFrameContext {
    const ofe::FrameRGB& frame;
    const std::vector<ofe::FaceBox>& faces;
    const ofe::FramingResult& framing;
    int64_t now_ms = 0;
};

struct FrameTimings {
    double det_ms = 0.0;
    double emo_ms = 0.0;
    double hand_ms = 0.0;
};

struct FaceDetectionResult {
    std::vector<ofe::FaceBox> faces;
    double elapsed_ms = 0.0;
};

struct LiveSessionDeps {
    const ofe::AppConfig& cfg;
    const std::string& device_path;
    const LoadedModels& models;
    ofe::V4L2Camera& camera;
    ofe::ObsServer& server;
    ofe::AsyncVideoWorker& video_worker;
    ofe::AutoFrameConfig effective_framing{};
    int out_w = 0;
    int out_h = 0;
};

class LiveSessionPipeline {
public:
    explicit LiveSessionPipeline(const LiveSessionDeps& deps)
        : cfg_(deps.cfg),
          device_path_(deps.device_path),
          models_(deps.models),
          camera_(deps.camera),
          server_(deps.server),
          video_worker_(deps.video_worker),
          effective_framing_(deps.effective_framing),
          out_w_(deps.out_w),
          out_h_(deps.out_h),
          is_scrfd_(deps.models.detector && is_scrfd_detector(*deps.models.detector)),
          auto_framer_(deps.effective_framing),
          emotion_trigger_(deps.cfg.trigger),
          calibrator_(deps.cfg.calibrate_ms, deps.cfg.neutral_bias),
          reaction_trigger_(deps.cfg.reactions) {
        effective_framing_ = auto_framer_.config();
        last_framing_state_.camera_enabled = cfg_.enable_camera;
        last_framing_state_.auto_frame = effective_framing_.enabled;
    }

    LiveSessionPipeline(const LiveSessionPipeline&) = delete;
    LiveSessionPipeline& operator=(const LiveSessionPipeline&) = delete;

    StartupBannerInfo startup_banner_info() const {
        return StartupBannerInfo{
            device_path_,
            out_w_,
            out_h_,
            models_.reactions_active,
            auto_framer_.config(),
            emotion_trigger_.config(),
            reaction_trigger_.config(),
            calibrator_.duration_ms(),
        };
    }

    int run() {
        struct EmotionShutdownGuard {
            LiveSessionPipeline* pipeline;
            explicit EmotionShutdownGuard(LiveSessionPipeline* p) : pipeline(p) {}
            ~EmotionShutdownGuard() {
                if (!pipeline) {
                    return;
                }
                try {
                    pipeline->reset_emotion_on_shutdown();
                } catch (...) {
                }
            }
            EmotionShutdownGuard(const EmotionShutdownGuard&) = delete;
            EmotionShutdownGuard& operator=(const EmotionShutdownGuard&) = delete;
        };
        EmotionShutdownGuard emotion_shutdown_guard{this};

        if (!stop_requested()) {
            start_initial_calibration();
        }

        ofe::FrameRGB frame;
        std::string grab_err;
        while (!stop_requested()) {
            poll_control_requests(steady_now_ms());

            if (capture_health_.needs_reopen()) {
                if (!handle_capture_action(attempt_camera_reopen())) {
                    break;
                }
                continue;
            }

            const int64_t grab_start_ms = steady_now_ms();
            if (!camera_.grab_rgb(frame, 500, grab_err)) {
                const int64_t elapsed_ms = steady_now_ms() - grab_start_ms;
                if (!handle_capture_action(handle_grab_failure(GrabFailure{grab_err, elapsed_ms}))) {
                    break;
                }
                continue;
            }
            if (stop_requested()) {
                break;
            }
            capture_health_.record_success();

            const FaceDetectionResult det = detect_faces(frame);
            if (stop_requested()) {
                break;
            }
            const int64_t now_ms = steady_now_ms();

            const ofe::FramingResult framing = update_framing_and_video(frame, det.faces, now_ms);
            if (stop_requested()) {
                break;
            }
            const double emo_ms = process_emotion_frame(LiveFrameContext{frame, det.faces, framing, now_ms});
            if (stop_requested()) {
                break;
            }
            const double hand_ms = process_reactions_frame(frame, now_ms);
            if (stop_requested()) {
                break;
            }

            update_telemetry_and_print(FrameTimings{det.elapsed_ms, emo_ms, hand_ms},
                                       framing.state.zoom, now_ms);

            if (cfg_.max_frames > 0 && frame_count_ >= static_cast<uint64_t>(cfg_.max_frames)) {
                break;
            }
        }
        return exit_code_;
    }

private:
    void reset_emotion_on_shutdown() {
        if (!cfg_.enable_emotion || (!emotion_state_.visible && !emotion_state_.calibrating)) {
            return;
        }
        calibrator_.reset();
        emotion_trigger_.clear_active();
        emotion_state_ = emotion_trigger_.update_no_face(steady_now_ms());
        emotion_state_.calibrating = false;
        server_.publish_emotion(emotion_state_);
    }

    uint64_t next_framing_seq(uint64_t candidate) {
        framing_seq_ = std::max(candidate, framing_seq_ + 1);
        return framing_seq_;
    }

    void start_initial_calibration() {
        if (!cfg_.enable_emotion || !cfg_.calibrate) {
            return;
        }
        const int64_t cal_ms = steady_now_ms();
        calibrator_.start(cal_ms);
        emotion_state_ = emotion_trigger_.update_no_face(cal_ms);
        emotion_state_.calibrating = true;
        server_.publish_emotion(emotion_state_);
    }

    void poll_control_requests(int64_t poll_ms) {
        ofe::ControlPollContext<ofe::EmotionTrigger, ofe::NeutralCalibrator,
                                ofe::AutoFramer, ofe::ReactionTrigger, ofe::ObsServer>
            ctx{
                .emotion_enabled = cfg_.enable_emotion,
                .camera_enabled = cfg_.enable_camera,
                .reactions_active = models_.reactions_active,
                .emotion_trigger = emotion_trigger_,
                .calibrator = calibrator_,
                .emotion_state = emotion_state_,
                .auto_framer = auto_framer_,
                .frame_motion = frame_motion_,
                .reaction_trigger = reaction_trigger_,
                .server = server_,
            };
        const ofe::ControlPollResult applied = ofe::apply_control_requests(ctx, poll_ms);
        if (cfg_.quiet) {
            return;
        }
        if (applied.calibration_started) {
            std::cout << "\nRecalibrating neutral baseline (" << calibrator_.duration_ms()
                      << "ms) — look relaxed at your screen...\n";
        }
        if (applied.calibration_reset) {
            std::cout << "\nNeutral calibration reset.\n";
        }
        if (applied.framing_reset) {
            std::cout << "\nAuto-framing reset.\n";
        }
    }

    void settle_capture_loss(int64_t now_ms) {
        ofe::CaptureLossContext<ofe::EmotionTrigger, ofe::NeutralCalibrator,
                                ofe::ReactionTrigger, ofe::ObsServer>
            ctx{
                .camera_enabled = cfg_.enable_camera,
                .auto_frame_enabled = effective_framing_.enabled,
                .emotion_enabled = cfg_.enable_emotion,
                .reactions_active = models_.reactions_active,
                .frame_motion = frame_motion_,
                .emotion_trigger = emotion_trigger_,
                .calibrator = calibrator_,
                .emotion_state = emotion_state_,
                .reaction_trigger = reaction_trigger_,
                .last_framing_state = last_framing_state_,
                .framing_seq = framing_seq_,
                .framing_settled = framing_settled_,
                .publisher = server_,
            };
        ofe::settle_capture_loss_state(ctx, now_ms);
    }

    CaptureAction attempt_camera_reopen() {
        if (stop_requested()) {
            return CaptureAction::Stopped;
        }

        const int64_t now_ms = steady_now_ms();
        settle_capture_loss(now_ms);

        const ofe::ReopenDecision plan = capture_health_.plan_reopen(now_ms);
        if (plan.action == ofe::ReopenAction::FatalExit) {
            std::cerr << "\nError: sustained V4L2 capture failure on " << device_path_
                      << "; exiting cleanly.\n";
            return CaptureAction::FatalExit;
        }

        camera_.close();
        if (!sleep_interruptible_ms(plan.backoff_ms)) {
            return CaptureAction::Stopped;
        }

        std::string reopen_err;
        const bool opened = camera_.open(
            device_path_, cfg_.width, cfg_.height, cfg_.fps, reopen_err);
        if (stop_requested()) {
            camera_.close();
            return CaptureAction::Stopped;
        }
        if (opened) {
            capture_health_.record_reopen_success();
            std::cerr << "\nInfo: reconnected camera " << device_path_ << " (" << camera_.width()
                      << "x" << camera_.height() << " @ " << camera_.fps() << " FPS, "
                      << camera_.pixel_format() << ")\n";
            return CaptureAction::Reconnected;
        }

        if (capture_health_.record_reopen_failure(steady_now_ms())) {
            std::cerr << "\nWarning: camera reopen failed (" << reopen_err << ")\n";
        }
        return CaptureAction::Retry;
    }

    CaptureAction handle_grab_failure(const GrabFailure& failure) {
        if (stop_requested()) {
            return CaptureAction::Stopped;
        }

        const int64_t now_ms = steady_now_ms();
        const ofe::GrabFailureDecision decision = capture_health_.classify_grab_failure(
            now_ms, failure.elapsed_ms, camera_.disconnected());
        if (decision.should_log) {
            std::cerr << "\nWarning: V4L2 capture error (" << failure.error << ")\n";
        }
        if (decision.action == ofe::GrabFailureAction::Reopen) {
            return attempt_camera_reopen();
        }
        if (decision.should_settle) {
            settle_capture_loss(now_ms);
        }
        if (decision.backoff_ms > 0 && !sleep_interruptible_ms(decision.backoff_ms)) {
            return CaptureAction::Stopped;
        }
        return CaptureAction::Retry;
    }

    bool sync_video_worker_dimensions() {
        if (!cfg_.enable_camera) {
            return true;
        }
        int new_out_w = 0;
        int new_out_h = 0;
        ofe::compute_output_dimensions(camera_.width(), camera_.height(),
                                       effective_framing_.target_aspect,
                                       cfg_.req_frame_width, cfg_.req_frame_height,
                                       new_out_w, new_out_h);
        if (new_out_w == out_w_ && new_out_h == out_h_) {
            return true;
        }

        bool restarted = false;
        {
            ScopedStopSignalMask sig_mask;
            restarted = video_worker_.start(
                &server_, new_out_w, new_out_h, cfg_.jpeg_quality);
        }
        if (!restarted) {
            if (!stop_requested()) {
                std::cerr << "\nError: failed to restart async video encoder worker ("
                          << new_out_w << "x" << new_out_h << ")\n";
                exit_code_ = 1;
            }
            return false;
        }
        out_w_ = new_out_w;
        out_h_ = new_out_h;
        if (!cfg_.quiet) {
            std::cerr << "\nInfo: resized video output to " << out_w_ << "x" << out_h_ << "\n";
        }
        return !stop_requested();
    }

    bool handle_capture_action(CaptureAction action) {
        switch (action) {
            case CaptureAction::FatalExit:
                exit_code_ = 1;
                return false;
            case CaptureAction::Stopped:
                return false;
            case CaptureAction::Reconnected:
                frame_motion_.reset();
                return sync_video_worker_dimensions();
            case CaptureAction::Retry:
                return true;
        }
        return true;
    }

    FaceDetectionResult detect_faces(const ofe::FrameRGB& frame) {
        FaceDetectionResult result{};
        const auto t0 = std::chrono::steady_clock::now();
        if (models_.detector) {
            std::optional<ScopedStopSignalMask> sig_mask;
            if (!detector_signals_warmed_) {
                sig_mask.emplace();
                detector_signals_warmed_ = true;
            }
            result.faces = models_.detector->detect_rgb(
                frame.data.data(), frame.width, frame.height, cfg_.face_conf);
        }
        const auto t1 = std::chrono::steady_clock::now();
        result.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return result;
    }

    ofe::FramingResult update_framing_and_video(const ofe::FrameRGB& frame,
                                                const std::vector<ofe::FaceBox>& faces,
                                                int64_t now_ms) {
        const ofe::FrameMotionSample body_motion =
            frame_motion_.update(frame.data.data(), frame.width, frame.height, now_ms);

        ofe::FramingResult framing{};
        if (cfg_.enable_camera || models_.detector) {
            framing = auto_framer_.update(faces, frame.width, frame.height, now_ms);
            framing.state.camera_enabled = cfg_.enable_camera;
            ofe::blend_frame_motion(framing.state, body_motion);
            framing.state.seq = next_framing_seq(framing.state.seq);
            last_framing_state_ = framing.state;
            framing_settled_ = false;
            server_.publish_framing(framing.state);
            if (cfg_.enable_camera && !stop_requested() && server_.wants_video_frame()) {
                video_worker_.submit(frame.data, frame.width, frame.height, framing.crop_px);
            }
        } else {
            ofe::FramingState mstate{};
            mstate.camera_enabled = false;
            mstate.auto_frame = false;
            ofe::blend_frame_motion(mstate, body_motion);
            mstate.timestamp_ms = now_ms;
            mstate.seq = next_framing_seq(0);
            last_framing_state_ = mstate;
            framing_settled_ = false;
            server_.publish_framing(mstate);
        }
        return framing;
    }

    double process_emotion_frame(const LiveFrameContext& fctx) {
        if (!cfg_.enable_emotion || !models_.detector || !models_.classifier) {
            return 0.0;
        }

        double emo_ms = 0.0;
        if (fctx.framing.tracked_face_index >= 0 &&
            static_cast<size_t>(fctx.framing.tracked_face_index) < fctx.faces.size()) {
            const auto& f = fctx.faces[static_cast<size_t>(fctx.framing.tracked_face_index)];
            int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
            ofe::compute_emotion_roi(f, is_scrfd_, fctx.frame.width, fctx.frame.height, rx1, ry1, rx2, ry2);
            const auto t_emo0 = std::chrono::steady_clock::now();
            ofe::EmotionPrediction pred{};
            {
                std::optional<ScopedStopSignalMask> sig_mask;
                if (!classifier_signals_warmed_) {
                    sig_mask.emplace();
                    classifier_signals_warmed_ = true;
                }
                pred = models_.classifier->predict_roi_rgb(
                    fctx.frame.data.data(), fctx.frame.width, fctx.frame.height, rx1, ry1, rx2, ry2);
            }
            const auto t_emo1 = std::chrono::steady_clock::now();
            emo_ms = std::chrono::duration<double, std::milli>(t_emo1 - t_emo0).count();
            if (stop_requested()) {
                return emo_ms;
            }

            if (calibrator_.is_calibrating()) {
                const bool finished = calibrator_.feed_sample(pred, fctx.now_ms);
                emotion_state_ = emotion_trigger_.update_no_face(fctx.now_ms);
                emotion_state_.calibrating = !finished;
                emotion_state_.face_box = fctx.framing.state.face;
                emotion_state_.framed_box = fctx.framing.state.face_rel;
                if (finished && !cfg_.quiet) {
                    const auto& b = calibrator_.baseline();
                    int max_idx = 0;
                    for (int i = 1; i < ofe::kNumEmotions; ++i) {
                        if (b[i] > b[max_idx]) max_idx = i;
                    }
                    std::printf("\nCalibration complete (%d samples, removed %s resting bias %.2f)\n",
                                calibrator_.sample_count(),
                                ofe::kEmotionNames[max_idx],
                                static_cast<double>(b[max_idx]));
                    std::fflush(stdout);
                }
            } else {
                if (calibrator_.is_calibrated()) {
                    pred = calibrator_.apply(pred);
                }
                emotion_state_ = emotion_trigger_.update(pred, fctx.framing.state.face, fctx.now_ms);
                emotion_state_.framed_box = fctx.framing.state.face_rel;
                emotion_state_.calibrating = false;
            }
        } else {
            emotion_state_ = emotion_trigger_.update_no_face(fctx.now_ms);
            emotion_state_.calibrating = calibrator_.is_calibrating();
        }
        if (emotion_state_.calibrating) {
            emotion_state_.visible = false;
        }
        server_.publish_emotion(emotion_state_);
        return emo_ms;
    }

    double process_reactions_frame(const ofe::FrameRGB& frame, int64_t now_ms) {
        if (!models_.reactions_active || !models_.hand_detector) {
            return 0.0;
        }
        if (cfg_.hand_skip > 1 && (frame_count_ % static_cast<uint64_t>(cfg_.hand_skip) != 0)) {
            ofe::expire_reaction_if_elapsed(reaction_trigger_, server_, now_ms);
            return 0.0;
        }
        const auto th0 = std::chrono::steady_clock::now();
        std::vector<ofe::HandLandmarks> hands;
        {
            std::optional<ScopedStopSignalMask> sig_mask;
            if (!hand_signals_warmed_) {
                sig_mask.emplace();
                hand_signals_warmed_ = true;
            }
            hands = models_.hand_detector->detect_rgb(
                frame.data.data(), frame.width, frame.height, cfg_.hand_conf, 2);
        }
        const auto th1 = std::chrono::steady_clock::now();
        const double hand_ms = std::chrono::duration<double, std::milli>(th1 - th0).count();
        if (stop_requested()) {
            return hand_ms;
        }
        reaction_trigger_.update(hands, frame.width, frame.height, now_ms);
        server_.publish_reaction(reaction_trigger_.state());
        return hand_ms;
    }

    void update_telemetry_and_print(const FrameTimings& timings, float zoom, int64_t now_ms) {
        det_ms_ema_ = (det_ms_ema_ == 0.0) ? timings.det_ms : (0.85 * det_ms_ema_ + 0.15 * timings.det_ms);
        emo_ms_ema_ = (emo_ms_ema_ == 0.0) ? timings.emo_ms : (0.85 * emo_ms_ema_ + 0.15 * timings.emo_ms);
        if (timings.hand_ms > 0.0) {
            hand_ms_ema_ = (hand_ms_ema_ == 0.0) ? timings.hand_ms
                                                 : (0.85 * hand_ms_ema_ + 0.15 * timings.hand_ms);
        }
        ++frame_count_;

        if (!cfg_.quiet && (now_ms - last_print_ms_ >= 200)) {
            last_print_ms_ = now_ms;
            print_live_status(cfg_, LiveStatus{
                frame_count_,
                models_.detector != nullptr,
                models_.reactions_active,
                det_ms_ema_,
                emo_ms_ema_,
                hand_ms_ema_,
                server_.video_client_count(),
                zoom,
                calibrator_.sample_count(),
                &emotion_state_,
                &reaction_trigger_.state(),
            });
        }
    }

    const ofe::AppConfig& cfg_;
    const std::string& device_path_;
    const LoadedModels& models_;
    ofe::V4L2Camera& camera_;
    ofe::ObsServer& server_;
    ofe::AsyncVideoWorker& video_worker_;
    ofe::AutoFrameConfig effective_framing_{};
    int out_w_ = 0;
    int out_h_ = 0;
    bool is_scrfd_ = false;
    ofe::AutoFramer auto_framer_;
    ofe::FrameMotionMeter frame_motion_{};
    ofe::EmotionTrigger emotion_trigger_;
    ofe::NeutralCalibrator calibrator_;
    ofe::ReactionTrigger reaction_trigger_;
    ofe::EmotionState emotion_state_{};
    ofe::FramingState last_framing_state_{};
    uint64_t framing_seq_ = 0;
    bool framing_settled_ = false;
    uint64_t frame_count_ = 0;
    double det_ms_ema_ = 0.0;
    double emo_ms_ema_ = 0.0;
    double hand_ms_ema_ = 0.0;
    int64_t last_print_ms_ = 0;
    bool detector_signals_warmed_ = false;
    bool classifier_signals_warmed_ = false;
    bool hand_signals_warmed_ = false;
    ofe::CaptureHealth capture_health_{};
    int exit_code_ = 0;
};

int run_live_session(const ofe::AppConfig& cfg,
                     const std::string& device_path,
                     const LoadedModels& models) {
    ignore_sigpipe();

    // Maintain strict RAII declaration order so shutdown always runs:
    // video_worker.stop() -> server.stop() -> camera.close().
    ofe::V4L2Camera camera;
    std::string err;
    if (!camera.open(device_path, cfg.width, cfg.height, cfg.fps, err)) {
        if (stop_requested()) {
            return 0;
        }
        std::cerr << "Error: " << err << "\n";
        return 1;
    }
    if (stop_requested()) {
        return 0;
    }

    ofe::AutoFrameConfig effective_framing = cfg.framing;
    effective_framing.enabled = cfg.enable_camera && cfg.framing.enabled;

    ofe::ServerConfig scfg;
    scfg.host = cfg.host;
    scfg.port = cfg.port;
    scfg.out_svg_path = cfg.out_svg;
    scfg.emotion_enabled = cfg.enable_emotion;
    scfg.camera_enabled = cfg.enable_camera;
    scfg.auto_frame_enabled = effective_framing.enabled;
    scfg.reactions_enabled = models.reactions_active;

    ofe::ObsServer server;
    bool server_started = false;
    {
        ScopedStopSignalMask sig_mask;
        server_started = server.start(scfg, err);
    }
    if (!server_started) {
        if (stop_requested()) {
            return 0;
        }
        std::cerr << "Error: " << err << "\n";
        return 1;
    }
    if (stop_requested()) {
        return 0;
    }

    int out_w = 0;
    int out_h = 0;
    if (cfg.enable_camera) {
        ofe::compute_output_dimensions(camera.width(), camera.height(), effective_framing.target_aspect,
                                       cfg.req_frame_width, cfg.req_frame_height, out_w, out_h);
    }

    ofe::AsyncVideoWorker video_worker;
    if (cfg.enable_camera) {
        bool worker_started = false;
        {
            ScopedStopSignalMask sig_mask;
            worker_started = video_worker.start(&server, out_w, out_h, cfg.jpeg_quality);
        }
        if (!worker_started) {
            if (stop_requested()) {
                return 0;
            }
            std::cerr << "Error: failed to start async video encoder worker\n";
            return 1;
        }
        if (stop_requested()) {
            return 0;
        }
    }

    LiveSessionPipeline pipeline(LiveSessionDeps{
        cfg,
        device_path,
        models,
        camera,
        server,
        video_worker,
        effective_framing,
        out_w,
        out_h,
    });
    print_startup_banner(cfg, pipeline.startup_banner_info(), camera, server);

    const int exit_code = pipeline.run();

    if (!cfg.quiet) std::cout << "\n";
    video_worker.stop();
    server.stop();
    camera.close();
    return exit_code;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const char* const argv0 = (argc > 0 && argv != nullptr) ? argv[0] : nullptr;

        ofe::AppConfig cfg;
        std::string err;
        if (!ofe::parse_cli_args(argc, argv, cfg, err)) {
            std::cerr << "Error: " << err << "\n";
            return 2;
        }

        if (cfg.show_help) {
            ofe::print_cli_help(argv0);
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
            ofe::print_devices(ofe::list_video_devices());
            return 0;
        }

        install_signal_handlers();

        // Validate input (--image or live camera device) before loading neural network models.
        ofe::FrameRGB image_frame;
        std::string device_path;
        if (!cfg.image_path.empty()) {
            if (!ofe::load_jpeg_file(cfg.image_path, image_frame, err)) {
                if (stop_requested()) {
                    return 0;
                }
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        } else {
            if (!select_live_device(cfg, device_path, err)) {
                if (stop_requested()) {
                    return 0;
                }
                std::cerr << "Error: " << err << "\n";
                return 1;
            }
        }
        if (stop_requested()) {
            return 0;
        }

        LoadedModels models;
        if (!load_models(cfg, argv0, models, err)) {
            if (stop_requested()) {
                return 0;
            }
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        if (stop_requested()) {
            return 0;
        }
        print_loaded_models(models);

        if (!cfg.image_path.empty()) {
            return run_single_image(cfg, image_frame, models);
        }

        return run_live_session(cfg, device_path, models);
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}
