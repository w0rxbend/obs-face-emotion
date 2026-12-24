#pragma once

#include "features/geometry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>

namespace ofe {

inline std::string trim(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) {
        ++a;
    }
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) {
        --b;
    }
    return std::string(sv.substr(a, b - a));
}

inline std::string to_lower(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

inline float sanitize_finite(float v, float fallback = 0.0f) {
    if (!std::isfinite(v)) {
        return fallback;
    }
    return (v == 0.0f) ? 0.0f : v;
}

inline float clamp_finite(float v, float lo, float hi, float fallback) {
    if (!std::isfinite(v)) {
        return std::clamp(fallback, lo, hi);
    }
    return std::clamp(v, lo, hi);
}

inline std::ostringstream make_json_stream(int precision = 4) {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    os << std::fixed << std::setprecision(precision);
    return os;
}

inline void write_box_json(std::ostringstream& os, const NormalizedBox& box) {
    os << "{\"valid\":" << (box.valid ? "true" : "false")
       << ",\"x\":" << sanitize_finite(box.x)
       << ",\"y\":" << sanitize_finite(box.y)
       << ",\"w\":" << sanitize_finite(box.w)
       << ",\"h\":" << sanitize_finite(box.h)
       << "}";
}

inline bool parse_strict_int(const std::string& val, int& out) {
    if (val.empty() || std::isspace(static_cast<unsigned char>(val.front()))) {
        return false;
    }
    try {
        size_t pos = 0;
        const int parsed = std::stoi(val, &pos, 10);
        if (pos != val.size()) {
            return false;
        }
        out = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

inline bool parse_strict_int64(const std::string& val, int64_t& out) {
    if (val.empty() || std::isspace(static_cast<unsigned char>(val.front()))) {
        return false;
    }
    try {
        size_t pos = 0;
        const long long parsed = std::stoll(val, &pos, 10);
        if (pos != val.size()) {
            return false;
        }
        out = static_cast<int64_t>(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

inline bool parse_strict_float(const std::string& val, float& out) {
    if (val.empty() || std::isspace(static_cast<unsigned char>(val.front()))) {
        return false;
    }
    try {
        size_t pos = 0;
        const float parsed = std::stof(val, &pos);
        if (pos != val.size() || !std::isfinite(parsed)) {
            return false;
        }
        out = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace ofe
