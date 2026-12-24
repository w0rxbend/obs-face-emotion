#include "capture/jpeg_encoder.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/video_worker.hpp"
#include "server/obs_server.hpp"
#include "vision/emotion.hpp"
#include "vision/face_detector.hpp"
#include "vision/hand_detector.hpp"
#include "vision/ncnn_loader.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

std::string http_get(int port, const std::string& path) {
    int fd = connect_local(port);
    CHECK(fd >= 0);
    const std::string req = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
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
    for (int attempt = 0; attempt < 30; ++attempt) {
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

    // 1. JpegEncoder bounds & error handling
    {
        JpegEncoder enc;
        std::vector<uint8_t> out = {1, 2, 3};
        std::string err;

        CHECK(!enc.encode_rgb(nullptr, 64, 64, 85, out, err));
        CHECK(!enc.encode_rgb(out.data(), 0, 64, 85, out, err));
        CHECK(!enc.encode_rgb(out.data(), 64, -1, 85, out, err));
        // Dimensions that overflow tjBufSize / int max
        std::vector<uint8_t> tiny(16, 0);
        CHECK(!enc.encode_rgb(tiny.data(), 100000, 100000, 85, out, err));

        // Valid encode
        std::vector<uint8_t> rgb(32 * 24 * 3, 128);
        CHECK(enc.encode_rgb(rgb.data(), 32, 24, 80, out, err));
        CHECK(out.size() > 100);
        CHECK(out[0] == 0xFF && out[1] == 0xD8);
        CHECK(out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9);
    }

    // 2. V4L2Camera open/close validation, decode_yuyv_frame stride/truncation, and load_jpeg_file safety
    {
        V4L2Camera cam;
        std::string err;
        CHECK(!cam.open("/dev/nonexistent_smartcam_video", 0, 480, 30, err));
        CHECK(!cam.open("/dev/nonexistent_smartcam_video", 640, 0, 30, err));
        CHECK(!cam.open("/dev/nonexistent_smartcam_video", 640, 480, 0, err));
        CHECK(!cam.open("/dev/nonexistent_smartcam_video", 640, 480, 30, err));
        CHECK(!cam.disconnected());
        CHECK(cam.width() == 0 && cam.height() == 0 && cam.bytesperline() == 0);

        FrameRGB frame;
        CHECK(!cam.grab_rgb(frame, 10, err));

        // YUYV padded row stride decoding (4x2 image, width*2 = 8 bytes, bytesperline = 16 bytes)
        const int yw = 4, yh = 2;
        const size_t stride = 16;
        std::vector<uint8_t> yuyv(yh * stride, 0xAA); // padding filled with 0xAA
        // Row 0: pure neutral gray Y=200, U=128, V=128
        for (int pair = 0; pair < 2; ++pair) {
            yuyv[pair * 4 + 0] = 200;
            yuyv[pair * 4 + 1] = 128;
            yuyv[pair * 4 + 2] = 200;
            yuyv[pair * 4 + 3] = 128;
        }
        // Row 1 (at byte offset 16): pure neutral dark gray Y=40, U=128, V=128
        for (int pair = 0; pair < 2; ++pair) {
            yuyv[stride + pair * 4 + 0] = 40;
            yuyv[stride + pair * 4 + 1] = 128;
            yuyv[stride + pair * 4 + 2] = 40;
            yuyv[stride + pair * 4 + 3] = 128;
        }

        // Truncated buffer rejected
        CHECK(!decode_yuyv_frame(yuyv.data(), yh * stride - 1, yw, yh, stride, frame));
        CHECK(!decode_yuyv_frame(nullptr, yuyv.size(), yw, yh, stride, frame));
        CHECK(!decode_yuyv_frame(yuyv.data(), yuyv.size(), 0, yh, stride, frame));
        CHECK(!decode_yuyv_frame(yuyv.data(), yuyv.size(), 9000, 2, 18000, frame));

        // Valid padded buffer decodes row-by-row accurately
        CHECK(decode_yuyv_frame(yuyv.data(), yuyv.size(), yw, yh, stride, frame));
        CHECK(frame.width == yw && frame.height == yh);
        CHECK(frame.data.size() == static_cast<size_t>(yw * yh * 3));
        for (int x = 0; x < yw; ++x) {
            CHECK(frame.data[x * 3 + 0] == 200);
            CHECK(frame.data[x * 3 + 1] == 200);
            CHECK(frame.data[x * 3 + 2] == 200);
            const size_t r1 = static_cast<size_t>(yw + x) * 3;
            CHECK(frame.data[r1 + 0] == 40);
            CHECK(frame.data[r1 + 1] == 40);
            CHECK(frame.data[r1 + 2] == 40);
        }

        // load_jpeg_file: roundtrip valid file & preserve `out` untouched on errors
        const auto tmp_dir = std::filesystem::temp_directory_path();
        const auto valid_path = tmp_dir / ("smartcam_b03_valid_" + std::to_string(::getpid()) + ".jpg");
        const auto empty_path = tmp_dir / ("smartcam_b03_empty_" + std::to_string(::getpid()) + ".jpg");
        const auto bad_path = tmp_dir / ("smartcam_b03_bad_" + std::to_string(::getpid()) + ".jpg");

        {
            JpegEncoder enc;
            std::vector<uint8_t> rgb(48 * 32 * 3, 210);
            std::vector<uint8_t> jpg;
            CHECK(enc.encode_rgb(rgb.data(), 48, 32, 95, jpg, err));
            std::ofstream ofs(valid_path, std::ios::binary);
            ofs.write(reinterpret_cast<const char*>(jpg.data()), static_cast<std::streamsize>(jpg.size()));
        }
        {
            std::ofstream ofs(empty_path, std::ios::binary);
        }
        {
            std::ofstream ofs(bad_path, std::ios::binary);
            const char junk[] = "not a jpeg";
            ofs.write(junk, sizeof(junk));
        }

        FrameRGB loaded;
        CHECK(load_jpeg_file(valid_path.string(), loaded, err));
        CHECK(loaded.width == 48 && loaded.height == 32);
        CHECK(loaded.data.size() == 48 * 32 * 3);
        CHECK(loaded.data[0] > 190 && loaded.data[1] > 190 && loaded.data[2] > 190);

        // Failure paths must NOT mutate `loaded`
        const int orig_w = loaded.width;
        const int orig_h = loaded.height;
        const size_t orig_sz = loaded.data.size();
        CHECK(!load_jpeg_file(empty_path.string(), loaded, err));
        CHECK(loaded.width == orig_w && loaded.height == orig_h && loaded.data.size() == orig_sz);
        CHECK(!load_jpeg_file(bad_path.string(), loaded, err));
        CHECK(loaded.width == orig_w && loaded.height == orig_h && loaded.data.size() == orig_sz);
        CHECK(!load_jpeg_file((tmp_dir / "does_not_exist_b03.jpg").string(), loaded, err));
        CHECK(loaded.width == orig_w && loaded.height == orig_h && loaded.data.size() == orig_sz);

        std::error_code ec;
        std::filesystem::remove(valid_path, ec);
        std::filesystem::remove(empty_path, ec);
        std::filesystem::remove(bad_path, ec);
    }

    // 3. AsyncVideoWorker lifecycle, validation, undersized submit, and rapid stop/restart (no deadlock)
    {
        ObsServer server;
        ServerConfig scfg;
        scfg.camera_enabled = true;
        scfg.emotion_enabled = false;
        scfg.reactions_enabled = false;
        const int port = start_test_server(server, scfg, 18910);

        AsyncVideoWorker worker;
        // Invalid start parameters rejected
        CHECK(!worker.start(nullptr, 64, 64, 80));
        CHECK(!worker.is_running());
        CHECK(!worker.start(&server, 0, 64, 80));
        CHECK(!worker.start(&server, 64, -1, 80));
        CHECK(!worker.is_running());

        // Submit while stopped is a safe no-op
        std::vector<uint8_t> rgb(64 * 48 * 3, 180);
        worker.submit(rgb, 64, 48, CropRect{0, 0, 64, 48});

        // Start validly, submit undersized & invalid frames (must not crash), then valid frame
        CHECK(worker.start(&server, 64, 48, 85));
        CHECK(worker.is_running());
        std::vector<uint8_t> undersized(10, 0);
        worker.submit(undersized, 64, 48, CropRect{0, 0, 64, 48});
        worker.submit(rgb, 0, 48, CropRect{0, 0, 64, 48});
        worker.submit(rgb, 64, 48, CropRect{0, 0, 64, 48});

        // Wait briefly for snapshot to become available via HTTP
        bool got_snap = false;
        for (int i = 0; i < 40; ++i) {
            const std::string resp = http_get(port, "/snapshot.jpg");
            if (resp.find("200 OK") != std::string::npos &&
                resp.find("Content-Type: image/jpeg") != std::string::npos) {
                got_snap = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got_snap);
        CHECK(worker.encode_error_count() == 0);

        // Stress rapid start/submit/stop cycles to verify no lost-wakeup shutdown deadlock
        for (int iter = 0; iter < 40; ++iter) {
            CHECK(worker.start(&server, 32, 24, 80));
            worker.submit(rgb, 64, 48, CropRect{0, 0, 64, 48});
            worker.stop();
            CHECK(!worker.is_running());
        }

        server.stop();
    }

    // 4. ncnn_loader.hpp thread clamping & memory buffer alignment/bounds validation
    {
        CHECK(clamp_ncnn_threads(-5) == 1);
        CHECK(clamp_ncnn_threads(0) == 1);
        CHECK(clamp_ncnn_threads(1) == 1);
        CHECK(clamp_ncnn_threads(8) == 8);
        CHECK(clamp_ncnn_threads(64) == 64);
        CHECK(clamp_ncnn_threads(256) == 64);

        alignas(16) unsigned char bin_buf[32] = {};
        const char* param_ok = "7767517\n0 0\n";
        size_t param_len = 0;
        std::string err;

        CHECK(!validate_ncnn_memory_buffers(nullptr, bin_buf, sizeof(bin_buf), param_len, "test", err));
        CHECK(!validate_ncnn_memory_buffers(param_ok, nullptr, sizeof(bin_buf), param_len, "test", err));
        CHECK(!validate_ncnn_memory_buffers(param_ok, bin_buf, 0, param_len, "test", err));
        CHECK(!validate_ncnn_memory_buffers("", bin_buf, sizeof(bin_buf), param_len, "test", err));
        // Misaligned bin pointer (+1, +2, +3) must be rejected
        CHECK(!validate_ncnn_memory_buffers(param_ok, bin_buf + 1, sizeof(bin_buf) - 1, param_len, "test", err));
        CHECK(!validate_ncnn_memory_buffers(param_ok, bin_buf + 2, sizeof(bin_buf) - 2, param_len, "test", err));
        CHECK(!validate_ncnn_memory_buffers(param_ok, bin_buf + 3, sizeof(bin_buf) - 3, param_len, "test", err));
        // Aligned pointer succeeds
        CHECK(validate_ncnn_memory_buffers(param_ok, bin_buf, sizeof(bin_buf), param_len, "test", err));
        CHECK(param_len == 12);
    }

    // 5. Vision detector/classifier unloaded guards, misaligned memory rejection, and real model tests
    {
        std::vector<uint8_t> rgb(64 * 64 * 3, 128);
        std::string err;

        // Unloaded FaceDetector / HandDetector / EmotionClassifier return safely without crashing
        FaceDetector fd;
        CHECK(!fd.is_loaded());
        CHECK(fd.detect_rgb(rgb.data(), 64, 64).empty());
        CHECK(fd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(fd.detect_rgb(rgb.data(), 0, 64).empty());

        HandDetector hd;
        CHECK(!hd.is_loaded());
        CHECK(hd.detect_rgb(rgb.data(), 64, 64).empty());
        CHECK(hd.detect_rgb(nullptr, 64, 64).empty());
        CHECK(hd.detect_rgb(rgb.data(), 1, 1).empty());

        EmotionClassifier ec;
        CHECK(!ec.is_loaded());
        auto p0 = ec.predict_roi_rgb(nullptr, 0, 0, 0, 0, 10, 10);
        CHECK(p0.top_index == 5 && p0.top_confidence == 0.0f);
        auto p1 = ec.predict_roi_rgb(rgb.data(), -10, -10, 0, 0, 10, 10);
        CHECK(p1.top_index == 5 && p1.top_confidence == 0.0f);

        // Misaligned memory load rejected cleanly
        alignas(16) unsigned char fake_bin[32] = {};
        const char* fake_param = "7767517\n0 0\n";
        CHECK(!fd.load_from_memory(FaceModelKind::RetinaFace320, fake_param, fake_bin + 1, 16, false, 2, err));
        CHECK(!fd.is_loaded());
        CHECK(!hd.load_from_memory(fake_param, fake_bin + 1, 16, fake_param, fake_bin, 16, false, 2, err));
        CHECK(!hd.is_loaded());
        CHECK(!ec.load_from_memory(EmotionModelKind::MbfVaMtl, fake_param, fake_bin + 1, 16, false, 2, err));
        CHECK(!ec.is_loaded());

        // Real model inference checks when repository models/ directory is available
        const std::filesystem::path models_dir = SMARTCAM_MODELS_DIR;
#if defined(__SANITIZE_ADDRESS__)
        constexpr bool kTestVulkan = false; // Vulkan ICD drivers dlopen/dlclose can trip LSan
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        constexpr bool kTestVulkan = false;
#else
        constexpr bool kTestVulkan = true;
#endif
#else
        constexpr bool kTestVulkan = true;
#endif

        if (std::filesystem::exists(models_dir / "RetinaFace_mobile320.ncnn.param")) {
            // Test target_size = INT_MAX (overflow-safe clamping) and cpu_threads clamping
            CHECK(fd.load(FaceModelKind::Scrfd2_5gKps,
                          (models_dir / "scrfd_2.5g_kps.ncnn.param").string(),
                          (models_dir / "scrfd_2.5g_kps.ncnn.bin").string(),
                          kTestVulkan, 0, err, std::numeric_limits<int>::max()));
            CHECK(fd.is_loaded());
            CHECK(!fd.backend_label().empty());
            (void)fd.detect_rgb(rgb.data(), 64, 64);
            CHECK(fd.detect_rgb(rgb.data(), 0, 64).empty());

            // RetinaFace (Vulkan if available & not under ASan, plus CPU)
            CHECK(fd.load(FaceModelKind::RetinaFace320,
                          (models_dir / "RetinaFace_mobile320.ncnn.param").string(),
                          (models_dir / "RetinaFace_mobile320.ncnn.bin").string(),
                          kTestVulkan, 2, err));
            CHECK(fd.is_loaded());
            (void)fd.detect_rgb(rgb.data(), 64, 64);

            CHECK(fd.load(FaceModelKind::RetinaFace320,
                          (models_dir / "RetinaFace_mobile320.ncnn.param").string(),
                          (models_dir / "RetinaFace_mobile320.ncnn.bin").string(),
                          false, 2, err));
            CHECK(fd.is_loaded());
            CHECK(fd.backend_label().find("ncnn CPU 2T") != std::string::npos);
            (void)fd.detect_rgb(rgb.data(), 64, 64);

            // Failed reload must clear loaded_ state
            CHECK(!fd.load(FaceModelKind::RetinaFace320,
                           (models_dir / "nonexistent.param").string(),
                           (models_dir / "nonexistent.bin").string(),
                           false, 2, err));
            CHECK(!fd.is_loaded());
            CHECK(fd.backend_label().empty());
            CHECK(fd.detect_rgb(rgb.data(), 64, 64).empty());
        }

        if (std::filesystem::exists(models_dir / "mbf_va_mtl.ncnn.param")) {
            CHECK(ec.load(EmotionModelKind::MbfVaMtl,
                          (models_dir / "mbf_va_mtl.ncnn.param").string(),
                          (models_dir / "mbf_va_mtl.ncnn.bin").string(),
                          kTestVulkan, 2, err));
            CHECK(ec.is_loaded());
            CHECK(!ec.backend_label().empty());
            const auto pred = ec.predict_roi_rgb(rgb.data(), 64, 64, 0, 0, 64, 64);
            CHECK(pred.top_index >= 0 && pred.top_index < kNumEmotions);
            CHECK(std::isfinite(pred.top_confidence) && pred.top_confidence >= 0.0f && pred.top_confidence <= 1.01f);
            // Invalid ROI dimensions still safe after load
            const auto bad_pred = ec.predict_roi_rgb(rgb.data(), 0, 64, 0, 0, 64, 64);
            CHECK(bad_pred.top_index == 5 && bad_pred.top_confidence == 0.0f);
        }

        if (std::filesystem::exists(models_dir / "palm_full.ncnn.param") &&
            std::filesystem::exists(models_dir / "hand_full.ncnn.param")) {
            CHECK(hd.load((models_dir / "palm_full.ncnn.param").string(),
                          (models_dir / "palm_full.ncnn.bin").string(),
                          (models_dir / "hand_full.ncnn.param").string(),
                          (models_dir / "hand_full.ncnn.bin").string(),
                          kTestVulkan, 2, err));
            CHECK(hd.is_loaded());
            CHECK(!hd.backend_label().empty());
            // 1x1 image exercises warp_quad_rgb / resize edge case safely
            std::vector<uint8_t> one_px(3, 128);
            (void)hd.detect_rgb(one_px.data(), 1, 1);
            (void)hd.detect_rgb(rgb.data(), 64, 64);

            // Partial failure (valid palm, missing hand) must clear both nets & loaded_
            CHECK(!hd.load((models_dir / "palm_full.ncnn.param").string(),
                           (models_dir / "palm_full.ncnn.bin").string(),
                           (models_dir / "missing_hand.param").string(),
                           (models_dir / "missing_hand.bin").string(),
                           false, 2, err));
            CHECK(!hd.is_loaded());
            CHECK(hd.backend_label().empty());
            CHECK(hd.detect_rgb(rgb.data(), 64, 64).empty());
        }
    }

    std::cout << "All capture, V4L2/TurboJPEG, AsyncVideoWorker, and ncnn vision tests passed!\n";
    return 0;
}
