// game_export.cpp — one game or a full JBL season as pitch-by-pitch JSON.
//
// Usage:
//   ./JojiGameExport [seed]
//   ./JojiGameExport --season 2026 --all-games --out-dir public/jbl/seasons/2026 [--limit N]
//   ./JojiGameExport --season 2026 --incremental --out-dir public/jbl/seasons/2026 [--through YYYY-MM-DD]
//   ./JojiGameExport --season 2026 --playoffs --out-dir public/jbl/seasons/2026
//   ./JojiGameExport --season 2027 --draft [--draft-seed N] --incremental --out-dir public/jbl/seasons/2027
//
// From 2027, --incremental fixes the season's fixtures in <out-dir>/schedule.tsv on January 1
// of that year (or right away with --fix-schedule) and reads them from there afterwards.
//
// --playoffs needs the full regular season in <out-dir>/schedule-log.tsv. It writes
// playoffs.json and playoffs/games/*.json without touching season.json or
// games/index.json (so regular-season standings are unaffected).
//
// --draft runs the offseason draft (seed = --draft-seed, default: the season year)
// and plays the season with the resulting rosters. It applies to every mode above
// (including --playoffs), so pass it consistently for a given season. Without it the
// hand-authored rosters in Teams.cpp are used, which is what 2026 was published with.
//
// --incremental exports only games not already recorded in
// <out-dir>/schedule-log.tsv, up through --through (defaults to today), and
// merges them into season.json/games/index.json without re-simulating games
// that were exported on a previous run.

#include "BallPhysicsEngine.h"
#include "DraftEngine.h"
#include "GameEngine.h"
#include "JsonExporter.h"
#include "PlayerStyle.h"
#include "PlayerTraits.h"
#include "ProgressionEngine.h"
#include "SeasonDates.h"
#include "Teams.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr int kIntraSeries = 18;
constexpr int kInterSeries = 6;
constexpr int kExpectedSeasonGames = 1458;
constexpr int kSeasonRounds = 162;

struct CliOptions {
    bool seasonMode = false;
    bool allGames = false;
    bool incremental = false;
    bool playoffs = false;
    bool draft = false;
    bool previews = false;       // write previews/<date>.json for upcoming games
    std::string previewDate;     // preview this date instead of the next playing day(s)
    int previewDays = 1;
    int previewSims = 400;       // simulations behind each win probability
    bool fixSchedule = false;   // write schedule.tsv now instead of waiting for January 1
    std::optional<unsigned> draftSeed;
    int season = 2026;
    int limit = 0;
    std::string outDir;
    std::string through;
    std::optional<uint32_t> seed;
};

struct GameExport {
    std::string gameId;
    std::string date;
    int awayIdx = 0;
    int homeIdx = 0;
    std::string away;
    std::string home;
    std::string venue;
    int awayScore = 0;
    int homeScore = 0;
    std::string gameFile;
    std::string winPitcher;
    std::string lossPitcher;
    std::string savePitcher;
    std::string json;
};

struct TeamStanding {
    int wins = 0;
    int losses = 0;
    int rs = 0;
    int ra = 0;
};

struct PendingGame {
    int awayIdx = 0;
    int homeIdx = 0;
    int dayIndex = 0;
};

std::vector<std::vector<std::pair<int, int>>> roundRobinRounds(std::vector<int> teamIndices) {
    std::vector<std::vector<std::pair<int, int>>> rounds;
    const int teamCount = static_cast<int>(teamIndices.size());
    if (teamCount % 2 != 0 || teamCount < 2) return rounds;

    std::vector<int> rotation = teamIndices;
    for (int round = 0; round < teamCount - 1; ++round) {
        std::vector<std::pair<int, int>> pairs;
        for (int i = 0; i < teamCount / 2; ++i) {
            pairs.push_back({rotation[static_cast<std::size_t>(i)],
                             rotation[static_cast<std::size_t>(teamCount - 1 - i)]});
        }
        rounds.push_back(pairs);

        const int moved = rotation.back();
        for (int i = teamCount - 1; i > 1; --i) {
            rotation[static_cast<std::size_t>(i)] = rotation[static_cast<std::size_t>(i - 1)];
        }
        rotation[1] = moved;
    }
    return rounds;
}

std::string leagueLabel(joji::League league) {
    switch (league) {
        case joji::League::A: return "North League";
        case joji::League::B: return "Mid League";
        case joji::League::C: return "South League";
    }
    return "JBL";
}

std::string todayDate() {
    const std::time_t t = std::time(nullptr);
    std::tm* tm = std::localtime(&t);
    char dateBuf[16];
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", tm);
    return dateBuf;
}

// dayIndex counts playing days from Opening Day; the All-Star break (and any other
// no-game days) are skipped.  See include/SeasonDates.h.
std::string dateForDay(int season, int dayIndex) {
    return joji::seasonDates(season).dateForPlayingDay(dayIndex);
}

std::string halfName(bool isTop) {
    return isTop ? "top" : "bottom";
}

std::string baseName(int base) {
    switch (base) {
        case 0: return "home";
        case 1: return "first";
        case 2: return "second";
        case 3: return "third";
        case 4: return "home";
        default: return "home";
    }
}

std::string positionLabel(joji::Position position) {
    switch (position) {
        case joji::Position::Pitcher:     return "P";
        case joji::Position::Catcher:     return "C";
        case joji::Position::FirstBase:   return "1B";
        case joji::Position::SecondBase:  return "2B";
        case joji::Position::ThirdBase:   return "3B";
        case joji::Position::Shortstop:   return "SS";
        case joji::Position::LeftField:   return "LF";
        case joji::Position::CenterField: return "CF";
        case joji::Position::RightField:  return "RF";
    }
    return "CF";
}

std::string scoreJson(const joji::GameState& st) {
    std::ostringstream out;
    out << "{\"away\":" << st.awayScore << ",\"home\":" << st.homeScore << "}";
    return out.str();
}

std::string basesJson(const joji::GameState& st) {
    auto runner = [](const std::optional<std::string>& value) {
        return value ? joji::jsonString(*value) : std::string("null");
    };
    std::ostringstream out;
    out << "{\"first\":" << runner(st.bases[0])
        << ",\"second\":" << runner(st.bases[1])
        << ",\"third\":" << runner(st.bases[2]) << "}";
    return out.str();
}

std::string nullableLineScore(const std::vector<int>& values) {
    return joji::exportNullableIntArrayToJson(values);
}

std::string runnerNamesScored(const joji::PlayResult& result) {
    const auto& scored = result.scorers;
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < scored.size(); ++i) {
        if (i > 0) out << ",";
        out << joji::jsonString(scored[i]);
    }
    out << "]";
    return out.str();
}

std::string runnerAdvancesJson(const joji::GameState& before,
                               const joji::GameState& after,
                               const joji::PlayResult& result) {
    std::vector<std::string> items;
    auto afterBaseFor = [&](const std::string& runner) -> int {
        for (int i = 0; i < 3; ++i)
            if (after.bases[i] && *after.bases[i] == runner) return i + 1;
        return -1;
    };
    auto add = [&](const std::string& runner, int from, int to, const std::string& status) {
        std::ostringstream item;
        item << "{\"runner\":" << joji::jsonString(runner)
             << ",\"from\":" << joji::jsonString(baseName(from))
             << ",\"to\":" << joji::jsonString(baseName(to))
             << ",\"result\":" << joji::jsonString(status) << "}";
        items.push_back(item.str());
    };

    for (int i = 0; i < 3; ++i) {
        if (!before.bases[i]) continue;
        const std::string& runner = *before.bases[i];
        bool wasOut = false;
        int outBase = 0;
        for (const auto& runnerOut : result.runnerOuts) {
            if (runnerOut.runnerName == runner) {
                wasOut = true;
                outBase = runnerOut.outAtBase;
                break;
            }
        }
        if (wasOut) {
            add(runner, i + 1, outBase, "out");
            continue;
        }
        const int afterBase = afterBaseFor(runner);
        if (afterBase > 0) add(runner, i + 1, afterBase, afterBase == i + 1 ? "held" : "safe");
        else if (std::find(result.scorers.begin(), result.scorers.end(), runner) != result.scorers.end())
            add(runner, i + 1, 4, "scored");
    }

    const int batterBase = afterBaseFor(result.batterName);
    bool batterAlreadyOut = false;
    for (const auto& runnerOut : result.runnerOuts) {
        if (runnerOut.runnerName == result.batterName) {
            batterAlreadyOut = true;
            break;
        }
    }
    if (result.type == joji::AtBatResultType::HomeRun) add(result.batterName, 0, 4, "scored");
    else if (batterBase > 0) add(result.batterName, 0, batterBase, "safe");
    else if (!batterAlreadyOut) {
        const bool batterOut =
            result.type == joji::AtBatResultType::StrikeOut ||
            result.type == joji::AtBatResultType::GroundOut ||
            result.type == joji::AtBatResultType::FlyOut ||
            result.type == joji::AtBatResultType::InfieldFly ||
            result.type == joji::AtBatResultType::SacrificeBunt ||
            result.type == joji::AtBatResultType::SqueezeBunt;
        if (batterOut) {
            const int target = result.throwDecision.targetBase > 0
                ? result.throwDecision.targetBase
                : (result.type == joji::AtBatResultType::FlyOut ||
                   result.type == joji::AtBatResultType::InfieldFly ? 0 : 1);
            add(result.batterName, 0, target, "out");
        }
    }
    for (const auto& runnerOut : result.runnerOuts) {
        if (runnerOut.runnerName == result.batterName) {
            add(result.batterName, 0, runnerOut.outAtBase, "out");
        }
    }

    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out << ",";
        out << items[i];
    }
    out << "]";
    return out.str();
}

std::string fieldersInvolvedJson(const joji::PlayResult& result) {
    std::vector<std::string> names;
    auto add = [&](const std::string& name) {
        if (!name.empty() &&
            std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
        }
    };
    add(result.fielderName);
    add(result.throwDecision.cutoffFielderName);
    add(result.throwingErrorFielderName);

    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out << ",";
        out << joji::jsonString(names[i]);
    }
    out << "]";
    return out.str();
}

std::string outRunnersJson(const joji::PlayResult& result) {
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < result.runnerOuts.size(); ++i) {
        if (i > 0) out << ",";
        out << joji::jsonString(result.runnerOuts[i].runnerName);
    }
    out << "]";
    return out.str();
}

std::string lineupJson(const std::vector<joji::Player>& lineup) {
    std::vector<std::string> names;
    names.reserve(lineup.size());
    for (const auto& player : lineup) names.push_back(player.name);
    return joji::exportStringArrayToJson(names);
}

std::string battersJson(const std::vector<joji::PlayerBoxScore>& stats,
                        const std::string& teamName) {
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < stats.size(); ++i) {
        const auto& p = stats[i];
        if (i > 0) out << ",";
        out << "{\"name\":" << joji::jsonString(p.name)
            << ",\"team\":" << joji::jsonString(teamName)
            << ",\"age\":" << p.age
            << ",\"jerseyNumber\":" << p.jerseyNumber
            << ",\"position\":" << joji::jsonString(positionLabel(p.position))
            << ",\"ab\":" << p.atBats
            << ",\"r\":" << p.runs
            << ",\"h\":" << p.hits
            << ",\"rbi\":" << p.rbi
            << ",\"sb\":" << p.stolenBases
            << ",\"cs\":" << p.caughtStealing
            << ",\"gidp\":" << p.gidp
            << ",\"hbp\":" << p.hitByPitch
            << ",\"sf\":" << p.sacFlies
            << ",\"sh\":" << p.sacBunts
            << ",\"bb\":" << p.walks
            << ",\"so\":" << p.strikeouts
            << ",\"hr\":" << p.homeRuns
            << ",\"runs\":" << p.runs
            << "}";
    }
    out << "]";
    return out.str();
}

std::string pitchersJson(const std::vector<joji::PitcherBoxScore>& stats,
                         const std::string& teamName) {
    std::ostringstream out;
    out << "[";
    for (std::size_t i = 0; i < stats.size(); ++i) {
        const auto& p = stats[i];
        if (i > 0) out << ",";
        out << std::fixed << std::setprecision(1)
            << "{\"name\":" << joji::jsonString(p.name)
            << ",\"team\":" << joji::jsonString(teamName)
            << ",\"jerseyNumber\":" << p.jerseyNumber
            << ",\"gamesStarted\":" << p.gamesStarted
            << ",\"role\":" << joji::jsonString(joji::toString(p.role))
            << ",\"outsRecorded\":" << p.outsRecorded
            << ",\"ip\":" << p.ip()
            << ",\"h\":" << p.hitsAllowed
            << ",\"r\":" << p.runsAllowed
            << ",\"er\":" << p.earnedRuns
            << ",\"bb\":" << p.walks
            << ",\"so\":" << p.strikeouts
            << ",\"hr\":" << p.homeRunsAllowed
            << ",\"pitches\":" << p.pitches
            << ",\"wins\":" << p.wins
            << ",\"losses\":" << p.losses
            << ",\"saves\":" << p.saves
            << "}";
    }
    out << "]";
    return out.str();
}

