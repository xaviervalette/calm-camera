// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shoulder Aim: aims the weapons of Ratchet & Clank (NTSC-U) with a reticle, from over his shoulder.
//   - L2 held with a weapon ready brings the camera there (Calm Camera's service does it);
//   - R2 is then a fire button, as Circle is;
//   - each shot leaves for what the reticle shows. What he throws (bombs, mines, robots, decoys) is
//     thrown to land there, near or far, and a ring on the ground shows where it will: at the
//     reticle or, too far for his arm, as near to it as he can throw.
//
// The game's Blaster fires where Ratchet faces, level, unless it finds a target by itself. It asks
// for that target every tick (rac1.weapon.blaster.pick_target), which is where the aim is worked
// out here; the shot, a moby of its own, is then turned as it appears.
//
// Structure offsets are those of OpenRAC's rac1-decomp (moby.h, the Blaster's code).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "calm_camera_service.h"
#include "openrac/games/rac1.hpp"
#include "openrac/mod.hpp"

namespace {

constexpr float kDegree = 3.14159265f / 180;

constexpr std::uint32_t kHero = 0x0013F350u, kLevelMode = 0x0015F5C4u;
constexpr std::uint32_t kHeroBody = 0x2080u, kHeroVehicle = 0x20A4u, kHeroFrame = 0x20B3u;
constexpr std::uint32_t kSlotState = 0x1090u + 0x24u, kSlotItem = 0x1090u + 0x28u;
constexpr std::int32_t kReady = 2, kBlaster = 0x0F, kDevastator = 0x0B, kRyno = 0x17;
constexpr std::uint32_t kOwned = 0x0013D4C0u;
constexpr std::uint32_t kMobySize = 0x100u, kMobyPos = 0x10u, kMobyFlags = 0x34u, kMobyRot = 0x40u;
constexpr std::uint32_t kMobyVars = 0x78u, kMobyIndex = 0xACu, kMobyState = 0x20u;
constexpr std::uint16_t kIsTarget = 0x1000;
constexpr int kShotClass = 305;
constexpr std::uint32_t kShotGoalYaw = 0x18u, kShotGoalPitch = 0x1Cu, kShotLife = 0x24u, kShotFull = 0x26u;
constexpr float kShotTilt = -90 * kDegree;  // its shape's own, kept in its pitch between ticks
constexpr float kRange = 23.f;  // a shot's life: 35 ticks at 40 units a second
constexpr float kFar = 60.f;
constexpr int kLeaves = 30;     // ticks a throw may take to leave his hand, once the button is let go
constexpr float kMiddle = 0.5f; // of an enemy, above its feet

// What he throws: the moby, its state once it flies, where it keeps its velocity (units a tick), what
// it falls by each tick, and the game's own throw: its speed along the ground and up.
struct Thrown {
    std::int32_t item;
    int oclass;
    std::uint8_t flies;
    std::uint32_t velocity;
    float falls, along, up;
};
constexpr Thrown kThrown[] = {
    {0x0A, 121, 1, 0x00, 0.003055f, 0.1416f, 0.0915f},  // Bomb Glove
    {0x11, 74, 1, 0x00, 0.002720f, 0.0722f, 0.0744f},   // Mine Glove
    {0x14, 230, 2, 0x00, 0.002550f, 0.1416f, 0.0220f},  // Glove of Doom
    {0x19, 203, 2, 0x10, 0.002550f, 0.1416f, 0.0220f},  // Decoy Glove
};
// What leaves straight: Blaster, Devastator, R.Y.N.O., and those that follow the way he faces.
constexpr std::int32_t kStraight[] = {kBlaster, kDevastator, kRyno, 0x09, 0x10, 0x13, 0x15};
constexpr int kRocket = 153, kSalvo = 457;

struct V {
    float x = 0, y = 0, z = 0;
};
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(V a) { return std::sqrt(dot(a, a)); }
float up_angle(V a) { return std::atan2(a.z, std::hypot(a.x, a.y)); }

const Thrown* thrown(std::int32_t item) {
    for (const auto& t : kThrown) {
        if (t.item == item) {
            return &t;
        }
    }
    return nullptr;
}
bool aimed(std::int32_t item) {
    return thrown(item) != nullptr || std::find(std::begin(kStraight), std::end(kStraight), item) != std::end(kStraight);
}

struct State {
    openrac::Mod* mod = nullptr;
    const calm_camera_shoulder* camera = nullptr;
    bool enabled = true, plain = true;
    bool lend = true, lent = false;
    float distance = 3.7f, side = 1.4f, speed = 0.7f, assist = 3 * kDegree;
    float brake = 0.5f, braking = 0;  // the stick slower on an enemy: at most, and now 0 to 1
    bool aiming = false;     // L2 held, the Blaster ready
    bool on_target = false, in_range = true;
    V point;                 // what the reticle shows
    int target = -1;         // the enemy there, its slot
    int still = 0;           // ticks left for a throw to leave towards `point`, no longer aiming
    std::int32_t item = 0;   // the weapon aimed
    V land, normal{0, 0, 1}; // where a throw would come down
    std::vector<int> flying, before;  // what was already in the air, and there, a tick ago
    float shown = 0, red = 0;  // the reticle's strength and colour
    int ring = 0, halo = 0, spot = 0;  // its pictures, and the ring on the ground
};
std::unique_ptr<State> g;

bool valid(std::uint32_t p) { return p >= 0x10000u && p < 0x02000000u - 0x3000u && p % 4 == 0; }
template <class T>
T read(std::uint32_t p) { return g->mod->memory().read<T>(p); }
template <class T>
void write(std::uint32_t p, T v) { g->mod->memory().write<T>(p, v); }
V read_v(std::uint32_t p) { return {read<float>(p), read<float>(p + 4), read<float>(p + 8)}; }
std::uint32_t hero() { return g->mod->relocate(kHero); }

// The game's address of the moby in `slot`: they lie in one array, Ratchet's own among them.
std::uint32_t moby(int slot) {
    const auto body = read<std::uint32_t>(hero() + kHeroBody);
    if (slot < 0 || !valid(body)) {
        return 0;
    }
    const auto at = body + (static_cast<std::uint32_t>(slot) - read<std::uint32_t>(body + kMobyIndex)) * kMobySize;
    return valid(at) ? at : 0;
}

bool playing() {
    return g->enabled && g->camera != nullptr && g->mod->loaded_level() >= 0
           && g->mod->play_status().phase == OPENRAC_PLAY_PLAYING
           && read<std::int32_t>(g->mod->relocate_level(0, kLevelMode)) == 0
           && read<std::uint8_t>(hero() + kHeroVehicle) == 0 && read<std::uint8_t>(hero() + kHeroFrame) == 0;
}
bool ready() {
    return playing() && read<std::int32_t>(hero() + kSlotState) == kReady
           && aimed(read<std::int32_t>(hero() + kSlotItem));
}

// The view and whether it is over the shoulder enough to aim by.
bool view(V& eye, V& forward, float& over) {
    float e[3], f[3];
    over = g->camera != nullptr ? g->camera->view(e, f) : -1;
    if (over < 0) {
        return false;
    }
    eye = {e[0], e[1], e[2]}, forward = {f[0], f[1], f[2]};
    return true;
}

bool line(V a, V b, openrac_line_hit& hit) {
    const float from[3] = {a.x, a.y, a.z}, to[3] = {b.x, b.y, b.z};
    const auto body = read<std::uint32_t>(hero() + kHeroBody);
    const int self = valid(body) ? read<std::int32_t>(body + kMobyIndex) : -1;
    return g->mod->collision_line(from, to, hit, OPENRAC_LINE_LEVEL | OPENRAC_LINE_MOBYS, self) && hit.hit;
}

// What the reticle shows, for a weapon at `hand`: nothing between the camera and Ratchet counts.
void take_aim(V eye, V forward, V hand, bool enemies) {
    const V start = eye + forward * std::max(dot(hand - eye, forward) + 0.3f, 0.5f);
    g->point = start + forward * kFar, g->on_target = false, g->target = -1;
    openrac_line_hit hit{};
    if (line(start, g->point, hit)) {
        g->point = {hit.point[0], hit.point[1], hit.point[2]};
        const auto at = moby(hit.moby);
        g->on_target = at != 0 && (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) != 0;
        g->target = g->on_target ? hit.moby : -1;
    }
    float best = g->assist;
    for (const auto& m : g->mod->moby_list()) {
        if (!enemies || g->on_target || best <= 0) {
            break;
        }
        const auto at = moby(m.slot);
        const V middle{m.position[0], m.position[1], m.position[2] + kMiddle}, seen = middle - eye;
        const float deep = dot(seen, forward);
        if (at == 0 || m.state >= 0x80 || deep < dot(hand - eye, forward) + 1 || length(middle - hand) > 40
            || (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) == 0) {
            continue;
        }
        const float off = std::max(std::acos(std::clamp(deep / length(seen), -1.f, 1.f)) - std::atan2(0.4f, deep), 0.f);
        if (off < best && (!line(hand, middle, hit) || hit.moby == m.slot)) {
            best = off, g->point = middle, g->target = m.slot;
        }
    }
    g->on_target = g->on_target || g->target >= 0;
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
        const bool blocked = line(hand, middle, hit) && hit.moby != m.slot;
#ifdef SHOULDER_AIM_TRACE
        char text[160];
        std::snprintf(text, sizeof text, "SLOW class=%d slot=%d near=%.2f blocked=%d by=%d far=%.1f", m.oclass, m.slot, near, blocked, hit.moby, length(middle - hand));
        g->mod->info(text);
#endif
        if (!blocked) {
            most = near;
        }
    }
    return most * most * (3 - 2 * most);
}

