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
constexpr std::int32_t kWater = 0, kShallows = 14;  // surface types

constexpr std::int16_t kFollow = 0, kSwim = 11, kLedge = 13, kWallJump = 80, kLook = 4, kLookArmed = 81;

constexpr std::uint32_t kHeroWater = 0x2F0u, kUnderwater = 0x394u;  // the surface's height; the eye is under it
constexpr float kDry = 0.5f;  // how far from the surface the eye stays

constexpr float kOwnDistance = 4.64f;   // the game's
constexpr float kPivotHeight = 1.55f;   // the point looked at, above his feet: he stands in the lower third
constexpr float kFirstPitch = 10 * kDegree, kMinPitch = -20 * kDegree, kMaxPitch = 65 * kDegree;
constexpr float kAimPitch = -50 * kDegree;  // how far up over the shoulder
constexpr float kLevelTurn = 45 * kDegree;  // a second, where the level turns the camera
constexpr float kDeadzone = 0.12f;
constexpr float kMargin = 0.3f;         // kept between the camera and a wall
constexpr float kNearest = 0.35f;      // never nearer to the point looked at
// Near walls: seen coming, risen over or along, and the stick held back rather than a fast zoom.
constexpr float kSteepest = 84 * kDegree;  // how far over him it may climb along a wall
constexpr float kLeast = 2.6f;          // the distance it climbs for
constexpr float kBow = 50 * kDegree;    // steeper than this, the view follows the climb by half
constexpr float kAhead = 30.f;          // ticks of his run looked ahead
constexpr float kCalmZoom = 0.02f;      // nearer by this part a tick at most, while it can
constexpr float kCramped = 1.7f;        // no turning to where there is less room than this
constexpr float kMaxAim = 40 * kDegree; // how far it looks down after him
constexpr int kLiftHold = 45;           // ticks the lower view has to stay free
constexpr int kHold = 25;               // ticks a way out has to stay free
constexpr float kNarrow = 0.06f, kWide = 1.1f;  // the circles Ratchet moves freely in
// The stick, as measured on a recent game of the series: the speed builds up in a straight line and
// stops almost at once.
constexpr float kBuildUp = 0.33f, kBuildUpAim = 0.18f;  // seconds to the whole speed
constexpr float kStop = 0.45f;          // the speed left a tick later
// He runs off a little ahead of the camera, and it catches up when he stops.
constexpr float kTrail = 4.f, kMostTrail = 1.2f;  // ticks behind; the most
constexpr int kBlend = 50;              // ticks between a camera of the game's and this one
constexpr int kLeave = 40;              // and back
constexpr float kTilt = 55 * kDegree;   // a second: the most it tilts by itself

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
    float yaw = 0, pitch = kFirstPitch, yaw_rate = 0, pitch_rate = 0;
    Spring x, y, z;        // the point followed, eased once...
    Spring soft_x, soft_y, soft_z;  // ...and twice: neither its speed nor its push ever jumps
    V from_eye, from_forward, from_hero;  // the view it started from
    V own_eye;             // the game's camera a tick ago
    int leave = 0;         // ticks gone of the glide to a camera of the game's
    V hero, anchor;        // where he was; the point the springs go to
    float boom = 6.5f;     // the distance now
    float zoom = 0;        // its speed, a proportion a tick
    int hold = 0;          // ticks before it may grow again
    Spring lift;           // extra tilt for want of room
    bool buried = false;   // the camera went through a wall or the ground
    V eye;                 // where it was
    float trail = 0;       // how much further back the camera is while he runs
    V run;                 // his way over the ground, a tick
    float brake = 1;       // how much of the stick's turn the walls let through
    float lifted = 0;      // the tilt chosen to see over something
    int lift_hold = 0;
    int hidden = 0;        // ticks something has been in front of him
    Spring height;         // of the point looked at, above his feet
    Spring dip, slack;     // the tilt the water asks; how much of its trailing the point may keep
    bool under = false;    // the eye is under water
    bool afloat = false;   // at the surface of water, or in a jump from it
    bool falling = false, watching = false;  // he falls; the camera stays up and watches
    float z_before = 0;    // the followed height a tick ago
    Spring aim;            // looking down after him in a long fall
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
bool on_foot() {
    if (!g->enabled || g->mod->loaded_level() < 0
        || g->mod->play_status().phase != OPENRAC_PLAY_PLAYING) {
        return false;
    }
    return current_camera() != 0 && read<std::uint8_t>(g->mod->relocate(kHero) + kHeroVehicle) == 0
           && read<std::uint8_t>(g->mod->relocate(kHero) + kHeroFrame) == 0;
}
// The game has a camera of its own for swimming, ledges and wall jumps: this one covers them too,
// so that nothing changes hands in the middle of a move.
bool in_play() {
    if (!on_foot()) {
        return false;
    }
    const auto id = read<std::int16_t>(current_camera() + kCameraId);
    return id == kFollow || id == kSwim || id == kLedge || id == kWallJump;
}

