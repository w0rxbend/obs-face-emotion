#pragma once

#include <cstddef>
#include <string_view>

namespace ofe {

struct EmbeddedModelData {
    const char* name = nullptr;
    const unsigned char* param_data = nullptr; // guaranteed NUL-terminated
    size_t param_size = 0;                     // byte size excluding trailing NUL
    const unsigned char* bin_data = nullptr;   // 16-byte aligned in .rodata
    size_t bin_size = 0;
};

// Look up an embedded ncnn model by stem name (e.g., "scrfd_10g_kps", "palm_full").
// Returns nullptr when built without SMARTCAM_EMBED_MODELS or if not embedded.
const EmbeddedModelData* find_embedded_model(std::string_view name);

// Total number of models embedded inside the binary.
size_t embedded_model_count();

} // namespace ofe
