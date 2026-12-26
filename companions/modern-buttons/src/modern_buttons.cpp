// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modern Buttons: the buttons of a recent shooter for Ratchet & Clank (NTSC-U), on foot.
//   - L2 aims (Shoulder Aim, Wrench on the Run); R2 fires the weapon or gadget in hand, or swings
//     the wrench, thrown while aiming;
//   - L1 held is the quick select, as Triangle is, picked from with either stick;
//   - R1 tapped changes between the wrench and the last weapon; held, or with Cross, it crouches as
//     ever, for the high and the long jump;
//   - R3 held looks around, as L1 did.
// It changes the pad's report before the other mods and the game read it. In menus, on vehicles and
// as Clank everything is as it was. Offsets are those of OpenRAC's rac1-decomp (hero.h).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "openrac/mod.hpp"

namespace {

constexpr std::uint32_t kHero = 0x0013F350u, kLevelMode = 0x0015F5C4u;
constexpr std::uint32_t kSlotItem = 0x1090u + 0x28u, kVehicle = 0x20A4u, kPending = 0x20B8u, kPack = 0x1090u + 3 * 0x50u + 0x28u;
constexpr std::int32_t kWrench = 0x08, kThrusterPack = 0x03;
// The report's two bytes of buttons, 0 while pressed.
constexpr std::uint8_t kR3 = 0x04;
constexpr std::uint8_t kR2 = 0x02, kL1 = 0x04, kR1 = 0x08, kTriangle = 0x10, kCircle = 0x20, kCross = 0x40, kSquare = 0x80;

constexpr int kTap = 9;     // ticks R1 may be down and still be a tap
constexpr int kLead = 2;    // ticks the game sees R1 before a Cross pressed with it
constexpr int kPulse = 4;   // ticks a press made for the player lasts
constexpr int kAgain = 18;  // ticks for the second of two taps, with the Thruster-Pack on

struct State {
    openrac::Mod* mod = nullptr;
    bool enabled = true;
    bool l1 = false, r1 = false, r2 = false, r3 = false;  // as the player held them a tick ago
    bool held_circle = false;
    int level = -1;
    bool select = false, look = false;  // L1 and R3, pressed on foot, until let go
    std::int32_t weapon = 0;            // what he last held but the wrench, on this level
    std::uint8_t fires = 0;             // what R2 is, from its press to its release
    int down = 0;                       // ticks R1 has been down, 0: not, or not pressed on foot
    int shown = 0;                      // ticks the game has seen it
    int owed = 0;                       // ticks of Cross the game has yet to see
    int circle = 0;                     // ticks left of a press of Circle
    int since = 1000;                   // ticks since the last tap
    int hover = 0;                      // ticks into two presses of R1 for the Thruster-Pack
};
std::unique_ptr<State> g;

template <class T>
T hero(std::uint32_t at) { return g->mod->memory().read<T>(g->mod->relocate(kHero) + at); }

bool on_foot() {
    return g->enabled && g->mod->loaded_level() >= 0 && g->mod->play_status().phase == OPENRAC_PLAY_PLAYING
           && g->mod->memory().read<std::int32_t>(g->mod->relocate_level(0, kLevelMode)) == 0
           && hero<std::uint8_t>(kVehicle) == 0;
}

void ask_for(std::int32_t item) { g->mod->memory().write<std::int32_t>(g->mod->relocate(kHero) + kPending, item); }

// The wrench for a weapon, or the last weapon for the wrench. Asked for the wrench this way, the game
// forgets which weapon its Circle is to bring back: that is remembered here.
void change() {
    if (hero<std::int32_t>(kSlotItem) != kWrench) {
        ask_for(kWrench);
    } else if (g->weapon > 0) {
        ask_for(g->weapon);
    } else {
        g->circle = kPulse;
    }
}

void pad(int port, std::uint8_t* report, int size) {
    if (port != 0 || report == nullptr || size < 6) {
        return;
    }
    const std::uint8_t first = report[0], buttons = report[1];
    auto down = [&](std::uint8_t b) { return (buttons & b) == 0; };
    auto press = [&](std::uint8_t b) { report[1] &= static_cast<std::uint8_t>(~b); };
    auto hide = [&](std::uint8_t b) { report[1] |= b; };
    const bool l1 = down(kL1), r1 = down(kR1), r2 = down(kR2), r3 = (first & kR3) == 0, foot = on_foot();

    if (g->mod->loaded_level() != g->level) {
        g->level = g->mod->loaded_level(), g->weapon = 0;
    }
    const bool circle = down(kCircle);
    if (foot) {
        const auto item = hero<std::int32_t>(kSlotItem);
        if (item > 0 && item != kWrench) {
            g->weapon = item;
        } else if (item == kWrench && circle && !g->held_circle && g->weapon > 0 && !down(kTriangle)) {
            ask_for(g->weapon);
        }
    }
    g->held_circle = circle;

    // Pressed on foot they keep their meaning until let go: the quick select stops the game.
    g->select = l1 && (g->select || (foot && !g->l1));
    g->look = r3 && (g->look || (foot && !g->r3 && !g->select));
    if (l1 && (g->select || foot)) {
        hide(kL1);
    }
    if (g->select) {
        press(kTriangle);
        // The quick select is the left stick's: the right one, the thumb that is free, picks too.
        auto pushed = [&](int at) { return std::hypot(report[at] - 128.f, report[at + 1] - 128.f); };
        if (pushed(2) > pushed(4)) {
            report[4] = report[2], report[5] = report[3];
        }
    }
    if (g->look) {
        report[0] |= kR3;
        press(kL1);
    }

    const bool ring = g->select || down(kTriangle);
    if (!r2) {
        g->fires = 0;
    } else if (foot && !g->r2 && !ring) {
        g->fires = hero<std::int32_t>(kSlotItem) == kWrench ? kSquare : kCircle;
    }
    if (foot || g->fires != 0) {
        hide(kR2);
    }
    if (foot && !ring && g->fires != 0) {
        press(g->fires);
    }

    g->since = g->since < 1000 ? g->since + 1 : 1000;
    if (foot) {
        if (r1 && !g->r1) {
            g->down = 1, g->shown = 0;
            g->hover = g->since < kAgain && hero<std::int32_t>(kPack) == kThrusterPack ? 1 : 0;
        } else if (r1 && g->down > 0) {
            ++g->down;
        }
        if (g->hover > 0) {
            // Two taps start the Thruster-Pack's hover: the first was kept from the game.
            const int at = g->hover++;
            at <= 3 || (at > 6 && (r1 || at <= 9)) ? press(kR1) : hide(kR1);
            if (at > 9 && !r1) {
                g->hover = 0;
            }
        } else if (r1 && g->down > 0) {
            if (g->shown == 0 && g->down <= kTap && !down(kCross)) {
                hide(kR1);  // a tap, perhaps
            } else {
                ++g->shown;
                if (g->shown <= kLead && down(kCross)) {
                    hide(kCross);
                    g->owed = kPulse;
                }
            }
        } else if (!r1 && g->r1 && g->down > 0 && g->shown == 0) {
            change();
            g->since = 0;
        }
        if (g->owed > 0 && (g->shown > kLead || !r1)) {
            // Let go sooner than the game saw them: they go on together.
            --g->owed;
            press(kCross), press(kR1);
        }
        if (g->circle > 0) {
            --g->circle;
            press(kCircle);
        }
    } else {
        g->owed = g->circle = g->hover = 0;
    }
    if (!r1) {
        g->down = 0;
    }
    g->l1 = l1, g->r1 = r1, g->r2 = r2, g->r3 = r3;
#ifdef MODERN_BUTTONS_TRACE
    char line[120];
    std::snprintf(line, sizeof line, "PAD in=%02x%02x out=%02x%02x foot=%d item=%d", static_cast<std::uint8_t>(~first), static_cast<std::uint8_t>(~buttons),
                  static_cast<std::uint8_t>(~report[0]), static_cast<std::uint8_t>(~report[1]), foot, foot ? hero<std::int32_t>(kSlotItem) : -1);
    g->mod->info(line);
#endif
}

void load(openrac::Mod& mod) {
    if (mod.game() != "rac1" || mod.version() != "ntsc") {
        throw openrac::Error("Modern Buttons needs the NTSC-U Ratchet & Clank");
    }
    g = std::make_unique<State>();
    g->mod = &mod;
    g->enabled = mod.setting<bool>("enabled");
    mod.on_settings([] { g->enabled = g->mod->setting<bool>("enabled"); });
    mod.on_pad(pad);
    mod.info("Modern Buttons: ready");
}

}  // namespace

OPENRAC_MOD_CPP("modern-buttons", "0.1.0", load)

extern "C" OPENRAC_MOD_EXPORT void openrac_mod_unload() { g.reset(); }
