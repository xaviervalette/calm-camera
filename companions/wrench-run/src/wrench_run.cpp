// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wrench on the Run: Ratchet & Clank (NTSC-U) with the wrench thrown on the move.
//
// The game throws the wrench in a state of its own (WRENCH_THROW), which holds Ratchet still from
// the first frame until the catch, and takes aim crouched, where he cannot walk. The wrench itself
// needs neither: once let go it flies, turns round and comes to wherever his hand is. So:
//   - L2 held with the wrench in hand aims it, while he is free to move: a reticle
//     shows where the wrench would go. R1 crouches as ever;
//   - L2 with Square throws, on the ground and in the air. He stays in the state he is in; the
//     game's own throwing animation plays on his upper body, in the layer the game uses for its
//     weapons; the wrench is let go by the game's own code, given one tick's look at the throw.
//   - while L2 is held the camera comes over his right shoulder (Calm Camera's service does it) and he
//     faces where it looks, the left stick moving him any way (Enhanced movement's strafe does it,
//     asked with the button it has for that, L2).
//
// Structure offsets are those of OpenRAC's rac1-decomp (hero.h, moby.h, moby_anim.h, item_def.h).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "openrac/games/rac1.hpp"
#include "openrac/mod.hpp"
#include "calm_camera_service.h"

