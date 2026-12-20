#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "Player.h"

namespace joji {

// How a player looks when pitching or batting. None of it changes the result of a pitch or a swing:
// it is for the replay, so two pitchers with the same ratings can still look different.
//
// Each value comes from the player's ratings plus a fixed offset taken from the name, so it is the same
// in every game and on every platform, and needs no stored data. Scales are whole numbers:
//   0..100        low to high
//   -100..100     one extreme to the other (the meaning is written at each field)

struct PitcherStyle {
    int arm;     // 0 sidearm .. 50 three-quarter .. 100 over the top
    int tempo;   // -100 works fast .. 0 normal .. +100 slow and deliberate
    int kick;    // 0 barely lifts the leg .. 100 high leg lift
    int stride;  // 0 short stride .. 100 long stride
};

struct BatterStyle {
    int stance;  // -100 closed .. 0 square .. +100 open
    int crouch;  // 0 upright .. 100 deep crouch
    int hands;   // 0 hands held low .. 100 held high
    int kick;    // 0 toe tap or no stride .. 100 big leg kick
    int swing;   // -100 level, short to the ball .. +100 big uppercut
    int height;  // 0 short .. 100 tall
    int bulk;    // 0 slight .. 100 thick through the body
};

// Uniform in [-1, 1) from a string, the same on every platform (FNV-1a, then a mix).
inline double styleNoise(const std::string& key) {
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : key) h = (h ^ c) * 1099511628211ull;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return static_cast<double>(h >> 11) / static_cast<double>(1ull << 52) - 1.0;
}

inline int styleClamp(double value, int low, int high) {
    return std::max(low, std::min(high, static_cast<int>(std::lround(value))));
}

inline PitcherStyle pitcherStyle(const Player& p) {
    const auto n = [&](const char* part) { return styleNoise(p.name + "|style|" + part); };
    const double velocity = p.pitchingVelocity - 50;
    PitcherStyle s{};
    s.arm = styleClamp(62 + 28 * n("arm") + velocity * 0.25 + (p.role == PlayerRole::Specialist ? -22 : 0), 5, 100);
    s.tempo = styleClamp(60 * n("tempo") + (p.pitcherRole == PitcherRole::Closer ? 25 : 0), -100, 100);
    s.kick = styleClamp(45 + velocity * 0.8 + 30 * n("kick"), 0, 100);
    s.stride = styleClamp(50 + velocity * 0.5 + 30 * n("stride"), 0, 100);
    return s;
}

inline BatterStyle batterStyle(const Player& p) {
    const auto n = [&](const char* part) { return styleNoise(p.name + "|style|" + part); };
    const double power = p.power - 50;
    const double contact = p.contact - 50;
    const bool catcher = p.position == Position::Catcher;
    BatterStyle s{};
    s.stance = styleClamp(45 * n("stance") + (p.pullTendency - 50) * 0.6, -100, 100);
    s.crouch = styleClamp(50 + 35 * n("crouch") + (catcher ? 8 : 0), 0, 100);
    s.hands = styleClamp(50 + 40 * n("hands"), 0, 100);
    s.kick = styleClamp(40 + power * 0.9 - contact * 0.4 + 25 * n("kick"), 0, 100);
    s.swing = styleClamp(power * 1.1 - contact * 0.5 + 30 * n("swing"), -100, 100);
    s.height = styleClamp(50 + 38 * n("height") - (catcher ? 8 : 0), 0, 100);
    s.bulk = styleClamp(45 + power * 0.7 + 25 * n("bulk")
                        + ((catcher || p.position == Position::FirstBase) ? 10 : 0), 0, 100);
    return s;
}

} // namespace joji
