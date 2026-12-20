#include "Random.h"

#include <chrono>

namespace joji {

bool chanceFromRoll(double probability, double roll) {
    if (probability <= 0.0) {
        return false;
    }
    if (probability >= 1.0) {
        return true;
    }
    return roll < probability;
}

Random::Random(std::optional<std::uint32_t> seed) {
    if (seed.has_value()) {
        engine_.seed(*seed);
        return;
    }

    const auto now = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    std::random_device device;
    std::seed_seq seedSequence{
        static_cast<std::uint32_t>(device()),
        static_cast<std::uint32_t>(now),
        static_cast<std::uint32_t>(now >> 32)
    };
    engine_.seed(seedSequence);
}

double Random::real(double minInclusive, double maxExclusive) {
    // Versioned game stream. Leave the historical draft/progression stream untouched.
    if (gameSequence_) {
        const double high = double(engine_() >> 5);
        const double unit = (high * 67108864.0 + double(engine_() >> 6)) * 0x1p-53;
        return minInclusive + (maxExclusive - minInclusive) * unit;
    }
    std::uniform_real_distribution<double> distribution(minInclusive, maxExclusive);
    return distribution(engine_);
}

int Random::integer(int minInclusive, int maxInclusive) {
    if (gameSequence_) {
        const std::uint64_t width = std::int64_t(maxInclusive) - minInclusive + 1;
        const std::uint64_t limit = (0x100000000ULL / width) * width;
        std::uint64_t draw;
        do { draw = engine_(); } while (draw >= limit);
        return int(std::int64_t(minInclusive) + std::int64_t(draw % width));
    }
    std::uniform_int_distribution<int> distribution(minInclusive, maxInclusive);
    return distribution(engine_);
}

bool Random::chance(double probability) {
    return chanceFromRoll(probability, real(0.0, 1.0));
}

} // namespace joji