namespace {

constexpr std::uint32_t kHero = 0x0013F350u, kLevelMode = 0x0015F5C4u, kItemDefs = 0x00179AC0u;
// Hero
constexpr std::uint32_t kPos = 0x80u, kYaw = 0x98u, kVelocity = 0xE0u, kMoveYaw = 0x180u;
constexpr std::uint32_t kUsingTicks = 0x1BCu, kAir = 0x30Eu;
constexpr std::uint32_t kMelee = 0xA54u, kLocked = 0xA58u, kLatch = 0xA64u, kFlip = 0xA7Cu;
constexpr std::uint32_t kChanging = 0xA9Cu, kFrame = 0xAA8u, kFrameStep = 0xAACu;
constexpr std::uint32_t kLayer = 0xD08u, kLayerFade = 0xD14u;
constexpr std::uint32_t kWrenchMoby = 0x1090u, kThrown = 0x1090u + 0x1Au, kSlotState = 0x1090u + 0x24u;
constexpr std::uint32_t kSlotItem = 0x1090u + 0x28u;
constexpr std::uint32_t kIce = 0x12E2u, kWading = 0x20A9u;
constexpr std::uint32_t kSlip = 0x12EAu, kMagnet = 0x308u;
constexpr std::uint32_t kState = 0x2084u, kMode = 0x208Cu, kPrev = 0x2090u, kVehicle = 0x20A4u;
constexpr std::uint32_t kUsing = 0x20A8u, kUsingHeld = 0x20AAu, kNoItems = 0x20ACu, kGravity = 0x20B3u;
constexpr std::uint32_t kStick = 0x229Cu;
// Moby and its animation layer
constexpr std::uint32_t kMobyPos = 0x10u, kMobySize = 0x100u, kMobyState = 0x20u, kMobyFlags = 0x34u;
constexpr std::uint32_t kMobyVars = 0x78u, kMobyIndex = 0xACu;
constexpr std::uint16_t kIsTarget = 0x1000;
constexpr std::uint32_t kLayerFrame = 0x20u, kLayerNext = 0x21u, kLayerSeq = 0x23u, kLayerSpeed = 0x28u;
constexpr std::uint32_t kLayerWeight = 0x08u, kLayerRate = 0x2Cu, kLayerJoints = 0u, kLayerCount = 2u, kLayerList = 0xCu;
constexpr std::uint32_t kMobyClass = 0x24u, kJointLists = 0x1Cu, kBody = 0x2080u;
constexpr std::uint32_t kWay = 0x40u, kSpeed = 0x60u, kNearWall = 0x76u;  // the thrown wrench's
constexpr std::uint32_t kItemSize = 0x4Cu, kMoveAnim = 0x28u;

constexpr std::int32_t kWrench = 0x08, kReady = 2;
constexpr std::int32_t kIdle = 0, kRun = 2, kCrouch = 4;
constexpr std::int32_t kCombo = 0x13, kSlam = 0x14, kThrow = 0x15;
constexpr std::int32_t kThrusterSlam = 0x22, kStandingUse = 0x23;
constexpr std::int32_t kModeAttack = 6;
constexpr std::int32_t kThrowAnim = 26;
constexpr std::int16_t kUpperBody = 10;  // of Ratchet's joint lists: the chest and all that hangs on it

constexpr int kFirstKey = 11, kLastKey = 18;  // of the throwing animation
constexpr int kBlend = 5;       // ticks from the running arm to the throwing one
constexpr int kLetGo = 15;      // ticks from the press to the wrench leaving
// Standing there is nothing to hide the wind-up: the arm starts well into it and lets go at once.
#ifndef QUICK_KEY
#define QUICK_KEY 15
#define QUICK_LETGO 4
#define QUICK_WEIGHT 0.25f
#endif
constexpr int kQuickKey = QUICK_KEY, kQuickBlend = 3, kQuickLetGo = QUICK_LETGO;
constexpr float kQuickWeight = QUICK_WEIGHT;
constexpr int kTurns = 12;      // ticks he may take to turn to where he throws, standing
constexpr int kTogether = 7;    // ticks Square may come before L2 and still be a throw
constexpr int kWants = 24;      // ticks a press waits for the wrench to be in his hand and free
constexpr float kWindUp = 2.2f; // how fast the arm goes back, against the standing throw
constexpr float kWeight = 0.55f; // of the throw over the running: all of it has him bent double
constexpr float kGain = 0.2f;    // what the game adds to a layer's weight each tick, up to 1
constexpr float kPushed = 0.22f;
constexpr float kDegree = 3.14159265f / 180;
constexpr float kReach = 8.f;   // how far the wrench gets from him
constexpr float kNear = 4 * kDegree;  // how far from the reticle an enemy or a crate may be
constexpr float kInto = 0.4f;         // how far below the ground it is sent, or the game would hold it up
constexpr float kThrough = 0.7f;      // what is hit is hit by going this far into it
constexpr float kShoulderUp = -0.3f;  // the point looked at, against Calm Camera's usual one
constexpr float kShoulderTurn = 0.7f; // the right stick's speed there
constexpr int kLinger = 18;           // ticks the camera stays there after L2: no to and fro between two throws
constexpr std::uint8_t kFlies = 10, kReturns = 11;  // the wrench's states once let go

struct V {
    float x = 0, y = 0, z = 0;
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float k) { return {a.x * k, a.y * k, a.z * k}; }
V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(V a) { return std::sqrt(dot(a, a)); }
V unit(V a) { return a * (1 / std::max(length(a), 1e-4f)); }

struct State {
    openrac::Mod* mod = nullptr;
    const calm_camera_shoulder* camera = nullptr;  // Calm Camera's, when it is there
    bool enabled = true, aim = true, reticle = true, shoulder = true, strafe = true;
    float side = 1.4f, distance = 3.7f;
    float brake = 0.5f, braking = 0;  // the stick slower on an enemy: at most, and now 0 to 1
    int linger = 0;           // ticks left over the shoulder
    bool inside = false;      // in a call of the mod's own
    int throwing = 0;         // ticks since the throw began, 0: not throwing
    bool for_throw = false;   // Square was last pressed with L2 held: never a swing, even once L2 is let go
    int pressed = 1000;       // ticks since Square went down
    bool quick = false;       // this throw is a standing one
    int turn = 0;             // ticks left to turn to it
    int want = 0;             // ticks left for a press that has not become a throw
    std::int32_t lent = -1;   // his mode of moving, while the game is shown another (ask_for_throw)
    bool ours = false;        // the arm's layer is the mod's
    bool l2 = false, square = false;  // as the player holds them
    int since = 1000;         // ticks since L2 went down
    bool free = false;        // L2 aims now: the game does not see it
    bool ringing = false;     // Triangle held: the weapon ring
    bool guns = false;        // Shoulder Aim is there: it shows where his other weapons aim
    bool strafes = false;     // Enhanced movement is there: L2 is its strafe
    bool gun = false;         // L2 held with a weapon out: that is what he aims
    bool aiming = false, on_target = false, sighted = false;
    V way{1, 0, 0}, point;    // where the wrench would go, and get to
    bool guided = false;      // in the air on its way to `goal`
    V goal;
    float shown = 0, red = 0; // the reticle's strength and colour
    int ring = 0, halo = 0;   // its pictures
#ifdef WRENCH_RUN_TRACE
    long tick = 0, left = 0;  // left: the last tick with the wrench in hand
#endif
};
std::unique_ptr<State> g;

bool valid(std::uint32_t p) { return p >= 0x10000u && p < 0x02000000u - 0x3000u && p % 4 == 0; }
template <class T>
T read(std::uint32_t p) { return g->mod->memory().read<T>(p); }
template <class T>
void write(std::uint32_t p, T v) { g->mod->memory().write<T>(p, v); }
std::uint32_t hero() { return g->mod->relocate(kHero); }
template <class T>
T h(std::uint32_t at) { return read<T>(hero() + at); }
template <class T>
void set(std::uint32_t at, T v) { write<T>(hero() + at, v); }

// The parts of the hero that a state's code works on, as they are now; put back when it goes.
class Kept {
public:
    Kept() {
        for (std::size_t i = 0; i < words_.size(); ++i) {
            words_[i] = h<std::uint32_t>(at(i));
        }
    }
    ~Kept() {
        for (std::size_t i = 0; i < words_.size(); ++i) {
            set<std::uint32_t>(at(i), words_[i]);
        }
    }
    Kept(const Kept&) = delete;
    Kept& operator=(const Kept&) = delete;

private:
    static constexpr std::uint32_t kFirst = 0x80u, kFirstEnd = 0xAC0u, kSecond = 0x2084u, kSecondEnd = 0x20B8u;
    static constexpr std::size_t kSplit = (kFirstEnd - kFirst) / 4;
    static std::uint32_t at(std::size_t i) {
        return static_cast<std::uint32_t>(i < kSplit ? kFirst + 4 * i : kSecond + 4 * (i - kSplit));
    }
    std::array<std::uint32_t, kSplit + (kSecondEnd - kSecond) / 4> words_{};
};

bool playing() {
    return g->enabled && g->mod->loaded_level() >= 0 && g->mod->play_status().phase == OPENRAC_PLAY_PLAYING
           && read<std::int32_t>(g->mod->relocate_level(0, kLevelMode)) == 0 && h<std::uint8_t>(kVehicle) == 0;
}
std::uint32_t wrench() {
    const auto m = h<std::uint32_t>(kWrenchMoby);
    return h<std::int32_t>(kSlotItem) == kWrench && h<std::int32_t>(kSlotState) == kReady && valid(m) ? m : 0;
}
bool away() { return h<std::uint8_t>(kThrown) != 0; }
V read_v(std::uint32_t p) { return {read<float>(p), read<float>(p + 4), read<float>(p + 8)}; }

// He may aim and throw in this mode of moving: on foot and in the air, not hurt, hanging or swimming.
bool free_mode() {
    const auto mode = h<std::int32_t>(kMode);
    return mode <= 2 || mode == 4 || mode == 5 || mode == 0xC;
}
// And here: not on a magnet's path or a slide, which have moves of their own.
bool free_place() {
    return h<std::uint8_t>(kGravity) == 0 && h<std::int16_t>(kMagnet) == 0 && h<std::uint8_t>(kSlip) == 0
           && h<std::uint8_t>(kNoItems) == 0;
}

std::uint32_t layer() {
    const auto l = g->ours ? h<std::uint32_t>(kLayer) : 0;
    return valid(l) && read<std::uint8_t>(l + kLayerSeq) == kThrowAnim ? l : 0;
}
void drop_layer() {
    if (layer() != 0) {
        set<std::int32_t>(kLayerFade, 1);
        set<std::uint8_t>(kUsing, 0), set<std::uint8_t>(kUsingHeld, 0);
    }
    g->ours = false;
}

// Starts the throwing animation on his arm. The game makes that layer when he starts to run with a
// weapon in use, from the weapon's row: for one call the wrench has such a row, and he "starts".
template <class Enter>
void start_layer(Enter enter) {
    if (h<std::uint32_t>(kLayer) != 0) {
        return;
    }
    const auto row = g->mod->relocate_level(0, kItemDefs) + kWrench * kItemSize;
    const auto anim = read<std::int32_t>(row + kMoveAnim);
    write<std::int32_t>(row + kMoveAnim, kThrowAnim);
    {
        const Kept kept;
        set<std::uint8_t>(kUsing, 1), set<std::uint8_t>(kUsingHeld, 1);
        set<std::int32_t>(kState, kIdle);
        // In water and on ice the game changes the whole body's animation here, even when told not to:
        // under a jump that began there, the jump would go on to frames the other one does not have.
        const auto ice = h<std::uint8_t>(kIce);
        set<std::uint8_t>(kWading, 0), set<std::uint8_t>(kIce, 0);
        g->inside = true;
        enter(kRun, 0);
        g->inside = false;
        set<std::uint8_t>(kIce, ice);
    }
    write<std::int32_t>(row + kMoveAnim, anim);
    g->ours = true;
    if (const auto l = layer()) {
        // The layer the game made is for one arm: the rest of the upper body turns with the throw.
        const auto lists = read<std::uint32_t>(read<std::uint32_t>(h<std::uint32_t>(kBody) + kMobyClass) + kJointLists);
        const auto list = valid(lists) && read<std::int32_t>(lists) > kUpperBody ? read<std::uint32_t>(lists + 4 + 4 * kUpperBody) : 0;
        if (valid(list)) {
            write<std::int16_t>(l + kLayerJoints, kUpperBody);
            write<std::int16_t>(l + kLayerCount, read<std::uint8_t>(list + 2));
            write<std::uint32_t>(l + kLayerList, list + read<std::uint8_t>(list) + 4);
        }
        write<std::uint8_t>(l + kLayerNext, static_cast<std::uint8_t>(g->quick ? kQuickKey : kFirstKey));
        write<float>(l + kLayerRate, 1.f / ((g->quick ? kQuickBlend : kBlend) * kWindUp));
        write<float>(l + kLayerSpeed, kWindUp);
        set<std::uint8_t>(kUsing, 1), set<std::uint8_t>(kUsingHeld, 0);
        set<std::int32_t>(kUsingTicks, 60);  // or he would stop to use it, his stick not pushed far
    }
}

// The game's address of the moby in `slot`: they lie in one array, Ratchet's own among them.
std::uint32_t moby(int slot) {
    const auto body = h<std::uint32_t>(kBody);
    if (slot < 0 || !valid(body)) {
        return 0;
    }
    const auto at = body + (static_cast<std::uint32_t>(slot) - read<std::uint32_t>(body + kMobyIndex)) * kMobySize;
    return valid(at) ? at : 0;
}
bool line(V a, V b, openrac_line_hit& hit) {
    const float from[3] = {a.x, a.y, a.z}, to[3] = {b.x, b.y, b.z};
    const auto body = h<std::uint32_t>(kBody);
    const int self = valid(body) ? read<std::int32_t>(body + kMobyIndex) : -1;
    return g->mod->collision_line(from, to, hit, OPENRAC_LINE_LEVEL | OPENRAC_LINE_MOBYS, self) && hit.hit;
}

// The view on the screen. On some levels the engine goes on telling of the game's own camera while
// Calm Camera shows another, so that is asked first.
bool view(V& eye, V& forward) {
    float e[3], f[3];
    if (g->camera != nullptr && g->camera->view(e, f) >= 0) {
        eye = {e[0], e[1], e[2]}, forward = unit({f[0], f[1], f[2]});
        return true;
    }
    openrac_camera c{};
    c.size = sizeof c;
    if (!g->mod->camera_view(c)) {
        return false;
    }
    eye = {c.eye[0], c.eye[1], c.eye[2]}, forward = unit({c.forward[0], c.forward[1], c.forward[2]});
    return true;
}

// How much the stick slows, 0 to 1: the reticle on an enemy or close by. It only ever slows what the
// player does; the view never moves for it.
float slowed(V eye, V forward, V hand, float reach) {
    constexpr float kAround = 4.5f * kDegree, kHalf = 0.45f;
    constexpr int kCrates[] = {500, 501, 502, 505, 511};  // targets to the game, not to be braked for
    const float his = std::max(dot(hand - eye, forward), 0.f);
    float most = 0;
    for (const auto& m : g->mod->moby_list()) {
        const V middle{m.position[0], m.position[1], m.position[2] + 0.6f}, seen = middle - eye;
        const float deep = dot(seen, forward);
        if (m.state >= 0x80 || deep < his + 0.7f || length(middle - hand) > reach
            || std::find(std::begin(kCrates), std::end(kCrates), m.oclass) != std::end(kCrates)) {
            continue;
        }
        const float off = std::acos(std::clamp(deep / length(seen), -1.f, 1.f)) - std::atan2(kHalf, deep);
        const float near = std::clamp(1 - off / kAround, 0.f, 1.f);
        const auto at = near > most ? moby(m.slot) : 0;
        if (at == 0 || (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) == 0) {
            continue;
        }
        openrac_line_hit hit{};
        if (!line(hand, middle, hit) || hit.moby == m.slot) {
            most = near;
        }
    }
    return most * most * (3 - 2 * most);
}

// Works out where the wrench would go: for what the reticle shows, or for an enemy or a crate near it.
void take_aim() {
    V eye, forward;
    if (!view(eye, forward)) {
        g->way = {std::cos(h<float>(kYaw)), std::sin(h<float>(kYaw)), 0};
        g->point = read_v(hero() + kPos) + V{0, 0, 0.9f} + g->way * kReach;
        g->on_target = false;
        return;
    }
    const V side = unit(cross(forward, {0, 0, 1})), up = cross(side, forward);
    const V hand = read_v(hero() + kPos) + V{0, 0, 0.9f};
    const float his = std::max(dot(hand - eye, forward), 0.f);
    // The middle of the picture, from beside him on: nothing between the camera and Ratchet counts.
    const V start = eye + forward * (his + 0.5f);
    V goal = eye + forward * (his + kReach);
    openrac_line_hit hit{};
    g->on_target = false;
    if (line(start, goal, hit)) {
        const auto at = moby(hit.moby);
        g->on_target = at != 0 && (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) != 0;
        // Into it, the ground too: the game then makes the wrench strike it, and turn back.
        goal = V{hit.point[0], hit.point[1], hit.point[2]} + forward * kThrough;
        if (hit.normal[2] > 0.5f && !g->on_target) {
            goal.z = std::min(goal.z, hit.point[2] - kInto);
        }
    }
    if (g->aim && !g->on_target) {
        float best = 1;
        for (const auto& m : g->mod->moby_list()) {
            const V at{m.position[0], m.position[1], m.position[2]};
            const float far = length(at - hand);
            if (m.state >= 0x80 || far > kReach + 1.5f || far < 1.f) {
                continue;
            }
            const auto p = moby(m.slot);
            if (p == 0 || (read<std::uint16_t>(p + kMobyFlags) & kIsTarget) == 0) {
                continue;
            }
            const V middle = at + V{0, 0, 0.5f}, seen = middle - eye;
            const float deep = dot(seen, forward);
            if (deep <= his) {
                continue;
            }
            const float beside = std::max(std::fabs(dot(seen, side)) - 0.4f, 0.f), below = std::max(std::fabs(dot(seen, up)) - 0.5f, 0.f);
            const float off = std::atan2(std::hypot(beside, below), deep) / kNear + far * 0.01f;
            if (off < best && (!line(hand, middle, hit) || hit.moby == m.slot)) {
                best = off, goal = middle + unit(middle - hand) * kThrough, g->on_target = true;
            }
        }
    }
    g->way = unit(goal - hand);
    g->point = goal;
}

// The game sends the wrench as far as it goes, along the ground if need be. It is turned round where
// the reticle was, and led there from where the hand let it go.
void guide() {
    if (!g->guided) {
        return;
    }
    const auto m = wrench();
    const auto vars = m != 0 ? read<std::uint32_t>(m + kMobyVars) : 0;
    if (!valid(vars) || !away() || read<std::uint8_t>(m + kMobyState) != kFlies) {
#ifdef WRENCH_RUN_TRACE
        g->mod->info("STRIKE");
#endif
        g->guided = false;
        return;
    }
    const V left = g->goal - read_v(m + kMobyPos);
    const float far = length(left);
    // Beyond it: nothing was in the way after all.
    if (far < 0.1f || dot(left, g->way) <= 0.02f) {
        write<float>(vars + kSpeed, 0);
        write<std::uint8_t>(m + kMobyState, kReturns);
        g->guided = false;
        return;
    }
    const V w = left * (1 / far);
    write<float>(vars + kWay, w.x), write<float>(vars + kWay + 4, w.y), write<float>(vars + kWay + 8, w.z);
    write<float>(vars + kSpeed, std::min(read<float>(vars + kSpeed), far));
}

// Lets the wrench go, by the game's own code: its movement for the throwing state, called at the
// frame where the hand opens, with everything else about him put back afterwards.
template <class Move>
void let_go(Move move) {
    const auto m = wrench();
    if (m == 0 || away() || read<std::uint8_t>(m + kMobyState) != 0) {
        return;
    }
    take_aim();
    const V speed = read_v(hero() + kVelocity);
    const float yaw = h<float>(kYaw);
    {
        const Kept kept;
        set<std::int32_t>(kState, kThrow), set<std::int32_t>(kMode, kModeAttack), set<std::int32_t>(kPrev, kRun);
        set<std::int32_t>(kLocked, 0), set<std::uint32_t>(kMelee, 0), set<std::int32_t>(kChanging, 0);
        set<float>(kFrame, 33.5f), set<float>(kFrameStep, 1);
        move();
    }
    if (!away()) {
        return;
    }
    set<std::int32_t>(kFlip, h<std::int32_t>(kFlip) == 0 ? 1 : 0);
    set<std::int32_t>(kLatch, 0);
    const auto vars = read<std::uint32_t>(m + kMobyVars);
    if (valid(vars)) {
        g->goal = g->point, g->guided = true;
        const V w = g->way = unit(g->goal - read_v(m + kMobyPos));
        write<float>(vars + kWay, w.x), write<float>(vars + kWay + 4, w.y), write<float>(vars + kWay + 8, w.z);
        // His own speed goes with it, or he would nearly catch it up on the way out.
        write<float>(vars + kSpeed, read<float>(vars + kSpeed) + std::max(0.f, speed.x * w.x + speed.y * w.y));
        if (w.x * std::cos(yaw) + w.y * std::sin(yaw) < 0.7f) {
            write<std::int16_t>(vars + kNearWall, 0);  // that wall is before him, not before the wrench
        }
    }
}

bool can_throw() {
    const auto m = wrench();
    return m != 0 && !away() && g->throwing == 0 && read<std::uint8_t>(m + kMobyState) == 0 && free_mode() && free_place();
}
// The game asks for a throw or a swing by itself in answer to Square, but in the air only in some
// jumps and late. Between his movement and that question it is shown him as running, which has it
// ask at once; the first answer, or the end of the tick, puts his mode back.
void ask_for_throw() {
    if (g->want != 0 && can_throw() && h<std::int32_t>(kMode) > 1) {
        g->lent = h<std::int32_t>(kMode);
        set<std::int32_t>(kMode, 1);
    }
}
void take_back() {
    if (g->lent >= 0) {
        set<std::int32_t>(kMode, g->lent);
        g->lent = -1;
    }
}

template <class Enter>
void begin(Enter enter) {
    g->throwing = 1, g->want = 0;
    g->quick = h<float>(kStick) <= kPushed;
    g->turn = g->quick ? kTurns : 0;
    start_layer(enter);
}

template <class Original>
std::int32_t enter(Original original, std::int32_t state, std::int32_t play) {
    take_back();
#ifdef WRENCH_RUN_TRACE
    const auto from = h<std::int32_t>(kState);
    g->mod->info("E " + std::to_string(g->tick) + " from " + std::to_string(from) + " to " + std::to_string(state) + " play " + std::to_string(play)
                 + " phase " + std::to_string(g->mod->play_status().phase) + " wrench " + std::to_string(wrench()) + " aims " + std::to_string(g->l2)
                 + " ring " + std::to_string(g->ringing) + " gun " + std::to_string(g->gun) + " veh " + std::to_string(h<std::uint8_t>(kVehicle)));
    // Tests: the first state asked for from a chosen tick of the throw (up to 100) or of the
    // wrench's flight becomes a hit taken.
    if (const char* at = std::getenv("WRENCH_RUN_HURT"); at != nullptr && playing() && !g->inside) {
        static bool done = false;
        const int n = std::atoi(at);
        if (!done && (n < 100 ? g->throwing >= n : away() && g->tick - g->left >= n - 100)) {
            done = true;
            g->mod->info("HIT at " + std::to_string(g->tick) + " throwing " + std::to_string(g->throwing));
            return original(0x16, 1);
        }
    }
#endif
    if (g->inside || !playing()) {
        return original(state, play);
    }
    const bool aims = g->l2 && g->free;
    if (aims && state == kCrouch) {
        return 0;
    }
    // A press for a throw is no slam of the Thruster-Pack's.
    if (state == kThrusterSlam && (g->l2 || g->want != 0 || g->throwing != 0)) {
        return 0;
    }
    if (wrench() == 0) {
        return original(state, play);
    }
    if (state == kCombo || state == kSlam || state == kThrow) {
        if (away() || g->throwing != 0) {
            return 0;  // nothing in his hand to swing
        }
        if (g->want != 0 && free_place()) {
            if (h<std::int32_t>(kMode) == kModeAttack) {
                original(h<float>(kStick) > kPushed ? kRun : kIdle, 1);
            }
            if (can_throw()) {
                begin([&](std::int32_t s, std::int32_t p) { original(s, p); });
            }
            return 0;
        }
        // The game remembers a press made while the wrench was away and would swing it once caught.
        if (g->for_throw || (g->l2 && !g->ringing && !g->gun)) {
            return 0;
        }
    }
    // The arm's layer looks like a weapon in use to the game, which has a pose for one used standing.
    if (state == kStandingUse && (g->throwing != 0 || layer() != 0)) {
        return 0;
    }
    return original(state, play);
}

// Turns him, standing, to where he throws.
void face_the_throw() {
    if (h<std::int32_t>(kState) != kIdle || h<float>(kStick) > kPushed || h<std::int16_t>(kAir) != 0) {
        return;
    }
    const float yaw = h<float>(kYaw);
    const float off = std::remainder(std::atan2(g->way.y, g->way.x) - yaw, 360 * kDegree);
    const float next = std::remainder(yaw + std::clamp(off * 0.3f, -0.25f, 0.25f), 360 * kDegree);
    set<float>(kYaw, next), set<float>(kMoveYaw, next);
}

template <class Original>
void move(Original original) {
    if (!playing()) {
        g->throwing = 0, g->want = 0, g->turn = 0, g->ours = false, g->aiming = false, g->guided = false;
        original();
        return;
    }
    g->aiming = g->l2 && g->free && !g->ringing && !g->gun && free_mode();
    if (g->aiming || g->throwing != 0) {
        take_aim();
    }
    guide();
    if (g->want != 0) {
        --g->want;
    }
    if (g->throwing != 0) {
        if (!free_mode() || wrench() == 0) {
            g->throwing = 0;
            drop_layer();
        } else if (++g->throwing > (g->quick ? kQuickLetGo : kLetGo)) {
            g->throwing = 0;
            let_go(original);
            if (const auto l = layer()) {
                write<float>(l + kLayerSpeed, 1);
            }
        }
    }
    if (g->turn > 0) {
        --g->turn;
        face_the_throw();
    }
    if (const auto l = layer(); l != 0 && h<std::int32_t>(kLayerFade) == 0) {
        write<float>(l + kLayerWeight, std::min(read<float>(l + kLayerWeight), (g->quick ? kQuickWeight : kWeight) - kGain));
    }
    // Until it is let go, the layer may still count from the frame his body was at.
    if (const auto l = layer(); l != 0 && g->throwing == 0 && read<std::uint8_t>(l + kLayerFrame) >= kLastKey) {
        drop_layer();
    }
    original();
    ask_for_throw();
}

void pad(int port, std::uint8_t* report, int size) {
    if (port != 0 || report == nullptr || size < 6) {
        return;
    }
    // Buttons are 0 while pressed. Triangle held is the weapon ring, L1 the first person.
    constexpr std::uint8_t kL2 = 0x01, kL1 = 0x04, kTriangle = 0x10, kSquare = 0x80;
    auto down = [&](std::uint8_t b) { return (report[1] & b) == 0; };
    // With another weapon in hand L2 aims that one.
    g->gun = down(kL2) && h<std::int32_t>(kSlotItem) != kWrench;
    const bool aims = down(kL2) && !g->gun, square = down(kSquare);
    g->since = aims && !g->l2 ? 0 : std::min(g->since + 1, 1000);
    const bool pressed = square && !g->square;
    g->l2 = aims, g->square = square;
    g->pressed = pressed ? 0 : std::min(g->pressed + 1, 1000);
    if (pressed) {
        g->for_throw = aims && !down(kTriangle);
    }
    g->free = playing() && !down(kL1) && free_place()
              && (free_mode() || h<std::int32_t>(kMode) == kModeAttack);
    if (!aims || !g->free) {
        return;
    }
    g->ringing = down(kTriangle);
    if (!g->strafe || !g->strafes) {
        report[1] |= kL2;  // the strafe of Enhanced movement is on L2
    }
    // The two pressed together, Square a moment early: the swing that began becomes the throw.
    if (g->since == 0 && g->pressed <= kTogether && !away() && g->throwing == 0 && !g->ringing && !g->gun) {
        g->for_throw = true, g->want = kWants;
    }
    // Only with the wrench in his hand: a press made while it flies would throw it again once caught,
    // perhaps after the player has stopped pressing.
    if (pressed && !away() && g->throwing == 0 && !g->ringing) {
        g->want = kWants;
    }
    if (g->want != 0 && g->want < kWants - 4) {
        // A press made while the wrench was not at hand is made again, as the game forgets it.
        report[1] = static_cast<std::uint8_t>(g->want % 2 == 0 ? report[1] | kSquare : report[1] & ~kSquare);
    }
}

// Whether he holds a weapon Shoulder Aim aims.
bool gun_out() {
    constexpr std::int32_t kGuns[] = {0x09, 0x0A, 0x0B, 0x0F, 0x10, 0x11, 0x13, 0x14, 0x15, 0x17, 0x19};
    return h<std::int32_t>(kSlotState) == kReady
           && std::find(std::begin(kGuns), std::end(kGuns), h<std::int32_t>(kSlotItem)) != std::end(kGuns);
}

void frame() {
    if (g->mod->loaded_level() >= 0) {
        take_back();
    }
    // From the first aim on as long as L2 is held, whatever he and the wrench do meanwhile.
    g->sighted = g->l2 && !g->ringing && !g->gun && playing() && (g->sighted || g->aiming);
    g->linger = g->sighted ? kLinger : playing() && !g->ringing && !g->gun ? std::max(g->linger - 1, 0) : 0;
    if (g->shoulder && g->camera != nullptr && g->linger > 0) {
        V eye, forward;
        const float slow = g->brake > 0 && view(eye, forward)
                               ? slowed(eye, forward, read_v(hero() + kPos) + V{0, 0, 0.9f}, kReach + 3) : 0.f;
        g->braking += std::clamp(slow - g->braking, -0.1f, 0.1f);
        g->camera->ask(g->side, kShoulderUp, g->distance, kShoulderTurn * (1 - g->brake * g->braking), 0);
    } else {
        g->braking = 0;
    }
    const float want = g->reticle && g->sighted && !(g->guns && gun_out()) ? 1.f : 0.f;
    g->shown += std::clamp(want - g->shown, -0.2f, 0.2f);
    g->red += ((g->on_target ? 1.f : 0.f) - g->red) * 0.35f;
}

// The reticle's picture: a ring with four marks and a dot, white, `grow` pixels thicker all round.
int picture(float grow) {
    constexpr int n = 128;
    std::vector<std::uint8_t> pixels(n * n * 4, 255);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float dx = x + 0.5f - n / 2.f, dy = y + 0.5f - n / 2.f, r = std::hypot(dx, dy);
            const float small = std::min(std::fabs(dx), std::fabs(dy)), big = std::max(std::fabs(dx), std::fabs(dy));
            const float ring = std::fabs(r - 38) - 2, dot = r - 3.5f;
            const float mark = std::max(small - 2, std::fabs(big - 46) - 7);
            const float d = std::min({ring, dot, mark}) - grow;
            pixels[(y * n + x) * 4 + 3] = static_cast<std::uint8_t>(255 * std::clamp(0.5f - d / (1 + grow * 0.5f), 0.f, 1.f));
        }
    }
    return g->mod->overlay_image_create(n, n, pixels.data());
}