std::optional<std::string> findPitcherWithStat(const std::vector<joji::PitcherBoxScore>& awayStats,
                                                const std::vector<joji::PitcherBoxScore>& homeStats,
                                                const std::string& stat) {
    auto find = [&](const std::vector<joji::PitcherBoxScore>& stats) -> std::optional<std::string> {
        for (const auto& p : stats) {
            if (stat == "win" && p.wins > 0) return p.name;
            if (stat == "loss" && p.losses > 0) return p.name;
            if (stat == "save" && p.saves > 0) return p.name;
        }
        return std::nullopt;
    };
    if (auto name = find(awayStats)) return name;
    if (auto name = find(homeStats)) return name;
    return std::nullopt;
}

std::string pitcherWithStat(const std::vector<joji::PitcherBoxScore>& awayStats,
                            const std::vector<joji::PitcherBoxScore>& homeStats,
                            const std::string& stat) {
    if (auto name = findPitcherWithStat(awayStats, homeStats, stat)) return joji::jsonString(*name);
    return "null";
}

std::string teamSlug(const std::string& name) {
    std::string slug;
    for (char ch : name) {
        if (std::isalnum(static_cast<unsigned char>(ch))) {
            slug.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        } else if (!slug.empty() && slug.back() != '-') {
            slug.push_back('-');
        }
    }
    if (!slug.empty() && slug.back() == '-') slug.pop_back();
    return slug;
}

// ── Rest days and tired relievers (2027+) ───────────────────────────────────
//
// Until 2026 the same nine hitters played every game and the best relievers
// pitched every day.  Games are simulated independently from a per-game seed,
// so rest cannot be carried from one game to the next; it is rolled per game
// instead (mt19937 is fully specified, so this is identical on every platform):
//   * each lineup regular sits out with probability 1/12 (at most 2 per team);
//     a bench player of the same kind (catcher / infielder / outfielder) starts
//   * each reliever is unavailable with probability 1/2 (at least 4 stay available)
constexpr unsigned kRestChanceDenominator = 12;
constexpr std::size_t kMaxRestingRegulars = 2;
constexpr unsigned kTiredRelieverChanceDenominator = 2;
constexpr std::size_t kMinAvailableRelievers = 4;

enum class PositionGroup { Catcher, Infield, Outfield, Other };

PositionGroup positionGroup(joji::Position position) {
    switch (position) {
        case joji::Position::Catcher: return PositionGroup::Catcher;
        case joji::Position::FirstBase:
        case joji::Position::SecondBase:
        case joji::Position::ThirdBase:
        case joji::Position::Shortstop: return PositionGroup::Infield;
        case joji::Position::LeftField:
        case joji::Position::CenterField:
        case joji::Position::RightField: return PositionGroup::Outfield;
        default: return PositionGroup::Other;
    }
}

void applyRestDays(joji::Team& team, uint32_t salt, std::vector<std::string>& unavailableRelievers) {
    std::mt19937 rng(salt);

    std::size_t resting = 0;
    for (std::size_t lineupIdx = 0; lineupIdx < team.lineup().size() && resting < kMaxRestingRegulars; ++lineupIdx) {
        if (rng() % kRestChanceDenominator != 0) continue;
        const joji::Player& regular = team.lineup()[lineupIdx];
        const PositionGroup group = positionGroup(regular.position);
        if (group == PositionGroup::Other) continue;

        // Best unused bench player of the same kind (exact position wins a tie).
        std::optional<std::size_t> pick;
        int pickScore = -1;
        for (std::size_t b = 0; b < team.bench().size(); ++b) {
            if (team.usedBench()[b]) continue;
            const joji::Player& candidate = team.bench()[b];
            if (positionGroup(candidate.position) != group) continue;
            const int score = candidate.contact + candidate.fielding + (candidate.position == regular.position ? 25 : 0);
            if (score > pickScore) {
                pickScore = score;
                pick = b;
            }
        }
        if (!pick) continue;
        team.sendPinchHitter(*pick, lineupIdx);
        ++resting;
    }

    const auto& bullpen = team.bullpen();
    std::size_t available = bullpen.size();
    for (const auto& reliever : bullpen) {
        if (available <= kMinAvailableRelievers) break;
        if (rng() % kTiredRelieverChanceDenominator != 0) continue;
        unavailableRelievers.push_back(reliever.name);
        --available;
    }
}

// ── Day form ────────────────────────────────────────────────────────────────
//
// Each player rides a slow wave (a new level about every ten days, different for
// every player) plus a little day-to-day noise.  It depends only on the player's
// name and the date, so any game can be re-simulated on its own.
constexpr int kFormWaveDays = 10;
constexpr double kFormWaveSize = 0.08;
constexpr double kFormDailySize = 0.02;

// Uniform in [-1, 1), the same on every platform.
double formNoise(const std::string& key) {
    std::uint64_t h = 1469598103934665603ull;  // FNV-1a
    for (const unsigned char c : key) h = (h ^ c) * 1099511628211ull;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return static_cast<double>(h >> 11) / static_cast<double>(1ull << 52) - 1.0;
}

// Days since 1970-01-01 for "YYYY-MM-DD".
int dayNumber(const std::string& date) {
    int y = std::stoi(date.substr(0, 4));
    const int m = std::stoi(date.substr(5, 2));
    const int d = std::stoi(date.substr(8, 2));
    y -= m <= 2;
    const int era = y / 400;
    const int yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

double formOn(const std::string& player, const char* kind, int day) {
    const std::string key = player + '|' + kind + '|';
    const int shifted = day + static_cast<int>((formNoise(key + "phase") + 1.0) * 500.0);
    const int wave = shifted / kFormWaveDays;
    const double t = static_cast<double>(shifted % kFormWaveDays) / kFormWaveDays;
    const double level = formNoise(key + std::to_string(wave)) * (1.0 - t)
                       + formNoise(key + std::to_string(wave + 1)) * t;
    return 1.0 + level * kFormWaveSize + formNoise(key + "d" + std::to_string(day)) * kFormDailySize;
}

using FormMap = std::map<std::string, joji::PlayerGameForm>;

FormMap dayForms(const joji::Team& away, const joji::Team& home, const std::string& date) {
    FormMap forms;
    const int day = dayNumber(date);
    for (const joji::Team* team : {&away, &home}) {
        for (const auto* group : {&team->lineup(), &team->bench(), &team->rotation(), &team->bullpen()}) {
            for (const auto& p : *group) {
                forms[p.name] = {formOn(p.name, "bat", day), formOn(p.name, "pitch", day),
                                 formOn(p.name, "field", day)};
            }
        }
    }
    return forms;
}

// Who was available at first pitch, with each one's form in percent above or below normal.
std::string teamFormJson(const joji::Team& team,
                         const FormMap& forms,
                         const std::vector<std::string>& unavailableRelievers) {
    std::ostringstream out;
    auto entry = [&](const joji::Player& p, bool pitcher, bool& first) {
        const auto& form = forms.at(p.name);
        const double value = pitcher ? form.pitchingForm : form.battingForm;
        out << (first ? "" : ",") << "{\"name\":" << joji::jsonString(p.name)
            << ",\"form\":" << std::lround((value - 1.0) * 100.0) << "}";
        first = false;
    };

    bool first = true;
    out << "{\"lineup\":[";
    for (const auto& p : team.lineup()) entry(p, false, first);
    out << "],\"bench\":[";
    first = true;
    for (const auto& p : team.bench()) {
        const bool starting = std::any_of(team.lineup().begin(), team.lineup().end(),
                                          [&](const joji::Player& s) { return s.name == p.name; });
        if (!starting) entry(p, false, first);
    }
    out << "],\"pitchers\":[";
    first = true;
    entry(team.starter(), true, first);
    for (const auto& p : team.bullpen()) {
        const bool tired = std::find(unavailableRelievers.begin(), unavailableRelievers.end(), p.name)
                           != unavailableRelievers.end();
        if (!tired) entry(p, true, first);
    }
    out << "]}";
    return out.str();
}

// How each player who appeared looks, keyed by name, for the replay (see PlayerStyle.h).
//   "pitch": [arm, tempo, kick, stride]
//   "bat":   [stance, crouch, hands, kick, swing, height, bulk]
std::string stylesJson(const joji::GameEngine& engine, const joji::Team& away, const joji::Team& home) {
    std::map<std::string, const joji::Player*> byName;
    for (const joji::Team* team : {&away, &home}) {
        for (const auto* group : {&team->lineup(), &team->bench(), &team->rotation(), &team->bullpen()}) {
            for (const auto& p : *group) byName.emplace(p.name, &p);
        }
        byName.emplace(team->starter().name, &team->starter());
    }
    std::map<std::string, std::pair<bool, bool>> appeared;  // batted, pitched
    for (const auto* stats : {&engine.awayPlayerStats(), &engine.homePlayerStats()}) {
        for (const auto& b : *stats) appeared[b.name].first = true;
    }
    for (const auto* stats : {&engine.awayPitcherStats(), &engine.homePitcherStats()}) {
        for (const auto& b : *stats) appeared[b.name].second = true;
    }
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto& [name, kinds] : appeared) {
        const auto found = byName.find(name);
        if (found == byName.end()) continue;
        out << (first ? "" : ",") << joji::jsonString(name) << ":{";
        first = false;
        if (kinds.second) {
            const auto s = joji::pitcherStyle(*found->second);
            out << "\"pitch\":[" << s.arm << "," << s.tempo << "," << s.kick << "," << s.stride << "]";
        }
        if (kinds.first) {
            const auto s = joji::batterStyle(*found->second);
            out << (kinds.second ? "," : "") << "\"bat\":[" << s.stance << "," << s.crouch << "," << s.hands << ","
                << s.kick << "," << s.swing << "," << s.height << "," << s.bulk << "]";
        }
        out << "}";
    }
    out << "}";
    return out.str();
}

// What each player who appeared is like on the field, keyed by name (see PlayerTraits.h). Whole
// numbers: 0 is neutral on the -100..100 scales, 100 is neutral on the percent scales.
//   "bat":   {"flyBall": -100 grounders .. 100 fly balls, "platoon": 40..160 how much left/right
//             matchups matter to him, "steal": 50..150 how eager he is to run}
//   "pitch": {"groundBall": -100 gives up flies .. 100 gets grounders,
//             "hold": -100 easy to run on .. 100 quick with a good move}
std::string traitsJson(const joji::GameEngine& engine, const joji::Team& away, const joji::Team& home) {
    std::map<std::string, const joji::Player*> byName;
    for (const joji::Team* team : {&away, &home}) {
        for (const auto* group : {&team->lineup(), &team->bench(), &team->rotation(), &team->bullpen()}) {
            for (const auto& p : *group) byName.emplace(p.name, &p);
        }
        byName.emplace(team->starter().name, &team->starter());
    }
    std::map<std::string, std::pair<bool, bool>> appeared;  // batted, pitched
    for (const auto* stats : {&engine.awayPlayerStats(), &engine.homePlayerStats()}) {
        for (const auto& b : *stats) appeared[b.name].first = true;
    }
    for (const auto* stats : {&engine.awayPitcherStats(), &engine.homePitcherStats()}) {
        for (const auto& b : *stats) appeared[b.name].second = true;
    }
    auto whole = [](double value, double scale) { return static_cast<int>(std::lround(value * scale)); };
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto& [name, kinds] : appeared) {
        const auto found = byName.find(name);
        if (found == byName.end()) continue;
        out << (first ? "" : ",") << joji::jsonString(name) << ":{";
        first = false;
        if (kinds.second) {
            const auto t = joji::pitcherTraits(*found->second);
            out << "\"pitch\":{\"groundBall\":" << whole(t.groundBall, 100) << ",\"hold\":" << whole(t.holdRunners, 100) << "}";
        }
        if (kinds.first) {
            const auto t = joji::batterTraits(*found->second);
            out << (kinds.second ? "," : "") << "\"bat\":{\"flyBall\":" << whole(t.flyBall, 100)
                << ",\"platoon\":" << whole(t.platoon, 100) << ",\"steal\":" << whole(t.stealNerve, 100) << "}";
        }
        out << "}";
    }
    out << "}";
    return out.str();
}

// ── Injured list ────────────────────────────────────────────────────────────
//
// MLB's injured list has a ten-day minimum.  A player's stints for a season come from his
// name alone (like form), so any single game can be simulated on its own: about half the
// players miss one stretch of 10-60 days somewhere between late March and the end of
// September, and a few miss a second.
constexpr int kIlSeasonDays = 185;
constexpr int kIlMinDays = 10;
constexpr int kIlExtraDays = 50;

bool onInjuredList(const std::string& name, int season, int day) {
    const int opening = dayNumber(std::to_string(season) + "-03-28");
    constexpr double chance[2] = {0.0, -0.7};  // formNoise is uniform on [-1, 1)
    for (int stint = 0; stint < 2; ++stint) {
        const std::string key = name + "|il|" + std::to_string(season) + "|" + std::to_string(stint);
        if (formNoise(key) >= chance[stint]) continue;
        const int start = opening + int((formNoise(key + "|start") + 1) / 2 * kIlSeasonDays);
        const double u = (formNoise(key + "|days") + 1) / 2;
        const int length = kIlMinDays + int(kIlExtraDays * u * u);
        if (day >= start && day < start + length) return true;
    }
    return false;
}