// Off the ground by himself: jumps, falls, flips, glides, ledge climbs, swings of the Swingshot.
bool airborne(std::int32_t state) {
    return (state >= 0x06 && state <= 0x12) || state == 0x14 || state == 0x1C || state == 0x22
           || state == 0x25 || state == 0x26 || state == 0x2C || state == 0x2D || state == 0x3C
           || state == 0x7A;
}
// At the surface of water, where he bobs.
bool afloat(std::int32_t state) { return state == 0x36 || state == 0x37 || state == 0x75; }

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
// A water surface is no wall: the line goes on behind it.
float clear(V from, V to) {
    const float all = length(to - from);
    if (all < 0.01f) {
        return 1;
    }
    const V way = (to - from) * (1 / all);
    V at = from;
    for (int surfaces = 0; surfaces < 3; ++surfaces) {
        openrac_line_hit hit{};
        const float a[3] = {at.x, at.y, at.z}, b[3] = {to.x, to.y, to.z};
        if (!g->mod->collision_line(a, b, hit, OPENRAC_LINE_LEVEL) || !hit.hit) {
            return 1;
        }
        const V point{hit.point[0], hit.point[1], hit.point[2]};
        const float gone = length(point - from);
        if (hit.surface != kWater && hit.surface != kShallows) {
            return std::clamp(gone / all, 0.f, 1.f);
        }
        if (gone + 0.05f >= all) {
            return 1;
        }
        at = from + way * (gone + 0.05f);
    }
    return 1;
}

// The game's own view, if it is of now: right after a scene the last one is still the scene's.
bool own_view(V& eye, V& forward) {
    openrac_camera view{};
    const auto camera = current_camera();
    if (camera == 0 || !g->mod->camera_view(view)) {
        return false;
    }
    eye = {view.eye[0], view.eye[1], view.eye[2]};
    forward = {view.forward[0], view.forward[1], view.forward[2]};
    const auto id = read<std::int16_t>(camera + kCameraId);
    return id != kLook && id != kLookArmed && finite(eye) && length(forward) > 0.9f;
}

