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
#include <utility>

#include "calm_camera_service.h"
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
constexpr std::uint32_t kHeroBody = 0x2080u, kHeroItems = 0x1090u;  // his moby, his items' mobys
constexpr std::uint32_t kMobyState = 0x20u, kMobyAlpha = 0x23u;
constexpr std::uint8_t kSolid = 0x80;

constexpr float kOwnDistance = 4.64f;   // the game's
constexpr float kPivotHeight = 1.7f;    // the point looked at, above his feet
constexpr float kFirstPitch = 12 * kDegree, kMinPitch = -20 * kDegree, kMaxPitch = 65 * kDegree;
constexpr float kAimPitch = -50 * kDegree;  // how far up over the shoulder
constexpr float kDeadzone = 0.12f;
constexpr float kMargin = 0.3f;         // kept between the camera and a wall
constexpr float kNearest = 0.35f;       // never nearer to the point looked at
constexpr float kTight = 3.2f;          // less room than this: try from higher up
constexpr float kMaxAim = 40 * kDegree; // how far it looks down after him
constexpr int kHold = 25;               // ticks a way out has to stay free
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
    bool on = false, frozen = false;
    std::uint32_t tick = 0, last = 0;
    float yaw = 0, pitch = kFirstPitch, yaw_rate = 0, pitch_rate = 0;
    Spring x, y, z;
    V hero, anchor;        // where he was; the point the springs go to
    float boom = 6.5f;     // the distance now
    float zoom = 0;        // its speed, a proportion a tick
    int hold = 0;          // ticks before it may grow again
    Spring lift;           // extra tilt for want of room
    bool buried = false;   // the camera went through a wall or the ground
    V eye;                 // where it was
    bool falling = false, watching = false;  // he falls; the camera stays up and watches
    float z_before = 0;    // the followed height a tick ago
    Spring aim;            // looking down after him in a long fall
    float slack = 1;       // how much of the followed point's lag the walls allow
    std::uint8_t alpha = kSolid;  // Ratchet's, as this mod left it
    float circle = kNarrow; // how far he may stray before the camera follows
    // Over the shoulder, for a mod that asks (calm_camera_service.h).
    float side = 0, up = 0, close = 6.5f, aim_speed = 1;
    bool plain = false;    // the stick goes the plain way then, whatever the game's options
    int asked = 0;         // ticks the last request still counts
    Spring over;           // how far there, 0 to 1
    Spring beside;         // to his right now, as the walls allow
    float reach = 6.5f;    // the distance wanted now
    V seen_eye, seen_forward;  // the view shown last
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

void fade(float distance);

