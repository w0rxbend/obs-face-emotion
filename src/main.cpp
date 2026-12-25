#include "app_config.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/video_worker.hpp"
#include "features/auto_framer.hpp"
#include "features/emotion_trigger.hpp"
#include "features/format_utils.hpp"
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
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <poll.h>
#include <signal.h>
#include <string>
#include <string_view>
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

bool path_exists(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::exists(p, ec) && !ec;
}

bool model_pair_exists(const std::filesystem::path& dir, std::string_view stem) {
    const std::string base(stem);
    return path_exists(dir / (base + ".ncnn.param")) &&
           path_exists(dir / (base + ".ncnn.bin"));
}

std::string find_models_dir(const char* argv0, const std::string& cli_dir) {
    namespace fs = std::filesystem;
    if (!cli_dir.empty()) return cli_dir;
    std::vector<fs::path> candidates;
    std::error_code ec;
    const fs::path exe = fs::canonical("/proc/self/exe", ec);
    if (!ec) {
        candidates.push_back(exe.parent_path() / "models");
        candidates.push_back(exe.parent_path().parent_path() / "models");
    } else if (argv0) {
        candidates.push_back(fs::path(argv0).parent_path() / "models");
    }
    candidates.emplace_back("models");
    for (const auto& c : candidates) {
        if (model_pair_exists(c, "scrfd_10g_kps") ||
            model_pair_exists(c, "scrfd_2.5g_kps") ||
            model_pair_exists(c, "RetinaFace_mobile320") ||
            (model_pair_exists(c, "palm_full") && model_pair_exists(c, "hand_full")) ||
            model_pair_exists(c, "enet_b0_8_best_vgaf") ||
            model_pair_exists(c, "mbf_va_mtl")) {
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

bool resolve_device_by_index(const std::vector<ofe::VideoDeviceInfo>& devs,
                             int idx, std::string& chosen_path) {
    for (const auto& d : devs) {
        if (d.index == idx) {
            chosen_path = d.path;
            return true;
        }
    }
    return false;
}

bool select_device(const ofe::AppConfig& cfg, std::string& chosen_path, std::string& err) {
    if (cfg.device.rfind("/dev/", 0) == 0) {
        chosen_path = cfg.device;
        return true;
    }

    int requested_idx = -1;
    if (!cfg.device.empty() &&
        (!ofe::parse_strict_int(ofe::trim(cfg.device), requested_idx) || requested_idx < 0)) {
        err = "Invalid --device argument: " + cfg.device;
        return false;
    }

    const auto devs = ofe::list_video_devices();
    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }
    if (devs.empty()) {
        err = "No V4L2 video capture devices found under /dev/video*";
        return false;
    }

    if (!cfg.device.empty()) {
        if (!resolve_device_by_index(devs, requested_idx, chosen_path)) {
            err = "Device index out of range: " + cfg.device;
            return false;
        }
        return true;
    }

    print_devices(devs);
    if (!::isatty(STDIN_FILENO)) {
        chosen_path = devs.front().path;
        std::cout << "Non-interactive stdin: auto-selected [0] " << chosen_path << "\n";
        return true;
    }

    std::cout << "Select device index [0]: " << std::flush;
    while (!stop_requested()) {
        pollfd pfd{};
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, 100);
        if (pr > 0) {
            break;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = "Device selection aborted (poll error on stdin)";
            return false;
        }
    }
    if (stop_requested()) {
        err = "Interrupted";
        return false;
    }

    std::string line;
    if (!std::getline(std::cin, line)) {
        err = stop_requested() ? "Interrupted" : "Device selection aborted (EOF or read error on stdin)";
        return false;
    }
    const std::string trimmed = ofe::trim(line);
    if (trimmed.empty()) {
        chosen_path = devs.front().path;
        return true;
    }

    int idx = -1;
    if (!ofe::parse_strict_int(trimmed, idx) || idx < 0) {
        err = "Invalid numeric selection: " + trimmed;
        return false;
    }
    if (!resolve_device_by_index(devs, idx, chosen_path)) {
        err = "Invalid selection: " + trimmed;
        return false;
    }
    return true;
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
    if (!model_pair_exists(dir, active_name) &&
        active_kind != ofe::FaceModelKind::RetinaFace320 &&
        model_pair_exists(dir, "RetinaFace_mobile320")) {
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
    if (model_pair_exists(dir, "palm_full") && model_pair_exists(dir, "hand_full")) {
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
            cached_models_dir = find_models_dir(argv0, cfg.models_dir);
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
    std::cout << "\n";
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
    std::cout << "Press Ctrl+C to stop.\n";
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
        std::printf(" | h=%d %s", st.reaction_state->hands_detected,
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

enum class CaptureAction {
    Retry,
    Reconnected,
    Stopped,
    FatalExit,
};

struct CaptureHealth {
    std::string device_path;
    int consecutive_errors = 0;
    int consecutive_fast_errors = 0;
    int reopen_attempts = 0;
    int64_t fatal_since_ms = 0;
    int64_t last_log_ms = 0;
    bool needs_reopen = false;

    void record_success() {
        consecutive_errors = 0;
        consecutive_fast_errors = 0;
        reopen_attempts = 0;
        fatal_since_ms = 0;
        needs_reopen = false;
    }

    void log_rate_limited(int64_t now_ms, const std::string& msg) {
        if (last_log_ms == 0 || (now_ms - last_log_ms) >= 5000) {
            last_log_ms = now_ms;
            std::cerr << "\nWarning: " << msg << "\n";
        }
    }
};

CaptureAction attempt_camera_reopen(const ofe::AppConfig& cfg,
                                    ofe::V4L2Camera& camera,
                                    CaptureHealth& health) {
    constexpr int kMaxReopenAttempts = 15;
    constexpr int64_t kMaxFatalWindowMs = 30000;

    if (stop_requested()) {
        return CaptureAction::Stopped;
    }

    const int64_t now_ms = steady_now_ms();
    if (health.fatal_since_ms == 0) {
        health.fatal_since_ms = now_ms;
    }
    if (health.reopen_attempts >= kMaxReopenAttempts ||
        (now_ms - health.fatal_since_ms) >= kMaxFatalWindowMs) {
        std::cerr << "\nError: sustained V4L2 capture failure on " << health.device_path
                  << "; exiting cleanly.\n";
        return CaptureAction::FatalExit;
    }

    const int64_t backoff_ms = std::min<int64_t>(1000, 250 * std::min(health.reopen_attempts + 1, 4));
    camera.close();
    if (!sleep_interruptible_ms(backoff_ms)) {
        return CaptureAction::Stopped;
    }

    ++health.reopen_attempts;
    std::string reopen_err;
    const bool opened = camera.open(health.device_path, cfg.width, cfg.height, cfg.fps, reopen_err);
    if (stop_requested()) {
        camera.close();
        return CaptureAction::Stopped;
    }
    if (opened) {
        std::cerr << "\nInfo: reconnected camera " << health.device_path << " (" << camera.width()
                  << "x" << camera.height() << " @ " << camera.fps() << " FPS, "
                  << camera.pixel_format() << ")\n";
        // Keep reopen_attempts/fatal_since_ms until grab_rgb succeeds to bound reopen-then-fail loops.
        health.needs_reopen = false;
        health.consecutive_errors = 0;
        health.consecutive_fast_errors = 0;
        return CaptureAction::Reconnected;
    }

    health.log_rate_limited(steady_now_ms(), "camera reopen failed (" + reopen_err + ")");
    return CaptureAction::Retry;
}

struct GrabFailure {
    const std::string& error;
    int64_t elapsed_ms = 0;
};

CaptureAction handle_grab_failure(const ofe::AppConfig& cfg,
                                  ofe::V4L2Camera& camera,
                                  CaptureHealth& health,
                                  const GrabFailure& failure) {
    if (stop_requested()) {
        return CaptureAction::Stopped;
    }

    const int64_t now_ms = steady_now_ms();
    const bool disconnected = camera.disconnected();
    const bool fast_fail = (failure.elapsed_ms < 5);

    ++health.consecutive_errors;
    health.consecutive_fast_errors = fast_fail ? (health.consecutive_fast_errors + 1) : 0;

    if (disconnected || fast_fail || health.consecutive_errors >= 4) {
        health.log_rate_limited(now_ms, "V4L2 capture error (" + failure.error + ")");
    }

    if (disconnected || health.consecutive_fast_errors >= 10 || health.consecutive_errors >= 10) {
        health.needs_reopen = true;
        return attempt_camera_reopen(cfg, camera, health);
    }

    if (fast_fail) {
        const int64_t backoff_ms = std::min<int64_t>(250, 25 * health.consecutive_fast_errors);
        if (!sleep_interruptible_ms(backoff_ms)) {
            return CaptureAction::Stopped;
        }
    }
    return CaptureAction::Retry;
}

int run_single_image(const ofe::AppConfig& cfg,
                     const ofe::FrameRGB& frame,
                     const LoadedModels& models) {
    if (models.detector) {
        if (stop_requested()) {
            return 0;
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto faces = models.detector->detect_rgb(
            frame.data.data(), frame.width, frame.height, cfg.face_conf);
        const auto t1 = std::chrono::steady_clock::now();
        if (stop_requested()) {
            return 0;
        }

        ofe::AutoFrameConfig effective_framing = cfg.framing;
        effective_framing.enabled = cfg.enable_camera && cfg.framing.enabled;
        ofe::AutoFramer framer(effective_framing);
        const auto framing = framer.update(faces, frame.width, frame.height, 0);

        if (framing.tracked_face_index < 0) {
            std::cout << "No face detected in " << cfg.image_path << "\n";
        } else {
            const auto& f = faces[static_cast<size_t>(framing.tracked_face_index)];
            const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

            double emo_ms = 0.0;
            ofe::EmotionPrediction pred{};
            if (models.classifier) {
                if (stop_requested()) {
                    return 0;
                }
                int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
                const bool is_scrfd = (models.detector->model_name() != "RetinaFace_mobile320");
                ofe::compute_emotion_roi(f, is_scrfd, frame.width, frame.height, rx1, ry1, rx2, ry2);
                const auto t_emo0 = std::chrono::steady_clock::now();
                pred = models.classifier->predict_roi_rgb(
                    frame.data.data(), frame.width, frame.height, rx1, ry1, rx2, ry2);
                const auto t_emo1 = std::chrono::steady_clock::now();
                emo_ms = std::chrono::duration<double, std::milli>(t_emo1 - t_emo0).count();
                if (stop_requested()) {
                    return 0;
                }
            }

            std::cout << std::fixed << std::setprecision(2)
                      << "Face @ (" << static_cast<int>(f.x1) << " " << static_cast<int>(f.y1)
                      << " " << static_cast<int>(f.x2) << " " << static_cast<int>(f.y2)
                      << ") score=" << std::setprecision(4) << f.score;
            if (models.classifier) {
                std::cout << " | " << ofe::kEmotionNames[pred.top_index] << " "
                          << ofe::kEmotionEmojis[pred.top_index] << " (" << std::setprecision(1)
                          << (pred.top_confidence * 100.0f) << "%)";
                if (pred.has_va) {
                    std::cout << std::setprecision(2) << " V=" << pred.valence << " A=" << pred.arousal;
                }
            }

            if (cfg.enable_camera) {
                std::cout << std::setprecision(2)
                          << " | crop=(" << static_cast<int>(framing.crop_px.x) << ","
                          << static_cast<int>(framing.crop_px.y) << " "
                          << static_cast<int>(framing.crop_px.w) << "x"
                          << static_cast<int>(framing.crop_px.h) << " "
                          << framing.state.zoom << "x)";
            }

            std::cout << std::setprecision(2) << " | det=" << det_ms << "ms";
            if (models.classifier) {
                std::cout << " emo=" << emo_ms << "ms total=" << (det_ms + emo_ms) << "ms";
            }
            std::cout << "\n";
        }
    }

    if (stop_requested()) {
        return 0;
    }

    if (models.hand_detector) {
        const auto th0 = std::chrono::steady_clock::now();
        const auto hands = models.hand_detector->detect_rgb(
            frame.data.data(), frame.width, frame.height, cfg.hand_conf, 2);
        const auto th1 = std::chrono::steady_clock::now();
        if (stop_requested()) {
            return 0;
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
    return 0;
}

struct LiveSessionPipeline {
    const ofe::AppConfig& cfg;
    const LoadedModels& models;
    ofe::V4L2Camera& camera;
    ofe::ObsServer& server;
    ofe::AsyncVideoWorker& video_worker;
    ofe::AutoFrameConfig effective_framing;
    int out_w = 0;
    int out_h = 0;
    bool is_scrfd = false;
    ofe::AutoFramer auto_framer;
    ofe::FrameMotionMeter frame_motion;
    ofe::EmotionTrigger emotion_trigger;
    ofe::NeutralCalibrator calibrator;
    ofe::ReactionTrigger reaction_trigger;
    ofe::EmotionState emotion_state{};
    ofe::ReactionState reaction_state{};
    uint64_t frame_count = 0;
    uint64_t motion_only_seq = 0;
    double det_ms_ema = 0.0;
    double emo_ms_ema = 0.0;
    double hand_ms_ema = 0.0;
    int64_t last_print_ms = 0;
    CaptureHealth capture_health;
    int exit_code = 0;
};

struct LiveFrameContext {
    const ofe::FrameRGB& frame;
    const std::vector<ofe::FaceBox>& faces;
    const ofe::FramingResult& framing;
    int64_t now_ms = 0;
};

void poll_control_requests(LiveSessionPipeline& pipe, int64_t poll_ms) {
    if (pipe.cfg.enable_emotion && pipe.server.take_calibrate_request()) {
        pipe.emotion_trigger.clear_active();
        pipe.calibrator.start(poll_ms);
        pipe.emotion_state = pipe.emotion_trigger.update_no_face(poll_ms);
        pipe.emotion_state.calibrating = true;
        pipe.server.publish_emotion(pipe.emotion_state);
        if (!pipe.cfg.quiet) {
            std::cout << "\nRecalibrating neutral baseline (" << pipe.calibrator.duration_ms()
                      << "ms) — look relaxed at your screen...\n";
        }
    }
    if (pipe.cfg.enable_emotion && pipe.server.take_calibrate_reset_request()) {
        pipe.calibrator.reset();
        if (!pipe.cfg.quiet) {
            std::cout << "\nNeutral calibration reset.\n";
        }
    }
    if (pipe.cfg.enable_camera && pipe.server.take_framing_reset_request()) {
        pipe.auto_framer.reset();
        pipe.frame_motion.reset();
        if (!pipe.cfg.quiet) {
            std::cout << "\nAuto-framing reset.\n";
        }
    }
    if (pipe.models.reactions_active) {
        const auto manual_rk = pipe.server.take_manual_reaction_request();
        if (manual_rk != ofe::ReactionKind::None) {
            pipe.reaction_state = pipe.reaction_trigger.trigger_manual(manual_rk, poll_ms);
            pipe.server.publish_reaction(pipe.reaction_state);
        }
    }
}

bool sync_video_worker_dimensions(LiveSessionPipeline& pipe) {
    if (!pipe.cfg.enable_camera) {
        return true;
    }
    int new_out_w = 0;
    int new_out_h = 0;
    ofe::compute_output_dimensions(pipe.camera.width(), pipe.camera.height(),
                                   pipe.effective_framing.target_aspect,
                                   pipe.cfg.req_frame_width, pipe.cfg.req_frame_height,
                                   new_out_w, new_out_h);
    if (new_out_w == pipe.out_w && new_out_h == pipe.out_h) {
        return true;
    }

    bool restarted = false;
    {
        ScopedStopSignalMask sig_mask;
        restarted = pipe.video_worker.start(
            &pipe.server, new_out_w, new_out_h, pipe.cfg.jpeg_quality);
    }
    if (!restarted) {
        if (!stop_requested()) {
            std::cerr << "\nError: failed to restart async video encoder worker ("
                      << new_out_w << "x" << new_out_h << ")\n";
            pipe.exit_code = 1;
        }
        return false;
    }
    pipe.out_w = new_out_w;
    pipe.out_h = new_out_h;
    if (!pipe.cfg.quiet) {
        std::cerr << "\nInfo: resized video output to " << pipe.out_w << "x" << pipe.out_h << "\n";
    }
    return !stop_requested();
}

bool handle_capture_action(LiveSessionPipeline& pipe, CaptureAction action) {
    switch (action) {
        case CaptureAction::FatalExit:
            pipe.exit_code = 1;
            return false;
        case CaptureAction::Stopped:
            return false;
        case CaptureAction::Reconnected:
            pipe.frame_motion.reset();
            return sync_video_worker_dimensions(pipe);
        case CaptureAction::Retry:
            return true;
    }
    return true;
}

ofe::FramingResult update_framing_and_video(LiveSessionPipeline& pipe,
                                            const ofe::FrameRGB& frame,
                                            const std::vector<ofe::FaceBox>& faces,
                                            int64_t now_ms) {
    const ofe::FrameMotionSample body_motion =
        pipe.frame_motion.update(frame.data.data(), frame.width, frame.height, now_ms);

    ofe::FramingResult framing{};
    if (pipe.cfg.enable_camera || pipe.models.detector) {
        framing = pipe.auto_framer.update(faces, frame.width, frame.height, now_ms);
        framing.state.camera_enabled = pipe.cfg.enable_camera;
        ofe::blend_frame_motion(framing.state, body_motion);
        pipe.server.publish_framing(framing.state);
        if (pipe.cfg.enable_camera && !stop_requested() && pipe.server.wants_video_frame()) {
            pipe.video_worker.submit(frame.data, frame.width, frame.height, framing.crop_px);
        }
    } else {
        ofe::FramingState mstate{};
        mstate.camera_enabled = false;
        mstate.auto_frame = false;
        ofe::blend_frame_motion(mstate, body_motion);
        mstate.timestamp_ms = now_ms;
        mstate.seq = ++pipe.motion_only_seq;
        pipe.server.publish_framing(mstate);
    }
    return framing;
}

double process_emotion_frame(LiveSessionPipeline& pipe, const LiveFrameContext& fctx) {
    if (!pipe.cfg.enable_emotion || !pipe.models.detector || !pipe.models.classifier) {
        return 0.0;
    }

    double emo_ms = 0.0;
    if (fctx.framing.tracked_face_index >= 0 &&
        static_cast<size_t>(fctx.framing.tracked_face_index) < fctx.faces.size()) {
        const auto& f = fctx.faces[static_cast<size_t>(fctx.framing.tracked_face_index)];
        int rx1 = 0, ry1 = 0, rx2 = 0, ry2 = 0;
        ofe::compute_emotion_roi(f, pipe.is_scrfd, fctx.frame.width, fctx.frame.height, rx1, ry1, rx2, ry2);
        const auto t_emo0 = std::chrono::steady_clock::now();
        auto pred = pipe.models.classifier->predict_roi_rgb(
            fctx.frame.data.data(), fctx.frame.width, fctx.frame.height, rx1, ry1, rx2, ry2);
        const auto t_emo1 = std::chrono::steady_clock::now();
        emo_ms = std::chrono::duration<double, std::milli>(t_emo1 - t_emo0).count();

        if (pipe.calibrator.is_calibrating()) {
            const bool finished = pipe.calibrator.feed_sample(pred, fctx.now_ms);
            pipe.emotion_state = pipe.emotion_trigger.update_no_face(fctx.now_ms);
            pipe.emotion_state.calibrating = !finished;
            pipe.emotion_state.face_box = fctx.framing.state.face;
            pipe.emotion_state.framed_box = fctx.framing.state.face_rel;
            if (finished && !pipe.cfg.quiet) {
                const auto& b = pipe.calibrator.baseline();
                int max_idx = 0;
                for (int i = 1; i < ofe::kNumEmotions; ++i) {
                    if (b[i] > b[max_idx]) max_idx = i;
                }
                std::printf("\nCalibration complete (%d samples, removed %s resting bias %.2f)\n",
                            pipe.calibrator.sample_count(),
                            ofe::kEmotionNames[max_idx],
                            static_cast<double>(b[max_idx]));
                std::fflush(stdout);
            }
        } else {
            if (pipe.calibrator.is_calibrated()) {
                pred = pipe.calibrator.apply(pred);
            }
            pipe.emotion_state = pipe.emotion_trigger.update(pred, fctx.framing.state.face, fctx.now_ms);
            pipe.emotion_state.framed_box = fctx.framing.state.face_rel;
            pipe.emotion_state.calibrating = false;
        }
    } else {
        pipe.emotion_state = pipe.emotion_trigger.update_no_face(fctx.now_ms);
        pipe.emotion_state.calibrating = pipe.calibrator.is_calibrating();
    }
    if (pipe.emotion_state.calibrating) {
        pipe.emotion_state.visible = false;
    }
    pipe.server.publish_emotion(pipe.emotion_state);
    return emo_ms;
}

double process_reactions_frame(LiveSessionPipeline& pipe,
                               const ofe::FrameRGB& frame,
                               int64_t now_ms) {
    if (!pipe.models.reactions_active || !pipe.models.hand_detector) {
        return 0.0;
    }
    if (pipe.cfg.hand_skip > 1 && (pipe.frame_count % static_cast<uint64_t>(pipe.cfg.hand_skip) != 0)) {
        return 0.0;
    }
    const auto th0 = std::chrono::steady_clock::now();
    const auto hands = pipe.models.hand_detector->detect_rgb(
        frame.data.data(), frame.width, frame.height, pipe.cfg.hand_conf, 2);
    const auto th1 = std::chrono::steady_clock::now();
    pipe.reaction_state = pipe.reaction_trigger.update(hands, frame.width, frame.height, now_ms);
    pipe.server.publish_reaction(pipe.reaction_state);
    return std::chrono::duration<double, std::milli>(th1 - th0).count();
}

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
        camera.close();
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
            camera.close();
            return 0;
        }
        std::cerr << "Error: " << err << "\n";
        camera.close();
        return 1;
    }
    if (stop_requested()) {
        server.stop();
        camera.close();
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
                server.stop();
                camera.close();
                return 0;
            }
            std::cerr << "Error: failed to start async video encoder worker\n";
            server.stop();
            camera.close();
            return 1;
        }
        if (stop_requested()) {
            video_worker.stop();
            server.stop();
            camera.close();
            return 0;
        }
    }

    LiveSessionPipeline pipe{
        .cfg = cfg,
        .models = models,
        .camera = camera,
        .server = server,
        .video_worker = video_worker,
        .effective_framing = effective_framing,
        .out_w = out_w,
        .out_h = out_h,
        .is_scrfd = models.detector && (models.detector->model_name() != "RetinaFace_mobile320"),
        .auto_framer = ofe::AutoFramer(effective_framing),
        .frame_motion = ofe::FrameMotionMeter{},
        .emotion_trigger = ofe::EmotionTrigger(cfg.trigger),
        .calibrator = ofe::NeutralCalibrator(cfg.calibrate_ms, cfg.neutral_bias),
        .reaction_trigger = ofe::ReactionTrigger(cfg.reactions),
        .capture_health = CaptureHealth{device_path},
    };
    pipe.effective_framing = pipe.auto_framer.config();

    print_startup_banner(
        cfg,
        StartupBannerInfo{
            device_path,
            out_w,
            out_h,
            models.reactions_active,
            pipe.auto_framer.config(),
            pipe.emotion_trigger.config(),
            pipe.reaction_trigger.config(),
            pipe.calibrator.duration_ms(),
        },
        camera,
        server);

    if (cfg.enable_emotion && cfg.calibrate) {
        const int64_t cal_ms = steady_now_ms();
        pipe.calibrator.start(cal_ms);
        pipe.emotion_state = pipe.emotion_trigger.update_no_face(cal_ms);
        pipe.emotion_state.calibrating = true;
        pipe.server.publish_emotion(pipe.emotion_state);
    }

    ofe::FrameRGB frame;
    std::string gerr;

    while (!stop_requested()) {
        poll_control_requests(pipe, steady_now_ms());

        if (pipe.capture_health.needs_reopen) {
            if (!handle_capture_action(pipe, attempt_camera_reopen(cfg, camera, pipe.capture_health))) {
                break;
            }
            continue;
        }

        const int64_t grab_start_ms = steady_now_ms();
        if (!camera.grab_rgb(frame, 500, gerr)) {
            const int64_t elapsed_ms = steady_now_ms() - grab_start_ms;
            const CaptureAction action =
                handle_grab_failure(cfg, camera, pipe.capture_health, GrabFailure{gerr, elapsed_ms});
            if (!handle_capture_action(pipe, action)) {
                break;
            }
            continue;
        }
        if (stop_requested()) {
            break;
        }
        pipe.capture_health.record_success();

        const auto t0 = std::chrono::steady_clock::now();
        std::vector<ofe::FaceBox> faces;
        if (models.detector) {
            faces = models.detector->detect_rgb(
                frame.data.data(), frame.width, frame.height, cfg.face_conf);
        }
        const auto t1 = std::chrono::steady_clock::now();
        if (stop_requested()) {
            break;
        }
        const int64_t now_ms = steady_now_ms();

        const ofe::FramingResult framing = update_framing_and_video(pipe, frame, faces, now_ms);
        if (stop_requested()) {
            break;
        }
        const double emo_ms = process_emotion_frame(pipe, LiveFrameContext{frame, faces, framing, now_ms});
        if (stop_requested()) {
            break;
        }
        const double hand_ms = process_reactions_frame(pipe, frame, now_ms);

        const double det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        pipe.det_ms_ema = (pipe.det_ms_ema == 0.0) ? det_ms : (0.85 * pipe.det_ms_ema + 0.15 * det_ms);
        pipe.emo_ms_ema = (pipe.emo_ms_ema == 0.0) ? emo_ms : (0.85 * pipe.emo_ms_ema + 0.15 * emo_ms);
        if (hand_ms > 0.0) {
            pipe.hand_ms_ema = (pipe.hand_ms_ema == 0.0) ? hand_ms : (0.85 * pipe.hand_ms_ema + 0.15 * hand_ms);
        }
        ++pipe.frame_count;

        if (!cfg.quiet && (now_ms - pipe.last_print_ms >= 200)) {
            pipe.last_print_ms = now_ms;
            print_live_status(cfg, LiveStatus{
                pipe.frame_count,
                models.detector != nullptr,
                models.reactions_active,
                pipe.det_ms_ema,
                pipe.emo_ms_ema,
                pipe.hand_ms_ema,
                server.video_client_count(),
                framing.state.zoom,
                pipe.calibrator.sample_count(),
                &pipe.emotion_state,
                &pipe.reaction_state,
            });
        }

        if (cfg.max_frames > 0 && pipe.frame_count >= static_cast<uint64_t>(cfg.max_frames)) {
            break;
        }
    }

    if (!cfg.quiet) std::cout << "\n";
    video_worker.stop();
    server.stop();
    camera.close();
    return pipe.exit_code;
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

    install_signal_handlers();

    // Validate input (--image or live camera device) before loading neural network models.
    ofe::FrameRGB image_frame;
    std::string device_path;
    if (!cfg.image_path.empty()) {
        if (!ofe::load_jpeg_file(cfg.image_path, image_frame, err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
    } else {
        if (!select_device(cfg, device_path, err)) {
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
    if (!load_models(cfg, argv[0], models, err)) {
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
}
