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
#include <cstdlib>
#include <memory>
#include <utility>

#include "calm_camera_service.h"
#include "openrac/games/rac1.hpp"
#include "openrac/mod.hpp"
#include "see_through.h"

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
// Near walls. The distance belongs to the place and to the way he looks, never to the moment: the
// same spot always gives the same picture, and nothing tilts or rises that the stick did not ask.
constexpr int kWays = 48;               // headings looked at around him
constexpr float kFar = 8.f;             // how far the size of a place is measured
constexpr float kSmallest = 2.4f;       // the size that counts as the narrowest
constexpr float kLeast = 4.3f;          // but no nearer than this for that alone
constexpr float kFill = 0.8f;           // the part of a place's half width it takes
constexpr float kQuantile = 0.25f;      // which of its widths counts: rather a narrow one
constexpr float kSettle = 1.8f;         // seconds to the distance of another place
constexpr float kSlope = 1.2f;          // how gently the distance changes along a turn, log per radian
constexpr float kIn = 0.2f, kOut = 0.9f;  // seconds, nearer and back out
constexpr float kRush = 0.035f;         // a wall seen coming: nearer by this part a tick
constexpr float kCatch = 0.12f;         // and by this part at most when it was not
constexpr float kEase = 0.006f;         // gathering that much speed a tick
constexpr float kOver = 2.f;            // nearer than this it slips down,
constexpr float kSink = 0.12f;          // by this much at the most
constexpr float kMaxAim = 40 * kDegree; // how far it looks down after him
constexpr int kHold = 25;               // ticks a way out has to stay free
constexpr float kNarrow = 0.06f, kWide = 1.1f;  // the circles Ratchet moves freely in
// The stick, as measured on a recent game of the series: the speed builds up in a straight line and
// stops almost at once.
constexpr float kBuildUp = 0.33f, kBuildUpAim = 0.18f;  // seconds to the whole speed
// Aiming with precision: the first third of the stick moves the view by a hair, the rim as fast as
// ever, and the speed builds up more slowly, so that a tap is a small correction.
constexpr float kFineStart = 0.12f, kFineBend = 2.6f, kFineBuildUp = 0.36f;
constexpr float kStop = 0.45f;          // the speed left a tick later
// He runs off a little ahead of the camera, and it catches up when he stops.
constexpr float kTrail = 4.f, kMostTrail = 1.2f;  // ticks behind; the most
// On a lift the camera goes up and down with it.
constexpr float kBoard = 0.10f;         // seconds to its speed
constexpr int kRide = 8;                // ticks it still counts when his feet miss it
constexpr float kFastest = 0.6f;        // a tick; more is no lift
// Seeing through walls, the distance is the player's alone.
constexpr float kOffFloor = 0.35f;      // how far over the ground he stands on the eye stays, looking up
constexpr float kOpenIn = 0.25f, kOpenOut = 0.6f;  // seconds, the walls open and close
constexpr int kOpenHold = 20;           // ticks a wall has to be gone first
constexpr int kBlend = 50;              // ticks between a camera of the game's and this one
constexpr int kLeave = 40;              // and back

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
    bool looks_through = false;  // the walls are, and all of the level is drawn
    int menu = 0;                // frames they stay so after a menu
    openrac::Mod* mod = nullptr;
    // Settings.
    bool enabled = true, steady_jumps = true, see_through = true;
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
    float zoom = 0;        // the speed of its logarithm
    float ways[kWays] = {};    // the room at every heading
    float around[kWays] = {};  // and level, for the size of the place
    int surveyed = 0;      // the next of those to look at
    float place = 6.5f;    // the distance this place asks for
    int moved = 0;         // ticks it has asked for another
    Spring size;           // the one in use
    Spring open;           // how wide the walls in front of him are seen through
    int covered = 0;       // ticks that still lasts
    float cover = 0;       // how much of him something hides
    int hold = 0;          // ticks before it may grow again
    bool buried = false;   // the camera went through a wall or the ground
    V eye;                 // where it was
    float trail = 0;       // how much further back the camera is while he runs
    V run;                 // his way over the ground, a tick
    Spring sunk;           // how far it has slipped down, very near
    float nearer = 0;      // how much it came nearer the last tick, log
    int hidden = 0;        // ticks something has been in front of him
    Spring height;         // of the point looked at, above his feet
    Spring dip, slack;     // the tilt the water asks; how much of its trailing the point may keep
    bool under = false;    // the eye is under water
    bool afloat = false;   // at the surface of water, or in a jump from it
    bool falling = false, watching = false;  // he falls; the camera stays up and watches
    int hung = 0;          // ticks he has not been falling
    int still = 0;         // ticks at one height
    int riding = 0;        // ticks what he stands on still counts as moving him
    Spring lift;           // the height it gives the camera, a tick
    float z_before = 0;    // the followed height a tick ago
    Spring aim;            // looking down after him in a long fall
    std::uint8_t alpha = kSolid;  // Ratchet's, as this mod left it
    float circle = kNarrow; // how far he may stray before the camera follows
    // Over the shoulder, for a mod that asks (calm_camera_service.h).
    float side = 0, up = 0, close = 6.5f, aim_speed = 1;
    float precision = 1;   // how much finer the stick is there, 0 to 1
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

