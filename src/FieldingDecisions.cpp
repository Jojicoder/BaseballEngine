// Throws and tags: who the defense goes after, and whether the runner is safe.
#include "GameEngineInternal.h"
#include "PlayerTraits.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace joji::detail {

namespace {

double runnerTravelSeconds(int fromBase, int toBase, int runnerSpeed, bool twoOuts, bool tagUp) {
    const std::vector<AnimationPoint> path = makeRunnerPath(fromBase, toBase, 0.0);
    double distance = 0.0;
    for (std::size_t i = 1; i < path.size(); ++i) {
        distance += distanceFeet(path[i - 1], path[i]);
    }

    // runnerBasePoint() lays the bases out on a 127 ft diamond so the animation fills the
    // screen. Timing has to use the real 90 ft base paths, the same units the ball uses.
    constexpr double RealBasePathScale = 90.0 / 127.2792;
    distance *= RealBasePathScale;

    const double topSpeed = std::clamp(18.5 + static_cast<double>(runnerSpeed) * 0.13, 20.8, 31.0);
    double acceleration = std::clamp(10.5 + static_cast<double>(runnerSpeed) * 0.09, 12.5, 21.0);
    // A runner set on the bag can anticipate the catch and push off immediately.
    if (tagUp) acceleration *= 1.4;
    const double accelerationTime = topSpeed / acceleration;
    const double accelerationDistance = 0.5 * acceleration * accelerationTime * accelerationTime;
    double travelTime = 0.0;
    if (distance <= accelerationDistance) {
        travelTime = std::sqrt((2.0 * distance) / acceleration);
    } else {
        travelTime = accelerationTime + (distance - accelerationDistance) / topSpeed;
    }

    const int turns = std::max(0, toBase - fromBase - 1);
    // Route-optimized turn penalty: fast runners take a wider, aggressive arc that
    // maintains more momentum (banana turn); slow runners square off and re-accelerate.
    // speed=90 → ~0.09s/turn; speed=50 → 0.16s/turn; speed=30 → ~0.22s/turn
    const double spdNorm = std::clamp((runnerSpeed - 50) / 50.0, -0.80, 0.80);
    const double turnPenalty = std::clamp(0.16 - spdNorm * 0.07, 0.08, 0.25);
    travelTime += static_cast<double>(turns) * turnPenalty;
    if (!tagUp) travelTime += 0.22;
    if (twoOuts) {
        travelTime = std::max(0.1, travelTime - 0.22);
    }
    return travelTime;
}

} // namespace

double throwArrivalSeconds(const Vector3& fieldingPoint,
                           int targetBase,
                           double fieldingTime,
                           double fielderArm, bool tagUp) {
    const AnimationPoint from{fieldingPoint.x, fieldingPoint.y, fieldingPoint.z, 0.0};
    const AnimationPoint to = runnerBasePoint(targetBase, 0.0);
    const double throwDistance = distanceFeet(from, to);
    double velocity = std::clamp(108.0 + (fielderArm - 128.0) * 0.42, 95.0, 145.0);
    // Effective speed of an outfield throw after catching a fly on the move.
    if (tagUp) velocity *= 0.90;
    // Glove-to-hand transfer and the crow hop take about 0.4 s. A throw from deep
    // in the gap is relayed through a cutoff man, which adds up to ~1.2 s.
    constexpr double TransferSeconds = 0.40;
    // Outfield tag-ups use a cutoff even on medium throws. Include the
    // relay man's reception, turn and release in the race to the plate.
    const double relaySeconds = tagUp
        ? (throwDistance > 165.0 ? 1.10 : 0.0)
        : std::clamp((throwDistance - 230.0) * 0.012, 0.0, 1.2);
    return std::max(0.0, fieldingTime) + TransferSeconds + relaySeconds + throwDistance / velocity;
}

TagPlay resolveTagChallenge(const std::string& runner,
                            int fromBase,
                            int targetBase,
                            int runnerSpeed,
                            double fielderArm,
                            const PlayResult& result,
                            bool twoOuts, bool tagUp) {
    TagPlay tag;
    tag.base = targetBase;
    tag.runnerName = runner;
    const double fieldingTime = std::max(result.fielderTravelTime,
                                         result.fieldingAvailableTime);
    tag.runnerArrivalTime = runnerTravelSeconds(fromBase, targetBase, runnerSpeed, twoOuts, tagUp);
    if (tagUp) tag.runnerArrivalTime += std::max(0.0, fieldingTime);
    tag.ballArrivalTime = throwArrivalSeconds(result.fieldingPoint,
                                              targetBase,
                                              fieldingTime,
                                              fielderArm, tagUp);
    tag.tagTime = 0.18;
    tag.runnerSafe = !(tag.ballArrivalTime + tag.tagTime < tag.runnerArrivalTime);
    return tag;
}