void draw(void*, const openrac_overlay* o) {
    if (!g || g->shown <= 0.01f) {
        return;
    }
    constexpr float x = 256, y = 224;  // the middle of the picture
    const float size = 36 - 6 * g->red + 10 * (1 - g->shown);
    const auto other = static_cast<std::uint32_t>(255 - 200 * g->red);
    const auto alpha = static_cast<std::uint32_t>((150 + 50 * g->red) * g->shown), dark = static_cast<std::uint32_t>(75 * g->shown);
    openrac::overlay_image(o, g->halo, x, y, size, size, 0, dark);
    openrac::overlay_image(o, g->ring, x, y, size, size, 0, 0xFF000000u | other << 16 | other << 8 | alpha);
}

void settings() {
    g->enabled = g->mod->setting<bool>("enabled");
    g->aim = g->mod->setting<bool>("aim");
    g->reticle = g->mod->setting<bool>("reticle");
    g->shoulder = g->mod->setting<bool>("shoulder");
    g->strafe = g->mod->setting<bool>("strafe");
    g->brake = static_cast<float>(std::clamp<std::int64_t>(g->mod->setting<std::int64_t>("brake"), 0, 80)) / 100;
    g->side = static_cast<float>(std::clamp<std::int64_t>(g->mod->setting<std::int64_t>("side"), -200, 200)) / 100;
    g->distance = static_cast<float>(std::clamp<std::int64_t>(g->mod->setting<std::int64_t>("distance"), 20, 60)) / 10;
}

