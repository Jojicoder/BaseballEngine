#pragma once

#include <algorithm>

#include "Player.h"
#include "PlayerStyle.h"

namespace joji {

// What a player is like on the field, beyond his ratings. Like PlayerStyle.h, every value comes from
// the player's ratings and look plus a fixed offset taken from his name: the same in every game and
// on every platform, nothing is stored, and a player keeps his character as he ages.
//
// Each trait averages out to neutral over the league (0 or 1.0), so adding them spreads players apart
// without moving the league's totals. Where a trait comes from how the player looks, what the replay
// shows and what the box score says agree: a big uppercut hits fly balls, a sidearm arm gets grounders,
// a pitcher who works fast holds runners.

struct BatterTraits {
    double flyBall;       // -1 puts the ball on the ground .. +1 lifts it (from the swing's uppercut)
    double platoon;       // 0.4 barely cares who pitches .. 1.6 hit hard by same-side pitchers; 1 is average
    double stealNerve;    // 0.5 rarely goes .. 1.5 always looking to run; 1 is average (on top of speed)
};

struct PitcherTraits {
    double groundBall;    // -1 gives up flies .. +1 gets grounders (sidearm arms lean this way)
    double holdRunners;   // -1 easy to run on .. +1 quick to the plate with a good move
};

// ── Left/right matchups ─────────────────────────────────────────────────────
//
// Several parts of the engine nudge a batter up or down depending on whether he faces a pitcher who
// throws from his own side. Each was tuned as a pair of values (same side / opposite side) and the
// league's totals depend on their average, so only the gap between the two is reshaped here: the
// average stays where it was and the gap is multiplied by `scale`.
constexpr double kSameSideShare = 0.68;   // share of matchups where batter and pitcher use the same side

inline double platoonValue(bool sameSide, double same, double opposite, double scale) {
    const double mean = kSameSideShare * same + (1.0 - kSameSideShare) * opposite;
    const double gap = opposite - same;
    return mean + (sameSide ? -(1.0 - kSameSideShare) : kSameSideShare) * gap * scale;
}

// How much of the original (very large) left/right gap is left, before the batter's own trait. About
// 0.25 puts the league-wide difference between a same-side and an opposite-side matchup at a few
// percent of a hitter's output, like real baseball. Left-handed bats feel it a little more.
constexpr double kPlatoonStrength = 0.25;

inline BatterTraits batterTraits(const Player& p);

inline double platoonScale(const Player& batter);

inline BatterTraits batterTraits(const Player& p) {
    const auto n = [&](const char* part) { return styleNoise(p.name + "|trait|" + part); };
    const BatterStyle look = batterStyle(p);
    BatterTraits t{};
    // The uppercut in the replay, centred on the league and shaken a little by the name.
    t.flyBall = std::clamp(look.swing / 60.0 - 0.12 + 0.5 * n("flyball"), -1.0, 1.0);
    t.platoon = std::clamp(1.0 + 0.6 * n("platoon"), 0.4, 1.6);
    t.stealNerve = std::clamp(1.0 + 0.5 * n("nerve"), 0.5, 1.5);
    return t;
}

inline double platoonScale(const Player& batter) {
    return kPlatoonStrength * batterTraits(batter).platoon * (batter.battingSide == BattingSide::Left ? 1.3 : 1.0);
}

inline PitcherTraits pitcherTraits(const Player& p) {
    const auto n = [&](const char* part) { return styleNoise(p.name + "|trait|" + part); };
    const PitcherStyle look = pitcherStyle(p);
    PitcherTraits t{};
    t.groundBall = std::clamp((62 - look.arm) / 40.0 * 0.6 + 0.6 * n("groundball"), -1.0, 1.0);
    t.holdRunners = std::clamp(-look.tempo / 100.0 * 0.5 + 0.6 * n("hold"), -1.0, 1.0);
    return t;
}

} // namespace joji
