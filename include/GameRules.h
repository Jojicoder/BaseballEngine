#pragma once

namespace joji {

struct GameRules {
    // A weather stoppage can end a regulation game after a complete, untied inning.
    int maxInnings = 18;
    bool useExtraInningTiebreaker = true;
    int tiebreakerStartInning = 10;
    int rainAfterInning = 0;
};

} // namespace joji
