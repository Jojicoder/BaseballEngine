// Base-running paths for replays and the SFML viewer.
#include "GameEngineInternal.h"

#include <algorithm>
#include <cmath>

namespace joji::detail {

AnimationPoint runnerBasePoint(int base, double timeSeconds) {
    switch (base) {
        case 1: return {90.0, 90.0, 0.0, timeSeconds};
        case 2: return {0.0, 180.0, 0.0, timeSeconds};
        case 3: return {-90.0, 90.0, 0.0, timeSeconds};
        case 4: return {0.0, 0.0, 0.0, timeSeconds};
        case 0:
        default:
            return {0.0, 0.0, 0.0, timeSeconds};
    }
}

namespace {

bool supportsRunnerAnimation(AtBatResultType type) {
    return type == AtBatResultType::Walk
        || type == AtBatResultType::HitByPitch
        || type == AtBatResultType::Single
        || type == AtBatResultType::Double
        || type == AtBatResultType::Triple
        || type == AtBatResultType::HomeRun
        || type == AtBatResultType::FielderChoice
        || type == AtBatResultType::GroundOut
        || type == AtBatResultType::FlyOut
        || type == AtBatResultType::SacrificeBunt
        || type == AtBatResultType::SqueezeBunt
        || type == AtBatResultType::BuntSingle
        || type == AtBatResultType::BuntFielderChoice;
}

bool runnerScoredOnPlay(const PlayResult& result, const std::string& runnerName) {
    return std::find(result.scorers.begin(), result.scorers.end(), runnerName) != result.scorers.end();
}

} // namespace

std::vector<AnimationPoint> makeRunnerPath(int fromBase, int toBase, double secondsPerBase) {
    std::vector<AnimationPoint> points;
    const int finalBase = std::clamp(toBase, 0, 4);
    const int startBase = std::clamp(fromBase, 0, 3);
    if (finalBase <= startBase) {
        points.push_back(runnerBasePoint(startBase, 0.0));
        return points;
    }

    const int baseCount = finalBase - startBase;
    double duration = secondsPerBase * static_cast<double>(baseCount);
    if (secondsPerBase > 0.0) {
        constexpr double RunnerVisualSpeedScale = 1.45;
        // Realistic visual timing: batter-runner to 1B ~3.8s, advancing runner ~3.5s/base.
        // Throw from outfield arrives at ~4-5s, so runner should be just ahead.
        const double minimumDuration =
            baseCount >= 3 ? 10.5 :
            baseCount == 2 ?  7.0 :
            startBase == 0 ?  3.8 : 3.2;
        duration = std::max(duration * RunnerVisualSpeedScale, minimumDuration);
    }

    for (int base = startBase; base <= finalBase; ++base) {
        const double progress = baseCount > 0
            ? static_cast<double>(base - startBase) / static_cast<double>(baseCount)
            : 0.0;
        points.push_back(runnerBasePoint(base, duration * progress));
    }
    return points;
}

namespace {

void stretchRunnerPathToDuration(std::vector<AnimationPoint>& points, double durationSeconds) {
    if (points.empty() || durationSeconds <= 0.0) {
        return;
    }
    const double currentDuration = std::max(0.001, points.back().timeSeconds);
    const double scale = durationSeconds / currentDuration;
    for (AnimationPoint& point : points) {
        point.timeSeconds *= scale;
    }
}

} // namespace

double distanceFeet(const AnimationPoint& left, const AnimationPoint& right) {
    const double dx = right.x - left.x;
    const double dy = right.y - left.y;
    return std::sqrt(dx * dx + dy * dy);
}

std::vector<RunnerAnimation> buildRunnerAnimationsFromBases(
    const std::array<std::optional<std::string>, 3>& beforeBases,
    const GameState& afterState,
    const PlayResult& result) {
    std::vector<RunnerAnimation> runners;
    if (!supportsRunnerAnimation(result.type)) {
        return runners;
    }

    std::vector<std::pair<std::string, int>> candidates;
    candidates.reserve(4);
    candidates.push_back({result.batterName, 0});
    for (int i = 0; i < 3; ++i) {
        if (beforeBases[static_cast<std::size_t>(i)].has_value()) {
            candidates.push_back({*beforeBases[static_cast<std::size_t>(i)], i + 1});
        }
    }

    for (const auto& candidate : candidates) {
        const std::string& runnerName = candidate.first;
        const int fromBase = candidate.second;
        int toBase = -1;
        for (int i = 0; i < 3; ++i) {
            if (afterState.bases[static_cast<std::size_t>(i)].has_value()
                && *afterState.bases[static_cast<std::size_t>(i)] == runnerName) {
                toBase = i + 1;
                break;
            }
        }

        const bool scored = runnerScoredOnPlay(result, runnerName);
        if (scored) {
            toBase = 4;
        }
        if (toBase < 0 || toBase == fromBase) {
            continue;
        }

        RunnerAnimation animation;
        animation.runnerName = runnerName;
        animation.fromBase = fromBase;
        animation.toBase = toBase;
        animation.scored = scored;
        const double secondsPerBase = result.type == AtBatResultType::Walk ? 4.5 : 2.5;
        animation.points = makeRunnerPath(fromBase, toBase, secondsPerBase);
        if (!animation.points.empty()) {
            animation.durationSeconds = animation.points.back().timeSeconds;
        }
        runners.push_back(animation);
    }

    // アウトになった走者のアニメーション (刺殺)
    for (const auto& runnerOut : result.runnerOuts) {
        RunnerAnimation animation;
        animation.runnerName = runnerOut.runnerName;
        animation.fromBase = runnerOut.fromBase;
        animation.toBase = runnerOut.outAtBase;
        animation.out = true;
        animation.scored = false;
        const double secondsPerBase = 2.5;
        animation.points = makeRunnerPath(runnerOut.fromBase, runnerOut.outAtBase, secondsPerBase);
        double timedArrival = 0.0;
        for (const TagPlay& tag : result.tagPlays) {
            if (tag.runnerName == runnerOut.runnerName
                && tag.base == runnerOut.outAtBase) {
                timedArrival = tag.runnerArrivalTime;
                break;
            }
        }
        if (timedArrival <= 0.0 && result.throwDecision.targetBase > 0) {
            const double fieldingTime = std::max(result.fielderTravelTime,
                                                 result.fieldingAvailableTime);
            timedArrival = throwArrivalSeconds(result.fieldingPoint,
                                               runnerOut.outAtBase,
                                               fieldingTime,
                                               128.0) + 0.23;
        }
        if (timedArrival > 0.0) {
            stretchRunnerPathToDuration(animation.points, timedArrival);
        }
        if (!animation.points.empty()) {
            animation.durationSeconds = animation.points.back().timeSeconds;
        }
        runners.push_back(animation);
    }

    // The viewer holds the first point until its timestamp. The decision time
    // covers just the first leg, even when an errant throw lets the runner score.
    for (auto& runner : runners) {
        if (runner.fromBase != 2 && runner.fromBase != 3) continue;
        const double arrival = result.tagUpArrival[runner.fromBase];
        if (arrival <= 0.0 || runner.points.size() < 2) continue;
        const double offset = arrival - runner.points[1].timeSeconds;
        runner.points.front().timeSeconds = std::max(result.fielderTravelTime,
                                                     result.fieldingAvailableTime);
        for (std::size_t i = 1; i < runner.points.size(); ++i) {
            runner.points[i].timeSeconds += offset;
        }
        runner.durationSeconds = runner.points.back().timeSeconds;
    }
    return runners;
}

std::vector<RunnerAnimation> buildBaseRunningAnimations(
    const std::vector<BaseRunningEvent>& events)
{
    std::vector<RunnerAnimation> result;
    for (const auto& ev : events) {
        if (ev.runnerName.empty()) continue;
        RunnerAnimation anim;
        anim.runnerName = ev.runnerName;
        anim.fromBase   = ev.fromBase;
        anim.toBase     = ev.toBase; // 4 = home is valid in RunnerAnimation
        anim.scored     = ev.scored;
        anim.out        = (ev.type == BaseRunningEventType::CaughtStealing
                           || ev.type == BaseRunningEventType::PickoffOut);
        const double spb = 2.5;
        anim.points = makeRunnerPath(ev.fromBase, ev.toBase, spb);
        if (!anim.points.empty())
            anim.durationSeconds = anim.points.back().timeSeconds;
        result.push_back(anim);
    }
    return result;
}

} // namespace joji::detail
