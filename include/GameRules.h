#pragma once

namespace joji {

struct GameRules {
    // A weather stoppage can end a regulation game after a complete, untied inning.
    int maxInnings = 18;
    bool useExtraInningTiebreaker = true;
    int tiebreakerStartInning = 10;
    int rainAfterInning = 0;
    // MLB rule since 2022: a pitcher may disengage from the rubber (pickoff throw or
    // step-off) twice per plate appearance; a third that fails to retire the runner is a
    // balk. 0 turns the limit off.
    int pickoffLimit = 0;
    // MLB ABS challenge system: each team may challenge a ball/strike call twice a game.
    bool absChallenges = false;
    // Start tag-ups at the catch. Older seasons use contact time for all advances.
    bool tagUpAtCatch = false;
};

} // namespace joji