void let_go() {
    if (g->on) {
        fade(1e3f);
        g->mod->camera_release();
        g->mod->camera_visibility_bypass(false);
        g->on = false;
        // The pause menu or the weapon wheel freezes the game: afterwards carry on as it was.
        g->frozen = g->enabled && g->mod->loaded_level() >= 0
                    && g->mod->play_status().phase == OPENRAC_PLAY_MENU;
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
    g->over.snap(0), g->beside.snap(0);
    g->boom = g->reach = g->distance;
    g->zoom = 0, g->hold = 0, g->slack = 1, g->buried = false;
    g->lift.snap(0), g->aim.snap(0);
    g->falling = g->watching = false, g->z_before = hero.z;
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
    g->falling = hero.z - g->hero.z < -0.12f && hero.z - g->hero.z > -3.f;
    g->hero = hero;

    // Sideways: he moves freely in a small circle, wider while he swings the wrench.
    // The wide circle is kept until he runs, so that nothing slides back after an attack.
    if (state == 19 || state == 20) {
        g->circle = kWide;
    } else if (state == 2 || state == 0x73) {
        g->circle += (kNarrow - g->circle) * 0.04f;
    }
    const float radius = g->circle * g->steadiness * (1 - g->over.at);  // aiming: right with him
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
    const float soft = 0.16f * g->steadiness * (1 - 0.7f * g->over.at);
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
    const bool plain = g->asked > 0 && g->plain;
    const float sx = !plain && read<std::uint8_t>(g->mod->relocate(kInvertX)) != 0 ? -1.f : 1.f;
    const float sy = !plain && read<std::uint8_t>(g->mod->relocate(kInvertY)) != 0 ? -1.f : 1.f;
    const float speed = 1 + (g->aim_speed - 1) * g->over.at;
    ease(g->yaw_rate, -g->stick_x * g->turn_speed * speed * sx);
    ease(g->pitch_rate, g->stick_y * g->tilt_speed * speed * sy);

    // Where the level itself turns the camera (a camera volume), follow it.
    if (read<std::int32_t>(data + kLocks) & 1) {
        const float ox = read<float>(data + kOrbit), oy = read<float>(data + kOrbit + 4);
        if (std::hypot(ox, oy) > 0.1f) {
            g->yaw = wrap(g->yaw + wrap(std::atan2(-oy, -ox) - g->yaw) * 0.08f);
        }
        g->yaw_rate = 0;
    }
    g->yaw = wrap(g->yaw + g->yaw_rate * kTick);
    const float lowest = kMinPitch + (kAimPitch - kMinPitch) * std::clamp(g->over.at, 0.f, 1.f);
    g->pitch = std::clamp(g->pitch + g->pitch_rate * kTick, lowest, kMaxPitch);
}

// How far back a view at this heading and pitch may sit from the pivot before a wall.
float room(V pivot, float yaw, float pitch) {
    const float all = g->reach + kMargin;
    return std::max(clear(pivot, pivot - looking(yaw, pitch) * all) * all - kMargin, 0.f);
}

// Over the shoulder and back, as asked: the distance goes in proportion, the walls count after it.
V shoulder(V pivot) {
    g->asked = std::max(g->asked - 1, 0);
    g->over.follow(g->asked > 0 ? 1.f : 0.f, 0.30f);
    if (g->asked == 0 && g->over.at < 0.002f) {
        g->over.snap(0);
    }
    const float k = g->over.at, before = g->reach;
    g->reach = g->distance * std::pow(g->close / g->distance, k);
    g->boom = std::max(g->boom * g->reach / before, kNearest);
    if (k == 0) {
        g->beside.snap(0);
        return pivot;
    }
    pivot.z += g->up * k;
    const float way = g->side < 0 ? -1.f : 1.f, all = std::fabs(g->side) + kMargin;
    const V right{std::sin(g->yaw) * way, -std::cos(g->yaw) * way, 0};
    const float free = std::max(clear(pivot, pivot + right * all) * all - kMargin, 0.f);
    g->beside.follow(free, free < g->beside.at ? 0.10f : 0.35f);
    return pivot + right * (std::min(g->beside.at, free + 0.2f) * k);
}

// He drops past an edge that would come between: the camera stays up there and watches him go down.
void watch_fall(V hero, V head) {
    const float lag = g->z.at - hero.z;
    if (g->falling) {
        const V now{g->x.at, g->y.at, g->z.at + kPivotHeight};
        const float held = g->z_before;
        if (!g->watching && lag > 0.5f && room(now, g->yaw, g->pitch + g->lift.at) < g->boom * 0.75f) {
            const V up{now.x, now.y, held + kPivotHeight};
            g->watching = room(up, g->yaw, g->pitch + g->lift.at) >= g->boom * 0.75f;
        }
        if (g->watching) {
            g->z.snap(held);
        }
    } else if (g->watching) {
        g->watching = false;
        // A long way down: a clean cut to behind him, rather than a dive through the rock.
        if (lag > 5.f) {
            g->z.snap(hero.z);
            g->lift.snap(0), g->aim.snap(0);
            g->boom = std::clamp(room(head, g->yaw, g->pitch), kNearest, g->reach);
            g->zoom = 0, g->buried = false;
        }
    }
    g->z_before = g->z.at;
}

// The distance and the tilt the walls leave. Both change at a limited speed that itself builds up,
// so a wall is a glide and never a cut: for a moment it may hide him instead.
void reach(V pivot) {
    // Little room at this tilt: look for more from higher up, over a ledge or along a wall.
    const float flat = room(pivot, g->yaw, g->pitch);
    float lift = 0, best = flat;
    if (flat < std::min(kTight, g->reach * 0.7f)) {
        for (int step = 1; step <= 6; ++step) {
            const float up = step * 9 * kDegree;
            if (g->pitch + up > kMaxPitch) {
                break;
            }
            const float there = room(pivot, g->yaw, g->pitch + up);
            if (there > best * 1.25f) {
                best = there, lift = up;
            }
        }
    }
    g->lift.follow(lift, lift > g->lift.at ? 0.45f : 0.9f);

    const float pitch = g->pitch + g->lift.at;
    const float hard = std::clamp(room(pivot, g->yaw, pitch), kNearest, g->reach);
    // Feelers to both sides see a wall coming; the further out, the less they count. They only
    // ever ask for a slow approach, so a post or a rail passing by hardly shows.
    float soft = hard;
    for (const auto& [turn, weight] : {std::pair{0.08f, 0.6f}, {0.16f, 0.4f}, {0.26f, 0.2f}}) {
        for (const float side : {turn, -turn}) {
            const float free = std::max(room(pivot, g->yaw + side, pitch), kNearest);
            soft = std::min(soft, hard + (free - hard) * weight);
        }
    }
    // Back out only once the way has been free for a while: no pumping along a row of pillars.
    g->hold = soft < g->boom * 1.02f ? kHold : std::max(g->hold - 1, 0);

    // The speed is a proportion of the distance a tick, which is how the eye takes a zoom.
    float wanted = std::log(soft / g->boom) * 0.2f;
    // Merely out of sight behind something, the camera can take its time; inside rock it cannot.
    const float nearer = hard >= g->boom ? -0.03f : g->buried ? -0.20f : -0.10f;
    wanted = std::clamp(wanted, nearer, g->hold > 0 ? 0.f : 0.012f);
    const float gain = g->buried ? 0.05f : std::fabs(wanted) > std::fabs(g->zoom) ? 0.016f : 0.025f;
    g->zoom += std::clamp(wanted - g->zoom, -gain, gain);
    g->boom = std::clamp(g->boom * std::exp(g->zoom), kNearest, g->reach);
}

// Ratchet, and what he carries, seen through when the camera is right behind him.
void fade(float distance) {
    const float solid = std::clamp((distance - 0.9f) / (2.1f - 0.9f), 0.f, 1.f);
    const auto alpha = static_cast<std::uint8_t>(0x28 + (kSolid - 0x28) * solid);
    if (alpha == kSolid && g->alpha == kSolid) {
        return;
    }
    const auto hero = g->mod->relocate(kHero);
    auto paint = [&](std::uint32_t field) {
        const auto moby = read<std::uint32_t>(hero + field);
        // Only what is as solid as this mod left it: the game fades him itself now and then.
        if (valid(moby) && read<std::uint8_t>(moby + kMobyState) < 0x80
            && read<std::uint8_t>(moby + kMobyAlpha) == g->alpha) {
            write<std::uint8_t>(moby + kMobyAlpha, alpha);
        }
    };
    paint(kHeroBody);
    for (std::uint32_t slot = 0; slot < 7; ++slot) {
        for (const std::uint32_t part : {0x0u, 0x4u, 0xCu}) {
            paint(kHeroItems + slot * 0x50u + part);
        }
    }
    g->alpha = alpha;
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
    g->seen_eye = eye, g->seen_forward = forward;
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
    // One run a tick. After a scene or first person start again from the
    // game's view. After a mere freeze (a menu, the weapon wheel's pause) carry on as it was.
    if (g->on && g->last == g->tick) {
        return;
    }
    if (!g->on && !(g->frozen && length(hero - g->hero) < 0.5f)) {
        start(data, hero);
    }
    g->last = g->tick;
    g->frozen = false;

    turn(data);
    follow(hero, read<std::int32_t>(g->mod->relocate(kHero) + kHeroState));
    // The followed point trails him: never through a wall.
    const V head = hero + V{0, 0, kPivotHeight};
    watch_fall(hero, head);
    V pivot{g->x.at, g->y.at, g->z.at + kPivotHeight};
    const float open = clear(head, pivot);
    const float slack = open < 1 ? open * 0.8f : 1.f;
    g->slack += (slack - g->slack) * (slack < g->slack ? 0.25f : 0.05f);
    pivot = head + (pivot - head) * g->slack;
    pivot = shoulder(pivot);
    reach(pivot);
    const float tilt = g->pitch + g->lift.at;
    const V eye = pivot - looking(g->yaw, tilt) * g->boom;
    const float below = std::max(pivot.z - head.z - 1.5f, 0.f);
    g->aim.follow(std::min(std::atan2(below, std::max(g->boom, 1.f)), kMaxAim), 0.35f);
    const V forward = looking(g->yaw, std::min(tilt + g->aim.at, 80 * kDegree));
    if (clear(pivot, eye) == 1) {
        g->buried = false;
    } else if (length(eye - g->eye) < 1.5f && clear(g->eye, eye) < 1) {
        g->buried = true;
    }
    g->eye = eye;
    turn_own_camera(data, hero);
    show(data, eye, forward);
    if (g->on) {
        fade(length(eye - head));
    }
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

const calm_camera_shoulder kShoulder = {
    sizeof(calm_camera_shoulder),
    [](float side, float up, float distance, float speed, int plain) {
        if (g && std::isfinite(side + up + distance + speed)) {
            g->side = std::clamp(side, -2.f, 2.f), g->up = std::clamp(up, -1.f, 1.f);
            g->close = std::clamp(distance, 1.f, 8.f), g->aim_speed = std::clamp(speed, 0.1f, 2.f);
            g->plain = plain != 0;
            g->asked = 3;
        }
    },
    [](float eye[3], float forward[3]) {
        if (!g || !g->on) {
            return -1.f;
        }
        eye[0] = g->seen_eye.x, eye[1] = g->seen_eye.y, eye[2] = g->seen_eye.z;
        forward[0] = g->seen_forward.x, forward[1] = g->seen_forward.y, forward[2] = g->seen_forward.z;
        return std::clamp(g->over.at, 0.f, 1.f);
    },
};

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
    mod.provide("calm-camera/shoulder", 1, kShoulder);
    mod.info("Calm Camera: ready");
}

}  // namespace

OPENRAC_MOD_CPP("calm-camera", "0.4.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() {
    if (g) {
        let_go();
        g.reset();
    }
}
