#include "capture/jpeg_encoder.hpp"
#include "test_macros.hpp"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

struct CmdResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

CmdResult run_binary(const std::string& bin_path,
                     const std::vector<std::string>& args,
                     const std::filesystem::path& cwd = {}) {
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    CHECK(::pipe(out_pipe) == 0);
    CHECK(::pipe(err_pipe) == 0);

    const pid_t pid = ::fork();
    CHECK(pid >= 0);

    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            _exit(126);
        }

        std::vector<char*> argv;
        argv.reserve(args.size() + 2);
        argv.push_back(const_cast<char*>(bin_path.c_str()));
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(bin_path.c_str(), argv.data());
        _exit(127);
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    CmdResult res;
    pollfd pfds[2] = {
        {out_pipe[0], POLLIN, 0},
        {err_pipe[0], POLLIN, 0},
    };
    int open_fds = 2;
    char buf[4096];
    while (open_fds > 0) {
        const int pr = ::poll(pfds, 2, 10000);
        if (pr < 0 && errno == EINTR) continue;
        CHECK(pr > 0);
        for (int i = 0; i < 2; ++i) {
            if (pfds[i].fd < 0) continue;
            if ((pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                const ssize_t n = ::read(pfds[i].fd, buf, sizeof(buf));
                if (n > 0) {
                    (i == 0 ? res.out : res.err).append(buf, static_cast<size_t>(n));
                } else if (n == 0 || (n < 0 && errno != EINTR)) {
                    ::close(pfds[i].fd);
                    pfds[i].fd = -1;
                    --open_fds;
                }
            }
        }
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    }
    return res;
}

} // namespace