#ifdef WRENCH_RUN_TRACE
void trace() {
    if (g->mod->loaded_level() < 0) {
        return;
    }
    const auto body = h<std::uint32_t>(0x2080);
    if (!valid(body)) {
        return;
    }
    char line[900];
    V ve, vf;
    view(ve, vf);
    if (!away()) {
        g->left = g->tick;
    }
    const auto w = h<std::uint32_t>(kWrenchMoby);
    const auto l = h<std::uint32_t>(kLayer);
    auto f = [](std::uint32_t p) { return read<float>(p); };
    std::snprintf(line, sizeof line,
                  "T n=%ld st=%d mode=%d step=%d p=%.3f,%.3f,%.3f yaw=%.3f v=%.4f,%.4f gs=%.4f ts=%.4f stick=%.2f air=%d seq=%d fr=%.1f chg=%d loop=%d item=%d thrown=%d thr=%d "
                  "w=%d wp=%.3f,%.3f,%.3f ws=%.3f bk=%d lay=%x lseq=%d lfr=%d lw=%.2f hp=%d using=%d aim=%d tgt=%d way=%.3f,%.3f,%.3f pt=%.3f,%.3f,%.3f vz=%.4f pack=%d eye=%.3f,%.3f,%.3f fwd=%.5f,%.5f,%.5f shown=%.2f",
                  g->tick++, h<std::int32_t>(kState), h<std::int32_t>(kMode), h<std::int32_t>(0x2088), h<float>(0x80), h<float>(0x84),
                  h<float>(0x88), h<float>(kYaw), h<float>(kVelocity), h<float>(kVelocity + 4), h<float>(0x194), h<float>(0x190), h<float>(kStick),
                  h<std::int16_t>(kAir), read<std::uint8_t>(body + 0x53), h<float>(kFrame), h<std::int32_t>(kChanging), h<std::int32_t>(0xAB0),
                  h<std::int32_t>(kSlotItem), h<std::uint8_t>(kThrown), g->throwing, valid(w) ? read<std::uint8_t>(w + kMobyState) : -1,
                  valid(w) ? f(w + 0x10) : 0, valid(w) ? f(w + 0x14) : 0, valid(w) ? f(w + 0x18) : 0,
                  valid(w) && valid(read<std::uint32_t>(w + kMobyVars)) ? f(read<std::uint32_t>(w + kMobyVars) + kSpeed) : 0, read<std::uint8_t>(body + 0x50), l,
                  valid(l) ? read<std::uint8_t>(l + 0x23) : -1, valid(l) ? read<std::uint8_t>(l + 0x20) : -1, valid(l) ? f(l + 8) : 0,
                  h<std::int32_t>(0x22A8), h<std::uint8_t>(kUsing), g->aiming, g->on_target, g->way.x, g->way.y, g->way.z, g->point.x, g->point.y, g->point.z,
                  h<float>(kVelocity + 8), h<std::int32_t>(0x11A8u), ve.x, ve.y, ve.z, vf.x, vf.y, vf.z, g->shown);
    g->mod->info(line);
    static bool once = false;
    static bool given = false;
    if (const char* id = std::getenv("WRENCH_RUN_GIVE"); id != nullptr && !given && g->mod->play_status().phase == OPENRAC_PLAY_PLAYING) {
        given = true;
        for (int n = std::atoi(id); n > 0; n /= 100) {
            g->mod->original<openrac::rac1::Item_Give>()(n % 100, 1);
        }
    }
    if (!once && g->mod->play_status().phase == OPENRAC_PLAY_PLAYING) {
        once = true;
        const auto cls = read<std::uint32_t>(body + 0x24);
        const auto table = read<std::uint32_t>(cls + 0x1C);
        std::snprintf(line, sizeof line, "J joints=%d lists=%d row=%d", read<std::uint8_t>(cls + 8), read<std::int32_t>(table),
                      read<std::int32_t>(g->mod->relocate_level(0, kItemDefs) + kWrench * kItemSize + 0x10));
        g->mod->info(line);
        for (int i = 0; i < std::min(40, read<std::int32_t>(table)); ++i) {
            const auto at = read<std::uint32_t>(table + 4 + 4 * i);
            std::string s = "J list " + std::to_string(i) + ":";
            const int n = read<std::uint8_t>(at), k = read<std::uint8_t>(at + 2);
            s += " n=" + std::to_string(n) + " k=" + std::to_string(k) + " :";
            for (int j = 0; j < n + k + 4 && j < 90; ++j) {
                s += " " + std::to_string(read<std::uint8_t>(at + 4 + j));
            }
            g->mod->info(s);
        }
    }
}
#endif