// The velocity that brings `t`, let go at `from`, down on `to`; the nearest he can throw to it when
// that is too far.
V throw_at(const Thrown& t, V from, V to) {
    // The game's own throw on flat ground: how long it flies, and how far.
    constexpr float kDrop = 0.5f;
    const float flat = (t.up + std::sqrt(t.up * t.up + 2 * t.falls * kDrop)) / t.falls, reach = t.along * flat;
    const V way = to - from;
    const float d = std::hypot(way.x, way.y), near = std::min(d, reach);
    const float over = std::clamp((d - reach) / 3, 0.f, 1.f);
    const float rise = way.z + (-kDrop - way.z) * over;
    // Nearer, it flies shorter and lower.
    float time = flat * (0.45f + 0.55f * near / reach), up = 0;
    for (int i = 0; i < 40; ++i, time *= 1.05f) {
        up = rise / time + t.falls * (time + 1) / 2;
        if (up > -0.12f) {
            break;
        }
    }
    up = std::min(up, 0.19f);
    const float along = near / time / std::max(d, 0.01f);
    return {way.x * along, way.y * along, up};
}
// Where it comes down.
void follow(const Thrown& t, V p, V v) {
    constexpr int kSteps = 4;
    for (int i = 0; i < 60; ++i) {
        const V next = p + V{v.x * kSteps, v.y * kSteps, v.z * kSteps - t.falls * kSteps * (kSteps + 1) / 2};
        openrac_line_hit hit{};
        if (line(p, next, hit)) {
            g->land = {hit.point[0], hit.point[1], hit.point[2]}, g->normal = {hit.normal[0], hit.normal[1], hit.normal[2]};
            return;
        }
        p = next, v.z -= t.falls * kSteps;
    }
    g->land = p, g->normal = {0, 0, 1};
}