int main(int argc, char** argv) {
    CHECK(argc >= 2);
    const std::string bin = std::filesystem::absolute(argv[1]).string();
    CHECK(std::filesystem::exists(bin));

#ifndef SMARTCAM_MODELS_DIR
#define SMARTCAM_MODELS_DIR "models"
#endif

    // 1. Immediate CLI flags
    bool has_embedded_models = false;
    {
        const auto ver = run_binary(bin, {"--version"});
        CHECK(ver.exit_code == 0);
        CHECK(ver.out.find("obs-smartcam ") != std::string::npos);
        has_embedded_models = (ver.out.find("embedded models") != std::string::npos);

        const auto help = run_binary(bin, {"--help"});
        CHECK(help.exit_code == 0);
        CHECK(help.out.find("Usage:") != std::string::npos);
    }

    // Create temporary valid JPEG and empty models directory for offline tests
    const auto tmp_dir = std::filesystem::temp_directory_path();
    const std::string tag = std::to_string(::getpid());
    const auto valid_jpg = tmp_dir / ("smartcam_b04_valid_" + tag + ".jpg");
    const auto empty_models = tmp_dir / ("smartcam_b04_empty_models_" + tag);
    std::error_code ec;
    std::filesystem::create_directories(empty_models, ec);
    {
        ofe::JpegEncoder enc;
        std::vector<uint8_t> rgb(64 * 48 * 3, 128);
        std::vector<uint8_t> jpg;
        std::string jerr;
        CHECK(enc.encode_rgb(rgb.data(), 64, 48, 85, jpg, jerr));
        std::ofstream ofs(valid_jpg, std::ios::binary);
        ofs.write(reinterpret_cast<const char*>(jpg.data()), static_cast<std::streamsize>(jpg.size()));
    }

    // 2. Fail-fast --image readability validation BEFORE model loading
    {
        const auto r = run_binary(bin, {
            "--image", (tmp_dir / ("does_not_exist_b04_" + tag + ".jpg")).string(),
            "--models-dir", empty_models.string(),
        });
        CHECK(r.exit_code == 1);
        CHECK(r.err.find("Failed to open JPEG file") != std::string::npos);
        CHECK(r.out.find("Loaded models") == std::string::npos);
    }

    // 3. Fail-fast strict --device index parsing BEFORE model loading (R04-03)
    {
        for (const char* bad_dev : {"0abc", "-1", "+0", "999999999999999"}) {
            const std::string bad_str(bad_dev);
            const auto r = run_binary(bin, {
                "--device", bad_str,
                "--models-dir", empty_models.string(),
            });
            CHECK(r.exit_code == 1);
            CHECK(r.err.find("Invalid --device argument: " + bad_str) != std::string::npos);
            CHECK(r.out.find("Loaded models") == std::string::npos);
        }
    }

    // 4. Explicit /dev/ path bypasses list_video_devices() and reaches camera.open()
    {
        const std::string fake_dev = "/dev/nonexistent_smartcam_video_" + tag;
        const auto r = run_binary(bin, {
            "--device", fake_dev,
            "--no-auto-frame",
            "--no-emotion",
            "--no-reactions",
        });
        CHECK(r.exit_code == 1);
        CHECK(r.out.find("Loaded models : none") != std::string::npos);
        CHECK(r.err.find("Cannot open " + fake_dev) != std::string::npos);
        CHECK(r.err.find("No V4L2 video capture devices found") == std::string::npos);
    }

    // 5. Zero-idle model loading: --no-auto-frame --no-emotion skips SCRFD completely
    {
        const auto r_passthrough = run_binary(bin, {
            "--camera",
            "--no-auto-frame",
            "--no-emotion",
            "--no-reactions",
            "--image", valid_jpg.string(),
        });
        CHECK(r_passthrough.exit_code == 0);
        CHECK(r_passthrough.out.find("Loaded models : none") != std::string::npos);
        CHECK(r_passthrough.out.find("SCRFD") == std::string::npos);
        CHECK(r_passthrough.out.find("RetinaFace") == std::string::npos);
        CHECK(r_passthrough.out.find("MediaPipe Hands") == std::string::npos);

        // Reactions + static camera (--no-auto-frame --no-emotion): loads ONLY hand models, zero face models
        std::vector<std::string> react_args = {
            "--camera",
            "--no-auto-frame",
            "--no-emotion",
            "--reactions",
            "--cpu",
            "--image", valid_jpg.string(),
        };
        if (!has_embedded_models) {
            react_args.push_back("--models-dir");
            react_args.push_back(SMARTCAM_MODELS_DIR);
        }
        const auto r_react_cam = run_binary(bin, react_args);
        CHECK(r_react_cam.exit_code == 0);
        CHECK(r_react_cam.out.find("MediaPipe Hands") != std::string::npos);
        CHECK(r_react_cam.out.find("Hands detected:") != std::string::npos);
        CHECK(r_react_cam.out.find("SCRFD") == std::string::npos);
        CHECK(r_react_cam.out.find("RetinaFace") == std::string::npos);
        CHECK(r_react_cam.out.find("enet_b0") == std::string::npos);
        CHECK(r_react_cam.out.find("mbf_va_mtl") == std::string::npos);
    }

    // 6. Fail-fast when --no-camera --no-emotion --reactions has no hand models available on disk
    {
        const auto r_empty = run_binary(bin, {
            "--no-camera",
            "--no-emotion",
            "--reactions",
            "--models-dir", empty_models.string(),
            "--image", valid_jpg.string(),
        });
        CHECK(r_empty.exit_code == 1);
        CHECK(r_empty.err.find("disabling reactions module") != std::string::npos);
        CHECK(r_empty.err.find("No active modules") != std::string::npos);
    }

    // 7. Full single-image pipeline with all models (exercises bounded embedded load_from_memory + no-face path)
    {
        std::vector<std::string> full_args = {
            "--cpu",
            "--image", valid_jpg.string(),
        };
        if (!has_embedded_models) {
            full_args.push_back("--models-dir");
            full_args.push_back(SMARTCAM_MODELS_DIR);
        }
        const auto r_full = run_binary(bin, full_args);
        CHECK(r_full.exit_code == 0);
        CHECK(r_full.out.find("Loaded models :") != std::string::npos);
        CHECK(r_full.out.find("No face detected in ") != std::string::npos);
        CHECK(r_full.out.find("Hands detected:") != std::string::npos);
    }

    // 8. Model-pair validation (R04-05): dangling .param without .bin triggers fallback to complete RetinaFace pair,
    //    and a dangling RetinaFace .param without .bin must NOT trigger a bogus fallback warning.
    {
        const auto models_src = std::filesystem::path(SMARTCAM_MODELS_DIR);
        const auto rf_param = models_src / "RetinaFace_mobile320.ncnn.param";
        const auto rf_bin = models_src / "RetinaFace_mobile320.ncnn.bin";
        if (std::filesystem::exists(rf_param) && std::filesystem::exists(rf_bin)) {
            const auto partial_dir = tmp_dir / ("smartcam_b04_partial_models_" + tag);
            std::filesystem::create_directories(partial_dir, ec);
            CHECK(!ec);
            {
                // Dangling scrfd_10g_kps.ncnn.param (missing .bin) alongside complete RetinaFace pair
                std::ofstream ofs(partial_dir / "scrfd_10g_kps.ncnn.param");
                ofs << "7767517\n0 0\n";
            }
            std::filesystem::copy_file(rf_param, partial_dir / "RetinaFace_mobile320.ncnn.param",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            CHECK(!ec);
            std::filesystem::copy_file(rf_bin, partial_dir / "RetinaFace_mobile320.ncnn.bin",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            CHECK(!ec);

            const auto r_fb = run_binary(bin, {
                "--cpu",
                "--no-emotion",
                "--no-reactions",
                "--models-dir", partial_dir.string(),
                "--image", valid_jpg.string(),
            });
            CHECK(r_fb.exit_code == 0);
            CHECK(r_fb.err.find("falling back to RetinaFace_mobile320") != std::string::npos);
            CHECK(r_fb.out.find("RetinaFace_mobile320") != std::string::npos);

            // Remove RetinaFace .bin so neither pair is complete: fallback must not trigger
            std::filesystem::remove(partial_dir / "RetinaFace_mobile320.ncnn.bin", ec);
            const auto r_nofb = run_binary(bin, {
                "--cpu",
                "--no-emotion",
                "--no-reactions",
                "--models-dir", partial_dir.string(),
                "--image", valid_jpg.string(),
            });
            CHECK(r_nofb.exit_code == 1);
            CHECK(r_nofb.err.find("falling back to RetinaFace_mobile320") == std::string::npos);

            std::filesystem::remove_all(partial_dir, ec);
        }
    }

    // 8b. Regular-file validation (R04-05): directories named like .ncnn.param/.bin are ignored
    {
        const auto dir_models = tmp_dir / ("smartcam_b04_dir_models_" + tag);
        std::filesystem::create_directories(dir_models / "palm_full.ncnn.param", ec);
        CHECK(!ec);
        std::filesystem::create_directories(dir_models / "palm_full.ncnn.bin", ec);
        CHECK(!ec);
        std::filesystem::create_directories(dir_models / "hand_full.ncnn.param", ec);
        CHECK(!ec);
        std::filesystem::create_directories(dir_models / "hand_full.ncnn.bin", ec);
        CHECK(!ec);

        const auto r_dir_hands = run_binary(bin, {
            "--no-camera",
            "--no-emotion",
            "--reactions",
            "--models-dir", dir_models.string(),
            "--image", valid_jpg.string(),
        });
        CHECK(r_dir_hands.exit_code == 1);
        CHECK(r_dir_hands.err.find("disabling reactions module") != std::string::npos);
        CHECK(r_dir_hands.err.find("No active modules") != std::string::npos);

        const auto models_src = std::filesystem::path(SMARTCAM_MODELS_DIR);
        const auto rf_param = models_src / "RetinaFace_mobile320.ncnn.param";
        const auto rf_bin = models_src / "RetinaFace_mobile320.ncnn.bin";
        if (std::filesystem::exists(rf_param) && std::filesystem::exists(rf_bin)) {
            std::filesystem::create_directories(dir_models / "scrfd_10g_kps.ncnn.param", ec);
            CHECK(!ec);
            std::filesystem::create_directories(dir_models / "scrfd_10g_kps.ncnn.bin", ec);
            CHECK(!ec);
            std::filesystem::copy_file(rf_param, dir_models / "RetinaFace_mobile320.ncnn.param",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            CHECK(!ec);
            std::filesystem::copy_file(rf_bin, dir_models / "RetinaFace_mobile320.ncnn.bin",
                                       std::filesystem::copy_options::overwrite_existing, ec);
            CHECK(!ec);

            const auto r_dir_fb = run_binary(bin, {
                "--cpu",
                "--no-emotion",
                "--no-reactions",
                "--models-dir", dir_models.string(),
                "--image", valid_jpg.string(),
            });
            CHECK(r_dir_fb.exit_code == 0);
            CHECK(r_dir_fb.err.find("falling back to RetinaFace_mobile320") != std::string::npos);
            CHECK(r_dir_fb.out.find("RetinaFace_mobile320") != std::string::npos);
        }

        std::filesystem::remove_all(dir_models, ec);
    }

    // 9. Lazy models_dir resolution (R04-05) + boundary-clamped runtime flags on --image
    {
        const auto isolated_cwd = tmp_dir / ("smartcam_b04_isolated_cwd_" + tag);
        std::filesystem::create_directories(isolated_cwd, ec);
        CHECK(!ec);

        // Zero models enabled succeeds from an isolated cwd with no models/ directory
        const auto r_zero = run_binary(bin, {
            "--camera",
            "--no-auto-frame",
            "--no-emotion",
            "--no-reactions",
            "--image", valid_jpg.string(),
        }, isolated_cwd);
        CHECK(r_zero.exit_code == 0);
        CHECK(r_zero.out.find("Loaded models : none") != std::string::npos);

        // Embedded models load cleanly from .rodata in an isolated cwd with boundary-clamped options
        if (has_embedded_models) {
            const auto r_emb = run_binary(bin, {
                "--cpu",
                "--threshold", "0.2",
                "--hysteresis", "0.5",
                "--reaction-hold-ms", "50",
                "--reaction-cooldown-ms", "99999",
                "--calibrate",
                "--calibrate-ms", "10",
                "--frame-smooth", "0.0",
                "--image", valid_jpg.string(),
            }, isolated_cwd);
            CHECK(r_emb.exit_code == 0);
            CHECK(r_emb.out.find("Loaded models :") != std::string::npos);
            CHECK(r_emb.out.find("No face detected in ") != std::string::npos);
            CHECK(r_emb.out.find("Hands detected:") != std::string::npos);
        }

        std::filesystem::remove_all(isolated_cwd, ec);
    }

    std::filesystem::remove(valid_jpg, ec);
    std::filesystem::remove_all(empty_models, ec);

    std::cout << "All main CLI & orchestration tests passed!\n";
    return 0;
}