namespace {

double tagOutProbability(const TagPlay& tag) {
    const double throwAheadSeconds = tag.runnerArrivalTime - (tag.ballArrivalTime + tag.tagTime);
    return std::clamp(0.38 + throwAheadSeconds * 0.22, 0.02, 0.94);
}

double tagSafeMarginSeconds(const TagPlay& tag) {
    return tag.ballArrivalTime + tag.tagTime - tag.runnerArrivalTime;
}

} // namespace

// The coach estimates a close race imperfectly. Taking third is worth less
// than scoring, so require a larger lead for the same chance of being sent.
double tagUpAttemptProbability(const TagPlay& tag) {
    constexpr double ReadUncertaintySeconds = 0.26;
    const double cushion = tag.base == 3 ? 0.35 : -0.45;
    return 1.0 / (1.0 + std::exp((cushion - tagSafeMarginSeconds(tag)) / ReadUncertaintySeconds));
}

// `cushionSeconds` is how much slack the base coach wants before sending a runner. The
// runner only goes when the throw is later than the runner by about that much.
double timedAdvanceProbability(const TagPlay& tag,
                               double baselineAggression,
                               double floor,
                               double ceiling,
                               double cushionSeconds) {
    const double margin = tagSafeMarginSeconds(tag) - cushionSeconds;
    const double timingRead = std::clamp(0.50 + margin * 0.62,
                                         0.02,
                                         0.98);
    double blended = baselineAggression * 0.28 + timingRead * 0.72;
    if (margin < -0.75) {
        blended *= 0.18;
    } else if (margin < -0.35) {
        blended *= 0.32;
    } else if (margin < -0.12) {
        blended *= 0.55;
    } else if (margin > 0.55) {
        blended += 0.08;
    }
    return std::clamp(blended, floor, ceiling);
}

bool runnerAttemptsTimedAdvance(const TagPlay& tag,
                                double baselineAggression,
                                double floor,
                                double ceiling,
                                Random& random) {
    return random.chance(timedAdvanceProbability(tag, baselineAggression, floor, ceiling));
}

ThrowOption makeThrowOption(const TagPlay& tag,
                            double runRisk,
                            double extraBaseRisk) {
    ThrowOption option;
    option.targetBase = tag.base;
    option.ballArrivalTime = tag.ballArrivalTime;
    option.runnerArrivalTime = tag.runnerArrivalTime;
    option.outProbability = tagOutProbability(tag);
    option.runRisk = runRisk;
    option.extraBaseRisk = extraBaseRisk;
    option.badThrowRisk = 0.03;
    option.accuracy = 1.0 - option.badThrowRisk;
    return option;
}

namespace {

double leverageMultiplier(const DefensiveDecisionContext& context) {
    const int scoreDiff = context.offenseScore - context.defenseScore;
    double leverage = 1.0;
    if (context.inning >= 7) {
        leverage += 0.16;
    }
    if (context.inning >= 9) {
        leverage += 0.12;
    }
    if (std::abs(scoreDiff) <= 1) {
        leverage += 0.18;
    } else if (std::abs(scoreDiff) >= 5) {
        leverage -= 0.18;
    }
    if (context.outs == 2) {
        leverage += 0.08;
    }
    return std::clamp(leverage, 0.72, 1.45);
}

double throwRiskPenalty(const ThrowOption& option,
                        const DefensiveDecisionContext& context) {
    double penalty = option.badThrowRisk * 1.8;
    if (option.targetBase == 4) {
        penalty += 0.03;
    }
    if (context.fieldingDistanceToTarget > 190.0) {
        penalty += 0.06;
    } else if (context.fieldingDistanceToTarget > 150.0) {
        penalty += 0.03;
    }
    if (context.outs == 2 && option.targetBase != 4) {
        penalty += 0.06;
    }
    return penalty;
}

std::string decisionReasonFor(const ThrowOption& option,
                              const DefensiveDecisionContext& context,
                              double score) {
    std::ostringstream out;
    if (option.targetBase == 4) {
        out << "protect run";
    } else if (context.forcePlayAvailable) {
        out << "take force";
    } else if (option.extraBaseRisk >= 0.60) {
        out << "cut lead runner";
    } else {
        out << "contain runner";
    }
    out << " pOut " << static_cast<int>(std::round(option.outProbability * 100.0))
        << "% score " << std::fixed << std::setprecision(2) << score;
    return out.str();
}

} // namespace