bool had(const std::vector<int>& in, int slot) { return std::find(in.begin(), in.end(), slot) != in.end(); }

// What has just left his hand goes to the reticle.
void send() {
    const V his = read_v(hero() + 0x80u);
    const auto* t = thrown(g->item);
    std::vector<int> flying, here;
    for (const auto& m : g->mod->moby_list()) {
        if (m.state >= 0x80) {
            continue;
        }
        const bool near = std::hypot(m.position[0] - his.x, m.position[1] - his.y) < 4;
        const bool flies = std::any_of(std::begin(kThrown), std::end(kThrown), [&](const Thrown& k) { return k.oclass == m.oclass && k.flies == m.state; });
        const bool rocket = m.oclass == kRocket || m.oclass == kSalvo;
        if (flies || rocket) {
            flying.push_back(m.slot);
        }
        if (!near || !(flies || rocket) || had(g->flying, m.slot) || !(g->aiming || g->still > 0)) {
            continue;
        }
        const auto at = moby(m.slot), vars = at != 0 ? read<std::uint32_t>(at + kMobyVars) : 0;
        if (!valid(vars)) {
            continue;
        }
        const V from = read_v(at + kMobyPos), way = g->point - from;
        if (flies && t != nullptr && t->oclass == m.oclass) {
            const V v = throw_at(*t, from, g->point);
            write<float>(vars + t->velocity, v.x), write<float>(vars + t->velocity + 4, v.y), write<float>(vars + t->velocity + 8, v.z);
            follow(*t, from, v);
            if (t->velocity != 0) {  // the decoy slows down as it nears where it is to stand
                write<float>(vars + 0x20, g->land.x), write<float>(vars + 0x24, g->land.y), write<float>(vars + 0x28, g->land.z);
            }
#ifdef SHOULDER_AIM_TRACE
            char all[200];
            std::snprintf(all, sizeof all, "THROW class=%d slot=%d point=%.3f,%.3f,%.3f land=%.3f,%.3f,%.3f from=%.3f,%.3f,%.3f", m.oclass, m.slot, g->point.x, g->point.y, g->point.z, g->land.x, g->land.y, g->land.z, from.x, from.y, from.z);
            g->mod->info(all);
#endif
        } else if (rocket && length(way) > 0.7f) {
            const float yaw = std::atan2(way.y, way.x), down = -up_angle(way);
            const auto enemy = moby(g->target);
            write<float>(at + kMobyRot + 4, down), write<float>(at + kMobyRot + 8, yaw);
            if (m.oclass == kRocket) {
                write<float>(vars + 0x2C, yaw), write<float>(vars + 0x30, down);
                write<std::uint32_t>(vars + 0x18, enemy);
                write<float>(vars + 0x1C, enemy != 0 ? kMiddle : 0.f);
            } else {
                write<float>(vars, g->point.x), write<float>(vars + 4, g->point.y), write<float>(vars + 8, g->point.z);
                write<std::uint32_t>(vars + 0x28, enemy);
            }
#ifdef SHOULDER_AIM_TRACE
            char all[200];
            std::snprintf(all, sizeof all, "ROCKET class=%d slot=%d point=%.3f,%.3f,%.3f from=%.3f,%.3f,%.3f target=%d", m.oclass, m.slot, g->point.x, g->point.y, g->point.z, from.x, from.y, from.z, g->target);
            g->mod->info(all);
#endif
        }
    }
    g->flying = std::move(flying);
}