// Out for the game on `day`: on the injured list, or (from 2028) a short day-to-day knock.
// One definition for the game itself and for the probable-starter previews.
bool playerUnavailable(const std::string& name, int season, int day) {
    if (season >= 2027 && onInjuredList(name, season, day)) return true;
    if (season < 2028) return false;
    const int phase = int((formNoise(name + "|phase") + 1) * 7);
    const int window = (day + phase) / 14;
    const auto key = name + "|injury|" + std::to_string(window);
    return formNoise(key) < -0.95 && (day + phase) % 14 < 3 + int((formNoise(key + "|days") + 1) * 4);
}

GameExport simulateGame(const std::vector<joji::Team>& baseTeams,
                        int awayIdx,
                        int homeIdx,
                        int season,
                        uint32_t seed,
                        int awayStarterSlot,
                        int homeStarterSlot,
                        const std::string& date,
                        const std::string& gameId,
                        bool restDays) {
    joji::Team awayTeam = baseTeams[static_cast<std::size_t>(awayIdx)];
    joji::Team homeTeam = baseTeams[static_cast<std::size_t>(homeIdx)];
    awayTeam.setStarterSlot(awayStarterSlot);
    homeTeam.setStarterSlot(homeStarterSlot);

    // From 2027: regulars sit out now and then and tired relievers are unavailable.
    // Decided from the game seed alone, so a game is still reproducible by itself.
    std::vector<std::string> unavailableRelievers;
    // From 2027 a team plays with 26 active players; the 27th is in the minors and is called
    // up only while someone on the roster is on the injured list.
    const bool useIl = season >= 2027 && restDays && date.size() >= 10;
    const int today = useIl ? dayNumber(date) : 0;
    std::vector<std::string> onIl;
    auto isOnIl = [&](const std::string& name) { return useIl && onInjuredList(name, season, today); };
    if (useIl) {
        for (auto* team : {&awayTeam, &homeTeam}) {
            const std::size_t bench = team->bench().size();
            int out = 0;
            for (const auto& p : team->lineup()) if (isOnIl(p.name)) { onIl.push_back(p.name); ++out; }
            for (const auto& p : team->rotation()) if (isOnIl(p.name)) { onIl.push_back(p.name); ++out; }
            for (const auto& p : team->bullpen()) if (isOnIl(p.name)) {
                onIl.push_back(p.name);
                unavailableRelievers.push_back(p.name);
                ++out;
            }
            for (std::size_t i = 0; i < bench; ++i) {
                if (!isOnIl(team->bench()[i].name)) continue;
                onIl.push_back(team->bench()[i].name);
                team->markBenchUnavailable(i);
                if (i + 1 < bench) ++out;
            }
            if (out == 0 && bench >= 5) team->markBenchUnavailable(bench - 1);
        }
    }
    if (restDays) {
        applyRestDays(awayTeam, seed ^ 0xA5A5A5A5u, unavailableRelievers);
        applyRestDays(homeTeam, seed ^ 0x5A5A5A5Au, unavailableRelievers);
    }

    joji::GameRules rules;
    if (season >= 2027) {
        // MLB rules: extra innings run until someone wins; two pickoff throws a plate appearance.
        rules.maxInnings = 99;
        rules.pickoffLimit = 2;
        rules.absChallenges = true;
        rules.tagUpAtCatch = true;
    }
    std::vector<std::string> injured;
    if (season >= 2027 && restDays) {
        // Independent calendar windows let incremental exports start on any date.
        const int day = dayNumber(date);
        auto unavailable = [day, season](const std::string& name) { return playerUnavailable(name, season, day); };
        for (auto* team : {&awayTeam, &homeTeam}) {
            for (std::size_t i = 0; i < team->bench().size(); ++i) {
                if (team->usedBench()[i] || !unavailable(team->bench()[i].name)) continue;
                injured.push_back(team->bench()[i].name);
                team->markBenchUnavailable(i);
            }
            if (unavailable(team->starter().name)) {
                for (std::size_t i = 0; i < team->rotation().size(); ++i) {
                    if (unavailable(team->rotation()[i].name)) continue;
                    injured.push_back(team->starter().name);
                    team->setStarterSlot(static_cast<int>(i));
                    break;
                }
            }
            for (std::size_t i = 0; i < team->lineup().size(); ++i) {
                const auto& player = team->lineup()[i];
                if (!unavailable(player.name)) continue;
                bool replaced = false;
                // Same kind of player first; failing that, anyone who can stand in.
                for (int pass = 0; pass < 2; ++pass) {
                    bool done = false;
                    for (std::size_t j = 0; j < team->bench().size() && !done; ++j) {
                        const auto& sub = team->bench()[j];
                        if (team->usedBench()[j] || unavailable(sub.name)) continue;
                        if (pass == 0 && positionGroup(player.position) != PositionGroup::Other
                            && positionGroup(player.position) != positionGroup(sub.position)) continue;
                        injured.push_back(player.name);
                        team->sendPinchHitter(j, i);
                        done = true;
                    }
                    if (done) { replaced = true; break; }
                }
                // With the bench used up he plays on, so he is not reported as out.
                if (!replaced) onIl.erase(std::remove(onIl.begin(), onIl.end(), player.name), onIl.end());
            }
            for (const auto& rp : team->bullpen()) {
                if (!unavailable(rp.name)) continue;
                injured.push_back(rp.name);
                unavailableRelievers.push_back(rp.name);
            }
        }
        const auto weather = homeTeam.name() + "|weather|" + date;
        if (season >= 2028 && formNoise(weather) < -0.992)
            rules.rainAfterInning = 5 + int(2 * (1 + formNoise(weather + "|start")));
    }
    joji::GameEngine engine(awayTeam, homeTeam, joji::Random{std::optional<uint32_t>{seed}},
                            rules, homeTeam.homeBallpark());
    engine.setFastMode(false);
    for (const auto& name : unavailableRelievers) engine.markRelieverUnavailable(name);
    // Exhibition games have no date and keep the engine's random form.
    std::string formJson;
    if (date.size() >= 10) {
        const FormMap forms = dayForms(awayTeam, homeTeam, date);
        engine.setGameForms(forms);
        formJson = "{\"away\":" + teamFormJson(awayTeam, forms, unavailableRelievers)
                 + ",\"home\":" + teamFormJson(homeTeam, forms, unavailableRelievers) + "}";
    }
    joji::BallPhysicsEngine physics;

    std::vector<std::string> events;
    auto pushEvent = [&](const std::string& json) { events.push_back(json); };

    int prevInning = -1;
    bool prevTop = true;

    while (!engine.isComplete()) {
        // Settle any half-inning transition left pending by the previous
        // play *before* snapshotting state — otherwise this snapshot (used
        // to label the play about to be simulated) is one half-inning
        // stale, mislabeling the first play of each new half-inning under
        // the previous inning/side and misattributing its score.
        engine.settleHalfInningIfNeeded();
        if (engine.isComplete()) break;
        const joji::GameState before = engine.state();

        if (before.inning != prevInning || before.isTop != prevTop) {
            std::ostringstream ev;
            ev << "{\"type\":\"half_inning\""
               << ",\"inning\":" << before.inning
               << ",\"half\":" << joji::jsonString(halfName(before.isTop))
               << ",\"isTop\":" << (before.isTop ? "true" : "false")
               << ",\"bases\":" << basesJson(before)
               << ",\"outs\":" << before.outs
               << ",\"score\":" << scoreJson(before)
               << "}";
            pushEvent(ev.str());
            prevInning = before.inning;
            prevTop = before.isTop;
        }

        // Lineup and pitching changes happen inside simulateNextPlay(), before the at-bat
        // it simulates — diff the active pitcher around the call to surface
        // them as an event, since the engine doesn't emit one on its own.
        const std::string pitcherBefore = engine.currentPitcher().name;

        const auto names = [](const joji::Team& team) {
            std::vector<std::string> order;
            for (const auto& player : team.lineup()) order.push_back(player.name);
            return order;
        };
        const auto awayBefore = names(engine.awayTeam());
        const auto homeBefore = names(engine.homeTeam());
        auto result = engine.simulateNextPlay();
        joji::GameState runningState = before;
        auto substitutions = [&](const joji::Team& team, const auto& order, bool batting) {
            for (std::size_t i = 0; i < order.size(); ++i) {
                const auto& replacement = team.lineup()[i].name;
                if (order[i] == replacement) continue;
                std::string kind = batting ? "batting" : "defensive";
                for (auto& base : runningState.bases) {
                    if (batting && base && *base == order[i]) {
                        base = replacement;
                        kind = "running";
                    }
                }
                std::ostringstream ev;
                ev << "{\"type\":\"substitution\",\"inning\":" << before.inning
                   << ",\"half\":" << joji::jsonString(halfName(before.isTop))
                   << ",\"isTop\":" << (before.isTop ? "true" : "false")
                   << ",\"team\":" << joji::jsonString(team.name())
                   << ",\"subType\":" << joji::jsonString(kind)
                   << ",\"playerOut\":" << joji::jsonString(order[i])
                   << ",\"playerIn\":" << joji::jsonString(replacement)
                   << ",\"score\":" << scoreJson(before)
                   << ",\"outs\":" << runningState.outs
                   << ",\"bases\":" << basesJson(runningState) << "}";
                pushEvent(ev.str());
            }
        };
        substitutions(engine.awayTeam(), awayBefore, before.isTop);
        substitutions(engine.homeTeam(), homeBefore, !before.isTop);

        const std::string pitcherAfter = engine.currentPitcher().name;
        if (pitcherAfter != pitcherBefore) {
            const std::string pitchingTeam = before.isTop ? homeTeam.name() : awayTeam.name();
            std::ostringstream ev;
            ev << "{\"type\":\"substitution\""
               << ",\"inning\":" << before.inning
               << ",\"half\":" << joji::jsonString(halfName(before.isTop))
               << ",\"isTop\":" << (before.isTop ? "true" : "false")
               << ",\"team\":" << joji::jsonString(pitchingTeam)
               << ",\"subType\":\"pitching\""
               << ",\"playerOut\":" << joji::jsonString(pitcherBefore)
               << ",\"playerIn\":" << joji::jsonString(pitcherAfter)
               << ",\"score\":" << scoreJson(before)
               << "}";
            pushEvent(ev.str());
        }

        const joji::GameState after = engine.state();
        const auto* ab = engine.lastAtBat() ? &engine.lastAtBat().value() : nullptr;

        if (ab) {
            // baseRunningEvents (steals/pickoffs) happen between pitches within
            // this at-bat; interleave them by afterPitch so they land in the
            // right spot in the play-by-play instead of all at once.
            std::size_t brIdx = 0;
            const auto& brEvents = ab->baseRunningEvents;
            auto emitBaseRunningEvent = [&](const joji::BaseRunningEvent& bre) {
                using T = joji::BaseRunningEventType;
                if (bre.type == T::StolenBase || bre.type == T::CaughtStealing) {
                    if (bre.fromBase >= 1 && bre.fromBase <= 3) {
                        runningState.bases[static_cast<std::size_t>(bre.fromBase - 1)] = std::nullopt;
                    }
                    if (bre.type == T::StolenBase) {
                        if (bre.toBase >= 1 && bre.toBase <= 3) {
                            runningState.bases[static_cast<std::size_t>(bre.toBase - 1)] = bre.runnerName;
                        } else if (bre.toBase == 4) {
                            if (before.isTop) ++runningState.awayScore; else ++runningState.homeScore;
                        }
                    } else {
                        ++runningState.outs;
                    }
                    std::ostringstream ev;
                    ev << "{\"type\":\"stolen_base\""
                       << ",\"inning\":" << before.inning
                       << ",\"half\":" << joji::jsonString(halfName(before.isTop))
                       << ",\"isTop\":" << (before.isTop ? "true" : "false")
                       << ",\"runner\":" << joji::jsonString(bre.runnerName)
                       << ",\"base\":" << joji::jsonString(baseName(bre.toBase))
                       << ",\"success\":" << (bre.type == T::StolenBase ? "true" : "false")
                       << ",\"score\":" << scoreJson(runningState)
                       << ",\"bases\":" << basesJson(runningState)
                       << ",\"outs\":" << runningState.outs
                       << "}";
                    pushEvent(ev.str());
                } else if (bre.type == T::PickoffAttempt || bre.type == T::PickoffOut) {
                    if (bre.type == T::PickoffOut && bre.fromBase >= 1 && bre.fromBase <= 3) {
                        runningState.bases[static_cast<std::size_t>(bre.fromBase - 1)] = std::nullopt;
                        ++runningState.outs;
                    }
                    std::ostringstream ev;
                    ev << "{\"type\":\"pickoff\""
                       << ",\"inning\":" << before.inning
                       << ",\"half\":" << joji::jsonString(halfName(before.isTop))
                       << ",\"isTop\":" << (before.isTop ? "true" : "false")
                       << ",\"runner\":" << joji::jsonString(bre.runnerName)
                       << ",\"base\":" << joji::jsonString(baseName(bre.fromBase))
                       << ",\"out\":" << (bre.type == T::PickoffOut ? "true" : "false")
                       << ",\"score\":" << scoreJson(runningState)
                       << ",\"bases\":" << basesJson(runningState)
                       << ",\"outs\":" << runningState.outs
                       << "}";
                    pushEvent(ev.str());
                } else {
                    runningState.bases.at(bre.fromBase - 1).reset();
                    if (bre.toBase == 4) {
                        if (before.isTop) ++runningState.awayScore; else ++runningState.homeScore;
                    } else runningState.bases.at(bre.toBase - 1) = bre.runnerName;
                    const char* kind = bre.type == T::WildPitch ? "wild_pitch"
                        : bre.type == T::PassedBall ? "passed_ball" : "balk";
                    std::ostringstream ev;
                    ev << "{\"type\":" << joji::jsonString(kind)
                       << ",\"inning\":" << before.inning
                       << ",\"half\":" << joji::jsonString(halfName(before.isTop))
                       << ",\"isTop\":" << (before.isTop ? "true" : "false")
                       << ",\"runner\":" << joji::jsonString(bre.runnerName)
                       << ",\"base\":" << joji::jsonString(baseName(bre.toBase))
                       << ",\"score\":" << scoreJson(runningState)
                       << ",\"bases\":" << basesJson(runningState)
                       << ",\"outs\":" << runningState.outs << "}";
                    pushEvent(ev.str());
                }
            };

            for (const auto& pl : ab->pitchLogs) {
                const bool finishes = result && &pl == &ab->pitchLogs.back();
                const auto& pitchAfter = finishes ? after : runningState;
                while (brIdx < brEvents.size() && brEvents[brIdx].afterPitch < pl.pitchNumber) {
                    emitBaseRunningEvent(brEvents[brIdx]);
                    ++brIdx;
                }
                std::ostringstream ev;
                ev << std::fixed << std::setprecision(2);
                ev << "{\"type\":\"pitch\""
                   << ",\"inning\":" << before.inning
                   << ",\"half\":" << joji::jsonString(halfName(before.isTop))
                   << ",\"isTop\":" << (before.isTop ? "true" : "false")
                   << ",\"pitcher\":" << joji::jsonString(ab->pitcher.name)
                   << ",\"batter\":" << joji::jsonString(ab->batter.name)
                   << ",\"pitchType\":" << joji::jsonString(joji::toString(pl.pitch.pitchType))
                   << ",\"outcome\":" << joji::jsonString(joji::toString(pl.pitchOutcome))
                   << ",\"ballsBefore\":" << pl.countBefore.balls
                   << ",\"strikesBefore\":" << pl.countBefore.strikes
                   << ",\"ballsAfter\":" << pl.countAfter.balls
                   << ",\"strikesAfter\":" << pl.countAfter.strikes
                   << ",\"balls\":" << pl.countBefore.balls
                   << ",\"strikes\":" << pl.countBefore.strikes
                   << ",\"outsBefore\":" << runningState.outs
                   << ",\"outsAfter\":" << pitchAfter.outs
                   << ",\"outs\":" << runningState.outs
                   << ",\"scoreBefore\":" << scoreJson(runningState)
                   << ",\"scoreAfter\":" << scoreJson(pitchAfter)
                   << ",\"score\":" << scoreJson(runningState)
                   << ",\"basesBefore\":" << basesJson(runningState)
                   << ",\"basesAfter\":" << basesJson(pitchAfter)
                   << ",\"bases\":" << basesJson(runningState)
                   << ",\"velo\":" << pl.pitch.pitchVelocity
                   << ",\"px\":" << pl.pitch.locationX
                   << ",\"pz\":" << pl.pitch.locationZ
                   << ",\"mx\":" << pl.pitch.movementX
                   << ",\"mz\":" << pl.pitch.movementZ
                   << ",\"batHand\":" << joji::jsonString(
                       ab->batter.battingSide == joji::BattingSide::Left ? "L" : "R")
                   << ",\"pitchHand\":" << joji::jsonString(
                       ab->pitcher.throwingHand == joji::ThrowingHand::Left ? "L" : "R")
                   << ",\"swing\":{\"offered\":"
                   << (pl.swingDecision.decision == joji::SwingDecisionType::Swing ? "true" : "false")
                   << ",\"probability\":" << pl.swingDecision.swingProbability
                   << ",\"reason\":" << joji::jsonString(pl.swingDecision.reason);
                if (pl.swing) {
                    ev << ",\"timingError\":" << pl.swing->timingError
                       << ",\"quality\":" << pl.swing->swingQuality
                       << ",\"batSpeed\":" << pl.swing->batSpeed;
                }
                if (pl.contactResult) {
                    ev << ",\"contact\":{\"barrelAccuracy\":" << pl.contactResult->barrelAccuracy
                       << ",\"timingQuality\":" << pl.contactResult->timingQuality
                       << ",\"verticalError\":" << pl.contactResult->verticalBatError
                       << ",\"horizontalError\":" << pl.contactResult->horizontalBatError
                       << "}";
                }
                ev << "}";
                if (pl.challenge) {
                    ev << ",\"challenge\":{\"by\":" << joji::jsonString(pl.challenge->by)
                       << ",\"call\":" << joji::jsonString(pl.challenge->original == joji::ZoneResultType::Ball ? "ball" : "strike")
                       << ",\"overturned\":" << (pl.challenge->overturned ? "true" : "false")
                       << ",\"left\":" << pl.challenge->leftAfter << "}";
                }
                ev << "}";
                pushEvent(ev.str());
            }
            while (brIdx < brEvents.size()) {
                emitBaseRunningEvent(brEvents[brIdx]);
                ++brIdx;
            }
        }

        if (!result) continue; // inning-ending running play, no completed PA
        std::ostringstream ev;
        const std::string resultStr = result->intentional ? "walks intentionally"
            : result->droppedThirdStrike ? "reaches on uncaught third strike" : joji::toString(result->type);
        ev << std::fixed << std::setprecision(1);
        ev << "{\"type\":\"play\""
           << ",\"inning\":" << before.inning
           << ",\"half\":" << joji::jsonString(halfName(before.isTop))
           << ",\"isTop\":" << (before.isTop ? "true" : "false")
           << ",\"batter\":" << joji::jsonString(result->batterName)
           << ",\"pitcher\":" << joji::jsonString(result->pitcherName)
           << ",\"result\":" << joji::jsonString(resultStr)
           << ",\"outsBefore\":" << runningState.outs
           << ",\"outsAfter\":" << after.outs
           << ",\"outs\":" << after.outs
           << ",\"scoreBefore\":" << scoreJson(runningState)
           << ",\"scoreAfter\":" << scoreJson(after)
           << ",\"score\":" << scoreJson(after)
           << ",\"basesBefore\":" << basesJson(runningState)
           << ",\"basesAfter\":" << basesJson(after)
           << ",\"bases\":" << basesJson(after)
           << ",\"runsScored\":" << runnerNamesScored(*result)
           << ",\"fielderId\":" << result->fielderId
           << ",\"rbi\":" << result->runsBattedIn
           << ",\"runnerAdvances\":" << runnerAdvancesJson(runningState, after, *result)
           << ",\"fieldersInvolved\":" << fieldersInvolvedJson(*result)
           << ",\"outRunners\":" << outRunnersJson(*result);
        if (!result->fielderName.empty()) {
            ev << ",\"fielder\":" << joji::jsonString(result->fielderName);
        }
        if (result->throwDecision.targetBase > 0) {
            ev << ",\"throwTo\":" << joji::jsonString(baseName(result->throwDecision.targetBase));
        }

        if (ab && ab->battedBallInput) {
            const auto ball = physics.simulate(*ab->battedBallInput);
            ev << ",\"hit\":{"
               << "\"ev\":" << ball.exitVelocity
               << ",\"la\":" << ball.launchAngle
               << ",\"sa\":" << ball.sprayAngle
               << ",\"landing\":{\"x\":" << ball.landingPoint.x
               << ",\"y\":" << ball.landingPoint.y << "}"
               << ",\"traj\":[";
            const std::size_t n = ball.trajectory.size();
            const std::size_t step = std::max(std::size_t{1}, n / 16);
            bool first = true;
            for (std::size_t i = 0; i < n; i += step) {
                if (!first) ev << ",";
                first = false;
                ev << "[" << ball.trajectory[i].x
                   << "," << ball.trajectory[i].y
                   << "," << ball.trajectory[i].z << "]";
            }
            if (n > 0 && (n - 1) % step != 0) {
                ev << ",[" << ball.trajectory[n - 1].x
                   << "," << ball.trajectory[n - 1].y
                   << "," << ball.trajectory[n - 1].z << "]";
            }
            ev << "]}";
        }
        ev << "}";
        pushEvent(ev.str());
    }
    // A walk-off can end the game before the loop body runs again for that
    // final half-inning (isComplete() flips true immediately) — flush it so
    // its runs land in the line score instead of being dropped.
    engine.settleHalfInningIfNeeded();

    const auto gr = engine.result();
    GameExport exported;
    exported.gameId = gameId;
    exported.date = date;
    exported.awayIdx = awayIdx;
    exported.homeIdx = homeIdx;
    exported.away = awayTeam.name();
    exported.home = homeTeam.name();
    exported.venue = homeTeam.homeBallpark().name;
    exported.awayScore = gr.awayScore;
    exported.homeScore = gr.homeScore;
    exported.gameFile = "games/" + gameId + ".json";
    exported.winPitcher = findPitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "win").value_or("");
    exported.lossPitcher = findPitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "loss").value_or("");
    exported.savePitcher = findPitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "save").value_or("");

    std::ostringstream out;
    out << "{\n";
    out << "  \"schemaVersion\":1,\n";
    out << "  \"gameId\":" << joji::jsonString(gameId) << ",\n";
    out << "  \"season\":" << season << ",\n";
    out << "  \"date\":" << joji::jsonString(date) << ",\n";
    out << "  \"seed\":" << seed << ",\n";
    if (rules.rainAfterInning && engine.state().inning == rules.rainAfterInning)
        out << "  \"rainShortened\":true,\n";
    if (!onIl.empty()) {
        out << "  \"injuredList\":[";
        for (std::size_t i = 0; i < onIl.size(); ++i)
            out << (i ? "," : "") << joji::jsonString(onIl[i]);
        out << "],\n";
    }
    if (!injured.empty()) {
        out << "  \"injured\":[";
        for (std::size_t i = 0; i < injured.size(); ++i)
            out << (i ? "," : "") << joji::jsonString(injured[i]);
        out << "],\n";
    }
    out << "  \"venue\":" << joji::jsonString(exported.venue) << ",\n";
    out << "  \"away\":" << joji::jsonString(exported.away) << ",\n";
    out << "  \"home\":" << joji::jsonString(exported.home) << ",\n";
    out << "  \"finalScore\":{\"away\":" << gr.awayScore
        << ",\"home\":" << gr.homeScore << "},\n";
    out << "  \"lineScore\":{\n";
    out << "    \"away\":" << nullableLineScore(engine.awayLineScore()) << ",\n";
    out << "    \"home\":" << nullableLineScore(engine.homeLineScore()) << "\n";
    out << "  },\n";
    out << "  \"awayLineup\":" << lineupJson(awayTeam.lineup()) << ",\n";
    out << "  \"homeLineup\":" << lineupJson(homeTeam.lineup()) << ",\n";
    out << "  \"winPitcher\":" << pitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "win") << ",\n";
    out << "  \"lossPitcher\":" << pitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "loss") << ",\n";
    out << "  \"savePitcher\":" << pitcherWithStat(engine.awayPitcherStats(), engine.homePitcherStats(), "save") << ",\n";
    if (!formJson.empty()) out << "  \"form\":" << formJson << ",\n";
    out << "  \"styles\":" << stylesJson(engine, awayTeam, homeTeam) << ",\n";
    out << "  \"traits\":" << traitsJson(engine, awayTeam, homeTeam) << ",\n";
    const auto& a = engine.awayBoxScore();
    const auto& h = engine.homeBoxScore();
    out << "  \"boxScore\":{\n"
        << "    \"errors\":" << a.errors + h.errors
        << ",\"wildPitches\":" << a.wildPitches + h.wildPitches
        << ",\"passedBalls\":" << a.passedBalls + h.passedBalls
        << ",\"balks\":" << a.balks + h.balks << ",\n";
    out << "    \"batters\":";
    out << "[";
    const std::string awayBatters = battersJson(engine.awayPlayerStats(), exported.away);
    const std::string homeBatters = battersJson(engine.homePlayerStats(), exported.home);
    out << awayBatters.substr(1, awayBatters.size() - 2);
    if (awayBatters.size() > 2 && homeBatters.size() > 2) out << ",";
    out << homeBatters.substr(1, homeBatters.size() - 2);
    out << "],\n";
    out << "    \"pitchers\":";
    out << "[";
    const std::string awayPitchers = pitchersJson(engine.awayPitcherStats(), exported.away);
    const std::string homePitchers = pitchersJson(engine.homePitcherStats(), exported.home);
    out << awayPitchers.substr(1, awayPitchers.size() - 2);
    if (awayPitchers.size() > 2 && homePitchers.size() > 2) out << ",";
    out << homePitchers.substr(1, homePitchers.size() - 2);
    out << "]\n";
    out << "  },\n";
    out << "  \"events\":[\n";
    for (std::size_t i = 0; i < events.size(); ++i) {
        out << "    " << events[i];
        if (i + 1 < events.size()) out << ",";
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
    exported.json = out.str();
    return exported;
}