void start(V hero) {
    V eye, forward;
    const V head = hero + V{0, 0, kPivotHeight};
    // The follow camera knows its own heading; the view shown may still be a scene's.
    const auto camera = current_camera();
    const auto data = read<std::uint32_t>(camera + kCameraData);
    bool seen = own_view(eye, forward);
    if (read<std::int16_t>(camera + kCameraId) == kFollow && valid(data)) {
        const float ox = read<float>(data + kOrbit), oy = read<float>(data + kOrbit + 4);
        if (std::hypot(ox, oy) > 0.1f) {
            g->yaw = std::atan2(-oy, -ox);
            seen = seen && std::fabs(wrap(std::atan2(forward.y, forward.x) - g->yaw)) < 20 * kDegree;
        }
    }
    const float away = seen ? length(eye - head) : 1e3f;
    if (seen && std::hypot(forward.x, forward.y) > 0.1f) {
        g->yaw = std::atan2(forward.y, forward.x);
        // Behind him already: keep the tilt too, so that nothing turns.
        if (away < 14.f) {
            g->pitch = std::clamp(std::asin(std::clamp(-forward.z, -1.f, 1.f)), kMinPitch, 35 * kDegree);
        }
    }
    g->yaw_rate = g->pitch_rate = g->trail = 0;
    g->anchor = g->hero = hero;
    g->x.snap(hero.x), g->y.snap(hero.y), g->z.snap(hero.z);
    g->soft_x.snap(hero.x), g->soft_y.snap(hero.y), g->soft_z.snap(hero.z);
    g->over.snap(0), g->beside.snap(0);
    g->boom = g->reach = g->distance;
    g->zoom = 0, g->hold = 0, g->buried = false, g->run = {}, g->brake = 1;
    g->slack.snap(1), g->lift.snap(0), g->aim.snap(0), g->dip.snap(0), g->height.snap(kPivotHeight), g->lifted = 0, g->lift_hold = 0;
    g->falling = g->watching = false, g->z_before = hero.z;
    g->leave = 0;
    g->blend = away < 14.f ? kBlend : 0;
    g->from_eye = eye, g->from_forward = forward, g->from_hero = hero;
}

// The point the camera follows, from where Ratchet is.
void follow(V hero, std::int32_t state) {
    // Placed elsewhere (a respawn, a teleport): go there at once.
    if (length(hero - g->hero) > 3.f) {
        g->anchor = hero;
        g->x.snap(hero.x), g->y.snap(hero.y), g->z.snap(hero.z);
        g->soft_x.snap(hero.x), g->soft_y.snap(hero.y), g->soft_z.snap(hero.z);
        g->trail = 0, g->run = {};
    }
    g->falling = hero.z - g->hero.z < -0.12f && hero.z - g->hero.z > -3.f;
    g->hero = hero;

    // Sideways: he moves freely in a small circle, wider while he swings the wrench.
    // The wide circle is kept until he runs, so that nothing slides back after an attack.
    if (state == 19 || state == 20) {
        g->circle = kWide;
    } else if (state == 2 || state == 0x73) {
        g->circle += (kNarrow - g->circle) * 0.04f;
    } else if (afloat(state) || (state >= 0x33 && state <= 0x35)) {
        g->circle += (kNarrow - g->circle) * 0.04f;
    }
    const float radius = g->circle * g->steadiness * (1 - g->over.at);  // aiming: right with him
    const float dx = hero.x - g->anchor.x, dy = hero.y - g->anchor.y, d = std::hypot(dx, dy);
    if (d > radius) {
        g->anchor.x += dx * (d - radius) / d;
        g->anchor.y += dy * (d - radius) / d;
    }

    // Up: the height is that of the ground, or of the water, he was on last. Jumps, bobbing and
    // small steps do not move it, unless he goes well above it or below it.
    float above = 0.12f, below = 0.12f;
    if (g->steady_jumps && airborne(state)) {
        above = 2.6f, below = g->afloat ? 0.6f : 0.05f;
    } else if (afloat(state)) {
        above = below = 0.5f;
        g->afloat = true;
    } else {
        g->afloat = false;
    }
    g->anchor.z = std::clamp(g->anchor.z, hero.z - above, hero.z + below);
    // Gently as a rule; quicker the further he drops, or he would leave the picture.
    const float drop = std::clamp((g->soft_z.at - hero.z - 1.0f) / 4.f, 0.f, 1.f);
    // Swimming he goes up and down on purpose: with him, and aimed at his body, not above his head.
    const bool swims = state >= 0x33 && state <= 0x35;
    g->height.follow(swims ? 0.5f : g->afloat ? 1.5f : kPivotHeight, swims ? 0.3f : 0.5f);
    const float time = (swims ? 0.12f : 0.30f) - (swims ? 0.02f : 0.20f) * drop;
    g->z.follow(g->anchor.z, time), g->soft_z.follow(g->z.at, time * 0.6f);
    // Sideways right with him, so that he keeps his place in the picture.
    const V before{g->soft_x.at, g->soft_y.at, 0};
    const float soft = 0.035f * g->steadiness * (1 - 0.4f * g->over.at);
    g->x.follow(g->anchor.x, soft), g->y.follow(g->anchor.y, soft);
    g->soft_x.follow(g->x.at, soft), g->soft_y.follow(g->y.at, soft);
    g->run = g->run * 0.85f + V{g->soft_x.at - before.x, g->soft_y.at - before.y, 0} * 0.15f;
    // Along the view more loosely.
    const float along = (g->soft_x.at - before.x) * std::cos(g->yaw) + (g->soft_y.at - before.y) * std::sin(g->yaw);
    g->trail = (g->trail + along) * std::exp(-1.f / kTrail);
}