// The flames and rays go where he faces: with such a weapon he turns to what the reticle shows.
bool follows_him(std::int32_t item) { return item == 0x09 || item == 0x10 || item == 0x13 || item == 0x15; }
void face() {
    const auto h = hero();
    const V way = g->point - read_v(h + 0x80u);
    if (std::hypot(way.x, way.y) > 1) {
        const float yaw = read<float>(h + 0x98u), off = std::remainder(std::atan2(way.y, way.x) - yaw, 360 * kDegree);
        write<float>(h + 0x98u, std::remainder(yaw + std::clamp(off, -0.35f, 0.35f), 360 * kDegree));
    }
}

// The game marks the ground where a throw would land by its own aim, which is not where it goes any
// more. It finds that place each tick from the velocity of what he holds: sent up, that lands nowhere
// and nothing is marked. It is put back at once, for the throw itself.
template <class Original>
void unmarked(Original original, std::uint32_t m, int oclass) {
    constexpr float kNowhere = 5.f;
    const auto* t = playing() ? thrown(read<std::int32_t>(hero() + kSlotItem)) : nullptr;
    const auto vars = read<std::uint32_t>(m + kMobyVars);
    if (t == nullptr || t->oclass != oclass || !valid(vars) || read<std::uint8_t>(m + kMobyState) >= t->flies) {
        original(m);
        return;
    }
    const auto up = vars + t->velocity + 8;
    const float was = read<float>(up);
    write<float>(up, kNowhere);
    original(m);
    if (read<float>(up) == kNowhere) {
        write<float>(up, was);
    }
}

