#include "vision/emotion.hpp"
#include "vision/face_detector.hpp"
#include "vision/hand_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

namespace {

bool read_file_bytes(const std::filesystem::path& path, std::vector<unsigned char>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    const auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

bool read_file_text(const std::filesystem::path& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    out.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool is_valid_prediction(const ofe::EmotionPrediction& p) {
    if (p.top_index < 0 || p.top_index >= ofe::kNumEmotions) return false;
    if (!std::isfinite(p.top_confidence) || p.top_confidence < 0.0f || p.top_confidence > 1.01f) {
        return false;
    }
    float psum = 0.0f;
    for (int i = 0; i < ofe::kNumEmotions; ++i) {
        if (!std::isfinite(p.logits[i]) || !std::isfinite(p.probs[i]) || p.probs[i] < 0.0f) {
            return false;
        }
        psum += p.probs[i];
    }
    return std::abs(psum - 1.0f) < 1e-3f;
}

} // namespace

int main() {
    using namespace ofe;

    // 1. Negative / zero / huge cpu_threads clamping
    {
        CHECK(clamp_ncnn_threads(std::numeric_limits<int>::min()) == 1);
        CHECK(clamp_ncnn_threads(-100) == 1);
        CHECK(clamp_ncnn_threads(-1) == 1);
        CHECK(clamp_ncnn_threads(0) == 1);
        CHECK(clamp_ncnn_threads(1) == 1);
        CHECK(clamp_ncnn_threads(8) == 8);
        CHECK(clamp_ncnn_threads(64) == 64);
        CHECK(clamp_ncnn_threads(65) == 64);
        CHECK(clamp_ncnn_threads(10000) == 64);
        CHECK(clamp_ncnn_threads(std::numeric_limits<int>::max()) == 64);

        const auto cfg_lo = resolve_ncnn_backend(false, -16);
        CHECK(!cfg_lo.use_vulkan && cfg_lo.cpu_threads == 1);
        const auto cfg_hi = resolve_ncnn_backend(false, 99999);
        CHECK(!cfg_hi.use_vulkan && cfg_hi.cpu_threads == 64);
    }

    // 2. Unloaded / null / zero-dimension / negative-dimension / inverted-ROI guards
    {
        std::vector<uint8_t> rgb(64 * 64 * 3, 128);

        FaceDetector fd;
        CHECK(!fd.is_loaded());
        CHECK(fd.detect_rgb(rgb.data(), 64, 64).empty());
        CHECK(fd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(fd.detect_rgb(rgb.data(), 0, 64).empty());
        CHECK(fd.detect_rgb(rgb.data(), 64, 0).empty());
        CHECK(fd.detect_rgb(rgb.data(), -32, -32).empty());

        HandDetector hd;
        CHECK(!hd.is_loaded());
        CHECK(hd.detect_rgb(rgb.data(), 64, 64).empty());
        CHECK(hd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(hd.detect_rgb(rgb.data(), 0, 64).empty());
        CHECK(hd.detect_rgb(rgb.data(), 64, 0).empty());
        CHECK(hd.detect_rgb(rgb.data(), -16, 64).empty());
        CHECK(hd.detect_rgb(rgb.data(), 64, 64, 0.5f, 0).empty());
        CHECK(hd.detect_rgb(rgb.data(), 64, 64, 0.5f, -2).empty());

        EmotionClassifier ec;
        CHECK(!ec.is_loaded());
        auto check_default_pred = [](const EmotionPrediction& p) {
            CHECK(p.top_index == 5 && p.top_confidence == 0.0f && !p.has_va);
        };
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 64, 64, 0, 0, 64, 64));
        check_default_pred(ec.predict_roi_rgb(nullptr, 64, 64, 0, 0, 64, 64));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 0, 64, 0, 0, 64, 64));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 64, 0, 0, 0, 64, 64));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), -64, 64, 0, 0, 64, 64));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), std::numeric_limits<int>::max(), 64, 0, 0, 64, 64));
        // Out-of-bounds and inverted ROIs while unloaded
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 64, 64, -50, -50, 200, 200));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 64, 64, 50, 50, 10, 10));
        check_default_pred(ec.predict_roi_rgb(rgb.data(), 64, 64, 32, 32, 32, 32));
    }

    // 3. Truncated / misaligned / null / empty load_from_memory buffers
    {
        alignas(16) unsigned char bin_buf[64] = {};
        const char* minimal_param = "7767517\n0 0\n";
        const char* bogus_param = "not a valid ncnn param file";
        const char* truncated_param = "7767517\n1 1\nConvolution conv0 1 1 in0 out0 0=8 1=3\n";
        std::string err;

        FaceDetector fd;
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, nullptr, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, minimal_param, nullptr, sizeof(bin_buf), false, 2, err));
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, minimal_param, bin_buf, 0, false, 2, err));
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, "", bin_buf, sizeof(bin_buf), false, 2, err));
        for (size_t off : {1u, 2u, 3u}) {
            CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, minimal_param,
                                       bin_buf + off, sizeof(bin_buf) - off, false, 2, err));
        }
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, bogus_param, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, truncated_param, bin_buf, 8, false, 2, err));
        CHECK(!fd.is_loaded() && fd.backend_label().empty());

        HandDetector hd;
        CHECK(!hd.load_from_memory(nullptr, bin_buf, sizeof(bin_buf), minimal_param, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!hd.load_from_memory(minimal_param, bin_buf, sizeof(bin_buf), nullptr, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!hd.load_from_memory(minimal_param, bin_buf + 1, sizeof(bin_buf) - 1,
                                   minimal_param, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!hd.load_from_memory(minimal_param, bin_buf, sizeof(bin_buf),
                                   minimal_param, bin_buf + 2, sizeof(bin_buf) - 2, false, 2, err));
        CHECK(!hd.load_from_memory(bogus_param, bin_buf, sizeof(bin_buf),
                                   bogus_param, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!hd.load_from_memory(truncated_param, bin_buf, 8,
                                   truncated_param, bin_buf, 8, false, 2, err));
        CHECK(!hd.is_loaded() && hd.backend_label().empty());

        EmotionClassifier ec;
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, nullptr, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, minimal_param, nullptr, sizeof(bin_buf), false, 2, err));
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, minimal_param, bin_buf, 0, false, 2, err));
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, minimal_param, bin_buf + 3, sizeof(bin_buf) - 3, false, 2, err));
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, bogus_param, bin_buf, sizeof(bin_buf), false, 2, err));
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, truncated_param, bin_buf, 8, false, 2, err));
        CHECK(!ec.is_loaded() && ec.backend_label().empty());
    }

    // 4. Real model exercises: truncated bin rejection, aligned in-memory load, thread clamping, out-of-bounds/inverted ROIs
    const std::filesystem::path models_dir = SMARTCAM_MODELS_DIR;
