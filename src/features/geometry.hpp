#pragma once

namespace ofe {

struct NormalizedBox {
    bool valid = false;
    float x = 0.5f; // normalized [0, 1] center-x
    float y = 0.5f; // normalized [0, 1] center-y
    float w = 0.0f;
    float h = 0.0f;
};

} // namespace ofe