// The Blaster's question each tick: what to fire at from `from`. `yaw` and `pitch` come in as the
// way the barrel points and go out as the way to fire; the game counts a pitch down as above 0.
template <class Original>
std::uint32_t pick(Original original, std::int32_t blaster, std::uint32_t from, std::uint32_t yaw, std::uint32_t pitch) {
    V eye, forward;
    float over;
    if (!g->aiming || !view(eye, forward, over)) {
        // Its own target gets a mark. The way to it is written already: the shot goes there without.
        const auto found = original(blaster, from, yaw, pitch);
#ifdef SHOULDER_AIM_TRACE
        if (found != 0) g->mod->info("BPICK found");
        static int listed = 0;
        if (std::getenv("LISTT") != nullptr && listed++ == 60) {
            for (const auto& m : g->mod->moby_list()) {
                const auto at = moby(m.slot);
                if (at == 0 || (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) == 0) continue;
                char line[60];
                std::snprintf(line, sizeof line, "TGT %d", m.slot);
                g->mod->info(line);
            }
        }
        static const bool keep = std::getenv("KEEPMARK") != nullptr;
        if (keep) return found;
#endif
        return playing() ? 0u : found;
    }
    const V barrel = read_v(from);
    // From beside the barrel on: nothing between the camera and Ratchet counts.
    const V start = eye + forward * std::max(dot(barrel - eye, forward) + 0.3f, 0.5f);
    const V end = start + forward * kFar;
    g->point = end, g->on_target = false;
    openrac_line_hit hit{};
    const float a[3] = {start.x, start.y, start.z}, b[3] = {end.x, end.y, end.z};
    if (g->mod->collision_line(a, b, hit) && hit.hit) {
        g->point = {hit.point[0], hit.point[1], hit.point[2]};
        const auto at = moby(hit.moby);
        g->on_target = at != 0 && (read<std::uint16_t>(at + kMobyFlags) & kIsTarget) != 0;
    }
    if (!g->on_target && g->assist > 0) {
        // The game's own search, asked along the reticle. It wants the pitch the other way round
        // from how it answers.
        const V way = g->point - barrel;
        write<float>(yaw, std::atan2(way.y, way.x));
        write<float>(pitch, up_angle(way));
        const auto found = original(blaster, from, yaw, pitch);
        if (valid(found)) {
            const V to = read_v(found + kMobyPos) - barrel;
            const float down = read<float>(pitch), flat = std::hypot(to.x, to.y);
            const V middle{barrel.x + to.x, barrel.y + to.y, barrel.z - std::tan(down) * flat};
            const V seen = middle - eye;
            const float off = std::acos(std::clamp(dot(seen, forward) / std::max(length(seen), 0.01f), -1.f, 1.f));
            if (off < g->assist + std::atan2(0.4f, length(seen))) {
                g->point = middle, g->on_target = true;
            }
        }
    }
    const V way = g->point - barrel;
    g->in_range = length(way) < kRange;
    g->on_target = g->on_target && g->in_range;
    write<float>(yaw, std::atan2(way.y, way.x));
    write<float>(pitch, -up_angle(way));
    return 0;  // no target of the game's: no mark of its own, and the shot goes as told
}

// A shot appears pointing where the barrel does and would turn to its way: it points there at once.
void straighten_shots() {
    for (const auto& m : g->mod->moby_list()) {
        if (m.oclass != kShotClass || m.state >= 0x80) {
            continue;
        }
        const auto at = moby(m.slot), vars = at != 0 ? read<std::uint32_t>(at + kMobyVars) : 0;
#ifdef SHOULDER_AIM_TRACE
        if (valid(vars)) {
            char all[120];
            std::snprintf(all, sizeof all, "B slot=%d life=%d pos=%.3f,%.3f,%.3f", m.slot, read<std::int16_t>(vars + kShotLife), m.position[0], m.position[1], m.position[2]);
            g->mod->info(all);
        }
#endif
        if (!valid(vars) || read<std::int16_t>(vars + kShotLife) < read<std::int16_t>(vars + kShotFull) - 1) {
            continue;
        }
        const V way = g->point - read_v(at + kMobyPos);
        if (length(way) > 0.7f) {
            const float yaw = std::atan2(way.y, way.x), pitch = -up_angle(way);
            write<float>(at + kMobyRot + 8, yaw), write<float>(vars + kShotGoalYaw, yaw);
            write<float>(at + kMobyRot + 4, pitch + kShotTilt), write<float>(vars + kShotGoalPitch, pitch);
        }
#ifdef SHOULDER_AIM_TRACE
        const V p = read_v(at + kMobyPos), q = g->point;
        char line[240];
        std::snprintf(line, sizeof line, "S slot=%d life=%d/%d rot=%.4f,%.4f goal=%.4f,%.4f pos=%.3f,%.3f,%.3f point=%.3f,%.3f,%.3f",
                      m.slot, read<std::int16_t>(vars + kShotLife), read<std::int16_t>(vars + kShotFull),
                      read<float>(at + kMobyRot + 4), read<float>(at + kMobyRot + 8), read<float>(vars + kShotGoalPitch),
                      read<float>(vars + kShotGoalYaw), p.x, p.y, p.z, q.x, q.y, q.z);
        g->mod->info(line);
#endif
    }
}