// Builds the full season's game order (matchups + day index) deterministically
// from `season` alone. Cheap: no simulation happens here, so incremental export
// can call this every run just to know "what game N is" without re-playing games
// that were already exported on a previous day.
std::vector<PendingGame> buildLegacySchedule(const std::vector<joji::Team>& teams, int season) {
    const int teamCount = static_cast<int>(teams.size());
    std::vector<int> allTeamIndices;
    allTeamIndices.reserve(teams.size());
    for (int i = 0; i < teamCount; ++i) allTeamIndices.push_back(i);

    std::map<joji::League, std::vector<int>> byLeague;
    for (int i = 0; i < teamCount; ++i) {
        byLeague[teams[static_cast<std::size_t>(i)].league()].push_back(i);
    }

    const auto leagueRounds = roundRobinRounds(allTeamIndices);
    std::vector<std::vector<std::pair<int, int>>> intraRounds;
    for (int round = 0; round < 5; ++round) {
        std::vector<std::pair<int, int>> combined;
        for (const auto& entry : byLeague) {
            const auto rounds = roundRobinRounds(entry.second);
            combined.insert(combined.end(), rounds[static_cast<std::size_t>(round)].begin(),
                            rounds[static_cast<std::size_t>(round)].end());
        }
        intraRounds.push_back(combined);
    }

    std::mt19937 rng(static_cast<uint32_t>(season * 2654435761u));
    std::vector<PendingGame> scheduled;
    scheduled.reserve(kExpectedSeasonGames);
    const int playingDays = joji::seasonDates(season).playingDays();
    auto appendRound = [&](int round, std::vector<std::pair<int, int>> pairs) {
        const int dayIndex = kSeasonRounds > 1
            ? (round * (playingDays - 1)) / (kSeasonRounds - 1)
            : 0;
        std::shuffle(pairs.begin(), pairs.end(), rng);
        for (const auto& pair : pairs) {
            const int a = pair.first;
            const int b = pair.second;
            if ((round % 2) == 0) {
                scheduled.push_back(PendingGame{b, a, dayIndex});
            } else {
                scheduled.push_back(PendingGame{a, b, dayIndex});
            }
        }
    };

    int round = 0;
    for (int cycle = 0; cycle < kInterSeries; ++cycle) {
        for (const auto& pairs : leagueRounds) {
            appendRound(round, pairs);
            ++round;
        }
    }
    for (int cycle = 0; cycle < kIntraSeries - kInterSeries; ++cycle) {
        for (const auto& pairs : intraRounds) {
            appendRound(round, pairs);
            ++round;
        }
    }

    return scheduled;
}

