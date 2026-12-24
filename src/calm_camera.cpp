// SPDX-License-Identifier: GPL-3.0-or-later
//
// Calm Camera: a modern third-person camera for Ratchet & Clank (NTSC-U), made against motion
// sickness. One piece of code owns the whole camera, so nothing pulls against anything else:
//   - the right stick alone turns it, and it stops without swinging back;
//   - it follows a point that ignores small steps (wrench swings) and eases after larger ones;
//   - it keeps its height through jumps;
//   - it sits further back and comes nearer only when a wall is in the way.
//
// The game's own follow camera keeps running underneath, turned to the same heading (the strafe
// reads it), and gets the picture back in first person, scenes, vehicles and on magnetic ground.
//
// Addresses and offsets are those of OpenRAC's Keyboard and mouse, Modern Controls and Lock-strafe
// sources (GPL-3.0-or-later).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "openrac/games/rac1.hpp"
#include "openrac/mod.hpp"

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kTick = 1.f / 60.f;
constexpr float kDegree = kPi / 180.f;

// The game's addresses (NTSC-U) and structure offsets.
constexpr std::uint32_t kHero = 0x0013F350u, kCameras = 0x00166C80u, kLevelMode = 0x0015F5C4u;
constexpr std::uint32_t kInvertX = 0x0015EDE0u, kInvertY = 0x0015EDDCu;
constexpr std::uint32_t kCurrent = 0x180u, kCameraData = 0x70u, kCameraId = 0x86u;
constexpr std::uint32_t kEye = 0x00u, kOrbit = 0x130u, kOrbitSmooth = 0x140u, kLocks = 0x1B8u;
constexpr std::uint32_t kHeroPos = 0x80u, kHeroState = 0x2084u;
constexpr std::uint32_t kHeroVehicle = 0x20A4u, kHeroFrame = 0x20B3u;

constexpr float kOwnDistance = 4.64f;   // the game's
constexpr float kPivotHeight = 1.7f;    // the point looked at, above his feet
constexpr float kFirstPitch = 12 * kDegree, kMinPitch = -20 * kDegree, kMaxPitch = 65 * kDegree;
constexpr float kDeadzone = 0.12f;
constexpr float kMargin = 0.3f;         // kept between the camera and a wall
constexpr float kNarrow = 0.35f, kWide = 1.1f;  // the circles Ratchet moves freely in
constexpr int kBlend = 18;              // ticks between the game's camera and this one

