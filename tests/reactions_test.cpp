#include "features/gesture_reactions.hpp"
#include "server/obs_server.hpp"

#include <arpa/inet.h>
#include <cstdlib>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n"; \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

namespace {

using namespace ofe;

// Helper to construct a realistic synthetic hand centered at (cx, cy) with palm size ~100px.
HandLandmarks make_base_hand(float cx, float cy) {
    HandLandmarks h{};
    h.palm_score = 0.95f;
    h.landmark_score = 0.95f;
    h.cx = cx;
    h.cy = cy;
    h.size = 180.0f;
    h.points[0] = {cx, cy + 50.0f, 0.0f}; // wrist
    // MCPs
    h.points[5] = {cx - 28.0f, cy - 45.0f, 0.0f};
    h.points[9] = {cx - 6.0f, cy - 50.0f, 0.0f};
    h.points[13] = {cx + 16.0f, cy - 45.0f, 0.0f};
    h.points[17] = {cx + 36.0f, cy - 34.0f, 0.0f};
    // Default curled fingers
    for (int f = 0; f < 4; ++f) {
        const int mcp = 5 + f * 4;
        const float mx = h.points[mcp].x;
        const float my = h.points[mcp].y;
        h.points[mcp + 1] = {mx, my - 18.0f, 0.0f};
        h.points[mcp + 2] = {mx, my + 5.0f, 0.0f};
        h.points[mcp + 3] = {mx, my + 24.0f, 0.0f};
    }
    // Neutral thumb
    h.points[1] = {cx - 26.0f, cy + 28.0f, 0.0f};
    h.points[2] = {cx - 42.0f, cy + 4.0f, 0.0f};
    h.points[3] = {cx - 48.0f, cy - 12.0f, 0.0f};
    h.points[4] = {cx - 40.0f, cy - 16.0f, 0.0f};
    return h;
}

void extend_finger(HandLandmarks& h, int mcp, float tip_dx, float len = 95.0f) {
    const float mx = h.points[mcp].x;
    const float my = h.points[mcp].y;
    h.points[mcp + 1] = {mx + tip_dx * 0.35f, my - len * 0.38f, 0.0f};
    h.points[mcp + 2] = {mx + tip_dx * 0.70f, my - len * 0.72f, 0.0f};
    h.points[mcp + 3] = {mx + tip_dx, my - len, 0.0f};
}

HandLandmarks make_thumbs_up(float cx, float cy) {
    HandLandmarks h = make_base_hand(cx, cy);
    // Thumb pointing straight UP above knuckles
    h.points[1] = {cx - 18.0f, cy + 12.0f, 0.0f};
    h.points[2] = {cx - 22.0f, cy - 22.0f, 0.0f};
    h.points[3] = {cx - 24.0f, cy - 62.0f, 0.0f};
    h.points[4] = {cx - 24.0f, cy - 102.0f, 0.0f};
    return h;
}

HandLandmarks make_thumbs_down(float cx, float cy) {
    HandLandmarks h = make_base_hand(cx, cy);
    // Invert palm horizontally so knuckles are above thumb pointing DOWN
    h.points[0] = {cx, cy - 50.0f, 0.0f};
    h.points[5] = {cx - 28.0f, cy + 10.0f, 0.0f};
    h.points[9] = {cx - 6.0f, cy + 12.0f, 0.0f};
    h.points[13] = {cx + 16.0f, cy + 10.0f, 0.0f};
    h.points[17] = {cx + 36.0f, cy + 6.0f, 0.0f};
    for (int f = 0; f < 4; ++f) {
        const int mcp = 5 + f * 4;
        const float mx = h.points[mcp].x;
        const float my = h.points[mcp].y;
        h.points[mcp + 1] = {mx, my + 10.0f, 0.0f};
        h.points[mcp + 2] = {mx, my - 4.0f, 0.0f};
        h.points[mcp + 3] = {mx, my - 12.0f, 0.0f};
    }
    h.points[1] = {cx - 18.0f, cy - 10.0f, 0.0f};
    h.points[2] = {cx - 22.0f, cy + 18.0f, 0.0f};
    h.points[3] = {cx - 24.0f, cy + 56.0f, 0.0f};
    h.points[4] = {cx - 24.0f, cy + 98.0f, 0.0f};
    return h;
}

HandLandmarks make_peace(float cx, float cy) {
    HandLandmarks h = make_base_hand(cx, cy);
    extend_finger(h, 5, -24.0f, 98.0f); // index angled left
    extend_finger(h, 9, +24.0f, 102.0f); // middle angled right
    return h;
}

HandLandmarks make_rock_on(float cx, float cy) {
    HandLandmarks h = make_base_hand(cx, cy);
    extend_finger(h, 5, -10.0f, 96.0f); // index up
    extend_finger(h, 17, +14.0f, 84.0f); // pinky up
    return h;
}

std::pair<HandLandmarks, HandLandmarks> make_two_hand_heart(float cx, float cy) {
    HandLandmarks left = make_base_hand(cx - 85.0f, cy + 10.0f);
    HandLandmarks right = make_base_hand(cx + 85.0f, cy + 10.0f);
    // Curved index arches meeting at top center (cx, cy - 50)
    left.points[6] = {cx - 42.0f, cy - 68.0f, 0.0f};
    left.points[8] = {cx - 6.0f, cy - 48.0f, 0.0f};
    right.points[6] = {cx + 42.0f, cy - 68.0f, 0.0f};
    right.points[8] = {cx + 6.0f, cy - 48.0f, 0.0f};
    // Thumbs meeting at bottom point (cx, cy + 28)
    left.points[4] = {cx - 5.0f, cy + 28.0f, 0.0f};
    right.points[4] = {cx + 5.0f, cy + 28.0f, 0.0f};
    return {left, right};
}

std::string http_request(int port, const std::string& method, const std::string& path) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    timeval tv{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    const std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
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

} // namespace

int main() {
    // 1. Single-hand pose classification
    const auto tu1 = make_thumbs_up(350.0f, 360.0f);
    const auto tu2 = make_thumbs_up(850.0f, 360.0f);
    const auto td1 = make_thumbs_down(350.0f, 360.0f);
    const auto td2 = make_thumbs_down(850.0f, 360.0f);
    const auto pc1 = make_peace(350.0f, 360.0f);
    const auto pc2 = make_peace(850.0f, 360.0f);
    const auto rk1 = make_rock_on(350.0f, 360.0f);
    const auto rk2 = make_rock_on(850.0f, 360.0f);
    const auto [hl, hr] = make_two_hand_heart(640.0f, 360.0f);

    CHECK(classify_hand_pose(tu1) == HandPose::ThumbsUp);
    CHECK(classify_hand_pose(td1) == HandPose::ThumbsDown);
    CHECK(classify_hand_pose(pc1) == HandPose::Peace);
    CHECK(classify_hand_pose(rk1) == HandPose::RockOn);
    CHECK(is_two_hand_heart(hl, hr));

    // 2. All 8 Apple Reaction candidates
    CHECK(detect_reaction_candidate({tu1}) == ReactionKind::ThumbsUp);
    CHECK(detect_reaction_candidate({td1}) == ReactionKind::ThumbsDown);
    CHECK(detect_reaction_candidate({tu1, tu2}) == ReactionKind::Fireworks);
    CHECK(detect_reaction_candidate({td1, td2}) == ReactionKind::Rain);
    CHECK(detect_reaction_candidate({pc1}) == ReactionKind::Balloons);
    CHECK(detect_reaction_candidate({pc1, pc2}) == ReactionKind::Confetti);
    CHECK(detect_reaction_candidate({hl, hr}) == ReactionKind::Hearts);
    CHECK(detect_reaction_candidate({rk1, rk2}) == ReactionKind::Lasers);

    // 3. Hold-to-trigger debounce + seamless 1-hand -> 2-hand promotion
    ReactionConfig rcfg;
    rcfg.hold_ms = 600;
    rcfg.cooldown_ms = 2000;
    rcfg.duration_ms = 3000;
    ReactionTrigger trig(rcfg);

    // Raise 1 thumb at t=1000 -> starts holding ThumbsUp (not fired yet)
    auto s1 = trig.update({tu1}, 1280, 720, 1000);
    CHECK(!s1.active && s1.candidate_id == "thumbs_up");

    // 200ms later, 2nd thumb joins -> promotes smoothly to Fireworks without firing ThumbsUp!
    auto s2 = trig.update({tu1, tu2}, 1280, 720, 1200);
    CHECK(!s2.active && s2.candidate_id == "fireworks" && s2.hold_progress > 0.25f);

    // Brief 1-hand flicker (fireworks -> thumbs_up -> fireworks) does NOT reset the hold timer
    auto s2b = trig.update({tu1}, 1280, 720, 1350);
    CHECK(!s2b.active && s2b.candidate_id == "fireworks");

    // At t=1650 (held >= 600ms) -> fires Fireworks!
    auto s3 = trig.update({tu1, tu2}, 1280, 720, 1650);
    CHECK(s3.active && s3.reaction == ReactionKind::Fireworks && s3.trigger_id == 1);

    // Continuing to hold or flickering 1->2 hands MUST NOT re-trigger while wait_release is active
    CHECK(trig.update({tu1}, 1280, 720, 3900).trigger_id == 1);
    CHECK(trig.update({tu1, tu2}, 1280, 720, 4200).trigger_id == 1);

    // Must release continuously for >= release_ms (500ms) to re-arm
    trig.update({}, 1280, 720, 4500);
    trig.update({}, 1280, 720, 5100);
    trig.update({pc1}, 1280, 720, 5200);
    auto s5 = trig.update({pc1}, 1280, 720, 5850);
    CHECK(s5.active && s5.reaction == ReactionKind::Balloons && s5.trigger_id == 2);

    // 4. HTTP /reactions page & /api/reactions/trigger endpoint
    ObsServer server;
    ServerConfig scfg;
    scfg.reactions_enabled = true;
    std::string err;
    int port = 18890;
    for (int i = 0; i < 15; ++i) {
        scfg.port = port + i;
        if (server.start(scfg, err)) {
            port = scfg.port;
            break;
        }
    }

    const std::string page = http_request(port, "GET", "/reactions");
    CHECK(page.find("200 OK") != std::string::npos);
    CHECK(page.find("OBS Gesture Reactions") != std::string::npos);
    CHECK(page.find("/api/reactions/events") != std::string::npos);

    const std::string trig_resp = http_request(port, "POST", "/api/reactions/trigger?name=hearts");
    CHECK(trig_resp.find("200 OK") != std::string::npos);
    CHECK(server.take_manual_reaction_request() == ReactionKind::Hearts);

    const std::string bad_resp = http_request(port, "POST", "/api/reactions/trigger?name=invalid");
    CHECK(bad_resp.find("400 Bad Request") != std::string::npos);

    server.stop();
    std::cout << "All 8 Apple hand gesture reaction & server tests passed!\n";
    return 0;
}