// From 2027 the regular season is played in three-game series.
//
// Every team plays one series per slot, so a slot is 9 pairings of the 18 teams. A team has
// 54 series: 30 inside its league (6 against each of 5 rivals) and 24 against the other two
// leagues (2 against each of 12 teams), half of them at home. The slots are laid out on the
// calendar with the off days spread evenly, and the All-Star break always falls between two
// series. Deterministic from `season` alone, like the legacy schedule.
std::vector<PendingGame> buildSeriesSchedule(const std::vector<joji::Team>& teams, int season) {
    constexpr int kSeriesLength = 3;
    constexpr int kIntraSeriesPerPair = 6;   // 18 games
    constexpr int kInterSeriesPerPair = 2;   //  6 games
    const int teamCount = static_cast<int>(teams.size());

    std::vector<int> allTeamIndices;
    std::map<joji::League, std::vector<int>> byLeague;
    std::vector<int> leagueOf(static_cast<std::size_t>(teamCount), 0);
    for (int i = 0; i < teamCount; ++i) {
        allTeamIndices.push_back(i);
        const joji::League league = teams[static_cast<std::size_t>(i)].league();
        byLeague[league].push_back(i);
        leagueOf[static_cast<std::size_t>(i)] = static_cast<int>(league);
    }

    // Each pairing appears once in a full round robin of all teams, and once more per
    // inner round of the leagues' own round robins.
    const auto allRounds = roundRobinRounds(allTeamIndices);
    std::vector<std::vector<std::pair<int, int>>> leagueRounds;
    for (std::size_t round = 0; round + 1 < byLeague.begin()->second.size(); ++round) {
        std::vector<std::pair<int, int>> combined;
        for (const auto& entry : byLeague) {
            const auto rounds = roundRobinRounds(entry.second);
            combined.insert(combined.end(), rounds[round].begin(), rounds[round].end());
        }
        leagueRounds.push_back(combined);
    }

    // std::shuffle gives different orders in different standard libraries, so shuffle by
    // hand from mt19937, which is the same everywhere. The calendar then comes out the same
    // on every machine that exports the season.
    std::mt19937 rng(static_cast<uint32_t>(season * 2654435761u));
    using Slot = std::vector<std::pair<int, int>>;
    auto shuffleInPlace = [&](auto& items) {
        for (std::size_t i = items.size(); i > 1; --i) {
            std::swap(items[i - 1], items[static_cast<std::size_t>(rng() % i)]);
        }
    };
    auto shuffled = [&](std::vector<Slot> rounds) {
        shuffleInPlace(rounds);
        return rounds;
    };
    auto sameRivalTwiceInARow = [&](const std::vector<Slot>& slots) {
        std::vector<int> previous(static_cast<std::size_t>(teamCount), -1);
        for (const auto& slot : slots) {
            for (const auto& pair : slot) {
                if (previous[static_cast<std::size_t>(pair.first)] == pair.second) return true;
                if (previous[static_cast<std::size_t>(pair.second)] == pair.first) return true;
            }
            for (const auto& pair : slot) {
                previous[static_cast<std::size_t>(pair.first)] = pair.second;
                previous[static_cast<std::size_t>(pair.second)] = pair.first;
            }
        }
        return false;
    };

    // Full round robin, two rounds of league play, full round robin again, two more.
    // Shuffled until no team meets the same rival in back-to-back series.
    std::vector<Slot> slots;
    for (int attempt = 0; attempt < 5000; ++attempt) {
        slots.clear();
        for (int block = 0; block < kInterSeriesPerPair; ++block) {
            for (auto& slot : shuffled(allRounds)) slots.push_back(std::move(slot));
            for (int cycle = 0; cycle < (kIntraSeriesPerPair - kInterSeriesPerPair) / kInterSeriesPerPair; ++cycle) {
                for (auto& slot : shuffled(leagueRounds)) slots.push_back(std::move(slot));
            }
        }
        if (!sameRivalTwiceInARow(slots)) break;
    }

    // Home and away: each pairing splits its series evenly. Within that, the team that has
    // been on the road longest hosts, which keeps home stands and road trips short. Several
    // tries with different tie-breaks; the one with the shortest stands and trips wins.
    auto pairKey = [&](int a, int b) { return std::min(a, b) * teamCount + std::max(a, b); };
    std::vector<std::vector<PendingGame>> slotGames;
    int bestScore = -1;
    for (uint32_t attempt = 0; attempt < 300; ++attempt) {
        std::mt19937 tryRng(static_cast<uint32_t>(season) * 7919u + attempt);
        auto shuffleTry = [&](auto& items) {
            for (std::size_t i = items.size(); i > 1; --i) {
                std::swap(items[i - 1], items[static_cast<std::size_t>(tryRng() % i)]);
            }
        };
        std::map<int, std::pair<int, int>> homeLeft;   // key -> {home left for lower team, for higher}
        for (int a = 0; a < teamCount; ++a) {
            for (int b = a + 1; b < teamCount; ++b) {
                const int n = leagueOf[static_cast<std::size_t>(a)] == leagueOf[static_cast<std::size_t>(b)]
                    ? kIntraSeriesPerPair : kInterSeriesPerPair;
                homeLeft[pairKey(a, b)] = {n / 2, n / 2};
            }
        }
        std::vector<int> homeRun(static_cast<std::size_t>(teamCount), 0);   // + home, - away
        std::vector<std::vector<PendingGame>> games(slots.size());
        int longest = 0;
        int longStretches = 0;
        for (std::size_t s = 0; s < slots.size(); ++s) {
            Slot pairs = slots[s];
            shuffleTry(pairs);
            for (const auto& pair : pairs) {
                const int a = std::min(pair.first, pair.second);
                const int b = std::max(pair.first, pair.second);
                auto& left = homeLeft[pairKey(a, b)];
                bool aHome;
                if (left.first == 0) aHome = false;
                else if (left.second == 0) aHome = true;
                else {
                    // The team that has been away the longest (most negative run) hosts.
                    const int aRun = homeRun[static_cast<std::size_t>(a)];
                    const int bRun = homeRun[static_cast<std::size_t>(b)];
                    aHome = aRun != bRun ? aRun < bRun : (tryRng() & 1u) != 0u;
                }
                (aHome ? left.first : left.second)--;
                const int home = aHome ? a : b;
                const int away = aHome ? b : a;
                int& homeState = homeRun[static_cast<std::size_t>(home)];
                int& awayState = homeRun[static_cast<std::size_t>(away)];
                homeState = homeState > 0 ? homeState + 1 : 1;
                awayState = awayState < 0 ? awayState - 1 : -1;
                longest = std::max({longest, homeState, -awayState});
                if (homeState == 4 || -awayState == 4) ++longStretches;
                games[s].push_back(PendingGame{away, home, 0});
            }
        }
        const int score = longest * 10000 + longStretches;
        if (bestScore < 0 || score < bestScore) {
            bestScore = score;
            slotGames = std::move(games);
        }
    }

    // Calendar: share the series out over the stretches between breaks in proportion to
    // their length, and spread each stretch's off days evenly between its series.
    const auto segments = joji::seasonDates(season).playingSegments();
    int totalDays = 0;
    for (const auto& seg : segments) totalDays += seg.second;
    std::vector<int> seriesIn(segments.size(), 0);
    {
        const int total = static_cast<int>(slots.size());
        std::vector<std::pair<double, std::size_t>> remainders;
        int given = 0;
        for (std::size_t i = 0; i < segments.size(); ++i) {
            const double exact = static_cast<double>(total) * segments[i].second / totalDays;
            seriesIn[i] = static_cast<int>(exact);
            given += seriesIn[i];
            remainders.push_back({exact - seriesIn[i], i});
        }
        std::sort(remainders.begin(), remainders.end(),
                  [](const auto& l, const auto& r) {
                      return l.first != r.first ? l.first > r.first : l.second < r.second;
                  });
        for (std::size_t i = 0; given < total && i < remainders.size(); ++i, ++given) {
            seriesIn[remainders[i].second]++;
        }
    }

    std::vector<PendingGame> scheduled;
    scheduled.reserve(kExpectedSeasonGames);
    std::size_t nextSlot = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const int count = seriesIn[i];
        const int offDays = segments[i].second - count * kSeriesLength;
        for (int j = 0; j < count; ++j, ++nextSlot) {
            const int offsBefore = count > 1 ? (j * offDays) / (count - 1) : 0;
            const int firstDay = segments[i].first + j * kSeriesLength + offsBefore;
            for (int d = 0; d < kSeriesLength; ++d) {
                for (PendingGame game : slotGames[nextSlot]) {
                    game.dayIndex = firstDay + d;
                    scheduled.push_back(game);
                }
            }
        }
    }
    return scheduled;
}

// 2026 keeps its published one-game-a-day layout; later seasons play three-game series.
std::vector<PendingGame> buildSchedule(const std::vector<joji::Team>& teams, int season) {
    return season >= 2027 ? buildSeriesSchedule(teams, season) : buildLegacySchedule(teams, season);
}

// Replays (cheaply, no simulation) the starter-rotation counters for every
// scheduled game before `uptoIndex`, so a later call to simulateRange() can
// resume mid-season without re-simulating already-exported games.
std::vector<int> fastForwardTeamGames(const std::vector<joji::Team>& teams,
                                      const std::vector<PendingGame>& scheduled,
                                      int uptoIndex) {
    std::vector<int> teamGames(teams.size(), 0);
    const int limit = std::min(uptoIndex, static_cast<int>(scheduled.size()));
    for (int i = 0; i < limit; ++i) {
        const auto& sg = scheduled[static_cast<std::size_t>(i)];
        teamGames[static_cast<std::size_t>(sg.awayIdx)]++;
        teamGames[static_cast<std::size_t>(sg.homeIdx)]++;
    }
    return teamGames;
}

// Simulates (the expensive part) only scheduled games in [fromIndex, toIndex).
// gameId/seed are derived from the absolute schedule position (i + 1), so the
// same game index always produces the same game regardless of whether it was
// exported via --all-games or one day at a time via --incremental.
std::vector<GameExport> simulateRange(const std::vector<joji::Team>& teams,
                                      int season,
                                      const std::vector<PendingGame>& scheduled,
                                      int fromIndex,
                                      int toIndex) {
    std::vector<int> teamGames = fastForwardTeamGames(teams, scheduled, fromIndex);
    std::vector<GameExport> games;
    const int limit = std::min(toIndex, static_cast<int>(scheduled.size()));

    for (int i = std::max(0, fromIndex); i < limit; ++i) {
        const auto& sg = scheduled[static_cast<std::size_t>(i)];
        const int awaySlot = teamGames[static_cast<std::size_t>(sg.awayIdx)] % 5;
        const int homeSlot = teamGames[static_cast<std::size_t>(sg.homeIdx)] % 5;
        teamGames[static_cast<std::size_t>(sg.awayIdx)]++;
        teamGames[static_cast<std::size_t>(sg.homeIdx)]++;

        const int gameNumber = i + 1;
        const std::string gameNumberText = std::to_string(gameNumber);
        const std::string gameId = std::to_string(season) + "-" +
            (gameNumber < 1000 ? std::string(3 - gameNumberText.size(), '0') : "") +
            gameNumberText;
        const uint32_t seed = static_cast<uint32_t>(season * 100000 + gameNumber);
        games.push_back(simulateGame(teams, sg.awayIdx, sg.homeIdx, season, seed,
                                     awaySlot, homeSlot, dateForDay(season, sg.dayIndex), gameId,
                                     /*restDays=*/season >= 2027));
    }

    return games;
}