DefensiveDecision chooseDefensiveDecision(std::vector<ThrowOption> options,
                                          const DefensiveDecisionContext& context) {
    DefensiveDecision decision;
    decision.options = std::move(options);
    const ThrowOption* bestOption = nullptr;
    double bestScore = -1000.0;
    const double leverage = leverageMultiplier(context);
    for (const ThrowOption& option : decision.options) {
        const double runValue = option.targetBase == 4
            ? 1.12 * option.runRisk
            : 0.52 * option.extraBaseRisk;
        const double outValue = option.outProbability * (0.88 + context.outs * 0.18);
        const double lateRunBonus = option.targetBase == 4 && context.inning >= 7
            ? 0.18 * option.runRisk
            : 0.0;
        const double score = (outValue + runValue + lateRunBonus) * leverage
            - throwRiskPenalty(option, context);
        if (score > bestScore) {
            bestScore = score;
            bestOption = &option;
        }
    }

    const double holdThreshold =
        context.outs == 2 ? 0.78 :
        context.inning >= 8 ? 0.63 : 0.58;
    if (bestOption != nullptr
        && bestOption->outProbability >= 0.22
        && bestScore >= holdThreshold) {
        decision.chosenTargetBase = bestOption->targetBase;
        decision.holdBall = false;
        decision.cutoff = (bestOption->targetBase >= 3
                           && (context.fieldingDistanceToTarget > 165.0
                               || bestOption->outProbability < 0.50));
        decision.reason = decisionReasonFor(*bestOption, context, bestScore);
        return decision;
    }

    decision.holdBall = true;
    decision.reason = bestOption == nullptr
        ? "hold ball: no throw option"
        : "hold ball: low value/risk";
    return decision;
}

namespace {

const Fielder* findFielder(const DefenseAlignment& defense, FieldPosition position) {
    for (const Fielder& fielder : defense.fielders) {
        if (fielder.position == position) {
            return &fielder;
        }
    }
    return nullptr;
}

const Fielder* chooseCutoffFielder(const DefenseAlignment& defense,
                                   int targetBase,
                                   double sprayAngle) {
    if (targetBase == 4) {
        if (sprayAngle > 18.0) {
            if (const Fielder* firstBase = findFielder(defense, FieldPosition::FirstBase)) {
                return firstBase;
            }
        }
        if (sprayAngle < -8.0) {
            if (const Fielder* shortstop = findFielder(defense, FieldPosition::Shortstop)) {
                return shortstop;
            }
        }
        if (const Fielder* secondBase = findFielder(defense, FieldPosition::SecondBase)) {
            return secondBase;
        }
    }
    if (targetBase == 3) {
        if (const Fielder* shortstop = findFielder(defense, FieldPosition::Shortstop)) {
            return shortstop;
        }
    }
    if (targetBase == 2) {
        const FieldPosition preferred = sprayAngle < 0.0
            ? FieldPosition::Shortstop
            : FieldPosition::SecondBase;
        if (const Fielder* middleInfielder = findFielder(defense, preferred)) {
            return middleInfielder;
        }
    }
    return nullptr;
}

double throwDistanceToBase(const Vector3& fieldingPoint, int targetBase) {
    const AnimationPoint from{fieldingPoint.x, fieldingPoint.y, fieldingPoint.z, 0.0};
    return distanceFeet(from, runnerBasePoint(targetBase, 0.0));
}

} // namespace

DefensiveDecisionContext makeDecisionContext(const GameState& state,
                                             const PlayResult& result,
                                             int targetBase,
                                             int basesOnHit,
                                             bool forcePlayAvailable) {
    DefensiveDecisionContext context;
    context.inning = state.inning;
    context.isTop = state.isTop;
    context.outs = state.outs;
    context.offenseScore = state.isTop ? state.awayScore : state.homeScore;
    context.defenseScore = state.isTop ? state.homeScore : state.awayScore;
    context.basesOnHit = basesOnHit;
    context.forcePlayAvailable = forcePlayAvailable;
    context.fieldingDistanceToTarget = targetBase > 0
        ? throwDistanceToBase(result.fieldingPoint, targetBase)
        : 0.0;
    return context;
}

namespace {

double throwDistanceBetween(const Vector3& fromPoint, const Vector3& toPoint) {
    const double dx = toPoint.x - fromPoint.x;
    const double dy = toPoint.y - fromPoint.y;
    return std::sqrt(dx * dx + dy * dy);
}

} // namespace