void load(openrac::Mod& mod) {
    if (mod.game() != "rac1" || mod.version() != "ntsc") {
        throw openrac::Error("Wrench on the Run needs the NTSC-U Ratchet & Clank");
    }
    if (!mod.has_overlay_images() || !mod.has_collision_line() || !mod.has_camera()) {
        throw openrac::Error("Wrench on the Run needs a newer OpenRAC");
    }
    g = std::make_unique<State>();
    g->mod = &mod;
    settings();
    mod.on_settings([] { settings(); });
    g->ring = picture(0), g->halo = picture(3);
    if (mod.has_services()) {
        mod.on_mods_loaded([] {
            g->camera = g->mod->service<calm_camera_shoulder>("calm-camera/shoulder", 1);
            g->strafes = g->mod->loaded("rac1-enhanced-movement");
            g->guns = g->mod->loaded("shoulder-aim");
        });
    }
    mod.on_pad(pad);
    mod.on_overlay(draw);
    mod.on_frame([] { frame(); });
    mod.hook<openrac::rac1::Hero_EnterMoveState>(
        [](auto original, std::int32_t state, std::int32_t play) { return enter(original, state, play); });
    mod.hook<openrac::rac1::Hero_UpdateMovement>([](auto original) { move(original); });
#ifdef WRENCH_RUN_TRACE
    mod.hook<openrac::rac1::Item_Give>([](auto original, std::int32_t item, std::int32_t equip) { original(item, equip); });
    mod.on_frame([] { trace(); });
#endif
    mod.info("Wrench on the Run: ready");
}

}  // namespace

OPENRAC_MOD_CPP("wrench-run", "0.8.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() { g.reset(); }