struct V {
    float x = 0, y = 0, z = 0;
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float length(V a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
V cross(V a, V b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float wrap(float a) { return std::remainder(a, 2 * kPi); }
bool finite(V a) { return std::isfinite(a.x + a.y + a.z); }

// A critically damped spring: reaches its target without passing it.
struct Spring {
    float at = 0, speed = 0;
    void snap(float to) { at = to, speed = 0; }
    void follow(float to, float time) {
        if (time < 0.02f) {
            snap(to);
            return;
        }
        const float w = 2.f / time, d = at - to, e = std::exp(-w * kTick);
        const float t = (speed + w * d) * kTick;
        speed = (speed - w * t) * e;
        at = to + (d + t) * e;
    }
};

struct State {
    openrac::Mod* mod = nullptr;
    // Settings.
    bool enabled = true, steady_jumps = true;
    float distance = 6.5f, turn_speed = 0, tilt_speed = 0, steadiness = 1;
    // The right stick, -1..1, after the dead zone and the curve.
    float stick_x = 0, stick_y = 0;
    // The camera.
    bool on = false;
    std::uint32_t tick = 0, last = 0;
    float yaw = 0, pitch = kFirstPitch, yaw_rate = 0, pitch_rate = 0;
    Spring x, y, z;
    V hero, anchor;        // where he was; the point the springs go to
    float boom = 6.5f;     // the distance now
    float circle = kNarrow; // how far he may stray before the camera follows
    int blend = 0;         // ticks left of the blend from the game's camera
};
std::unique_ptr<State> g;

bool valid(std::uint32_t p) { return p >= 0x10000u && p < 0x02000000u - 0x3000u && p % 4 == 0; }
template <class T>
T read(std::uint32_t p) { return g->mod->memory().read<T>(p); }
template <class T>
void write(std::uint32_t p, T v) { g->mod->memory().write<T>(p, v); }

std::uint32_t current_camera() {
    const auto block = g->mod->relocate_level(0, kCameras);
    const auto camera = valid(block) ? read<std::uint32_t>(block + kCurrent) : 0;
    return valid(camera) ? camera : 0;
}

// Whether Ratchet is played on foot, upright, under the camera behind him.
bool in_play() {
    if (!g->enabled || g->mod->loaded_level() < 0
        || g->mod->play_status().phase != OPENRAC_PLAY_PLAYING) {
        return false;
    }
    const auto camera = current_camera();
    return camera != 0 && read<std::int16_t>(camera + kCameraId) == 0
           && read<std::uint8_t>(g->mod->relocate(kHero) + kHeroVehicle) == 0
           && read<std::uint8_t>(g->mod->relocate(kHero) + kHeroFrame) == 0;
}

bool airborne(std::int32_t state) {
    // Jump, running jump, flip, double jump and glide, jump attack.
    return state == 7 || state == 9 || state == 11 || state == 14 || state == 20;
}

void let_go() {
    if (g->on) {
        g->mod->camera_release();
        g->mod->camera_visibility_bypass(false);
        g->on = false;
    }
}

V looking(float yaw, float pitch) {
    return {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), -std::sin(pitch)};
}

// How far along from..to is clear, 0 to 1. Only the level's walls count: crates and enemies
// passing by would make the camera pump.
float clear(V from, V to) {
    openrac_line_hit hit{};
    const float a[3] = {from.x, from.y, from.z}, b[3] = {to.x, to.y, to.z};
    if (!g->mod->collision_line(a, b, hit, OPENRAC_LINE_LEVEL) || !hit.hit) {
        return 1;
    }
    const float all = length(to - from);
    const V at{hit.point[0], hit.point[1], hit.point[2]};
    return all > 0.01f ? std::clamp(length(at - from) / all, 0.f, 1.f) : 1;
}

// The game's own view, if it is of now: right after a scene the last one is still the scene's.
bool own_view(std::uint32_t data, V& eye, V& forward) {
    openrac_camera view{};
    if (!g->mod->camera_view(view)) {
        return false;
    }
    eye = {view.eye[0], view.eye[1], view.eye[2]};
    forward = {view.forward[0], view.forward[1], view.forward[2]};
    const V now{read<float>(data + kEye), read<float>(data + kEye + 4), read<float>(data + kEye + 8)};
    return length(eye - now) < 1.5f;
}

void start(std::uint32_t data, V hero) {
    g->yaw = std::atan2(-read<float>(data + kOrbit + 4), -read<float>(data + kOrbit));
    g->yaw_rate = g->pitch_rate = 0;
    g->anchor = g->hero = hero;
    g->x.snap(hero.x), g->y.snap(hero.y), g->z.snap(hero.z);
    g->boom = g->distance;
    V eye, forward;
    g->blend = own_view(data, eye, forward) ? kBlend : 0;
}

// The point the camera follows, from where Ratchet is.
void follow(V hero, std::int32_t state) {
    // Placed elsewhere (a respawn, a teleport): go there at once.
    if (length(hero - g->hero) > 3.f) {
        g->anchor = hero;
        g->x.snap(hero.x), g->y.snap(hero.y), g->z.snap(hero.z);
    }
    g->hero = hero;

    // Sideways: he moves freely in a small circle, wider while he swings the wrench.
    // The wide circle is kept until he runs, so that nothing slides back after an attack.
    if (state == 19 || state == 20) {
        g->circle = kWide;
    } else if (state == 2 || state == 0x73) {
        g->circle += (kNarrow - g->circle) * 0.04f;
    }
    const float radius = g->circle * g->steadiness;
    const float dx = hero.x - g->anchor.x, dy = hero.y - g->anchor.y, d = std::hypot(dx, dy);
    if (d > radius) {
        g->anchor.x += dx * (d - radius) / d;
        g->anchor.y += dy * (d - radius) / d;
    }

    // Up: the height is kept through a jump, unless he goes well above it or falls below it.
    constexpr float kHighest = 2.4f;
    float time = 0.30f;
    if (g->steady_jumps && airborne(state)) {
        if (hero.z < g->anchor.z) {
            time = 0.14f;
            g->anchor.z = hero.z;
        } else {
            g->anchor.z = std::max(g->anchor.z, hero.z - kHighest);
        }
    } else {
        g->anchor.z = hero.z;
        // A long drop has to be kept up with; a step or a landing is eased.
        if (g->z.at - hero.z > 1.5f) {
            time = 0.14f;
        }
    }
    const float soft = 0.16f * g->steadiness;
    g->x.follow(g->anchor.x, soft), g->y.follow(g->anchor.y, soft), g->z.follow(g->anchor.z, time);
}

void turn(std::uint32_t data) {
    // The speed eases up and down but never past zero: no swing back on release.
    auto ease = [](float& rate, float wanted) {
        rate += (wanted - rate) * (std::fabs(wanted) < std::fabs(rate) ? 0.45f : 0.30f);
        if (std::fabs(rate) < 1e-4f) {
            rate = 0;
        }
    };
    const float sx = read<std::uint8_t>(g->mod->relocate(kInvertX)) != 0 ? -1.f : 1.f;
    const float sy = read<std::uint8_t>(g->mod->relocate(kInvertY)) != 0 ? -1.f : 1.f;
    ease(g->yaw_rate, -g->stick_x * g->turn_speed * sx);
    ease(g->pitch_rate, g->stick_y * g->tilt_speed * sy);

    // Where the level itself turns the camera (a camera volume), follow it.
    if (read<std::int32_t>(data + kLocks) & 1) {
        const float ox = read<float>(data + kOrbit), oy = read<float>(data + kOrbit + 4);
        if (std::hypot(ox, oy) > 0.1f) {
            g->yaw = wrap(g->yaw + wrap(std::atan2(-oy, -ox) - g->yaw) * 0.08f);
        }
        g->yaw_rate = 0;
    }
    g->yaw = wrap(g->yaw + g->yaw_rate * kTick);
    g->pitch = std::clamp(g->pitch + g->pitch_rate * kTick, kMinPitch, kMaxPitch);
}

// The distance the walls leave, taken at once when they close in and given back slowly.
void reach(V pivot, V back) {
    const V left{-std::sin(g->yaw), std::cos(g->yaw), 0};
    const V end = pivot + back * (g->distance + kMargin);
    const float all = g->distance + kMargin;
    const float middle = clear(pivot, end) * all - kMargin;
    float room = middle;
    for (const V side : {left * 0.35f, left * -0.35f, V{0, 0, 0.3f}, V{0, 0, -0.3f}}) {
        // Only where the side ray can start: beside a wall it would begin inside it.
        if (clear(pivot, pivot + side) == 1) {
            room = std::min(room, clear(pivot + side, end + side) * all - kMargin);
        }
    }
    // Feelers to both sides: near a wall the camera starts coming in before it gets there.
    for (const float turn : {0.18f, -0.18f}) {
        const float c = std::cos(turn), n = std::sin(turn);
        const V side{back.x * c - back.y * n, back.x * n + back.y * c, back.z};
        const float free = clear(pivot, pivot + side * all) * all - kMargin;
        room = std::min(room, free + (g->distance - free) * 0.4f);
    }
    room = std::clamp(room, 0.6f, g->distance);
    g->boom += (room - g->boom) * (room < g->boom ? 0.35f : 0.05f);
    g->boom = std::min(g->boom, std::max(middle, 0.6f));
}

// The game's own camera underneath, on the same heading, so that what reads it agrees.
void turn_own_camera(std::uint32_t data, V hero) {
    if (read<std::int32_t>(data + kLocks) & 1) {
        return;
    }
    const float cx = -std::cos(g->yaw), cy = -std::sin(g->yaw);
    for (const auto at : {kOrbit, kOrbitSmooth}) {
        const float size = std::hypot(read<float>(data + at), read<float>(data + at + 4));
        if (std::isfinite(size) && size > 0.1f) {
            write<float>(data + at, cx * size), write<float>(data + at + 4, cy * size);
            write<float>(data + kEye, hero.x + cx * size);
            write<float>(data + kEye + 4, hero.y + cy * size);
        }
    }
}

void show(std::uint32_t data, V eye, V forward) {
    if (g->blend > 0) {
        V own_eye, own_forward;
        if (own_view(data, own_eye, own_forward)) {
            const float t = 1 - static_cast<float>(g->blend) / kBlend, k = t * t * (3 - 2 * t);
            eye = own_eye * (1 - k) + eye * k;
            forward = own_forward * (1 - k) + forward * k;
        }
        --g->blend;
    }
    const float size = length(forward);
    if (!finite(eye) || !(size > 0.01f)) {
        let_go();
        return;
    }
    forward = forward * (1 / size);
    V left{-forward.y, forward.x, 0};
    left = left * (1 / std::max(length(left), 1e-4f));
    const V up = cross(forward, left);
    openrac_camera c{};
    c.eye[0] = eye.x, c.eye[1] = eye.y, c.eye[2] = eye.z;
    c.forward[0] = forward.x, c.forward[1] = forward.y, c.forward[2] = forward.z;
    c.left[0] = left.x, c.left[1] = left.y, c.left[2] = left.z;
    c.up[0] = up.x, c.up[1] = up.y, c.up[2] = up.z;
    const bool shown = g->mod->camera_set(c);
#ifdef CALM_CAMERA_TRACE  // for the test runs only
    const auto h = g->mod->relocate(kHero);
    char line[300];
    std::snprintf(line, sizeof line, "V h=%.3f,%.3f,%.3f e=%.3f,%.3f,%.3f f=%.5f,%.5f,%.5f st=%d ok=%d",
                  read<float>(h + 0x80), read<float>(h + 0x84), read<float>(h + 0x88), eye.x, eye.y, eye.z,
                  forward.x, forward.y, forward.z, read<std::int32_t>(h + kHeroState), shown);
    g->mod->info(line);
#endif
    if (shown) {
        if (!g->on) {
            g->mod->camera_visibility_bypass(true);
        }
        g->on = true;
    }
}

void update(std::uint32_t camera) {
    const auto data = valid(camera) ? read<std::uint32_t>(camera + kCameraData) : 0;
    const V hero{read<float>(g->mod->relocate(kHero) + kHeroPos), read<float>(g->mod->relocate(kHero) + kHeroPos + 4),
                 read<float>(g->mod->relocate(kHero) + kHeroPos + 8)};
    if (!valid(data) || !finite(hero) || camera != current_camera() || !in_play()) {
        let_go();
        return;
    }
    // One run a tick; after a gap (a scene, first person) start again from the game's view.
    if (g->on && g->last == g->tick) {
        return;
    }
    if (!g->on || g->tick - g->last > 2) {
        start(data, hero);
    }
    g->last = g->tick;

    turn(data);
    follow(hero, read<std::int32_t>(g->mod->relocate(kHero) + kHeroState));
    const V forward = looking(g->yaw, g->pitch);
    V pivot{g->x.at, g->y.at, g->z.at + kPivotHeight};
    // The followed point trails him: never through a wall.
    const V head = hero + V{0, 0, kPivotHeight};
    const float open = clear(head, pivot);
    if (open < 1) {
        pivot = head + (pivot - head) * (open * 0.8f);
    }
    reach(pivot, forward * -1.f);
    turn_own_camera(data, hero);
    show(data, pivot - forward * g->boom, forward);
}

void pad(int port, std::uint8_t* report, int size) {
    if (port != 0 || report == nullptr || size < 6) {
        return;
    }
    g->stick_x = g->stick_y = 0;
    // Triangle held is the weapon ring, which reads the sticks itself.
    if (!g->on || !in_play() || (report[1] & 0x10) == 0
        || read<std::int32_t>(g->mod->relocate_level(0, kLevelMode)) != 0) {
        return;
    }
    const float x = (report[2] - 128) / 127.f, y = (report[3] - 128) / 127.f;
    const float push = std::min(std::hypot(x, y), 1.f);
    if (push > kDeadzone) {
        // A gentle start for small corrections, the whole speed at the rim.
        const float strength = std::pow((push - kDeadzone) / (1 - kDeadzone), 1.5f);
        g->stick_x = x / std::hypot(x, y) * strength;
        g->stick_y = y / std::hypot(x, y) * strength;
    }
    report[2] = report[3] = 128;  // the game's own camera gets no stick
}

void settings() {
    auto whole = [](const char* key, int low, int high) {
        return static_cast<float>(
            std::clamp<std::int64_t>(g->mod->setting<std::int64_t>(key), low, high));
    };
    g->enabled = g->mod->setting<bool>("enabled");
    g->steady_jumps = g->mod->setting<bool>("steady_jumps");
    g->distance = kOwnDistance * whole("distance", 100, 200) / 100;
    g->turn_speed = whole("turn_speed", 40, 360) * kDegree;
    g->tilt_speed = whole("tilt_speed", 30, 240) * kDegree;
    g->steadiness = whole("steadiness", 0, 200) / 100;
}

void load(openrac::Mod& mod) {
    if (mod.game() != "rac1" || mod.version() != "ntsc") {
        throw openrac::Error("Calm Camera needs the NTSC-U Ratchet & Clank");
    }
    g = std::make_unique<State>();
    g->mod = &mod;
    if (!mod.has_camera() || !mod.has_collision_line()) {
        throw openrac::Error("Calm Camera needs a newer OpenRAC");
    }
    settings();
    mod.on_settings([] { settings(); });
    mod.on_pad(pad);
    mod.on_frame([] {
        ++g->tick;
        if (g->on && !in_play()) {
            let_go();
        }
    });
    mod.hook<openrac::rac1::FollowCamera_ApplyOverrides>([](auto original, std::uint32_t camera) {
        original(camera);
        update(camera);
    });
    mod.info("Calm Camera: ready");
}

}  // namespace

OPENRAC_MOD_CPP("calm-camera", "0.2.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() {
    if (g) {
        let_go();
        g.reset();
    }
}
