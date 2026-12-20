#pragma once

#include "AtBatTypes.h"

namespace joji {

inline constexpr double ZoneBottom = 1.55;
inline constexpr double ZoneTop = 3.50;
inline constexpr double ZoneHalfWidth = 0.73;

inline bool inDecisionZone(const Pitch& pitch) {
    // Batter's attack zone includes a tenth of a foot off either edge.
    return pitch.locationX >= -(ZoneHalfWidth + 0.10) && pitch.locationX <= ZoneHalfWidth + 0.10
        && pitch.locationZ >= ZoneBottom && pitch.locationZ <= ZoneTop;
}

struct UmpireProfile {
    double horizBias   = 0.0; // + = wider zone horizontally
    double vertBias    = 0.0; // + = higher zone top
    double framingBias = 0.0; // > 0 = elite framer expands effective strike zone
};

class ZoneJudge {
public:
    ZoneJudge() = default;
    explicit ZoneJudge(UmpireProfile ump) : ump_(ump) {}

    ZoneResult judge(const Pitch& pitch) const;
    // The ABS zone: no umpire bias, no framing.
    static ZoneResult truth(const Pitch& pitch);

private:
    UmpireProfile ump_;
};

} // namespace joji