std::vector<GameExport> generateSeason(const std::vector<joji::Team>& teams,
                                       int season,
                                       int limit) {
    const auto scheduled = buildSchedule(teams, season);
    const int toIndex = limit > 0
        ? std::min(limit, static_cast<int>(scheduled.size()))
        : static_cast<int>(scheduled.size());
    return simulateRange(teams, season, scheduled, 0, toIndex);
}

// ── Incremental (one day at a time) export ──────────────────────────────────
//
// Full re-simulation of the whole season on every run (--all-games) is
// wasteful once a season has been running for a while: it replays every
// already-published game just to reach today's slice, and re-commits
// unchanged game files every day. schedule-log.tsv is a small, easy-to-parse
// sidecar (no JSON parser needed) recording the summary of every game already
// exported, so each incremental run only has to simulate *new* games and can
// rebuild season.json's standings/schedule from cheap stored data for the rest.

std::string scheduleLogLine(const GameExport& g) {
    std::ostringstream out;
    out << g.gameId << '\t' << g.date << '\t' << g.awayIdx << '\t' << g.homeIdx << '\t'
        << g.away << '\t' << g.home << '\t' << g.venue << '\t' << g.awayScore << '\t'
        << g.homeScore << '\t' << g.gameFile << '\t' << g.winPitcher << '\t' << g.lossPitcher
        << '\t' << g.savePitcher;
    return out.str();
}

// From 2027 the fixture list is written to <out-dir>/schedule.tsv on January 1 of the season
// (the first export run of that year) and read back from then on, so changing the scheduler
// later can never move games that are still to be played. Until then the schedule is just
// drawn from the code and can still change. `fixNow` (--fix-schedule) writes it right away.
// Columns: game number, playing-day index, date, away team, home team.
// Delete the file (or run the workflow in rebuild mode) to draw the season again.
// 2026 keeps deriving its schedule from the code, as it was published.
std::vector<PendingGame> loadOrCreateSchedule(const std::filesystem::path& outDir,
                                              const std::vector<joji::Team>& teams,
                                              int season,
                                              bool fixNow) {
    if (season < 2027) return buildSchedule(teams, season);

    const std::filesystem::path path = outDir / "schedule.tsv";
    std::ifstream in(path);
    if (!in) {
        const std::vector<PendingGame> built = buildSchedule(teams, season);
        const bool seasonYearReached = todayDate() >= std::to_string(season) + "-01-01";
        if (!fixNow && !seasonYearReached) return built;
        std::ostringstream out;
        for (std::size_t i = 0; i < built.size(); ++i) {
            out << (i + 1) << '\t' << built[i].dayIndex << '\t' << dateForDay(season, built[i].dayIndex)
                << '\t' << teams[static_cast<std::size_t>(built[i].awayIdx)].name()
                << '\t' << teams[static_cast<std::size_t>(built[i].homeIdx)].name() << '\n';
        }
        std::filesystem::create_directories(outDir);
        std::ofstream file(path);
        if (!file) throw std::runtime_error("Unable to write " + path.string());
        file << out.str();
        std::cerr << "Fixed the " << season << " schedule (" << built.size() << " games) in " << path.string() << ".\n";
        return built;
    }

    std::map<std::string, int> indexByName;
    for (std::size_t i = 0; i < teams.size(); ++i) indexByName[teams[i].name()] = static_cast<int>(i);

    std::vector<PendingGame> scheduled;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) cols.push_back(cell);
        const std::string where = path.string() + " line " + std::to_string(scheduled.size() + 1);
        if (cols.size() != 5) throw std::runtime_error(where + ": expected 5 columns");
        if (std::stoi(cols[0]) != static_cast<int>(scheduled.size()) + 1) {
            throw std::runtime_error(where + ": game numbers must run 1, 2, 3, ...");
        }
        const auto away = indexByName.find(cols[3]);
        const auto home = indexByName.find(cols[4]);
        if (away == indexByName.end() || home == indexByName.end()) {
            throw std::runtime_error(where + ": unknown team");
        }
        PendingGame game;
        game.dayIndex = std::stoi(cols[1]);
        game.awayIdx = away->second;
        game.homeIdx = home->second;
        if (dateForDay(season, game.dayIndex) != cols[2]) {
            throw std::runtime_error(where + ": date does not match the season calendar");
        }
        scheduled.push_back(game);
    }
    if (static_cast<int>(scheduled.size()) != kExpectedSeasonGames) {
        throw std::runtime_error(path.string() + ": expected " + std::to_string(kExpectedSeasonGames)
                                 + " games, found " + std::to_string(scheduled.size()));
    }
    return scheduled;
}

std::vector<GameExport> readScheduleLog(const std::filesystem::path& path) {
    std::vector<GameExport> rows;
    std::ifstream in(path);
    if (!in) return rows;

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> cols;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) cols.push_back(cell);
        if (cols.size() < 10) continue;

        GameExport g;
        g.gameId = cols[0];
        g.date = cols[1];
        g.awayIdx = std::stoi(cols[2]);
        g.homeIdx = std::stoi(cols[3]);
        g.away = cols[4];
        g.home = cols[5];
        g.venue = cols[6];
        g.awayScore = std::stoi(cols[7]);
        g.homeScore = std::stoi(cols[8]);
        g.gameFile = cols[9];
        // schedule-log.tsv rows written before the pitcher-decision columns
        // existed only have 10 columns — default those games to "no decision"
        // rather than throwing on out-of-range access.
        g.winPitcher = cols.size() > 10 ? cols[10] : "";
        g.lossPitcher = cols.size() > 11 ? cols[11] : "";
        g.savePitcher = cols.size() > 12 ? cols[12] : "";
        rows.push_back(std::move(g));
    }
    return rows;
}

void appendScheduleLog(const std::filesystem::path& path, const std::vector<GameExport>& games) {
    std::ofstream out(path, std::ios::app);
    for (const auto& g : games) out << scheduleLogLine(g) << "\n";
}

std::string gamesIndexJson(const std::vector<GameExport>& games) {
    std::ostringstream out;
    out << "[\n";
    for (std::size_t i = 0; i < games.size(); ++i) {
        const auto& g = games[i];
        out << "  " << joji::jsonString(g.gameId + ".json");
        if (i + 1 < games.size()) out << ",";
        out << "\n";
    }
    out << "]\n";
    return out.str();
}

std::string seasonJson(const std::vector<joji::Team>& teams,
                       const std::vector<GameExport>& games,
                       int season) {
    std::vector<TeamStanding> standings(teams.size());
    for (const auto& g : games) {
        TeamStanding& away = standings[static_cast<std::size_t>(g.awayIdx)];
        TeamStanding& home = standings[static_cast<std::size_t>(g.homeIdx)];
        away.rs += g.awayScore;
        away.ra += g.homeScore;
        home.rs += g.homeScore;
        home.ra += g.awayScore;
        if (g.awayScore > g.homeScore) {
            away.wins++;
            home.losses++;
        } else if (g.homeScore > g.awayScore) {
            home.wins++;
            away.losses++;
        }
    }

    std::ostringstream out;
    out << "{\n";
    out << "  \"schemaVersion\":1,\n";
    out << "  \"season\":" << season << ",\n";
    out << "  \"league\":\"JBL\",\n";
    out << "  \"generatedAt\":" << joji::jsonString(todayDate()) << ",\n";
    out << "  \"teams\":[\n";
    for (std::size_t i = 0; i < teams.size(); ++i) {
        const auto& t = teams[i];
        const auto& s = standings[i];
        const int gamesPlayed = s.wins + s.losses;
        const double pct = gamesPlayed > 0 ? static_cast<double>(s.wins) / gamesPlayed : 0.0;
        out << std::fixed << std::setprecision(3)
            << "    {\"name\":" << joji::jsonString(t.name())
            << ",\"division\":" << joji::jsonString(leagueLabel(t.league()))
            << ",\"slug\":" << joji::jsonString(teamSlug(t.name()))
            << ",\"wins\":" << s.wins
            << ",\"losses\":" << s.losses
            << ",\"pct\":" << pct
            << std::setprecision(2)
            << ",\"rs\":" << s.rs
            << ",\"ra\":" << s.ra
            << ",\"rsPerGame\":" << (gamesPlayed > 0 ? static_cast<double>(s.rs) / gamesPlayed : 0.0)
            << ",\"raPerGame\":" << (gamesPlayed > 0 ? static_cast<double>(s.ra) / gamesPlayed : 0.0)
            << "}";
        if (i + 1 < teams.size()) out << ",";
        out << "\n";
    }
    out << "  ],\n";
    out << "  \"players\":[\n";
    bool firstPlayer = true;
    for (const auto& team : teams) {
        for (const auto& player : team.lineup()) {
            if (!firstPlayer) out << ",\n";
            firstPlayer = false;
            out << "    {\"name\":" << joji::jsonString(player.name)
                << ",\"team\":" << joji::jsonString(team.name())
                << ",\"age\":" << player.age
                << ",\"position\":" << joji::jsonString(positionLabel(player.position))
                << "}";
        }
    }
    out << "\n  ],\n";
    out << "  \"battingLeaders\":[],\n";
    out << "  \"pitchingLeaders\":[],\n";
    out << "  \"schedule\":[\n";
    for (std::size_t i = 0; i < games.size(); ++i) {
        const auto& g = games[i];
        out << "    {\"gameId\":" << joji::jsonString(g.gameId)
            << ",\"date\":" << joji::jsonString(g.date)
            << ",\"away\":" << joji::jsonString(g.away)
            << ",\"home\":" << joji::jsonString(g.home)
            << ",\"venue\":" << joji::jsonString(g.venue)
            << ",\"status\":\"final\""
            << ",\"finalScore\":{\"away\":" << g.awayScore << ",\"home\":" << g.homeScore << "}"
            << ",\"gameFile\":" << joji::jsonString(g.gameFile)
            << ",\"winPitcher\":" << (g.winPitcher.empty() ? "null" : joji::jsonString(g.winPitcher))
            << ",\"lossPitcher\":" << (g.lossPitcher.empty() ? "null" : joji::jsonString(g.lossPitcher))
            << ",\"savePitcher\":" << (g.savePitcher.empty() ? "null" : joji::jsonString(g.savePitcher))
            << "}";
        if (i + 1 < games.size()) out << ",";
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
    return out.str();
}

CliOptions parseArgs(int argc, char* argv[]) {
    CliOptions opts;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--season" && i + 1 < argc) {
            opts.seasonMode = true;
            opts.season = std::stoi(argv[++i]);
        } else if (arg == "--all-games") {
            opts.allGames = true;
        } else if (arg == "--incremental") {
            opts.incremental = true;
        } else if (arg == "--playoffs") {
            opts.playoffs = true;
        } else if (arg == "--draft") {
            opts.draft = true;
        } else if (arg == "--draft-seed" && i + 1 < argc) {
            opts.draftSeed = static_cast<unsigned>(std::stoul(argv[++i]));
        } else if (arg == "--out-dir" && i + 1 < argc) {
            opts.outDir = argv[++i];
        } else if (arg == "--limit" && i + 1 < argc) {
            opts.limit = std::stoi(argv[++i]);
        } else if (arg == "--previews") {
            opts.previews = true;
        } else if (arg == "--preview-date" && i + 1 < argc) {
            opts.previewDate = argv[++i];
        } else if (arg == "--preview-sims" && i + 1 < argc) {
            opts.previewSims = std::max(1, std::stoi(argv[++i]));
        } else if (arg == "--preview-days" && i + 1 < argc) {
            opts.previewDays = std::stoi(argv[++i]);
        } else if (arg == "--fix-schedule") {
            opts.fixSchedule = true;
        } else if (arg == "--through" && i + 1 < argc) {
            opts.through = argv[++i];
        } else if (!arg.empty() && arg[0] != '-') {
            opts.seed = static_cast<uint32_t>(std::stoul(arg));
        }
    }
    return opts;
}

void writeTextFile(const std::filesystem::path& path, const std::string& contents) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path);
    if (!out) {
        throw std::runtime_error("Unable to write " + path.string());
    }
    out << contents;
}

// The rosters a season is played with: the hand-authored teams (2026), or, with --draft,
// the result of every offseason since then (draft, then everyone ages a year).
// See include/ProgressionEngine.h.
std::vector<joji::Team> loadTeams(const CliOptions& opts) {
    std::vector<joji::Team> teams = joji::allTeams();
    if (!opts.draft) return teams;

    joji::SeasonRosterOptions options;
    options.draftSeed = opts.draftSeed;
    joji::SeasonRosters rosters = joji::buildSeasonRosters(teams, opts.season, options);

    int promoted = 0;
    for (const auto& change : rosters.draft.changes) {
        if (change.type == joji::RosterChangeType::Promoted) ++promoted;
    }
    std::cerr << "Draft " << opts.season << " (seed " << rosters.draft.seed << "): " << promoted
              << " rookies made a roster; " << rosters.progression.changes.size() << " players aged; " << rosters.progression.retirements.size() << " retired.\n";
    return rosters.teams;
}

