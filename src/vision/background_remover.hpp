#pragma once

#include "features/background.hpp"
#include "vision/embedded_models.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace ofe {

// The optional, better model. It is not shipped because its license is GPL-3.0; see scripts/fetch-rvm.sh.
inline constexpr const char* kRvmModel = "rvm_mobilenetv3";
inline constexpr const char* kHumanSegModel = "pphumanseg"; // shipped

// Finds the person in RGB24 frames and replaces everything else. Uses Robust Video Matting, which
// remembers earlier frames, when it is loaded, and otherwise (or if it fails) PP-HumanSeg. If neither
// works, only the new background is shown, never the real one. Use from one thread at a time.
class BackgroundRemover {
public:
    explicit BackgroundRemover(BackgroundStyle style);
    ~BackgroundRemover();

    BackgroundRemover(const BackgroundRemover&) = delete;
    BackgroundRemover& operator=(const BackgroundRemover&) = delete;

    bool load_human_seg(const std::string& param_path, const std::string& bin_path, bool use_vulkan, int cpu_threads, std::string& err);
    bool load_human_seg(const EmbeddedModelData& model, bool use_vulkan, int cpu_threads, std::string& err);
    bool load_rvm(const std::string& param_path, const std::string& bin_path, bool use_vulkan, int cpu_threads, std::string& err);

    BackgroundPainter& painter() { return painter_; }

    // `src` and `dst` hold width * height * 3 bytes and must not overlap.
    void apply(const uint8_t* src, int width, int height, uint8_t* dst);

    // The person in this frame; false if no model could tell.
    bool find_person(const uint8_t* src, int width, int height, PersonMask& mask);

    std::string backend_label() const;

private:
    struct HumanSeg;
    struct Rvm;
    std::unique_ptr<HumanSeg> human_seg_;
    std::unique_ptr<Rvm> rvm_;
    BackgroundPainter painter_;
    PersonMask mask_;
    bool warned_ = false;
};

} // namespace ofe