// How far behind him the camera is left, less when he runs at it.
float trailing() {
    const float back = kMostTrail * std::tanh(g->trail / kMostTrail);
    return (back > 0 ? back : back * 0.4f) * std::min(g->steadiness, 1.f) * (1 - std::clamp(g->over.at, 0.f, 1.f));
}

void turn(std::uint32_t data) {  // the follow camera's data, 0 while another is current
    const float build = kBuildUp + (kBuildUpAim - kBuildUp) * std::clamp(g->over.at, 0.f, 1.f);
    auto ease = [build](float& rate, float wanted, float full) {
        const float step = full * kTick / build;
        if (rate * wanted >= 0 && std::fabs(wanted) > std::fabs(rate)) {
            rate += std::clamp(wanted - rate, -step, step);
            return;
        }
        // Slower, or the other way: through a stop first.
        const float to = rate * wanted > 0 ? wanted : 0.f;
        rate = to + (rate - to) * kStop;
        if (std::fabs(rate - to) < full * 0.01f) {
            rate = to;
        }
    };
    const bool plain = g->asked > 0 && g->plain;
    const float sx = !plain && read<std::uint8_t>(g->mod->relocate(kInvertX)) != 0 ? -1.f : 1.f;
    const float sy = !plain && read<std::uint8_t>(g->mod->relocate(kInvertY)) != 0 ? -1.f : 1.f;
    const float speed = 1 + (g->aim_speed - 1) * g->over.at;
    const bool led = data != 0 && (read<std::int32_t>(data + kLocks) & 1) != 0;
    if (!led) {
        ease(g->yaw_rate, -g->stick_x * g->turn_speed * speed * sx, g->turn_speed * speed);
    }
    ease(g->pitch_rate, g->stick_y * g->tilt_speed * speed * sy, g->tilt_speed * speed);

    // Where the level itself turns the camera (a camera volume), follow it.
    if (led) {
        const float ox = read<float>(data + kOrbit), oy = read<float>(data + kOrbit + 4);
        if (std::hypot(ox, oy) > 0.1f) {
            const float wanted = std::clamp(wrap(std::atan2(-oy, -ox) - g->yaw) * 1.5f, -kLevelTurn, kLevelTurn);
            g->yaw_rate += (wanted - g->yaw_rate) * 0.05f;
        }
    }
    g->yaw = wrap(g->yaw + g->yaw_rate * (led ? 1.f : g->brake) * kTick);
    const float lowest = kMinPitch + (kAimPitch - kMinPitch) * std::clamp(g->over.at, 0.f, 1.f);
    g->pitch = std::clamp(g->pitch + g->pitch_rate * kTick, lowest, kMaxPitch);
}

// The tilt of the view: the stick's, more where there is little room, and what the water asks.
float tilt() { return g->pitch + g->lift.at + g->dip.at; }

