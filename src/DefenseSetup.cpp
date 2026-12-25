// Where the nine fielders stand and how good each one is for this game.
#include "GameEngineInternal.h"
#include "PlayerTraits.h"

#include <algorithm>

namespace joji::detail {

namespace {

double clampValue(double value, double min, double max) {
    return std::max(min, std::min(value, max));
}

FieldPosition toFieldPosition(Position pos) {
    switch (pos) {
        case Position::Pitcher:     return FieldPosition::Pitcher;
        case Position::Catcher:     return FieldPosition::Catcher;
        case Position::FirstBase:   return FieldPosition::FirstBase;
        case Position::SecondBase:  return FieldPosition::SecondBase;
        case Position::ThirdBase:   return FieldPosition::ThirdBase;
        case Position::Shortstop:   return FieldPosition::Shortstop;
        case Position::LeftField:   return FieldPosition::LeftField;
        case Position::CenterField: return FieldPosition::CenterField;
        case Position::RightField:  return FieldPosition::RightField;
    }
    return FieldPosition::CenterField;
}

// Fallback: 守備位置 → ラインアップインデックス (position 未設定チーム向け)
std::size_t lineupIndexForPosition(FieldPosition position) {
    switch (position) {
        case FieldPosition::Pitcher:     return 8;
        case FieldPosition::Catcher:     return 7;
        case FieldPosition::FirstBase:   return 2;
        case FieldPosition::SecondBase:  return 5;
        case FieldPosition::ThirdBase:   return 4;
        case FieldPosition::Shortstop:   return 3;
        case FieldPosition::LeftField:   return 1;
        case FieldPosition::CenterField: return 0;
        case FieldPosition::RightField:  return 6;
    }
    return 0;
}

void applyPlayerStats(Fielder& fielder, const Player& player) {
    const double speedFactor    = clampValue(0.88 + static_cast<double>(player.speed)    / 420.0, 0.88, 1.10);
    const double fieldingFactor = clampValue((static_cast<double>(player.fielding) - 50.0) / 50.0, -0.8, 0.8);
    const double armFactor      = clampValue(0.86 + static_cast<double>(player.arm)      / 360.0, 0.86, 1.12);
    fielder.name             = player.name;
    fielder.speedFeetPerSecond *= speedFactor;
    fielder.reactionSeconds += styleNoise(player.name + "|read") * 0.04;
    fielder.reactionSeconds  = clampValue(fielder.reactionSeconds - fieldingFactor * 0.035, 0.18, 0.65);
    fielder.fielding         = clampValue(fielder.fielding + fieldingFactor * 0.08, 0.62, 0.98);
    fielder.armStrength      *= armFactor;
    fielder.routeEfficiency  = clampValue(fielder.routeEfficiency + fieldingFactor * 0.06, 0.78, 0.99);
    // Outfielders: poor fielders misread initial ball direction → extra time before committing
    const bool isOF = (fielder.position == FieldPosition::LeftField
                    || fielder.position == FieldPosition::CenterField
                    || fielder.position == FieldPosition::RightField);
    fielder.flyReadDelay = isOF ? clampValue(0.18 - fielder.fielding * 0.20, 0.0, 0.10) : 0.0;
}

// fieldingForm を適用した Player コピーを返す
Player applyFieldingForm(const Player& p, const std::unordered_map<std::string, PlayerGameForm>& forms) {
    auto it = forms.find(p.name);
    if (it == forms.end()) return p;
    Player formed = p;
    const double f = it->second.fieldingForm;
    formed.fielding = std::max(0, static_cast<int>(formed.fielding * f));
    formed.arm      = std::max(0, static_cast<int>(formed.arm      * f));
    formed.speed    = std::max(0, static_cast<int>(formed.speed    * f));
    return formed;
}

} // namespace

DefenseAlignment buildDefenseAlignment(const Team& team, const Player& pitcher,
    const std::unordered_map<std::string, PlayerGameForm>& forms) {
    DefenseAlignment defense = DefenseAlignment::standard();
    const auto& lineup = team.lineup();
    if (lineup.empty()) return defense;

    for (auto& fielder : defense.fielders) {
        if (fielder.position == FieldPosition::Pitcher) {
            applyPlayerStats(fielder, applyFieldingForm(pitcher, forms));
            continue;
        }
        const Player* matched = nullptr;
        for (const auto& p : lineup) {
            if (toFieldPosition(p.position) == fielder.position) {
                matched = &p;
                break;
            }
        }
        if (matched) {
            applyPlayerStats(fielder, applyFieldingForm(*matched, forms));
        } else {
            const std::size_t idx = lineupIndexForPosition(fielder.position);
            applyPlayerStats(fielder, applyFieldingForm(
                lineup.at(std::min(idx, lineup.size() - 1)), forms));
        }
    }

    return defense;
}

} // namespace joji::detail
