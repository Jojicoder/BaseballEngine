#include "Team.h"

#include <stdexcept>
#include <unordered_set>

namespace joji {

namespace {

// Deterministic per-team jersey numbers: derived from the player's name so a
// given roster always produces the same numbers across runs/rebuilds, with
// collisions (within the same team) resolved by walking forward to the next
// free slot.
void assignJerseyNumbers(std::vector<Player>& players, std::unordered_set<int>& used) {
    for (auto& p : players) {
        std::size_t h = std::hash<std::string>{}(p.name);
        int num = static_cast<int>(h % 99) + 1; // 1..99
        while (used.count(num)) {
            num = (num % 99) + 1;
        }
        p.jerseyNumber = num;
        used.insert(num);
    }
}

} // namespace

std::string toString(PitcherRole role) {
    switch (role) {
        case PitcherRole::Starter:      return "SP";
        case PitcherRole::LongRelief:   return "LR";
        case PitcherRole::MiddleRelief: return "MR";
        case PitcherRole::Setup:        return "SU";
        case PitcherRole::Closer:       return "CL";
    }
    return "RP";
}

Team::Team(std::string teamName, std::vector<Player> lineup,
           std::vector<Player> rotation, std::vector<Player> bullpen,
           std::vector<Player> bench, BallparkConfig ballpark, League league)
    : name_(std::move(teamName))
    , lineup_(std::move(lineup))
    , rotation_(std::move(rotation))
    , bullpen_(std::move(bullpen))
    , bench_(std::move(bench))
    , usedBench_(bench_.size(), false)
    , homeBallpark_(std::move(ballpark))
    , league_(league) {
    if (lineup_.empty()) throw std::invalid_argument("Team lineup cannot be empty.");
    if (rotation_.empty()) throw std::invalid_argument("Team rotation cannot be empty.");

    std::unordered_set<int> usedJerseyNumbers;
    assignJerseyNumbers(lineup_, usedJerseyNumbers);
    assignJerseyNumbers(rotation_, usedJerseyNumbers);
    assignJerseyNumbers(bullpen_, usedJerseyNumbers);
    assignJerseyNumbers(bench_, usedJerseyNumbers);

    // Some rosters list a starter on the bench too. That copy must never come in,
    // or one player ends up in two places (batting while standing on a base).
    for (std::size_t i = 0; i < bench_.size(); ++i) {
        for (const auto& starter : lineup_) {
            if (starter.name == bench_[i].name) usedBench_[i] = true;
        }
    }
}

const BallparkConfig& Team::homeBallpark() const { return homeBallpark_; }
League Team::league() const { return league_; }

const std::string& Team::name() const { return name_; }

const std::vector<Player>& Team::lineup() const { return lineup_; }

const Player& Team::currentBatter() const {
    return lineup_.at(static_cast<std::size_t>(currentBattingIndex_));
}

const Player& Team::starter() const {
    return rotation_.at(static_cast<std::size_t>(rotationSlot_) % rotation_.size());
}

const std::vector<Player>& Team::rotation() const { return rotation_; }

void Team::setStarterSlot(int slot) {
    rotationSlot_ = slot % static_cast<int>(rotation_.size());
}

const std::vector<Player>& Team::bullpen() const { return bullpen_; }

int Team::currentBattingIndex() const { return currentBattingIndex_; }

void Team::advanceBatter() {
    currentBattingIndex_ = (currentBattingIndex_ + 1) % static_cast<int>(lineup_.size());
}

void Team::retreatBatter() {
    const int n = static_cast<int>(lineup_.size());
    currentBattingIndex_ = (currentBattingIndex_ - 1 + n) % n;
}

const Player& Team::nextBatter() const {
    const int n = static_cast<int>(lineup_.size());
    const int next = (currentBattingIndex_ + 1) % n;
    return lineup_.at(static_cast<std::size_t>(next));
}

const std::vector<Player>& Team::bench() const { return bench_; }
const std::vector<bool>& Team::usedBench() const { return usedBench_; }

bool Team::hasBenchPlayer() const {
    for (std::size_t i = 0; i < bench_.size(); ++i) {
        if (!usedBench_[i]) return true;
    }
    return false;
}

void Team::sendPinchHitter(std::size_t benchIndex, std::size_t lineupIndex) {
    const Position slot = lineup_.at(lineupIndex).position;
    lineup_.at(lineupIndex) = bench_.at(benchIndex);
    lineup_.at(lineupIndex).position = slot;
    usedBench_.at(benchIndex) = true;
}

void Team::sendPinchRunner(std::size_t benchIndex, std::size_t lineupIndex) {
    const Position slot = lineup_.at(lineupIndex).position;
    lineup_.at(lineupIndex) = bench_.at(benchIndex);
    lineup_.at(lineupIndex).position = slot;
    usedBench_.at(benchIndex) = true;
}

} // namespace joji