// ── Postseason (MLB format) ─────────────────────────────────────────────────
//
// 6 teams: the 3 division winners (seeds 1–3, by record) and the 3 best
// remaining teams as wild cards (seeds 4–6, by record).
//
//   Wild Card Series     (Bo3): #3 v #6, #4 v #5   — higher seed hosts every game
//   Division Series      (Bo5): #1 v W(#4/#5), #2 v W(#3/#6)   — 2-2-1
//   Championship Series  (Bo7): division series winners   — 2-3-2
//
// Seeds #1/#2 get a first-round bye. The bracket is fixed (no re-seeding).
// Tie-breakers: win pct, head-to-head, run differential, then name.
//
// Every game is seeded from (season, series, game number), so re-running with
// the same schedule-log.tsv always reproduces the same postseason.

struct SeriesResult {
    std::string id;
    std::string round;
    int bestOf = 3;
    int topIdx = 0;
    int bottomIdx = 0;
    int topSeed = 0;
    int bottomSeed = 0;
    int topWins = 0;
    int bottomWins = 0;
    int winnerIdx = -1;
    std::vector<GameExport> games;
    std::vector<int> gameNumbers;
};

std::string addDays(const std::string& date, int days) {
    std::tm tm{};
    tm.tm_year = std::stoi(date.substr(0, 4)) - 1900;
    tm.tm_mon = std::stoi(date.substr(5, 2)) - 1;
    tm.tm_mday = std::stoi(date.substr(8, 2)) + days;
    std::mktime(&tm);
    char dateBuf[16];
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &tm);
    return dateBuf;
}

bool topHostsGame(int bestOf, int gameNumber) {
    // gameNumber is 1-based.
    if (bestOf == 3) return true;
    if (bestOf == 5) return gameNumber <= 2 || gameNumber == 5;
    return gameNumber <= 2 || gameNumber >= 6; // Bo7: 2-3-2
}

SeriesResult playSeries(const std::vector<joji::Team>& teams,
                        int season,
                        const std::string& id,
                        const std::string& round,
                        int bestOf,
                        int seriesNo,
                        int topIdx,
                        int topSeed,
                        int bottomIdx,
                        int bottomSeed,
                        const std::string& firstDate,
                        std::vector<int>& playoffGamesPlayed) {
    SeriesResult series;
    series.id = id;
    series.round = round;
    series.bestOf = bestOf;
    series.topIdx = topIdx;
    series.bottomIdx = bottomIdx;
    series.topSeed = topSeed;
    series.bottomSeed = bottomSeed;

    const int needed = bestOf / 2 + 1;
    for (int g = 1; series.topWins < needed && series.bottomWins < needed; ++g) {
        const bool topHome = topHostsGame(bestOf, g);
        const int homeIdx = topHome ? topIdx : bottomIdx;
        const int awayIdx = topHome ? bottomIdx : topIdx;
        // Postseason uses a 4-man rotation (the 5th starter is skipped).
        const int awaySlot = playoffGamesPlayed[static_cast<std::size_t>(awayIdx)]++ % 4;
        const int homeSlot = playoffGamesPlayed[static_cast<std::size_t>(homeIdx)]++ % 4;

        const std::string gameId = std::to_string(season) + "-P-" + id + "-G" + std::to_string(g);
        const uint32_t seed = static_cast<uint32_t>(season * 100000 + 90000 + seriesNo * 10 + g);
        GameExport game = simulateGame(teams, awayIdx, homeIdx, season, seed, awaySlot, homeSlot,
                                       addDays(firstDate, g - 1), gameId, /*restDays=*/false);
        game.gameFile = "playoffs/games/" + gameId + ".json";

        if (game.awayScore == game.homeScore) {
            throw std::runtime_error("Playoff game ended tied: " + gameId);
        }
        const bool awayWon = game.awayScore > game.homeScore;
        const bool topWon = (awayWon && awayIdx == topIdx) || (!awayWon && homeIdx == topIdx);
        if (topWon) series.topWins++; else series.bottomWins++;
        series.games.push_back(std::move(game));
        series.gameNumbers.push_back(g);
    }
    series.winnerIdx = series.topWins > series.bottomWins ? topIdx : bottomIdx;
    return series;
}

std::string lastGameDate(const SeriesResult& series) {
    return series.games.empty() ? std::string() : series.games.back().date;
}

std::string playoffsJson(const std::vector<joji::Team>& teams,
                         int season,
                         const std::vector<int>& seedTeam, // index 1..6
                         const std::vector<TeamStanding>& standings,
                         const std::vector<SeriesResult>& allSeries,
                         int championIdx) {
    std::ostringstream out;
    auto teamName = [&](int idx) { return joji::jsonString(teams[static_cast<std::size_t>(idx)].name()); };

    out << "{\n  \"schemaVersion\":1,\n  \"season\":" << season << ",\n";
    out << "  \"format\":\"mlb-6\",\n";
    if (championIdx >= 0) out << "  \"champion\":" << teamName(championIdx) << ",\n";
    out << "  \"seeds\":[\n";
    for (int s = 1; s <= 6; ++s) {
        const int idx = seedTeam[static_cast<std::size_t>(s)];
        const auto& st = standings[static_cast<std::size_t>(idx)];
        out << "    {\"seed\":" << s << ",\"team\":" << teamName(idx)
            << ",\"division\":" << joji::jsonString(leagueLabel(teams[static_cast<std::size_t>(idx)].league()))
            << ",\"wins\":" << st.wins << ",\"losses\":" << st.losses
            << ",\"divisionWinner\":" << (s <= 3 ? "true" : "false") << "}";
        out << (s < 6 ? ",\n" : "\n");
    }
    out << "  ],\n  \"series\":[\n";
    for (std::size_t i = 0; i < allSeries.size(); ++i) {
        const auto& s = allSeries[i];
        out << "    {\"id\":" << joji::jsonString(s.id)
            << ",\"round\":" << joji::jsonString(s.round)
            << ",\"bestOf\":" << s.bestOf
            << ",\"top\":{\"team\":" << teamName(s.topIdx) << ",\"seed\":" << s.topSeed << "}"
            << ",\"bottom\":{\"team\":" << teamName(s.bottomIdx) << ",\"seed\":" << s.bottomSeed << "}"
            << ",\"wins\":{" << teamName(s.topIdx) << ":" << s.topWins << ","
            << teamName(s.bottomIdx) << ":" << s.bottomWins << "}"
            << ",\"winner\":" << (s.winnerIdx >= 0 ? teamName(s.winnerIdx) : std::string("null"))
            << ",\"games\":[";
        for (std::size_t g = 0; g < s.games.size(); ++g) {
            out << joji::jsonString(s.games[g].gameId) << (g + 1 < s.games.size() ? "," : "");
        }
        out << "]}" << (i + 1 < allSeries.size() ? ",\n" : "\n");
    }
    out << "  ],\n  \"games\":[\n";
    bool first = true;
    for (const auto& s : allSeries) {
        for (std::size_t g = 0; g < s.games.size(); ++g) {
            const auto& game = s.games[g];
            if (!first) out << ",\n";
            first = false;
            out << "    {\"gameId\":" << joji::jsonString(game.gameId)
                << ",\"date\":" << joji::jsonString(game.date)
                << ",\"away\":" << joji::jsonString(game.away)
                << ",\"home\":" << joji::jsonString(game.home)
                << ",\"venue\":" << joji::jsonString(game.venue)
                << ",\"status\":\"final\""
                << ",\"finalScore\":{\"away\":" << game.awayScore << ",\"home\":" << game.homeScore << "}"
                << ",\"gameFile\":" << joji::jsonString(game.gameFile)
                << ",\"winPitcher\":" << (game.winPitcher.empty() ? "null" : joji::jsonString(game.winPitcher))
                << ",\"lossPitcher\":" << (game.lossPitcher.empty() ? "null" : joji::jsonString(game.lossPitcher))
                << ",\"savePitcher\":" << (game.savePitcher.empty() ? "null" : joji::jsonString(game.savePitcher))
                << ",\"series\":" << joji::jsonString(s.id)
                << ",\"gameNumber\":" << s.gameNumbers[g] << "}";
        }
    }
    out << "\n  ]\n}\n";
    return out.str();
}

// From 2027 the postseason is revealed day by day like the regular season: the whole bracket is
// decided up front (every game is seeded from its series and number), but only games dated on
// or before `through` are written, and a series shows only the games played so far.
SeriesResult revealedSeries(const SeriesResult& full, const std::string& topName, const std::string& through) {
    SeriesResult shown = full;
    shown.games.clear();
    shown.gameNumbers.clear();
    shown.topWins = 0;
    shown.bottomWins = 0;
    for (std::size_t g = 0; g < full.games.size(); ++g) {
        const auto& game = full.games[g];
        if (game.date > through) break;
        const std::string& winner = game.awayScore > game.homeScore ? game.away : game.home;
        if (winner == topName) shown.topWins++; else shown.bottomWins++;
        shown.games.push_back(game);
        shown.gameNumbers.push_back(full.gameNumbers[g]);
    }
    if (shown.games.size() != full.games.size()) shown.winnerIdx = -1;
    return shown;
}

int exportPlayoffs(const std::vector<joji::Team>& teams, int season, const std::filesystem::path& root,
                   const std::string& throughOption) {
    const std::vector<GameExport> regular = readScheduleLog(root / "schedule-log.tsv");
    if (season >= 2027 && static_cast<int>(regular.size()) != kExpectedSeasonGames) {
        std::cerr << "Regular season not finished yet (" << regular.size() << "/" << kExpectedSeasonGames
                  << " games); no postseason to publish.\n";
        return 0;
    }
    if (static_cast<int>(regular.size()) != kExpectedSeasonGames) {
        std::cerr << "Regular season is not complete (" << regular.size() << "/" << kExpectedSeasonGames
                  << " games in schedule-log.tsv). Playoffs need the full season.\n";
        return 1;
    }

    const std::size_t n = teams.size();
    std::vector<TeamStanding> standings(n);
    std::vector<std::vector<int>> headToHead(n, std::vector<int>(n, 0));
    std::string lastDate;
    for (const auto& g : regular) {
        auto& away = standings[static_cast<std::size_t>(g.awayIdx)];
        auto& home = standings[static_cast<std::size_t>(g.homeIdx)];
        away.rs += g.awayScore; away.ra += g.homeScore;
        home.rs += g.homeScore; home.ra += g.awayScore;
        if (g.awayScore > g.homeScore) {
            away.wins++; home.losses++;
            headToHead[static_cast<std::size_t>(g.awayIdx)][static_cast<std::size_t>(g.homeIdx)]++;
        } else {
            home.wins++; away.losses++;
            headToHead[static_cast<std::size_t>(g.homeIdx)][static_cast<std::size_t>(g.awayIdx)]++;
        }
        if (g.date > lastDate) lastDate = g.date;
    }

    // true if team a ranks ahead of team b.
    auto better = [&](int a, int b) {
        const auto& sa = standings[static_cast<std::size_t>(a)];
        const auto& sb = standings[static_cast<std::size_t>(b)];
        const long lhs = static_cast<long>(sa.wins) * (sb.wins + sb.losses);
        const long rhs = static_cast<long>(sb.wins) * (sa.wins + sa.losses);
        if (lhs != rhs) return lhs > rhs;
        const int hA = headToHead[static_cast<std::size_t>(a)][static_cast<std::size_t>(b)];
        const int hB = headToHead[static_cast<std::size_t>(b)][static_cast<std::size_t>(a)];
        if (hA != hB) return hA > hB;
        const int diffA = sa.rs - sa.ra;
        const int diffB = sb.rs - sb.ra;
        if (diffA != diffB) return diffA > diffB;
        return teams[static_cast<std::size_t>(a)].name() < teams[static_cast<std::size_t>(b)].name();
    };

    std::map<int, std::vector<int>> byDivision;
    for (std::size_t i = 0; i < n; ++i) {
        byDivision[static_cast<int>(teams[i].league())].push_back(static_cast<int>(i));
    }
    std::vector<int> winners;
    std::vector<int> rest;
    for (auto& [division, members] : byDivision) {
        std::sort(members.begin(), members.end(), better);
        winners.push_back(members.front());
        rest.insert(rest.end(), members.begin() + 1, members.end());
    }
    if (winners.size() != 3) {
        std::cerr << "Expected 3 divisions, found " << winners.size() << ".\n";
        return 1;
    }
    std::sort(winners.begin(), winners.end(), better);
    std::sort(rest.begin(), rest.end(), better);

    std::vector<int> seedTeam(7, -1); // 1-based
    for (int i = 0; i < 3; ++i) seedTeam[static_cast<std::size_t>(i + 1)] = winners[static_cast<std::size_t>(i)];
    for (int i = 0; i < 3; ++i) seedTeam[static_cast<std::size_t>(i + 4)] = rest[static_cast<std::size_t>(i)];
    auto seedOf = [&](int idx) {
        for (int s = 1; s <= 6; ++s) if (seedTeam[static_cast<std::size_t>(s)] == idx) return s;
        return 0;
    };

    std::vector<int> playoffGames(n, 0);
    std::vector<SeriesResult> all;
    const std::string wcStart = addDays(lastDate, 2);

    all.push_back(playSeries(teams, season, "wc1", "Wild Card Series", 3, 1, seedTeam[3], 3, seedTeam[6], 6, wcStart, playoffGames));
    all.push_back(playSeries(teams, season, "wc2", "Wild Card Series", 3, 2, seedTeam[4], 4, seedTeam[5], 5, wcStart, playoffGames));

    const std::string sfStart = addDays(std::max(lastGameDate(all[0]), lastGameDate(all[1])), 2);
    const int wc1Winner = all[0].winnerIdx;
    const int wc2Winner = all[1].winnerIdx;
    all.push_back(playSeries(teams, season, "sf1", "Division Series", 5, 3, seedTeam[1], 1, wc2Winner, seedOf(wc2Winner), sfStart, playoffGames));
    all.push_back(playSeries(teams, season, "sf2", "Division Series", 5, 4, seedTeam[2], 2, wc1Winner, seedOf(wc1Winner), sfStart, playoffGames));

    const std::string finalStart = addDays(std::max(lastGameDate(all[2]), lastGameDate(all[3])), 2);
    int topIdx = all[2].winnerIdx;
    int bottomIdx = all[3].winnerIdx;
    if (seedOf(bottomIdx) < seedOf(topIdx)) std::swap(topIdx, bottomIdx); // better seed hosts
    all.push_back(playSeries(teams, season, "final", "Championship Series", 7, 5, topIdx, seedOf(topIdx), bottomIdx, seedOf(bottomIdx), finalStart, playoffGames));

    int champion = all.back().winnerIdx;

    if (season >= 2027) {
        const std::string through = throughOption.empty() ? todayDate() : throughOption;
        std::vector<SeriesResult> shown;
        for (const auto& series : all) {
            SeriesResult part = revealedSeries(series, teams[static_cast<std::size_t>(series.topIdx)].name(), through);
            if (!part.games.empty()) shown.push_back(std::move(part));
        }
        champion = !shown.empty() && shown.back().id == "final" && shown.back().winnerIdx >= 0 ? shown.back().winnerIdx : -1;
        all = std::move(shown);
    }

    for (const auto& series : all) {
        for (const auto& game : series.games) {
            // Already published (and gzipped by the daily job): same seed, same game.
            if (std::filesystem::exists(root / (game.gameFile + ".gz"))) continue;
            writeTextFile(root / game.gameFile, game.json);
        }
    }
    writeTextFile(root / "playoffs.json", playoffsJson(teams, season, seedTeam, standings, all, champion));

    for (const auto& series : all) {
        std::cerr << series.round << " " << series.id << ": "
                  << teams[static_cast<std::size_t>(series.topIdx)].name() << " (#" << series.topSeed << ") "
                  << series.topWins << "-" << series.bottomWins << " "
                  << teams[static_cast<std::size_t>(series.bottomIdx)].name() << " (#" << series.bottomSeed << ")\n";
    }
    if (champion >= 0) std::cerr << "Champion: " << teams[static_cast<std::size_t>(champion)].name() << "\n";
    return 0;
}