void frame() {
    if (g->lend && !g->lent && playing()) {
        g->lent = true;
        if (read<std::uint8_t>(g->mod->relocate(kOwned) + kBlaster) == 0) {
            g->mod->original<openrac::rac1::Item_Give>()(kBlaster, 0);
        }
    }
    if (g->aiming && !ready()) {
        g->aiming = false;
    }
    V eye, forward;
    float over;
    g->braking = g->aiming ? g->braking : 0;
    g->still = g->aiming ? kLeaves : playing() ? std::max(g->still - 1, 0) : 0;
    if (g->aiming) {
        g->item = read<std::int32_t>(hero() + kSlotItem);
        float slow = 0;
        if (g->brake > 0 && view(eye, forward, over)) {
            slow = slowed(eye, forward, read_v(hero() + 0x80u) + V{0, 0, 0.9f}, 25);
        }
        g->braking += std::clamp(slow - g->braking, -0.1f, 0.1f);
        g->camera->ask(g->side, -0.3f, g->distance, g->speed * (1 - g->brake * g->braking), g->plain);
        if (g->item == kBlaster) {
            straighten_shots();
        } else if (view(eye, forward, over)) {
            const V flat = V{forward.x, forward.y, 0} * (1 / std::max(std::hypot(forward.x, forward.y), 0.01f));
            const auto* t = thrown(g->item);
            const V hand = read_v(hero() + 0x80u) + (t != nullptr ? flat * 0.86f + V{0, 0, 0.49f} : V{0, 0, 0.9f});
            take_aim(eye, forward, hand, t == nullptr);
            g->in_range = true;
            if (follows_him(g->item)) {
                face();
            }
            if (t != nullptr) {
                follow(*t, hand, throw_at(*t, hand, g->point));
            }
        }
    }
    if (g->mod->loaded_level() >= 0) {
        send();
    }
    const float want = g->aiming && view(eye, forward, over) ? std::clamp(over * 1.6f - 0.6f, 0.f, 1.f) : 0.f;
    g->shown = want < g->shown ? std::max(want, g->shown - 0.15f) : want;
    g->red += ((g->on_target ? 1.f : 0.f) - g->red) * 0.35f;
#ifdef SHOULDER_AIM_TRACE
    if (view(eye, forward, over)) {
        const auto h = hero();
        char line[400];
        for (const auto& m : g->mod->moby_list()) {
            const auto at = moby(m.slot);
            if (at != 0 && m.state < 0x80 && (read<std::uint16_t>(at + kMobyFlags) & kIsTarget)
                && length(read_v(at + kMobyPos) - read_v(h + 0x80)) < 45) {
                std::snprintf(line, sizeof line, "E slot=%d class=%d pos=%.3f,%.3f,%.3f", m.slot, m.oclass, m.position[0], m.position[1], m.position[2]);
                g->mod->info(line);
            }
        }
        std::snprintf(line, sizeof line, "W item=%d state=%d sel=%d A over=%.3f h=%.3f,%.3f,%.3f face=%.3f move=%.3f st=%d e=%.3f,%.3f,%.3f f=%.4f,%.4f,%.4f tgt=%d aim=%d saved=%d,%d,%d,%d",
                      read<std::int32_t>(h + kSlotItem), read<std::int32_t>(h + kSlotState), read<std::int32_t>(h + 0x20D4),
                      over, read<float>(h + 0x80), read<float>(h + 0x84), read<float>(h + 0x88), read<float>(h + 0x98),
                      read<float>(h + 0x180), read<std::int32_t>(h + 0x2084), eye.x, eye.y, eye.z, forward.x, forward.y, forward.z, g->on_target, g->aiming,
                      read<std::int32_t>(h + 0x20F0), read<std::int32_t>(h + 0x20F4), read<std::int32_t>(h + 0x20B8), read<std::int32_t>(h + 0x20BC));
        g->mod->info(line);
    }
#endif
}

