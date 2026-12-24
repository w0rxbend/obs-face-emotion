#include "features/auto_framer.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace ofe {

namespace {

constexpr float kTwoPi = 6.28318530718f;

float one_euro_alpha(float cutoff_hz, float dt) {
    if (dt <= 0.0f || cutoff_hz <= 0.0f) return 1.0f;
    const float tau = 1.0f / (kTwoPi * cutoff_hz);
    return 1.0f / (1.0f + tau / dt);
}

// Analytic critically-damped 2nd-order spring: C1 continuous velocity, zero overshoot, unconditionally stable.
void step_critically_damped_spring(float& pos, float& vel, float target,
                                   float omega, float max_vel, float dt) {
    if (dt <= 0.0f) return;
    const float x0 = pos - target;
    const float e = std::exp(-omega * dt);
    const float c2 = vel + omega * x0;
    pos = target + (x0 + c2 * dt) * e;
    vel = (vel - omega * c2 * dt) * e;
    if (max_vel > 0.0f) {
        vel = std::clamp(vel, -max_vel, max_vel);
    }
}

std::string trim_lower(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    std::string out = s.substr(a, b - a);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

void compute_max_crop(int src_w, int src_h, float aspect, float& max_w, float& max_h) {
    const float sw = static_cast<float>(std::max(1, src_w));
    const float sh = static_cast<float>(std::max(1, src_h));
    const float src_ar = sw / sh;
    const float ar = (aspect > 0.0f) ? aspect : src_ar;
    if (src_ar >= ar) {
        max_h = sh;
        max_w = sh * ar;
    } else {
        max_w = sw;
        max_h = sw / ar;
    }
}

void write_box_json(std::ostringstream& os, const NormalizedBox& box) {
    os << "{\"valid\":" << (box.valid ? "true" : "false")
       << ",\"x\":" << box.x
       << ",\"y\":" << box.y
       << ",\"w\":" << box.w
       << ",\"h\":" << box.h
       << "}";
}

} // namespace

float OneEuroFilter::filter(float x, float dt) {
    if (!initialized_ || dt <= 1e-5f) {
        initialized_ = true;
        x_hat_ = x;
        dx_hat_ = 0.0f;
        return x;
    }
    const float dx = (x - x_hat_) / dt;
    const float a_d = one_euro_alpha(d_cutoff_, dt);
    dx_hat_ = a_d * dx + (1.0f - a_d) * dx_hat_;

    const float cutoff = min_cutoff_ + beta_ * std::abs(dx_hat_);
    const float a = one_euro_alpha(cutoff, dt);
    x_hat_ = a * x + (1.0f - a) * x_hat_;
    return x_hat_;
}

AutoFramer::AutoFramer(const AutoFrameConfig& cfg) : cfg_(cfg) {
    cfg_.face_fill = std::clamp(cfg_.face_fill, 0.12f, 0.85f);
    cfg_.headroom = std::clamp(cfg_.headroom, 0.18f, 0.65f);
    cfg_.min_zoom = std::clamp(cfg_.min_zoom, 1.0f, 6.0f);
    cfg_.max_zoom = std::clamp(cfg_.max_zoom, cfg_.min_zoom, 6.0f);
    cfg_.smooth_tau_sec = std::clamp(cfg_.smooth_tau_sec, 0.05f, 3.0f);
    cfg_.deadzone = std::clamp(cfg_.deadzone, 0.0f, 0.35f);
    cfg_.lost_hold_ms = std::max<int64_t>(0, cfg_.lost_hold_ms);
}

void AutoFramer::reset() {
    force_recenter_ = true;
    pan_latched_ = true;
    zoom_latched_ = true;
    has_last_face_ = false;
    face_x_filter_.reset();
    face_y_filter_.reset();
    face_scale_filter_.reset();
    has_motion_prev_ = false;
    motion_vx_ = 0.0f;
    motion_vy_ = 0.0f;
    motion_energy_ = 0.0f;
}

void AutoFramer::update_motion(bool has_face, float nx, float ny, float nh,
                               int64_t now_ms, FramingState& state) {
    const float dt = has_motion_prev_
                         ? std::clamp(static_cast<float>(now_ms - motion_prev_ms_) * 0.001f, 0.0f, 0.5f)
                         : 0.0f;
    if (has_face && has_motion_prev_ && dt >= 0.004f && dt < 0.35f) {
        auto deadband = [](float v, float db) {
            if (std::abs(v) <= db) return 0.0f;
            return (v > 0.0f) ? (v - db) : (v + db);
        };
        const float rvx = deadband((nx - motion_prev_x_) / dt, 0.03f);
        const float rvy = deadband((ny - motion_prev_y_) / dt, 0.03f);
        const float rvz = deadband((nh - motion_prev_h_) / dt, 0.025f);

        const float goal_vx = std::tanh(rvx * 1.45f);
        const float goal_vy = std::tanh(rvy * 1.45f);
        const float raw_speed = std::hypot(rvx, rvy) * 1.25f + std::abs(rvz) * 2.2f;
        const float goal_energy = std::clamp(std::tanh(raw_speed * 0.95f), 0.0f, 1.0f);

        const float a_vel = 1.0f - std::exp(-dt / 0.08f);
        const float a_e = 1.0f - std::exp(-dt / (goal_energy > motion_energy_ ? 0.06f : 0.28f));
        motion_vx_ += (goal_vx - motion_vx_) * a_vel;
        motion_vy_ += (goal_vy - motion_vy_) * a_vel;
        motion_energy_ += (goal_energy - motion_energy_) * a_e;
    } else if (dt > 0.0f) {
        const float decay = std::exp(-dt / 0.22f);
        motion_vx_ *= decay;
        motion_vy_ *= decay;
        motion_energy_ *= decay;
    }

    if (has_face) {
        motion_prev_x_ = nx;
        motion_prev_y_ = ny;
        motion_prev_h_ = nh;
        has_motion_prev_ = true;
    } else if (dt >= 0.35f) {
        has_motion_prev_ = false;
    }
    motion_prev_ms_ = now_ms;

    if (std::abs(motion_vx_) < 1e-4f) motion_vx_ = 0.0f;
    if (std::abs(motion_vy_) < 1e-4f) motion_vy_ = 0.0f;
    if (motion_energy_ < 1e-4f) motion_energy_ = 0.0f;

    state.motion_vx = std::clamp(motion_vx_, -1.0f, 1.0f);
    state.motion_vy = std::clamp(motion_vy_, -1.0f, 1.0f);
    state.motion_energy = std::clamp(motion_energy_, 0.0f, 1.0f);
}

int AutoFramer::select_face(const std::vector<FaceBox>& faces, int src_w, int src_h, int64_t now_ms) const {
    if (faces.empty()) return -1;
    if (faces.size() == 1) return 0;

    const float sw = static_cast<float>(std::max(1, src_w));
    const float sh = static_cast<float>(std::max(1, src_h));
    const float inv_area = 1.0f / (sw * sh);
    const bool use_continuity = has_last_face_ && (now_ms - last_face_ms_ <= std::max<int64_t>(1500, cfg_.lost_hold_ms));

    int best_idx = 0;
    float best_rank = -1.0f;
    for (size_t i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        const float bw = std::max(1.0f, f.x2 - f.x1);
        const float bh = std::max(1.0f, f.y2 - f.y1);
        const float area_norm = bw * bh * inv_area;
        const float size_weight = 0.25f + std::sqrt(std::max(0.0f, area_norm));

        float rank = f.score * size_weight;
        if (use_continuity) {
            const float cx = (f.x1 + f.x2) * 0.5f;
            const float cy = (f.y1 + f.y2) * 0.5f;
            const float dx = (cx - last_face_cx_) / sw;
            const float dy = (cy - last_face_cy_) / sh;
            const float dist = std::hypot(dx, dy);
            const float prox = std::exp(-dist * 5.0f);
            rank *= (0.35f + 0.65f * prox);
        }
        if (rank > best_rank) {
            best_rank = rank;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

FramingResult AutoFramer::update(const std::vector<FaceBox>& faces, int src_w, int src_h, int64_t now_ms) {
    FramingResult res{};
    src_w = std::max(1, src_w);
    src_h = std::max(1, src_h);
    const float sw = static_cast<float>(src_w);
    const float sh = static_cast<float>(src_h);
    const float ar = (cfg_.target_aspect > 0.0f) ? cfg_.target_aspect : (sw / sh);

    float max_w = sw;
    float max_h = sh;
    compute_max_crop(src_w, src_h, ar, max_w, max_h);

    res.tracked_face_index = select_face(faces, src_w, src_h, now_ms);
    const bool has_face = (res.tracked_face_index >= 0);

    auto populate_face_boxes = [&](const CropRect& crop_px) {
        if (!has_face) return;
        const auto& f = faces[res.tracked_face_index];
        res.state.face.valid = true;
        res.state.face.x = ((f.x1 + f.x2) * 0.5f) / sw;
        res.state.face.y = ((f.y1 + f.y2) * 0.5f) / sh;
        res.state.face.w = (f.x2 - f.x1) / sw;
        res.state.face.h = (f.y2 - f.y1) / sh;

        res.state.face_rel.valid = true;
        res.state.face_rel.x = std::clamp((((f.x1 + f.x2) * 0.5f) - crop_px.x) / std::max(1.0f, crop_px.w), 0.0f, 1.0f);
        res.state.face_rel.y = std::clamp((((f.y1 + f.y2) * 0.5f) - crop_px.y) / std::max(1.0f, crop_px.h), 0.0f, 1.0f);
        res.state.face_rel.w = std::clamp((f.x2 - f.x1) / std::max(1.0f, crop_px.w), 0.0f, 1.0f);
        res.state.face_rel.h = std::clamp((f.y2 - f.y1) / std::max(1.0f, crop_px.h), 0.0f, 1.0f);
    };

    if (!cfg_.enabled) {
        const float cx = sw * 0.5f;
        const float cy = sh * 0.5f;
        res.crop_px = {cx - max_w * 0.5f, cy - max_h * 0.5f, max_w, max_h};
        res.state.camera_enabled = true;
        res.state.auto_frame = false;
        res.state.tracking = has_face;
        res.state.holding = false;
        res.state.x = res.crop_px.x / sw;
        res.state.y = res.crop_px.y / sh;
        res.state.w = res.crop_px.w / sw;
        res.state.h = res.crop_px.h / sh;
        res.state.zoom = 1.0f;
        res.state.timestamp_ms = now_ms;
        res.state.seq = ++seq_;
        populate_face_boxes(res.crop_px);
        update_motion(has_face, res.state.face.x, res.state.face.y, res.state.face.h, now_ms, res.state);
        return res;
    }

    if (last_src_w_ != src_w || last_src_h_ != src_h) {
        initialized_ = false;
        face_x_filter_.reset();
        face_y_filter_.reset();
        face_scale_filter_.reset();
        last_src_w_ = src_w;
        last_src_h_ = src_h;
    }

    const float dt = initialized_
                         ? std::clamp(static_cast<float>(now_ms - last_ms_) * 0.001f, 0.0f, 0.20f)
                         : 0.0f;
    const float min_crop_h = max_h / cfg_.max_zoom;
    const float max_crop_h = max_h / cfg_.min_zoom;

    float target_cx = sw * 0.5f;
    float target_cy = sh * 0.5f;
    float target_h = max_crop_h;
    bool holding = false;
    bool bypass_deadzone = false;

    if (has_face) {
        const auto& f = faces[res.tracked_face_index];
        const float box_cx = (f.x1 + f.x2) * 0.5f;
        const float box_cy = (f.y1 + f.y2) * 0.5f;
        const float box_w = std::max(1.0f, f.x2 - f.x1);
        const float box_h = std::max(1.0f, f.y2 - f.y1);

        // Landmark-stabilized anchor & geometric-mean face scale:
        // immune to jaw/mouth opening while talking and detector stride jumps.
        float raw_cx = box_cx;
        float raw_cy = box_cy;
        if (f.has_landmarks) {
            const float eye_mid_x = 0.5f * (f.landmarks[0].x + f.landmarks[1].x);
            const float eye_mid_y = 0.5f * (f.landmarks[0].y + f.landmarks[1].y);
            const float nose_x = f.landmarks[2].x;
            raw_cx = 0.50f * box_cx + 0.35f * eye_mid_x + 0.15f * nose_x;
            raw_cy = 0.55f * (eye_mid_y + 0.16f * box_h) + 0.45f * box_cy;
        }
        const float geo_h = 1.18f * std::sqrt(box_w * box_h);
        float raw_scale_norm = (0.65f * geo_h + 0.35f * box_h) / sh;

        // Clamp single-frame outlier spikes in face scale (>18%) before 1-Euro filtering
        if (face_scale_filter_.initialized() && dt > 0.0f && dt < 0.15f) {
            const float prev_s = face_scale_filter_.value();
            const float max_step = prev_s * 0.18f;
            raw_scale_norm = std::clamp(raw_scale_norm, prev_s - max_step, prev_s + max_step);
        }

        // If returning after a long disappearance, reset pre-filters cleanly to current face
        if (has_last_face_ && (now_ms - last_face_ms_) > cfg_.lost_hold_ms) {
            face_x_filter_.reset();
            face_y_filter_.reset();
            face_scale_filter_.reset();
        }

        const float filt_cx = face_x_filter_.filter(raw_cx / sw, dt) * sw;
        const float filt_cy = face_y_filter_.filter(raw_cy / sh, dt) * sh;
        const float filt_h = face_scale_filter_.filter(raw_scale_norm, dt) * sh;

        has_last_face_ = true;
        last_face_cx_ = filt_cx;
        last_face_cy_ = filt_cy;
        last_face_ms_ = now_ms;

        float desired_h = filt_h / cfg_.face_fill;
        const float desired_w_min = box_w / std::min(0.85f, cfg_.face_fill * 1.45f);
        desired_h = std::max(desired_h, desired_w_min / ar);
        target_h = std::clamp(desired_h, min_crop_h, max_crop_h);

        const float target_w = target_h * ar;
        target_cx = filt_cx;
        target_cy = filt_cy + (0.5f - cfg_.headroom) * target_h;

        target_cx = std::clamp(target_cx, target_w * 0.5f, sw - target_w * 0.5f);
        target_cy = std::clamp(target_cy, target_h * 0.5f, sh - target_h * 0.5f);
    } else if (initialized_) {
        const int64_t lost_for_ms = has_last_face_ ? (now_ms - last_face_ms_) : (cfg_.lost_hold_ms + 1);
        if (!force_recenter_ && lost_for_ms <= cfg_.lost_hold_ms) {
            holding = true;
            target_cx = cur_cx_;
            target_cy = cur_cy_;
            target_h = cur_h_;
        } else {
            // Smoothly return all the way to centered full frame (bypass deadzone so zoom reaches 1.00x)
            target_cx = sw * 0.5f;
            target_cy = sh * 0.5f;
            target_h = max_crop_h;
            bypass_deadzone = true;
        }
    }

    if (!initialized_) {
        cur_cx_ = target_cx;
        cur_cy_ = target_cy;
        cur_h_ = target_h;
        vel_cx_ = 0.0f;
        vel_cy_ = 0.0f;
        vel_h_ = 0.0f;
        last_ms_ = now_ms;
        initialized_ = true;
        force_recenter_ = false;
        pan_latched_ = false;
        zoom_latched_ = false;
        pan_engage_ = 0.0f;
        zoom_engage_ = 0.0f;
    } else {
        last_ms_ = now_ms;

        const float cur_w = cur_h_ * ar;
        const float pan_err = std::hypot((target_cx - cur_cx_) / std::max(1.0f, cur_w),
                                         (target_cy - cur_cy_) / std::max(1.0f, cur_h_));
        const float zoom_err = std::abs(target_h - cur_h_) / std::max(1.0f, cur_h_);

        const float pan_enter = cfg_.deadzone;
        const float pan_exit = cfg_.deadzone * 0.25f;
        const float zoom_enter = std::max(0.06f, cfg_.deadzone * 2.2f);
        const float zoom_exit = zoom_enter * 0.25f;

        if (force_recenter_) {
            bypass_deadzone = true;
            if (pan_err <= std::max(0.005f, pan_exit) && zoom_err <= std::max(0.008f, zoom_exit)) {
                force_recenter_ = false;
            }
        }

        if (bypass_deadzone) {
            pan_latched_ = true;
            zoom_latched_ = true;
        } else {
            if (!pan_latched_ && pan_err > pan_enter) {
                pan_latched_ = true;
            } else if (pan_latched_ && pan_err <= pan_exit) {
                pan_latched_ = false;
            }
            if (!zoom_latched_ && zoom_err > zoom_enter) {
                zoom_latched_ = true;
            } else if (zoom_latched_ && zoom_err <= zoom_exit) {
                zoom_latched_ = false;
            }
        }

        if (dt > 0.0f) {
            // Smoothly ramp deadzone engagement [0, 1] so motion starts & stops with C2 continuity
            const float pan_goal = pan_latched_ ? 1.0f : 0.0f;
            const float zoom_goal = zoom_latched_ ? 1.0f : 0.0f;
            const float ramp_up = 1.0f - std::exp(-dt / 0.14f);
            const float ramp_dn = 1.0f - std::exp(-dt / 0.22f);
            pan_engage_ += (pan_goal - pan_engage_) * (pan_latched_ ? ramp_up : ramp_dn);
            zoom_engage_ += (zoom_goal - zoom_engage_) * (zoom_latched_ ? ramp_up : ramp_dn);

            const float eff_cx = cur_cx_ + pan_engage_ * (target_cx - cur_cx_);
            const float eff_cy = cur_cy_ + pan_engage_ * (target_cy - cur_cy_);
            const float eff_h = cur_h_ + zoom_engage_ * (target_h - cur_h_);

            const float omega_pan = 2.0f / cfg_.smooth_tau_sec;
            const float omega_zoom = 2.0f / (cfg_.smooth_tau_sec * 2.2f);
            const float max_pan_vel = 1.5f * sw;
            const float max_zoom_vel = 0.65f * max_h;

            step_critically_damped_spring(cur_cx_, vel_cx_, eff_cx, omega_pan, max_pan_vel, dt);
            step_critically_damped_spring(cur_cy_, vel_cy_, eff_cy, omega_pan, max_pan_vel, dt);
            step_critically_damped_spring(cur_h_, vel_h_, eff_h, omega_zoom, max_zoom_vel, dt);
        }
    }

    // Clamp inside source bounds and zero outward velocity on boundary contact
    const float clamped_h = std::clamp(cur_h_, min_crop_h, max_crop_h);
    if (clamped_h != cur_h_) {
        cur_h_ = clamped_h;
        vel_h_ = 0.0f;
    }
    const float final_w = std::min(sw, cur_h_ * ar);
    const float final_h = std::min(sh, final_w / ar);

    const float clamped_cx = std::clamp(cur_cx_, final_w * 0.5f, sw - final_w * 0.5f);
    if (clamped_cx != cur_cx_) {
        cur_cx_ = clamped_cx;
        vel_cx_ = 0.0f;
    }
    const float clamped_cy = std::clamp(cur_cy_, final_h * 0.5f, sh - final_h * 0.5f);
    if (clamped_cy != cur_cy_) {
        cur_cy_ = clamped_cy;
        vel_cy_ = 0.0f;
    }

    res.crop_px.x = std::clamp(cur_cx_ - final_w * 0.5f, 0.0f, std::max(0.0f, sw - final_w));
    res.crop_px.y = std::clamp(cur_cy_ - final_h * 0.5f, 0.0f, std::max(0.0f, sh - final_h));
    res.crop_px.w = final_w;
    res.crop_px.h = final_h;

    res.state.camera_enabled = true;
    res.state.auto_frame = true;
    res.state.tracking = has_face;
    res.state.holding = holding;
    res.state.x = res.crop_px.x / sw;
    res.state.y = res.crop_px.y / sh;
    res.state.w = res.crop_px.w / sw;
    res.state.h = res.crop_px.h / sh;
    res.state.zoom = max_h / std::max(1.0f, res.crop_px.h);
    res.state.timestamp_ms = now_ms;
    res.state.seq = ++seq_;
    populate_face_boxes(res.crop_px);
    update_motion(has_face,
                  has_face ? (last_face_cx_ / sw) : 0.5f,
                  has_face ? (last_face_cy_ / sh) : 0.5f,
                  has_face ? res.state.face.h : 0.25f,
                  now_ms,
                  res.state);

    return res;
}

std::string framing_state_to_json(const FramingState& st) {
    std::ostringstream os;
    os << std::fixed << std::setprecision(4);
    os << "{"
       << "\"camera_enabled\":" << (st.camera_enabled ? "true" : "false") << ","
       << "\"auto_frame\":" << (st.auto_frame ? "true" : "false") << ","
       << "\"tracking\":" << (st.tracking ? "true" : "false") << ","
       << "\"holding\":" << (st.holding ? "true" : "false") << ","
       << "\"zoom\":" << st.zoom << ","
       << "\"crop\":{"
       << "\"x\":" << st.x << ","
       << "\"y\":" << st.y << ","
       << "\"w\":" << st.w << ","
       << "\"h\":" << st.h
       << "},"
       << "\"face\":";
    write_box_json(os, st.face);
    os << ",\"face_rel\":";
    write_box_json(os, st.face_rel);
    os << ",\"motion\":{"
       << "\"vx\":" << st.motion_vx << ","
       << "\"vy\":" << st.motion_vy << ","
       << "\"energy\":" << st.motion_energy
       << "}";
    os << ",\"ts\":" << st.timestamp_ms << ","
       << "\"seq\":" << st.seq
       << "}";
    return os.str();
}

bool parse_aspect_ratio(const std::string& spec, float& out_aspect, std::string& err) {
    const std::string s = trim_lower(spec);
    if (s.empty() || s == "auto" || s == "source") {
        out_aspect = 0.0f;
        return true;
    }
    const size_t sep = s.find_first_of(":/");
    try {
        if (sep != std::string::npos) {
            const float w = std::stof(s.substr(0, sep));
            const float h = std::stof(s.substr(sep + 1));
            if (!(w > 0.0f && h > 0.0f)) {
                err = "Invalid aspect ratio '" + spec + "' (width and height must be > 0)";
                return false;
            }
            const float ar = w / h;
            if (ar < 0.2f || ar > 5.0f) {
                err = "Aspect ratio out of supported range [0.2, 5.0]: " + spec;
                return false;
            }
            out_aspect = ar;
            return true;
        }
        const float ar = std::stof(s);
        if (!(ar >= 0.2f && ar <= 5.0f)) {
            err = "Aspect ratio out of supported range [0.2, 5.0]: " + spec;
            return false;
        }
        out_aspect = ar;
        return true;
    } catch (...) {
        err = "Invalid aspect ratio '" + spec + "' (expected e.g. auto, 16:9, 4:3, 1:1, 9:16)";
        return false;
    }
}

bool parse_frame_size(const std::string& spec, int& out_w, int& out_h, std::string& err) {
    const std::string s = trim_lower(spec);
    if (s.empty() || s == "auto") {
        out_w = 0;
        out_h = 0;
        return true;
    }
    const size_t sep = s.find('x');
    if (sep == std::string::npos) {
        err = "Invalid frame size '" + spec + "' (expected WxH, e.g. 1280x720 or 720x720)";
        return false;
    }
    try {
        const int w = std::stoi(s.substr(0, sep));
        const int h = std::stoi(s.substr(sep + 1));
        if (w < 64 || w > 3840 || h < 64 || h > 2160) {
            err = "Frame size out of range [64..3840]x[64..2160]: " + spec;
            return false;
        }
        out_w = w;
        out_h = h;
        return true;
    } catch (...) {
        err = "Invalid frame size '" + spec + "' (expected WxH, e.g. 1280x720)";
        return false;
    }
}

void compute_output_dimensions(int src_w, int src_h, float target_aspect,
                               int req_w, int req_h, int& out_w, int& out_h) {
    src_w = std::max(64, src_w);
    src_h = std::max(64, src_h);
    if (req_w > 0 && req_h > 0) {
        out_w = std::clamp(req_w, 64, 3840);
        out_h = std::clamp(req_h, 64, 2160);
    } else {
        float max_w = static_cast<float>(src_w);
        float max_h = static_cast<float>(src_h);
        compute_max_crop(src_w, src_h, target_aspect, max_w, max_h);
        out_w = std::clamp(static_cast<int>(std::lround(max_w)), 64, 3840);
        out_h = std::clamp(static_cast<int>(std::lround(max_h)), 64, 2160);
    }
    out_w = std::max(64, out_w & ~1);
    out_h = std::max(64, out_h & ~1);
}

void crop_and_resize_rgb(const uint8_t* src_rgb, int src_w, int src_h,
                         const CropRect& crop,
                         uint8_t* dst_rgb, int dst_w, int dst_h) {
    if (!src_rgb || !dst_rgb || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return;
    }

    if (dst_w == src_w && dst_h == src_h &&
        std::abs(crop.x) < 1e-3f && std::abs(crop.y) < 1e-3f &&
        std::abs(crop.w - static_cast<float>(src_w)) < 1e-3f &&
        std::abs(crop.h - static_cast<float>(src_h)) < 1e-3f) {
        std::memcpy(dst_rgb, src_rgb, static_cast<size_t>(src_w) * static_cast<size_t>(src_h) * 3);
        return;
    }

    const float cw = std::clamp(crop.w, 1.0f, static_cast<float>(src_w));
    const float ch = std::clamp(crop.h, 1.0f, static_cast<float>(src_h));
    const float cx = std::clamp(crop.x, 0.0f, std::max(0.0f, static_cast<float>(src_w) - cw));
    const float cy = std::clamp(crop.y, 0.0f, std::max(0.0f, static_cast<float>(src_h) - ch));

    const float scale_x = cw / static_cast<float>(dst_w);
    const float scale_y = ch / static_cast<float>(dst_h);
    const float max_sx = static_cast<float>(src_w - 1);
    const float max_sy = static_cast<float>(src_h - 1);

    std::vector<int> x0_lut(static_cast<size_t>(dst_w));
    std::vector<int> x1_lut(static_cast<size_t>(dst_w));
    std::vector<int> fx_lut(static_cast<size_t>(dst_w));
    for (int ox = 0; ox < dst_w; ++ox) {
        const float sx = std::clamp(cx + (static_cast<float>(ox) + 0.5f) * scale_x - 0.5f, 0.0f, max_sx);
        const int x0 = static_cast<int>(sx);
        const int x1 = std::min(x0 + 1, src_w - 1);
        const int fx = std::clamp(static_cast<int>((sx - static_cast<float>(x0)) * 256.0f + 0.5f), 0, 256);
        x0_lut[ox] = x0 * 3;
        x1_lut[ox] = x1 * 3;
        fx_lut[ox] = fx;
    }

    const size_t src_stride = static_cast<size_t>(src_w) * 3;
    const size_t dst_stride = static_cast<size_t>(dst_w) * 3;

    for (int oy = 0; oy < dst_h; ++oy) {
        const float sy = std::clamp(cy + (static_cast<float>(oy) + 0.5f) * scale_y - 0.5f, 0.0f, max_sy);
        const int y0 = static_cast<int>(sy);
        const int y1 = std::min(y0 + 1, src_h - 1);
        const int fy = std::clamp(static_cast<int>((sy - static_cast<float>(y0)) * 256.0f + 0.5f), 0, 256);
        const int ify = 256 - fy;

        const uint8_t* row0 = src_rgb + static_cast<size_t>(y0) * src_stride;
        const uint8_t* row1 = src_rgb + static_cast<size_t>(y1) * src_stride;
        uint8_t* dst = dst_rgb + static_cast<size_t>(oy) * dst_stride;

        for (int ox = 0; ox < dst_w; ++ox) {
            const int o0 = x0_lut[ox];
            const int o1 = x1_lut[ox];
            const int fx = fx_lut[ox];
            const int ifx = 256 - fx;

            const int w00 = ifx * ify;
            const int w10 = fx * ify;
            const int w01 = ifx * fy;
            const int w11 = fx * fy;

            const uint8_t* p00 = row0 + o0;
            const uint8_t* p10 = row0 + o1;
            const uint8_t* p01 = row1 + o0;
            const uint8_t* p11 = row1 + o1;

            dst[0] = static_cast<uint8_t>((p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 32768) >> 16);
            dst[1] = static_cast<uint8_t>((p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 32768) >> 16);
            dst[2] = static_cast<uint8_t>((p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 32768) >> 16);
            dst += 3;
        }
    }
}

} // namespace ofe
