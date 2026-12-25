#pragma once

// Helpers shared by the GameEngine source files. Not part of the public API.

#include "AnimationTypes.h"
#include "AtBatTypes.h"
#include "GameState.h"
#include "PlayResolutionEngine.h"
#include "Random.h"
#include "Stats.h"
#include "Team.h"

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace joji::detail {

// DefenseSetup.cpp
DefenseAlignment buildDefenseAlignment(const Team& team, const Player& pitcher,
    const std::unordered_map<std::string, PlayerGameForm>& forms);

// RunnerAnimations.cpp
AnimationPoint runnerBasePoint(int base, double timeSeconds);
std::vector<AnimationPoint> makeRunnerPath(int fromBase, int toBase, double secondsPerBase);
double distanceFeet(const AnimationPoint& left, const AnimationPoint& right);
std::vector<RunnerAnimation> buildRunnerAnimationsFromBases(
    const std::array<std::optional<std::string>, 3>& beforeBases,
    const GameState& afterState,
    const PlayResult& result);
std::vector<RunnerAnimation> buildBaseRunningAnimations(
    const std::vector<BaseRunningEvent>& events);

// FieldingDecisions.cpp
struct DefensiveDecisionContext {
    int inning = 1;
    bool isTop = true;
    int outs = 0;
    int offenseScore = 0;
    int defenseScore = 0;
    int basesOnHit = 0;
    double fieldingDistanceToTarget = 0.0;
    bool forcePlayAvailable = false;
};

double throwArrivalSeconds(const Vector3& fieldingPoint, int targetBase,
                           double fieldingTime, double fielderArm, bool tagUp = false);
TagPlay resolveTagChallenge(const std::string& runner, int fromBase, int targetBase,
                            int runnerSpeed, double fielderArm, const PlayResult& result,
                            bool twoOuts, bool tagUp = false);
double tagUpAttemptProbability(const TagPlay& tag);
double timedAdvanceProbability(const TagPlay& tag, double baselineAggression,
                               double floor, double ceiling, double cushionSeconds = 0.0);
bool runnerAttemptsTimedAdvance(const TagPlay& tag, double baselineAggression,
                                double floor, double ceiling, Random& random);
ThrowOption makeThrowOption(const TagPlay& tag, double runRisk, double extraBaseRisk);
DefensiveDecision chooseDefensiveDecision(std::vector<ThrowOption> options,
                                          const DefensiveDecisionContext& context = {});
DefensiveDecisionContext makeDecisionContext(const GameState& state, const PlayResult& result,
                                             int targetBase, int basesOnHit,
                                             bool forcePlayAvailable = false);
ThrowDecision makeDefensiveThrowDecision(const PlayResult& result,
                                         const DefensiveDecision& decision,
                                         const DefenseAlignment& defense);
void applyThrowAccuracy(PlayResult& result, TagPlay& tag, double fielderArm, Random& random);
bool badThrowAllowsExtraBase(PlayResult& result, Random& random);

} // namespace joji::detail