// The eye stays on Ratchet's side of the water: over it while he floats, under it once he dives.
// It goes through once, gently, instead of lying in the surface.
void water(V pivot, std::int32_t state) {
    const float surface = read<float>(g->mod->relocate(kHero) + kHeroWater);
    const float now = g->pitch + g->lift.at, eye = pivot.z + std::sin(now) * g->boom;
    float wanted = eye;
    if (state >= 0x33 && state <= 0x35) {
        wanted = std::min(eye, surface - kDry);
    } else if (afloat(state) || (state == 0x12 && g->afloat)) {
        wanted = std::max(eye, surface + kDry);
    }
    float more = 0;
    if (wanted != eye && std::isfinite(surface) && std::fabs(surface - pivot.z) < 12.f) {
        more = std::asin(std::clamp((wanted - pivot.z) / g->boom, -0.6f, 0.9f)) - now;
    }
    g->dip.follow(more, 0.45f);
}

// The game tints the picture and dulls the sound by where its own camera is: say where this one is.
void tell_water(V eye, std::int32_t state) {
    openrac_line_hit hit{};
    const float a[3] = {eye.x, eye.y, eye.z + 0.75f}, b[3] = {eye.x, eye.y, eye.z - 0.75f};
    if (g->mod->collision_line(a, b, hit, OPENRAC_LINE_LEVEL) && hit.hit && hit.surface == kWater) {
        g->under = eye.z < hit.point[2] + 0.04f;
    } else if (state >= 0x33 && state <= 0x35) {
        g->under = eye.z < read<float>(g->mod->relocate(kHero) + kHeroWater);
    } else {
        g->under = false;
    }
    write<std::int32_t>(g->mod->relocate_level(0, kCameras) + kUnderwater, g->under ? 1 : 0);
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

// The best place at this heading: the extra tilt, and the distance it gives. A wall costs half in
// distance and half in tilt, so the camera rises along it as he comes nearer.
struct Place {
    float lift = 0, distance = 0;
};
Place place(V pivot, float yaw) {
    const float flat = room(pivot, yaw, g->pitch);
    if (g->over.at > 0 || flat >= g->reach * 0.98f) {
        return {0, flat};
    }
    const float enough = std::max(std::sqrt(flat * g->reach), std::min(kLeast, g->reach * 0.9f));
    Place best{0, flat};
    for (float low = 0; g->pitch + low < kSteepest - 0.01f;) {
        float up = std::min(low + 8 * kDegree, kSteepest - g->pitch);
        float there = room(pivot, yaw, g->pitch + up);
        if (there >= enough) {
            for (int halves = 0; halves < 3; ++halves) {
                const float middle = (low + up) / 2, seen = room(pivot, yaw, g->pitch + middle);
                (seen >= enough ? up : low) = middle;
                there = seen >= enough ? seen : there;
            }
            return {up, there};
        }
        if (there > best.distance * 1.1f) {
            best = {up, there};
        }
        low = up;
    }
    return best;
}

// He drops past an edge that would come between: the camera stays up there and watches him go down.
void watch_fall(V hero, V head) {
    const float lag = g->soft_z.at - hero.z;
    if (g->falling) {
        const V now{g->soft_x.at, g->soft_y.at, g->soft_z.at + g->height.at};
        const float held = g->z_before;
        if (!g->watching && lag > 0.5f && room(now, g->yaw, tilt()) < g->boom * 0.75f) {
            const V up{now.x, now.y, held + g->height.at};
            g->watching = room(up, g->yaw, tilt()) >= g->boom * 0.75f;
        }
        if (g->watching) {
            g->z.snap(held), g->soft_z.snap(held);
        }
    } else if (g->watching) {
        g->watching = false;
        // A long way down: a clean cut to behind him, rather than a dive through the rock.
        if (lag > 5.f) {
            g->z.snap(hero.z), g->soft_z.snap(hero.z);
            const Place there = place(head, g->yaw);
            g->lift.snap(there.lift), g->lifted = there.lift, g->aim.snap(0);
            g->boom = std::clamp(there.distance, kNearest, g->reach);
            g->zoom = 0, g->buried = false;
        }
    }
    g->z_before = g->soft_z.at;
}

// Turning towards a wall waits for the distance and the tilt to get there at their own calm speed,
// and stops where there would be no room at all. It never turns back by itself.
// Returns the tilt and the distance to be at for the turn to go on: rather higher than nearer.
Place hold_turn(V pivot) {
    float let = 1;
    Place ahead{0, g->reach};
    const float speed = std::fabs(g->yaw_rate) * kTick;
    if (g->over.at == 0 && speed > 0.05f * kDegree) {
        const float way = g->yaw_rate < 0 ? -1.f : 1.f, now = tilt();
        const float here = std::max(place(pivot, g->yaw).distance, kNearest);
        constexpr float kAngles[] = {2, 4, 7, 11, 16, 22};
        float free[std::size(kAngles)];
        for (std::size_t i = 0; i < std::size(kAngles); ++i) {
            free[i] = std::max(room(pivot, g->yaw + way * kAngles[i] * kDegree, now), kNearest);
        }
        for (std::size_t i = 0; i < std::size(kAngles); ++i) {
            // A rail or a thin post: past it in a moment, no need to do anything.
            if (free[i] >= g->boom || (i > 0 && i + 1 < std::size(kAngles) && free[i - 1] >= g->boom && free[i + 1] >= g->boom)) {
                continue;
            }
            const float ticks = std::log(g->boom / free[i]) / kCalmZoom;
            let = std::min(let, std::max(kAngles[i] - 1.5f, 0.f) * kDegree / ticks / speed);
            const Place best = place(pivot, g->yaw + way * kAngles[i] * kDegree);
            if (here > kCramped * 1.15f && best.distance < kCramped) {
                let = std::min(let, std::max(static_cast<float>(i) - 0.5f, 0.f) * 0.1f);
            } else {
                const bool rising = g->lift.at < best.lift - 2 * kDegree;
                ahead.distance = std::min(ahead.distance, rising ? std::max(free[i], best.distance * 0.8f) : free[i]);
                ahead.lift = std::max(ahead.lift, best.lift + 2 * kDegree);
            }
        }
    }
    g->brake += std::clamp(let - g->brake, -0.12f, 0.04f);
    return ahead;
}

// The distance and the tilt the walls leave. Both change at a limited speed that itself builds up,
// so a wall is a glide and never a cut: for a moment it may hide him instead.
void reach(V pivot) {
    const Place turning = hold_turn(pivot);
    float ahead = turning.distance;
    Place to = place(pivot, g->yaw);
    to.lift = std::max(to.lift, turning.lift);
    // Where he will be in half a second, and what the stick is turning to.
    auto also = [&to](Place other) {
        to.lift = std::max(to.lift, other.lift), to.distance = std::min(to.distance, other.distance);
    };
    if (length(g->run) > 0.01f) {
        const V on = g->run * kAhead;
        also(place(pivot + on * std::max(clear(pivot, pivot + on * 1.2f) - 0.1f, 0.f), g->yaw));
    }
    if (std::fabs(g->yaw_rate) > 0.1f) {
        also(place(pivot, g->yaw + std::copysign(12 * kDegree, g->yaw_rate)));
    }
    // Down again only once the lower view has been free for a while.
    if (to.lift >= g->lifted) {
        g->lifted = to.lift, g->lift_hold = kLiftHold;
    } else if (--g->lift_hold <= 0) {
        g->lifted = to.lift;
    }
    const float was = g->lift.at;
    g->lift.follow(g->lifted, g->lifted > g->lift.at ? 0.35f : 1.0f);
    g->lift.at = std::clamp(g->lift.at, was - kTilt * kTick, was + kTilt * kTick);
    g->lift.speed = std::clamp(g->lift.speed, -kTilt, kTilt);

    const float pitch = tilt();
    const float hard = std::clamp(room(pivot, g->yaw, pitch), kNearest, g->reach);
    // Something thin, with the view free on both sides: it may pass in front of him.
    const bool thin = hard < g->boom && room(pivot, g->yaw + 0.15f, pitch) >= g->boom
                      && room(pivot, g->yaw - 0.15f, pitch) >= g->boom;
    g->hidden = hard < g->boom ? g->hidden + 1 : 0;
    // What his run brings behind something soon: just early enough to be there at the calm speed.
    if (g->over.at == 0 && length(g->run) > 0.01f) {
        for (const float ticks : {10.f, 20.f, 32.f, 45.f}) {
            const V on = g->run * ticks;
            const V then = pivot + on * std::max(clear(pivot, pivot + on * 1.2f) - 0.1f, 0.f);
            const float up = std::max(g->lift.at, std::min(g->lifted, g->lift.at + kTilt * 0.6f * kTick * ticks));
            const float seen = std::max(room(then, g->yaw, g->pitch + g->dip.at + up), kNearest);
            if (std::log(g->boom / seen) > ticks * kCalmZoom * 0.6f) {
                ahead = std::min(ahead, seen);
            }
        }
    }
    const float soft = std::clamp(std::min(std::max(to.distance, hard), ahead), kNearest, g->reach);
    // Back out only once the way has been free for a while: no pumping along a row of pillars.
    g->hold = soft < g->boom * 1.02f ? kHold : std::max(g->hold - 1, 0);

    // The speed is a proportion of the distance a tick, which is how the eye takes a zoom.
    float wanted = std::log(std::min(soft, thin && g->hidden < 15 ? soft : std::max(hard, soft * 0.5f)) / g->boom) * 0.2f;
    const float aimed = std::clamp(g->over.at, 0.f, 1.f);
    const float calm = kCalmZoom + 0.04f * aimed;
    // Merely out of sight behind something, the camera can take its time; inside rock it cannot.
    const float nearer = hard >= g->boom || (thin && g->hidden < 15) ? -calm
                         : g->buried ? -0.05f - 0.09f * aimed
                                     : -calm - 0.01f - (g->hidden > 15 ? 0.01f : 0.f);
    wanted = std::clamp(wanted, nearer, g->hold > 0 ? 0.f : std::clamp(0.03f / g->boom, 0.012f, 0.03f));
    const float gain = g->buried ? 0.006f + 0.009f * aimed : 0.003f;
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

void show(V eye, V forward) {
    if (g->blend > 0) {
        // The view it started from goes along with him while it fades.
        const float t = 1 - static_cast<float>(g->blend) / kBlend, k = t * t * t * (t * (6 * t - 15) + 10);
        eye = (g->from_eye + (g->hero - g->from_hero)) * (1 - k) + eye * k;
        forward = g->from_forward * (1 - k) + forward * k;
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

// The level takes the camera for a shot, a rail or the Swingshot: glide over to it, with him.
bool leave(V hero) {
    V eye, forward;
    if (!g->on || !on_foot() || g->leave >= kLeave || !own_view(eye, forward)) {
        return false;
    }
    const V moved = g->leave > 0 ? eye - g->own_eye : V{};
    g->own_eye = eye;
    if (g->leave == 0) {
        g->from_eye = g->seen_eye, g->from_forward = g->seen_forward, g->from_hero = hero;
    }
    const V from = g->from_eye + (hero - g->from_hero);
    if (length(eye - from) > 12.f || length(moved) > 1.5f) {
        return false;  // a cut of the level's own
    }
    const float t = static_cast<float>(++g->leave) / kLeave, k = t * t * t * (t * (6 * t - 15) + 10);
    g->hero = hero;
    show(from * (1 - k) + (eye + moved) * k, g->from_forward * (1 - k) + forward * k);
    return g->on;
}

// Once a tick, after everything has moved.
void update() {
    const auto hero_at = g->mod->relocate(kHero);
    const V hero{read<float>(hero_at + kHeroPos), read<float>(hero_at + kHeroPos + 4), read<float>(hero_at + kHeroPos + 8)};
    const auto camera = current_camera();
    const auto data = camera != 0 ? read<std::uint32_t>(camera + kCameraData) : 0;
    if (!finite(hero) || !in_play() || !valid(data)) {
        if (!finite(hero) || !leave(hero)) {
            let_go();
        }
        return;
    }
    // After a mere freeze (a menu, the weapon wheel's pause) carry on as it was; after anything
    // else glide in from the view there is.
    if ((!g->on && !(g->frozen && length(hero - g->hero) < 0.5f)) || g->leave > 0) {
        start(hero);
    }
    g->frozen = false;

    turn(read<std::int16_t>(camera + kCameraId) == kFollow ? data : 0);
    const auto state = read<std::int32_t>(g->mod->relocate(kHero) + kHeroState);
    follow(hero, state);
    // The followed point trails him: never through a wall.
    const V head = hero + V{0, 0, g->height.at};
    watch_fall(hero, head);
    V pivot{g->soft_x.at, g->soft_y.at, g->soft_z.at + g->height.at};
    pivot = pivot - V{std::cos(g->yaw), std::sin(g->yaw), 0} * trailing();
    const float open = clear(head, pivot);
    const float slack = open < 1 ? open * 0.8f : 1.f;
    g->slack.follow(slack, slack < g->slack.at ? 0.16f : 0.5f);
    pivot = head + (pivot - head) * std::clamp(g->slack.at, 0.f, 1.f);
    pivot = shoulder(pivot);
    water(pivot, state);
    reach(pivot);
    // Climbing over him, the view bows less than the camera rises: he stands lower in the picture.
    float view = tilt();
    const V eye = pivot - looking(g->yaw, view) * g->boom;
    if (g->lift.at > 0 && view > kBow) {
        const float own = std::max(g->pitch + g->dip.at, kBow);
        view = view > own ? own + (view - own) * 0.55f : view;
    }
    const float below = std::max(pivot.z - head.z - 2.5f, 0.f);
    g->aim.follow(std::min(std::atan2(below, std::max(g->boom, 1.f)), kMaxAim), 0.6f);
    const V forward = looking(g->yaw, std::min(view + g->aim.at, 80 * kDegree));
    if (clear(pivot, eye) == 1) {
        g->buried = false;
    } else if (length(eye - g->eye) < 1.5f && clear(g->eye, eye) < 1) {
        g->buried = true;
    }
    g->eye = eye;
    show(eye, forward);
    if (g->on) {
        tell_water(g->seen_eye, state);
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
    g->distance = kOwnDistance * whole("distance", 80, 200) / 100;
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
        if (g->on && !on_foot()) {
            let_go();
        }
    });
    mod.hook<openrac::rac1::Level_UpdatePlay>([](auto original) {
        original();
        update();
    });
    mod.hook<openrac::rac1::FollowCamera_ApplyOverrides>([](auto original, std::uint32_t camera) {
        original(camera);
        // The game's own camera underneath, on the same heading: what reads it agrees.
        const auto data = valid(camera) ? read<std::uint32_t>(camera + kCameraData) : 0;
        if (g->on && g->leave == 0 && valid(data) && camera == current_camera() && in_play()) {
            const auto at = g->mod->relocate(kHero) + kHeroPos;
            turn_own_camera(data, {read<float>(at), read<float>(at + 4), read<float>(at + 8)});
        }
    });
    mod.provide("calm-camera/shoulder", 1, kShoulder);
    mod.info("Calm Camera: ready");
}

}  // namespace

OPENRAC_MOD_CPP("calm-camera", "0.6.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() {
    if (g) {
        let_go();
        g.reset();
    }
}