void pad(int port, std::uint8_t* report, int size) {
    if (port != 0 || report == nullptr || size < 6) {
        return;
    }
    // Buttons are 0 while pressed. Triangle held is the weapon ring.
    V eye, forward;
    float over;
    const bool held = (report[1] & 0x01) == 0 && (report[1] & 0x10) != 0;
    g->aiming = held && ready() && view(eye, forward, over);
    if (g->aiming) {
        report[1] |= 0x04;  // not L1's first person at the same time
    }
    if (g->aiming && (report[1] & 0x02) == 0) {
        report[1] = static_cast<std::uint8_t>((report[1] | 0x02) & ~0x20);  // R2 is Circle
    }
}

// The reticle's picture: a ring with four marks and a dot, white, `grow` pixels thicker all round.
int picture(float grow) {
    constexpr int n = 128;
    std::vector<std::uint8_t> pixels(n * n * 4, 255);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float dx = x + 0.5f - n / 2.f, dy = y + 0.5f - n / 2.f, r = std::hypot(dx, dy);
            const float small = std::min(std::fabs(dx), std::fabs(dy)), big = std::max(std::fabs(dx), std::fabs(dy));
            const float ring = std::fabs(r - 38) - 2.5f, dot = r - 4;
            const float mark = std::max(small - 2.5f, std::fabs(big - 47) - 9);
            const float d = std::min({ring, dot, mark}) - grow;
            pixels[(y * n + x) * 4 + 3] = static_cast<std::uint8_t>(255 * std::clamp(0.5f - d / (1 + grow * 0.5f), 0.f, 1.f));
        }
    }
    return g->mod->overlay_image_create(n, n, pixels.data());
}

// The one on the ground: a wide orange ring with a dark edge, and a dot.
int spot() {
    constexpr int n = 128;
    std::vector<std::uint8_t> pixels(n * n * 4);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const float r = std::hypot(x + 0.5f - n / 2.f, y + 0.5f - n / 2.f);
            const float d = std::min(std::fabs(r - 50) - 5, r - 9);
            const float in = std::clamp(0.5f - d, 0.f, 1.f), edge = std::clamp(0.5f - (d - 4) / 2, 0.f, 1.f);
            auto* p = &pixels[(y * n + x) * 4];
            p[0] = static_cast<std::uint8_t>(255 * in), p[1] = static_cast<std::uint8_t>(170 * in), p[2] = static_cast<std::uint8_t>(40 * in);
            p[3] = static_cast<std::uint8_t>(230 * in + 110 * edge * (1 - in));
        }
    }
    return g->mod->overlay_image_create(n, n, pixels.data());
}

void draw(void*, const openrac_overlay* o) {
    if (!g || g->shown <= 0.01f) {
        return;
    }
    const float strength = g->shown * (g->in_range ? 1.f : 0.5f);
    const auto other = static_cast<std::uint32_t>(255 - 200 * g->red);
    if (thrown(g->item) != nullptr) {
        // A ring lying where the throw comes down, in place of the reticle.
        const V n = g->normal * (1 / std::max(length(g->normal), 0.01f));
        const V aside = std::fabs(n.z) > 0.3f ? V{1, 0, 0} : V{0, 0, 1};
        V a = aside - n * dot(aside, n);
        a = a * (1 / std::max(length(a), 0.01f));
        const V b{n.y * a.z - n.z * a.y, n.z * a.x - n.x * a.z, n.x * a.y - n.y * a.x}, middle = g->land + n * 0.05f;
        const float r = 0.75f;
        const V corner[4] = {middle - a * r - b * r, middle + a * r - b * r, middle - a * r + b * r, middle + a * r + b * r};
        float xy[8];
        bool seen = true;
        for (int i = 0; i < 4; ++i) {
            const float w[3] = {corner[i].x, corner[i].y, corner[i].z};
            seen = o->project(o->context, w, &xy[2 * i], &xy[2 * i + 1]) != 0 && seen;
        }
        if (seen) {
            constexpr float uv[8] = {0, 0, 1, 0, 0, 1, 1, 1};
            openrac::overlay_image_quad(o, g->spot, xy, uv, 0xFFFFFF00u | static_cast<std::uint32_t>(230 * strength));
        }
        return;
    }
    const float size = 36 - 6 * g->red + 10 * (1 - g->shown);
    const auto alpha = static_cast<std::uint32_t>((150 + 50 * g->red) * strength), dark = static_cast<std::uint32_t>(75 * strength);
    openrac::overlay_image(o, g->halo, 256, 224, size, size, 0, dark);
    openrac::overlay_image(o, g->ring, 256, 224, size, size, 0, 0xFF000000u | other << 16 | other << 8 | alpha);
}