// Walls are seen through: they neither move the camera nor hide him.
bool through() { return g->see_through && see_through::ready(); }

// The walls, once the camera is not this one's any more. While a menu freezes the picture they stay
// as they were, or the wall before the camera would fill it.
constexpr int kStill = 4;
void close_walls() {
    if (g->on || !g->looks_through) {
        return;
    }
    if (g->menu > 0) {
        g->menu = g->mod->loaded_level() >= 0 && g->mod->play_status().phase == OPENRAC_PLAY_MENU ? kStill : g->menu - 1;
        if (g->menu > 0) {
            return;
        }
    }
    see_through::off();
    g->mod->camera_visibility_bypass(false);
    g->looks_through = false;
}

void let_go() {
    if (g->on) {
        fade(1e3f);
        g->mod->camera_release();
        g->on = false;
        // The pause menu or the weapon wheel freezes the game: afterwards carry on as it was.
        g->frozen = g->enabled && g->mod->loaded_level() >= 0
                    && g->mod->play_status().phase == OPENRAC_PLAY_MENU;
        g->menu = g->frozen ? kStill : 0;
        close_walls();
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
        // The tilt stays the player's: near walls the game's own camera goes up and looks down.
    }
    g->yaw_rate = g->pitch_rate = g->trail = 0;
    g->anchor = g->hero = hero;
    g->x.snap(hero.x), g->y.snap(hero.y), g->z.snap(hero.z);
    g->soft_x.snap(hero.x), g->soft_y.snap(hero.y), g->soft_z.snap(hero.z);
    g->over.snap(0), g->beside.snap(0);
    g->boom = g->reach = g->distance;
    g->zoom = 0, g->hold = 0, g->buried = false, g->run = {}, g->size.snap(0);
    g->riding = 0, g->lift.snap(0), g->slack.snap(1), g->sunk.snap(0), g->aim.snap(0), g->dip.snap(0), g->height.snap(kPivotHeight);
    g->falling = g->watching = false, g->z_before = hero.z;
    g->leave = 0;
    g->blend = away < 14.f ? kBlend : 0;
    g->from_eye = eye, g->from_forward = forward, g->from_hero = hero;
}

// Whether something that is not the level itself carries him: a lift, a platform.
bool carried(V hero, std::int32_t state) {
    if (airborne(state) || afloat(state)) {
        return false;
    }
    openrac_line_hit hit{};
    const float a[3] = {hero.x, hero.y, hero.z + 0.5f}, b[3] = {hero.x, hero.y, hero.z - 0.6f};
    return g->mod->collision_line(a, b, hit, OPENRAC_LINE_LEVEL | OPENRAC_LINE_MOBYS, 0) && hit.hit && hit.moby > 0;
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
    g->still = std::fabs(hero.z - g->hero.z) > 0.05f ? 0 : g->still + 1;
    // What carries him carries the camera: the springs alone would trail a lift until he left the picture.
    const float rise = hero.z - g->hero.z;
    g->riding = carried(hero, state) ? kRide : airborne(state) ? 0 : std::max(g->riding - 1, 0);
    g->lift.follow(g->riding > 0 && std::fabs(rise) < kFastest ? rise : 0.f, kBoard);
    g->anchor.z += g->lift.at, g->z.at += g->lift.at, g->soft_z.at += g->lift.at;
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
    const float most = kMostTrail * std::min(g->reach / g->distance, 1.f), back = most * std::tanh(g->trail / most);
    return (back > 0 ? back : back * 0.4f) * std::min(g->steadiness, 1.f) * (1 - std::clamp(g->over.at, 0.f, 1.f));
}