ThrowDecision makeDefensiveThrowDecision(const PlayResult& result,
                                         const DefensiveDecision& decision,
                                         const DefenseAlignment& defense) {
    ThrowDecision throwDecision;
    if (decision.holdBall || decision.chosenTargetBase == 0) {
        return throwDecision;
    }

    const int targetBase = decision.chosenTargetBase;
    throwDecision.targetBase = targetBase;
    throwDecision.targetSequence = {targetBase};

    const double throwDistance = throwDistanceToBase(result.fieldingPoint, targetBase);
    const bool longThrow = throwDistance > 170.0;
    if ((decision.cutoff || longThrow)
        && targetBase >= 2
        && targetBase <= 4) {
        if (const Fielder* cutoff = chooseCutoffFielder(defense,
                                                       targetBase,
                                                       result.battedBall.sprayAngle)) {
            throwDecision.useCutoff = true;
            throwDecision.cutoffFielderName = cutoff->name;
            throwDecision.cutoffPoint = cutoff->startPosition;
        }
    }
    return throwDecision;
}

void applyThrowAccuracy(PlayResult& result,
                        TagPlay& tag,
                        double fielderArm,
                        Random& random) {
    if (result.throwDecision.targetBase != 3
        && result.throwDecision.targetBase != 4) {
        result.throwDecision.throwAccuracy = 1.0;
        return;
    }

    double distance = throwDistanceToBase(result.fieldingPoint,
                                          result.throwDecision.targetBase);
    if (result.throwDecision.useCutoff) {
        const Vector3 target{
            runnerBasePoint(result.throwDecision.targetBase, 0.0).x,
            runnerBasePoint(result.throwDecision.targetBase, 0.0).y,
            0.0
        };
        const double firstLeg = throwDistanceBetween(result.fieldingPoint,
                                                     result.throwDecision.cutoffPoint);
        const double secondLeg = throwDistanceBetween(result.throwDecision.cutoffPoint,
                                                      target);
        distance = std::max(firstLeg, secondLeg);
    }
    const double distanceFactor = std::clamp((distance - 130.0) / 220.0, 0.0, 0.16);
    const double armFactor = std::clamp((fielderArm - 128.0) / 220.0, -0.08, 0.10);
    const double cutoffFactor = result.throwDecision.useCutoff ? -0.025 : 0.0;
    const double baseRisk = result.throwDecision.targetBase == 4 ? 0.035 : 0.025;
    const double accuracy = styleNoise(result.fielderName + "|accuracy") * 0.021;
    const double badThrowRisk = std::clamp(baseRisk + accuracy + distanceFactor - armFactor + cutoffFactor,
                                           0.01,
                                           0.18);

    const bool wasRunnerSafe = tag.runnerSafe;
    result.throwDecision.throwAccuracy = 1.0 - badThrowRisk;
    if (!random.chance(badThrowRisk)) {
        return;
    }

    result.throwDecision.badThrow = true;
    result.throwDecision.throwAccuracy = 1.0 - badThrowRisk;
    result.throwDecision.offlineFeet = random.real(4.0, 18.0);
    result.throwDecision.arrivalDelaySeconds = random.real(0.15, 0.45);
    tag.ballArrivalTime += result.throwDecision.arrivalDelaySeconds;
    tag.tagTime += 0.08 + result.throwDecision.offlineFeet * 0.01;
    tag.runnerSafe = !(tag.ballArrivalTime + tag.tagTime < tag.runnerArrivalTime);
    if (!wasRunnerSafe && tag.runnerSafe) {
        result.throwingError = true;
        result.throwingErrorFielderName = result.throwDecision.useCutoff
            ? result.throwDecision.cutoffFielderName
            : result.fielderName;
    }
}

bool badThrowAllowsExtraBase(PlayResult& result, Random& random) {
    if (!result.throwDecision.badThrow || result.throwDecision.offlineFeet < 12.0) {
        return false;
    }
    const double chance = std::clamp((result.throwDecision.offlineFeet - 10.0) * 0.035,
                                     0.05,
                                     0.35);
    if (!random.chance(chance)) {
        return false;
    }
    result.throwingError = true;
    result.badThrowExtraBase = true;
    if (result.throwingErrorFielderName.empty()) {
        result.throwingErrorFielderName = result.throwDecision.useCutoff
            ? result.throwDecision.cutoffFielderName
            : result.fielderName;
    }
    return true;
}

} // namespace joji::detail