void settings() {
    auto whole = [](const char* key, int low, int high) {
        return static_cast<float>(std::clamp<std::int64_t>(g->mod->setting<std::int64_t>(key), low, high));
    };
    g->enabled = g->mod->setting<bool>("enabled");
    g->plain = g->mod->setting<bool>("plain");
    g->distance = whole("distance", 15, 60) / 10;
    g->side = whole("side", -200, 200) / 100;
    g->speed = whole("speed", 20, 100) / 100;
    g->lend = g->mod->setting<bool>("lend");
    g->assist = whole("assist", 0, 80) / 10 * kDegree;
    g->brake = whole("brake", 0, 80) / 100;
}

void load(openrac::Mod& mod) {
    if (mod.game() != "rac1" || mod.version() != "ntsc") {
        throw openrac::Error("Shoulder Aim needs the NTSC-U Ratchet & Clank");
    }
    if (!mod.has_services() || !mod.has_overlay_images() || !mod.has_collision_line()) {
        throw openrac::Error("Shoulder Aim needs a newer OpenRAC");
    }
    g = std::make_unique<State>();
    g->mod = &mod;
    settings();
    mod.on_settings([] { settings(); });
    g->ring = picture(0), g->halo = picture(3), g->spot = spot();
    mod.on_mods_loaded([] { g->camera = g->mod->service<calm_camera_shoulder>("calm-camera/shoulder", 1); });
    mod.on_pad(pad);
    mod.on_frame([] { frame(); });
    mod.on_overlay(draw);
    mod.hook<openrac::rac1::Weapon_Blaster_PickTarget>(
        [](auto original, std::int32_t blaster, std::uint32_t from, std::uint32_t yaw, std::uint32_t pitch) {
            return pick(original, blaster, from, yaw, pitch);
        });
    mod.hook<openrac::rac1::Moby_Class121_Update>([](auto original, std::uint32_t m) { unmarked(original, m, 121); });
    mod.hook<openrac::rac1::Moby_Mine_Update>([](auto original, std::uint32_t m) { unmarked(original, m, 74); });
    mod.hook<openrac::rac1::Moby_Bomb_Update>([](auto original, std::uint32_t m) { unmarked(original, m, 230); });
    mod.hook<openrac::rac1::Moby_Decoy_Update>([](auto original, std::uint32_t m) { unmarked(original, m, 203); });
    // The R.Y.N.O. asks what to frame in green (nothing to skip), then for each missile's target.
    mod.hook<openrac::rac1::Weapon_Ryno_PickTarget>(
        [](auto original, std::uint32_t from, std::uint32_t aim, std::uint32_t skip, float far, float yaw, float pitch) -> std::uint32_t {
            const auto found = original(from, aim, skip, far, yaw, pitch);
#ifdef SHOULDER_AIM_TRACE
            char line[120];
            std::snprintf(line, sizeof line, "PICK skip=%x found=%x aiming=%d", skip, found, g->aiming);
            g->mod->info(line);
#endif
            return playing() && (g->aiming || skip == 0) ? 0u : found;
        });
    mod.hook<openrac::rac1::Item_Give>([](auto original, std::int32_t item, std::int32_t equip) { original(item, equip); });
#ifdef SHOULDER_AIM_TRACE  // the test runs give Ratchet a weapon
    static bool given = false;
    mod.on_frame([] {
        const char* id = std::getenv("AIM_GIVE");
        if (id != nullptr && !given && playing()) {
            given = true;
            g->mod->original<openrac::rac1::Item_Give>()(std::atoi(id), 1);
        }
    });
#endif
    mod.info("Shoulder Aim: ready");
}

}  // namespace

OPENRAC_MOD_CPP("shoulder-aim", "0.4.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() { g.reset(); }
