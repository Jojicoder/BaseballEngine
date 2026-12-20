#pragma once

#include "AtBatTypes.h"
#include "BallPhysicsEngine.h"
#include "ContactEngine.h"
#include "Player.h"
#include "PitchEngine.h"
#include "PlayResult.h"
#include "Random.h"
#include "SwingDecisionEngine.h"
#include "SwingEngine.h"
#include "ZoneJudge.h"

namespace joji {

class AtBatEngine {
public:
    explicit AtBatEngine(BallPhysicsEngine physicsEngine = BallPhysicsEngine{},
                         PitchEngine pitchEngine = PitchEngine{},
                         SwingDecisionEngine swingDecisionEngine = SwingDecisionEngine{},
                         ZoneJudge zoneJudge = ZoneJudge{},
                         SwingEngine swingEngine = SwingEngine{},
                         ContactEngine contactEngine = ContactEngine{});

    void setZoneJudge(ZoneJudge zj) { zoneJudge_ = std::move(zj); }
    // Non-owning; the state must outlive the pitch being simulated.
    void setAbs(AbsState* abs) { abs_ = abs; }

    PlayResult simulate(const Player& batter, const Player& pitcher, Random& random) const;
    AtBatResult simulatePlateAppearance(const Player& batter,
                                        const Player& pitcher,
                                        Random& random,
                                        bool buntIntent = false,
                                        const std::optional<BatterHistory>& history = std::nullopt) const;

    // 1球ずつモード
    AtBatState startAtBat(const Player& batter, const Player& pitcher) const;
    bool simulateNextPitch(AtBatState& state, Random& random) const; // true = 打席終了

private:
    PitchLog simulatePitch(const Player& batter,
                           const Player& pitcher,
                           const Count& count,
                           int pitchNumber,
                           const std::optional<BatterHistory>& history,
                           Random& random,
                           const std::optional<Pitch>& lastPitch = std::nullopt) const;

    void resolveAbs(PitchLog& log, const Player& batter, const Player& pitcher,
                    const Count& count, Random& random) const;

    BallPhysicsEngine physicsEngine_;
    PitchEngine pitchEngine_;
    SwingDecisionEngine swingDecisionEngine_;
    ZoneJudge zoneJudge_;
    SwingEngine swingEngine_;
    ContactEngine contactEngine_;
    AbsState* abs_ = nullptr;
};

} // namespace joji