void turn(std::uint32_t data) {  // the follow camera's data, 0 while another is current
    const float aimed = kBuildUpAim + (kFineBuildUp - kBuildUpAim) * g->precision;
    const float build = kBuildUp + (aimed - kBuildUp) * std::clamp(g->over.at, 0.f, 1.f);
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
    g->yaw = wrap(g->yaw + g->yaw_rate * kTick);
    const float lowest = kMinPitch + (kAimPitch - kMinPitch) * std::clamp(g->over.at, 0.f, 1.f);
    g->pitch = std::clamp(g->pitch + g->pitch_rate * kTick, lowest, kMaxPitch);
}

// The tilt of the view: the stick's, and what the water asks. Never the walls': the camera comes nearer
// along the way it looks, and the horizon stays where the player put it.
float tilt() { return std::clamp(g->pitch + g->dip.at, -50 * kDegree, 80 * kDegree); }

// The eye stays on Ratchet's side of the water: over it while he floats, under it once he dives.
// It goes through once, gently, instead of lying in the surface.
void water(V pivot, std::int32_t state) {
    const float surface = read<float>(g->mod->relocate(kHero) + kHeroWater);
    const float now = g->pitch, eye = pivot.z + std::sin(now) * g->boom;
    float wanted = eye;
    if (state >= 0x33 && state <= 0x35) {
        wanted = std::min(eye, surface - kDry);
    } else if (afloat(state) || (state == 0x12 && g->afloat)) {
        wanted = std::max(eye, surface + kDry);
    }
    float more = 0;
    if (wanted != eye && std::isfinite(surface) && std::fabs(surface - pivot.z) < 12.f) {
        more = std::asin(std::clamp((wanted - pivot.z) / std::max(g->boom, 2.5f), -0.6f, 0.9f)) - now;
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

float narrow();

// The distance kept here before the walls count.
float kept() {
    if (through()) {
        return g->distance;
    }
    return g->distance - (g->distance - std::min(kLeast, g->distance)) * narrow();
}

// Over the shoulder and back, as asked: the distance goes in proportion, the walls count after it.
V shoulder(V pivot) {
    g->asked = std::max(g->asked - 1, 0);
    g->over.follow(g->asked > 0 ? 1.f : 0.f, 0.30f);
    if (g->asked == 0 && g->over.at < 0.002f) {
        g->over.snap(0);
    }
    const float k = g->over.at, before = g->reach;
    const float own = kept();
    g->reach = own * std::pow(std::min(g->close, own) / own, k);
    g->boom = std::max(g->boom * g->reach / before, kNearest);
    if (k == 0) {
        g->beside.snap(0);
        return pivot;
    }
    pivot.z += g->up * k;
    const float way = g->side < 0 ? -1.f : 1.f, all = std::fabs(g->side) + kMargin;
    const V right{std::sin(g->yaw) * way, -std::cos(g->yaw) * way, 0};
    const float free = through() ? all - kMargin : std::max(clear(pivot, pivot + right * all) * all - kMargin, 0.f);
    g->beside.follow(free, free < g->beside.at ? 0.10f : 0.35f);
    return pivot + right * (std::min(g->beside.at, free + 0.2f) * k);
}

// 0 in the open, 1 in the narrowest places.
float narrow() {
    const float least = std::min(kSmallest, g->distance - 0.1f);
    return std::clamp((g->distance - g->size.at) / (g->distance - least), 0.f, 1.f);
}

// The size of the place he is in, from the width between its walls and not from where he stands in
// it: neither turning nor crossing the room changes the distance.
void survey(V pivot) {
    if (through()) {
        g->size.snap(0);
        return;
    }
    constexpr int kHalf = kWays / 2;
    const bool first = g->size.at == 0;
    for (int n = 0; n < (first ? kWays : 6); ++n) {
        const float a = 2 * kPi * static_cast<float>(g->surveyed) / kWays;
        g->around[g->surveyed] = clear(pivot, pivot + V{std::cos(a), std::sin(a), 0} * kFar) * kFar;
        g->surveyed = (g->surveyed + 7) % kWays;  // spread around him
    }
    float width[kHalf];
    for (int i = 0; i < kHalf; ++i) {
        const float a = g->around[i], b = g->around[i + kHalf];
        // One wall is not a room: open on the other side, there is all the width one wants.
        width[i] = std::max(a, b) > kFar * 0.95f ? kFar : (a + b) / 2;
    }
    std::nth_element(width, width + static_cast<int>(kHalf * kQuantile), width + kHalf);
    const float asks = std::clamp(width[static_cast<int>(kHalf * kQuantile)] * kFill, std::min(kSmallest, g->distance), g->distance);
    if (first) {
        g->place = asks, g->size.snap(asks);
        g->boom = std::min(g->boom, asks);
    }
    // Another size only when it is clearly another place, and for good.
    const bool other = std::fabs(asks - g->place) > g->place * 0.15f || (asks == g->distance && g->place < asks);
    g->moved = other ? g->moved + 1 : 0;
    if (g->moved > 30) {
        g->place = asks, g->moved = 0;
    }
    g->size.follow(g->place, kSettle);
}

// He drops past an edge that would come between: the camera stays up there and watches him go down.
void watch_fall(V hero, V head, std::int32_t state) {
    if (through()) {
        g->watching = false, g->z_before = g->soft_z.at;
        return;
    }
    const float lag = g->soft_z.at - hero.z;
    // A swing of the wrench holds him up for a moment, and the game then calls it standing: he has
    // landed once his height stays the same.
    g->hung = g->falling ? 0 : g->hung + 1;
    if (g->falling || (g->watching && (airborne(state) || g->still < 8) && g->hung < 60)) {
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
            g->aim.snap(0);
            g->boom = std::clamp(room(head, g->yaw, tilt()), kNearest, g->reach);
            g->zoom = 0, g->buried = false;
        }
    }
    g->z_before = g->soft_z.at;
}

// The distance the walls leave. It is a smooth shape around him, and the camera slides along that
// shape: a turn brings it nearer in proportion to the turn, a step in proportion to the step, and
// when nobody moves nothing moves. Backing onto a wall, the camera just stands still.
void reach(V pivot, float over_floor) {
    const float pitch = tilt();
    if (through()) {
        // The player's distance, whatever stands there. Only looking up brings the eye nearer, by as
        // much as he looks up: it would go under the ground.
        const float low = std::sin(-pitch);
        const float most = low > 0.01f ? std::max(over_floor - kOffFloor, 0.5f) / low : 1e3f;
        const float to = std::clamp(std::min(g->reach, most), kNearest, g->reach);
        Spring log{std::log(g->boom), g->zoom};
        log.follow(std::log(to), 0.15f);
        g->boom = std::exp(log.at), g->zoom = log.speed, g->nearer = 0, g->hold = 0, g->hidden = 0;
        return;
    }
    float raw[kWays], wide[kWays];
    for (int i = 0; i < kWays; ++i) {
        raw[i] = std::max(room(pivot, 2 * kPi * static_cast<float>(i) / kWays, pitch), kNearest);
    }
    // Thin things (a post, a rail) do not count: they pass in front of him.
    auto at = [](int i) { return (i + kWays) % kWays; };
    const float hard = std::clamp(room(pivot, g->yaw, pitch), kNearest, g->reach);
    const bool patient = g->hidden < 20;
    for (int i = 0; i < kWays; ++i) {
        wide[i] = std::max({raw[at(i - 1)], raw[i], raw[at(i + 1)]});
    }
    float closed[kWays];
    for (int i = 0; i < kWays; ++i) {
        closed[i] = patient ? std::min({wide[at(i - 1)], wide[i], wide[at(i + 1)]}) : raw[i];
    }
    auto shape = [&closed](float yaw) {
        const float here = wrap(yaw) / (2 * kPi) * kWays;
        float least = g->reach;
        for (int i = 0; i < kWays; ++i) {
            const float off = std::fabs(std::remainder(here - static_cast<float>(i), static_cast<float>(kWays))) * 2 * kPi / kWays;
            least = std::min(least, closed[i] * std::exp(kSlope * off));
        }
        return least;
    };
    // The spring is a little late: ask it for where the turn and the run will be by then.
    float soft = shape(g->yaw + g->yaw_rate * kIn), solid = g->reach;
    const float here = wrap(g->yaw) / (2 * kPi) * kWays;
    for (int i = 0; i < kWays; ++i) {
        if (std::fabs(std::remainder(here - static_cast<float>(i), static_cast<float>(kWays))) < 1) {
            solid = std::min(solid, closed[i]);
        }
    }
    const bool thin = patient && hard < solid * 0.95f;
    if (!thin) {
        soft = std::min(soft, hard);
    }
    // What his run brings: early enough to be there without a rush.
    if (length(g->run) > 0.01f) {
        for (const float ticks : {6.f, 14.f, 24.f, 36.f}) {
            const V on = g->run * ticks;
            const V then = pivot + on * std::max(clear(pivot, pivot + on * 1.2f) - 0.1f, 0.f);
            float seen = 0;
            for (const float side : {-0.13f, 0.f, 0.13f}) {
                seen = std::max(seen, room(then, g->yaw + side, pitch));
            }
            soft = std::min(soft, std::max(seen, kNearest) * std::exp(kRush * std::max(ticks - kIn * 60, 0.f)));
        }
    }
    soft = std::clamp(soft, kNearest, g->reach);
    g->hidden = hard < g->boom * 0.98f ? g->hidden + 1 : std::max(g->hidden - 1, 0);
    // Out again only once the way has been free for a while: no pumping along a row of pillars.
    g->hold = soft < g->boom * 1.02f ? kHold : std::max(g->hold - 1, 0);
    const float before = g->boom;
    Spring log{std::log(g->boom), g->zoom};
    if (soft < g->boom || g->hold == 0) {
        log.follow(std::log(soft), soft < g->boom ? kIn : kOut);
    } else {
        log.follow(log.at, 0.15f);
    }
    g->boom = std::exp(log.at), g->zoom = log.speed;
    // Something came between all the same: past it soon, but gathering speed rather than at once.
    float nearer = std::log(before / g->boom);
    if (!thin && g->boom > hard) {
        const float most = std::max(nearer, std::min(std::max(g->nearer, 0.f) + kEase, kCatch));
        const float all = std::min(std::log(before / hard), most);
        if (all > nearer) {
            nearer = all;
            g->boom = before * std::exp(-all);
            g->zoom = -all / kTick;
        }
    }
    g->nearer = nearer;
    g->boom = std::clamp(g->boom, kNearest, g->reach);
}

// Tells the renderer what may not hide him: always a narrow way to him, and nearly the whole picture
// once a wall is in between.
void open_walls(V eye, V hero) {
    if (!through()) {
        see_through::off();
        return;
    }
    const V middle = hero + V{0, 0, 0.9f}, way = middle - eye;
    const float flat = std::max(std::hypot(way.x, way.y), 0.01f);
    const V side{way.y / flat * 0.5f, -way.x / flat * 0.5f, 0};
    int hidden = 0;
    for (const V at : {middle, middle + side, middle - side, middle + V{0, 0, 0.7f}, middle - V{0, 0, 0.4f}}) {
        hidden += clear(at, eye) < 0.98f ? 1 : 0;
    }
    // A post or a rail opens only what it covers.
    const float now = hidden >= 4 ? 1.f : static_cast<float>(hidden) * 0.06f;
    if (now >= g->cover) {
        g->cover = now, g->covered = kOpenHold;
    } else if (--g->covered <= 0) {
        g->cover = now;
    }
    g->open.follow(g->cover, g->cover > g->open.at ? kOpenIn : kOpenOut);
    const float e[3] = {eye.x, eye.y, eye.z}, h[3] = {middle.x, middle.y, middle.z};
    see_through::set(e, h, std::min(hero.z, g->soft_z.at), std::clamp(g->open.at, 0.f, 1.f));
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
    std::snprintf(line, sizeof line, "V h=%.3f,%.3f,%.3f e=%.3f,%.3f,%.3f f=%.5f,%.5f,%.5f st=%d ok=%d vis=%.2f boom=%.3f",
                  read<float>(h + 0x80), read<float>(h + 0x84), read<float>(h + 0x88), eye.x, eye.y, eye.z,
                  forward.x, forward.y, forward.z, read<std::int32_t>(h + kHeroState), shown, g->open.at, g->boom);
    g->mod->info(line);
#endif
    if (shown) {
        if (!g->on) {
            g->mod->camera_visibility_bypass(true);
            g->looks_through = true;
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
    watch_fall(hero, head, state);
    V pivot{g->soft_x.at, g->soft_y.at, g->soft_z.at + g->height.at};
    pivot = pivot - V{std::cos(g->yaw), std::sin(g->yaw), 0} * trailing();
    const float open = through() ? 1.f : clear(head, pivot);
    const float slack = open < 1 ? open * 0.8f : 1.f;
    g->slack.follow(slack, slack < g->slack.at ? 0.16f : 0.5f);
    pivot = head + (pivot - head) * std::clamp(g->slack.at, 0.f, 1.f);
    survey(head);
    pivot = shoulder(pivot);
    water(pivot, state);
    const bool swims = state >= 0x33 && state <= 0x35;
    reach(pivot, swims ? 1e3f : pivot.z - g->soft_z.at);
    V eye = pivot - looking(g->yaw, tilt()) * g->boom;
    // Very near, it slips down to the height of his head, or he would leave the picture below. Straight
    // down: the horizon does not move.
    const float close = std::clamp(1 - g->boom / kOver, 0.f, 1.f) * (1 - std::clamp(g->over.at, 0.f, 1.f));
    const float sink = kSink * close, free = clear(eye, eye - V{0, 0, sink + kMargin}) * (sink + kMargin) - kMargin;
    g->sunk.follow(std::max(std::min(free, sink), 0.f), 0.12f);
    eye.z -= g->sunk.at;
    // Only where it stays up on an edge while he falls, or he would be lost.
    const float below = g->watching ? std::max(pivot.z - head.z - 2.5f, 0.f) : 0.f;
    g->aim.follow(std::min(std::atan2(below, std::max(g->boom, 3.f)), kMaxAim), 0.6f);
    const V forward = looking(g->yaw, std::min(tilt() + g->aim.at, 80 * kDegree));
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
        open_walls(g->seen_eye, hero);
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
        const float part = (push - kDeadzone) / (1 - kDeadzone), usual = std::pow(part, 1.5f);
        const float fine = kFineStart * part + (1 - kFineStart) * std::pow(part, kFineBend);
        const float strength = usual + (fine - usual) * g->precision * std::clamp(g->over.at, 0.f, 1.f);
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
    g->see_through = g->mod->setting<bool>("see_through");
    g->distance = kOwnDistance * whole("distance", 80, 200) / 100;
    g->turn_speed = whole("turn_speed", 40, 360) * kDegree;
    g->tilt_speed = whole("tilt_speed", 30, 240) * kDegree;
    g->steadiness = whole("steadiness", 0, 200) / 100;
    g->precision = whole("precision", 0, 100) / 100;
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
    see_through::install();
    settings();
    mod.on_settings([] { settings(); });
    mod.on_pad(pad);
    mod.on_frame([] {
        if (g->on && !on_foot()) {
            let_go();
        }
        close_walls();
#ifdef CALM_CAMERA_TRACE
        see_through::report();
#endif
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

OPENRAC_MOD_CPP("calm-camera", "0.12.1", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() {
    if (g) {
        let_go();
        g->mod->camera_visibility_bypass(false);
        see_through::leave();
        g.reset();
    }
}