#if defined(__SANITIZE_ADDRESS__)
    constexpr bool kAllowVulkan = false; // Avoid third-party Vulkan ICD dlopen leak noise under LSan
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    constexpr bool kAllowVulkan = false;
#else
    constexpr bool kAllowVulkan = true;
#endif
#else
    constexpr bool kAllowVulkan = true;
#endif

    std::vector<uint8_t> rgb64(64 * 64 * 3, 120);
    std::string err;

    // FaceDetector: real param + truncated bin rejected; real aligned in-memory load + thread clamping + null/zero dims
    if (std::filesystem::exists(models_dir / "RetinaFace_mobile320.ncnn.param") &&
        std::filesystem::exists(models_dir / "RetinaFace_mobile320.ncnn.bin")) {
        std::string param_txt;
        std::vector<unsigned char> bin_bytes;
        CHECK(read_file_text(models_dir / "RetinaFace_mobile320.ncnn.param", param_txt));
        CHECK(read_file_bytes(models_dir / "RetinaFace_mobile320.ncnn.bin", bin_bytes));

        FaceDetector fd;
        // Truncated bin buffer (16 bytes) must fail cleanly without OOB reads
        alignas(16) unsigned char trunc_bin[16] = {};
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, param_txt.c_str(),
                                   trunc_bin, sizeof(trunc_bin), false, 2, err));
        CHECK(!fd.is_loaded());

        // Real in-memory load with negative cpu_threads -> clamped to 1T on CPU
        CHECK(fd.load_from_memory(FaceModelKind::RetinaFace320, param_txt.c_str(),
                                  bin_bytes.data(), bin_bytes.size(), false, -8, err));
        CHECK(fd.is_loaded());
        CHECK(fd.backend_label().find("ncnn CPU 1T") != std::string::npos);

        // Null / zero / negative dims on loaded detector return empty safely
        CHECK(fd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(fd.detect_rgb(rgb64.data(), 0, 64).empty());
        CHECK(fd.detect_rgb(rgb64.data(), 64, 0).empty());
        CHECK(fd.detect_rgb(rgb64.data(), -10, 64).empty());
        (void)fd.detect_rgb(rgb64.data(), 64, 64);

        // Huge cpu_threads -> clamped to 64T on CPU
        CHECK(fd.load_from_memory(FaceModelKind::RetinaFace320, param_txt.c_str(),
                                  bin_bytes.data(), bin_bytes.size(), false, 4096, err));
        CHECK(fd.is_loaded());
        CHECK(fd.backend_label().find("ncnn CPU 64T") != std::string::npos);
    }

    // EmotionClassifier: real param + truncated bin rejected; real load + out-of-bounds & inverted ROIs
    if (std::filesystem::exists(models_dir / "mbf_va_mtl.ncnn.param") &&
        std::filesystem::exists(models_dir / "mbf_va_mtl.ncnn.bin")) {
        std::string param_txt;
        std::vector<unsigned char> bin_bytes;
        CHECK(read_file_text(models_dir / "mbf_va_mtl.ncnn.param", param_txt));
        CHECK(read_file_bytes(models_dir / "mbf_va_mtl.ncnn.bin", bin_bytes));

        EmotionClassifier ec;
        alignas(16) unsigned char trunc_bin[16] = {};
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, param_txt.c_str(),
                                   trunc_bin, sizeof(trunc_bin), false, 2, err));
        CHECK(!ec.is_loaded());

        // Real in-memory load with negative thread count clamped to 1T
        CHECK(ec.load_from_memory(EmotionModelKind::MbfVaMtl, param_txt.c_str(),
                                  bin_bytes.data(), bin_bytes.size(), false, -1, err));
        CHECK(ec.is_loaded());
        CHECK(ec.backend_label().find("ncnn CPU 1T") != std::string::npos);

        // Valid ROI
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 8, 8, 56, 56)));
        // Out-of-bounds ROIs (negative coords, beyond right/bottom, completely outside frame)
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, -40, -40, 20, 20)));
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 30, 30, 500, 500)));
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, -200, -200, -50, -50)));
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 200, 200, 300, 300)));
        // Inverted & zero-area ROIs
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 50, 50, 10, 10)));
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 32, 32, 32, 32)));
        CHECK(is_valid_prediction(ec.predict_roi_rgb(rgb64.data(), 64, 64, 63, 63, 63, 63)));
        // Null / zero / overflow frame dims return default neutral prediction safely
        auto bad0 = ec.predict_roi_rgb(nullptr, 64, 64, 0, 0, 64, 64);
        CHECK(bad0.top_index == 5 && bad0.top_confidence == 0.0f);
        auto bad1 = ec.predict_roi_rgb(rgb64.data(), 0, 64, 0, 0, 64, 64);
        CHECK(bad1.top_index == 5 && bad1.top_confidence == 0.0f);
        auto bad2 = ec.predict_roi_rgb(rgb64.data(), 64, -1, 0, 0, 64, 64);
        CHECK(bad2.top_index == 5 && bad2.top_confidence == 0.0f);
    }

    // HandDetector: real param + truncated bin rejected; real load + thread clamping + null/zero/1x1 guards
    if (std::filesystem::exists(models_dir / "palm_full.ncnn.param") &&
        std::filesystem::exists(models_dir / "palm_full.ncnn.bin") &&
        std::filesystem::exists(models_dir / "hand_full.ncnn.param") &&
        std::filesystem::exists(models_dir / "hand_full.ncnn.bin")) {
        std::string palm_param, hand_param;
        std::vector<unsigned char> palm_bin, hand_bin;
        CHECK(read_file_text(models_dir / "palm_full.ncnn.param", palm_param));
        CHECK(read_file_bytes(models_dir / "palm_full.ncnn.bin", palm_bin));
        CHECK(read_file_text(models_dir / "hand_full.ncnn.param", hand_param));
        CHECK(read_file_bytes(models_dir / "hand_full.ncnn.bin", hand_bin));

        HandDetector hd;
        alignas(16) unsigned char trunc_bin[16] = {};
        CHECK(!hd.load_from_memory(palm_param.c_str(), trunc_bin, sizeof(trunc_bin),
                                   hand_param.c_str(), hand_bin.data(), hand_bin.size(), false, 2, err));
        CHECK(!hd.is_loaded());
        CHECK(!hd.load_from_memory(palm_param.c_str(), palm_bin.data(), palm_bin.size(),
                                   hand_param.c_str(), trunc_bin, sizeof(trunc_bin), false, 2, err));
        CHECK(!hd.is_loaded());

        // Real in-memory load with huge cpu_threads clamped to 64T (CPU)
        CHECK(hd.load_from_memory(palm_param.c_str(), palm_bin.data(), palm_bin.size(),
                                  hand_param.c_str(), hand_bin.data(), hand_bin.size(),
                                  false, 999, err));
        CHECK(hd.is_loaded());
        CHECK(hd.backend_label().find("ncnn CPU 64T") != std::string::npos);

        CHECK(hd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(hd.detect_rgb(rgb64.data(), 0, 64).empty());
        CHECK(hd.detect_rgb(rgb64.data(), 64, 0).empty());
        CHECK(hd.detect_rgb(rgb64.data(), 64, 64, 0.5f, 0).empty());
        std::vector<uint8_t> one_px(3, 128);
        (void)hd.detect_rgb(one_px.data(), 1, 1);
        (void)hd.detect_rgb(rgb64.data(), 64, 64);

        // Also exercise optional Vulkan path in non-ASan Release builds
        if (kAllowVulkan) {
            CHECK(hd.load_from_memory(palm_param.c_str(), palm_bin.data(), palm_bin.size(),
                                      hand_param.c_str(), hand_bin.data(), hand_bin.size(),
                                      true, 2, err));
            CHECK(hd.is_loaded());
            (void)hd.detect_rgb(rgb64.data(), 64, 64);
        }
    }

    std::cout << "All vision detector, classifier, and ncnn_loader tests passed!\n";
    return 0;
}