// ── Pregame previews ────────────────────────────────────────────────────────
//
// For the next playing day(s): the probable starters and a win probability, so a game can be
// read before it is published. Nothing here depends on a result. The starter is whoever the
// game itself will start (the rotation slot, moved on if he is hurt that day), and the win
// probability is the share of --preview-sims (default 400) simulations of the same game, with other random
// seeds, that the visiting team wins. Written to <out-dir>/previews/<date>.json and kept, so
// a published game can be set against what was expected of it.

int moneyline(double p) {
    p = std::clamp(p, 0.03, 0.97);
    const double line = p >= 0.5 ? -100.0 * p / (1.0 - p) : 100.0 * (1.0 - p) / p;
    return static_cast<int>(std::lround(line / 5.0)) * 5;
}

const joji::Player& probableStarter(const joji::Team& team, int slot, int season, int day) {
    const auto& rotation = team.rotation();
    std::size_t pick = static_cast<std::size_t>(slot) % rotation.size();
    if (season >= 2027 && playerUnavailable(rotation[pick].name, season, day)) {
        for (std::size_t i = 0; i < rotation.size(); ++i) {
            if (playerUnavailable(rotation[i].name, season, day)) continue;
            pick = i;
            break;
        }
    }
    return rotation[pick];
}

std::string starterJson(const joji::Player& p) {
    std::ostringstream out;
    out << "{\"name\":" << joji::jsonString(p.name) << ",\"hand\":"
        << joji::jsonString(p.throwingHand == joji::ThrowingHand::Left ? "L" : "R")
        << ",\"overall\":" << joji::playerOverall(p) << "}";
    return out.str();
}

int exportPreviews(const std::vector<joji::Team>& teams, const CliOptions& opts) {
    const std::filesystem::path root(opts.outDir);
    const int season = opts.season;
    const auto scheduled = loadOrCreateSchedule(root, teams, season, opts.fixSchedule);

    std::vector<std::string> dates;
    if (!opts.previewDate.empty()) {
        dates.push_back(opts.previewDate);
    } else {
        const std::string after = opts.through.empty() ? todayDate() : opts.through;
        std::set<std::string> upcoming;
        for (const auto& sg : scheduled) {
            const std::string date = dateForDay(season, sg.dayIndex);
            if (date > after) upcoming.insert(date);
        }
        for (const auto& date : upcoming) {
            if (static_cast<int>(dates.size()) >= opts.previewDays) break;
            dates.push_back(date);
        }
    }
    if (dates.empty()) {
        std::cerr << "No upcoming games to preview.\n";
        return 0;
    }

    std::filesystem::create_directories(root / "previews");
    for (const auto& date : dates) {
        std::ostringstream out;
        out << std::fixed << std::setprecision(3);
        out << "{\n  \"schemaVersion\":1,\n  \"season\":" << season << ",\n  \"date\":"
            << joji::jsonString(date) << ",\n  \"simulations\":" << opts.previewSims << ",\n  \"games\":[";
        bool first = true;
        for (std::size_t i = 0; i < scheduled.size(); ++i) {
            const auto& sg = scheduled[i];
            if (dateForDay(season, sg.dayIndex) != date) continue;

            const std::vector<int> played = fastForwardTeamGames(teams, scheduled, static_cast<int>(i));
            const int awaySlot = played[static_cast<std::size_t>(sg.awayIdx)] % 5;
            const int homeSlot = played[static_cast<std::size_t>(sg.homeIdx)] % 5;
            const int day = dayNumber(date);
            const auto& away = teams[static_cast<std::size_t>(sg.awayIdx)];
            const auto& home = teams[static_cast<std::size_t>(sg.homeIdx)];

            const int gameNumber = static_cast<int>(i) + 1;
            const std::string gameNumberText = std::to_string(gameNumber);
            const std::string gameId = std::to_string(season) + "-" +
                (gameNumber < 1000 ? std::string(3 - gameNumberText.size(), '0') : "") + gameNumberText;
            const uint32_t baseSeed = static_cast<uint32_t>(season * 100000 + gameNumber);

            int awayWins = 0;
            for (int k = 0; k < opts.previewSims; ++k) {
                const uint32_t seed = baseSeed ^ (0x9E3779B1u * static_cast<uint32_t>(k + 1));
                const GameExport game = simulateGame(teams, sg.awayIdx, sg.homeIdx, season, seed,
                                                     awaySlot, homeSlot, date, gameId, /*restDays=*/season >= 2027);
                if (game.awayScore > game.homeScore) ++awayWins;
            }
            const double pAway = std::clamp(static_cast<double>(awayWins) / opts.previewSims, 0.03, 0.97);

            out << (first ? "\n    " : ",\n    ");
            first = false;
            out << "{\"gameId\":" << joji::jsonString(gameId)
                << ",\"date\":" << joji::jsonString(date)
                << ",\"away\":" << joji::jsonString(away.name())
                << ",\"home\":" << joji::jsonString(home.name())
                << ",\"venue\":" << joji::jsonString(home.homeBallpark().name)
                << ",\"awayStarter\":" << starterJson(probableStarter(away, awaySlot, season, day))
                << ",\"homeStarter\":" << starterJson(probableStarter(home, homeSlot, season, day))
                << ",\"winProbability\":{\"away\":" << pAway << ",\"home\":" << (1.0 - pAway) << "}"
                << ",\"moneyline\":{\"away\":" << moneyline(pAway) << ",\"home\":" << moneyline(1.0 - pAway) << "}}";
        }
        out << "\n  ]\n}\n";
        writeTextFile(root / "previews" / (date + ".json"), out.str());
        std::cerr << "Previewed " << date << ".\n";
    }
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        const CliOptions opts = parseArgs(argc, argv);
        const auto teams = loadTeams(opts);

        if (opts.playoffs) {
            if (opts.outDir.empty()) {
                std::cerr << "Usage: ./JojiGameExport --season YEAR --playoffs --out-dir DIR\n";
                return 2;
            }
            return exportPlayoffs(teams, opts.season, std::filesystem::path(opts.outDir), opts.through);
        }

        if (opts.previews) {
            if (opts.outDir.empty()) {
                std::cerr << "Usage: ./JojiGameExport --season YEAR --previews --out-dir DIR [--through DATE] [--preview-days N] [--preview-date DATE]\n";
                return 2;
            }
            return exportPreviews(teams, opts);
        }

        if (opts.incremental) {
            if (opts.outDir.empty()) {
                std::cerr << "Usage: ./JojiGameExport --season YEAR --incremental --out-dir DIR [--through YYYY-MM-DD]\n";
                return 2;
            }

            const std::filesystem::path root(opts.outDir);
            const std::filesystem::path gamesDir = root / "games";
            const std::filesystem::path scheduleLogPath = root / "schedule-log.tsv";
            std::filesystem::create_directories(gamesDir);

            std::vector<GameExport> exported = readScheduleLog(scheduleLogPath);
            const int alreadyExported = static_cast<int>(exported.size());

            const auto scheduled = loadOrCreateSchedule(root, teams, opts.season, opts.fixSchedule);
            if (alreadyExported >= static_cast<int>(scheduled.size())) {
                std::cerr << "Season " << opts.season << " already fully exported ("
                          << alreadyExported << " games).\n";
                return 0;
            }

            const std::string throughDate = opts.through.empty() ? todayDate() : opts.through;

            int toIndex = alreadyExported;
            while (toIndex < static_cast<int>(scheduled.size()) &&
                   dateForDay(opts.season, scheduled[static_cast<std::size_t>(toIndex)].dayIndex) <= throughDate) {
                ++toIndex;
            }

            if (toIndex == alreadyExported) {
                std::cerr << "No new JBL games scheduled through " << throughDate << ".\n";
                return 0;
            }

            const std::vector<GameExport> newGames =
                simulateRange(teams, opts.season, scheduled, alreadyExported, toIndex);

            for (const auto& game : newGames) {
                writeTextFile(root / game.gameFile, game.json);
            }
            appendScheduleLog(scheduleLogPath, newGames);

            std::vector<GameExport> combined = exported;
            combined.insert(combined.end(), newGames.begin(), newGames.end());

            writeTextFile(gamesDir / "index.json", gamesIndexJson(combined));
            writeTextFile(root / "season.json", seasonJson(teams, combined, opts.season));

            std::cerr << "Wrote " << newGames.size() << " new JBL game(s) through " << throughDate
                      << " (" << combined.size() << " total).\n";
            return 0;
        }

        if (opts.seasonMode || opts.allGames) {
            if (!opts.allGames || opts.outDir.empty()) {
                std::cerr << "Usage: ./JojiGameExport --season YEAR --all-games --out-dir DIR [--limit N]\n";
                return 2;
            }

            const std::vector<GameExport> games = generateSeason(teams, opts.season, opts.limit);
            const std::filesystem::path root(opts.outDir);
            const std::filesystem::path gamesDir = root / "games";
            std::filesystem::create_directories(gamesDir);

            for (const auto& game : games) {
                writeTextFile(root / game.gameFile, game.json);
            }
            writeTextFile(gamesDir / "index.json", gamesIndexJson(games));
            writeTextFile(root / "season.json", seasonJson(teams, games, opts.season));

            std::cerr << "Wrote " << games.size() << " game JSON files to "
                      << root.string() << "\n";
            return 0;
        }

        uint32_t seed = opts.seed.value_or(0);
        if (seed == 0) {
            const std::time_t t = std::time(nullptr);
            std::tm* tm = std::localtime(&t);
            seed = static_cast<uint32_t>(
                (tm->tm_year + 1900) * 10000 + (tm->tm_mon + 1) * 100 + tm->tm_mday);
        }

        const int n = static_cast<int>(teams.size());
        const int awayIdx = static_cast<int>((seed / 13) % n);
        int homeIdx = (awayIdx + static_cast<int>(seed % 5) + 1) % n;
        if (homeIdx == awayIdx) homeIdx = (awayIdx + 1) % n;

        const GameExport game = simulateGame(teams, awayIdx, homeIdx, 0, seed,
                                             static_cast<int>(seed % 5),
                                             static_cast<int>((seed + 2) % 5),
                                             todayDate(), "game-" + std::to_string(seed), /*restDays=*/false);
        std::cout << game.json;
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "JojiGameExport error: " << ex.what() << "\n";
        return 1;
    }
}
