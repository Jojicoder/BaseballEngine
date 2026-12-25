// regression_probe.cpp — used by tests/regression.sh.
//
// Writes what the season export does not contain, so that refactoring cannot
// change it unnoticed: every animation plan, the full box scores (including
// fielding stats), fast mode, and the text output of simulate().
//
// Usage: ./JojiRegressionProbe <out-dir>

#include "GameEngine.h"
#include "JsonExporter.h"
#include "Teams.h"

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <string>

namespace {

void line(std::ostream& out, const std::string& name, std::initializer_list<int> values) {
    out << name;
    for (int value : values) out << ' ' << value;
    out << '\n';
}

void writeStats(std::ostream& out, const joji::GameEngine& engine) {
    line(out, "score", {engine.state().awayScore, engine.state().homeScore, engine.state().inning});
    for (const auto* t : {&engine.awayBoxScore(), &engine.homeBoxScore()}) {
        line(out, "team", {t->runs, t->hits, t->walks, t->atBats, t->strikeouts, t->homeRuns,
            t->totalBases, t->errors, t->extraBasesTaken, t->runnerOutsOnBases,
            t->runnersThrownOutAtHome, t->sacFlyAttempts, t->sacFlySuccesses, t->sacBunts,
            t->doubles_, t->badThrows, t->throwingErrors, t->stolenBaseAttempts, t->stolenBases,
            t->caughtStealing, t->wildPitches, t->passedBalls, t->balks, t->pickoffAttempts,
            t->pickoffOuts, t->buntAttempts, t->buntSuccesses, t->infieldFlies});
    }
    for (const auto* side : {&engine.awayPlayerStats(), &engine.homePlayerStats()}) {
        for (const auto& p : *side) {
            line(out, p.name, {p.atBats, p.runs, p.hits, p.doubles, p.triples, p.homeRuns, p.walks,
                p.strikeouts, p.totalBases, p.rbi, p.sacFlies, p.sacBunts, p.gidp,
                p.reachedOnError, p.hitByPitch, p.stolenBases, p.caughtStealing,
                p.runnersCaughtStealing, p.putouts, p.assists, p.errors, p.outfieldAssists,
                p.rangeChances, p.rangePlays});
        }
    }
    for (const auto* side : {&engine.awayPitcherStats(), &engine.homePitcherStats()}) {
        for (const auto& p : *side) {
            line(out, p.name, {p.games, p.gamesStarted, p.outsRecorded, p.runsAllowed,
                p.earnedRuns, p.strikeouts, p.walks, p.homeRunsAllowed, p.hitsAllowed,
                p.battersFaced, p.wins, p.losses, p.saves, p.holds, p.blownSaves, p.pitches,
                p.gamesFinished, p.inheritedRunners, p.inheritedRunnersScored});
        }
    }
    for (const auto* side : {&engine.awayLineScore(), &engine.homeLineScore()}) {
        out << joji::exportNullableIntArrayToJson(*side) << '\n';
    }
    for (const auto& log : engine.logs()) out << log.inning << ' ' << log.isTop << ' ' << log.text << '\n';
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: ./JojiRegressionProbe <out-dir>\n";
        return 2;
    }
    const std::filesystem::path root(argv[1]);
    std::filesystem::create_directories(root);
    const auto teams = joji::allTeams();

    for (unsigned game = 0; game < 90; ++game) {
        const auto& away = teams[game % teams.size()];
        const auto& home = teams[(game * 7 + 3) % teams.size()];
        if (away.name() == home.name()) continue;

        joji::GameRules rules;
        rules.absChallenges = game % 2 == 1;
        if (game % 5 == 0) rules.rainAfterInning = 6;
        if (game % 3 == 0) rules.pickoffLimit = 2;

        joji::GameEngine engine(away, home, joji::Random{std::optional<std::uint32_t>{9000u + game}},
                                rules, home.homeBallpark());
        std::ofstream out(root / ("game-" + std::to_string(game) + ".txt"));

        if (game < 30) {
            // Pitch by pitch, as the SFML viewer does: keep every animation plan.
            for (int step = 0; step < 2000 && !engine.isComplete(); ++step) {
                engine.simulateNextPitch();
                if (engine.latestAnimationPlan()) out << joji::exportAnimationPlanToJson(*engine.latestAnimationPlan());
                if (engine.hasPendingAtBatResult()) {
                    engine.applyPendingAtBatResult();
                    if (engine.latestAnimationPlan()) out << joji::exportAnimationPlanToJson(*engine.latestAnimationPlan());
                }
            }
            engine.settleHalfInningIfNeeded();
        } else {
            // Whole games through simulate(), half of them in fast mode.
            engine.setFastMode(game < 60);
            engine.simulate(out);
        }
        writeStats(out, engine);
    }
    return 0;
}
