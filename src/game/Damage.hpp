#pragma once

#include "game/Levels.hpp"

#include <memory>

namespace everward {

struct EnemyStats {
    int maxHealth{}, damage{}, xp{};
};

struct HitDetails {
    std::string element;
    double factor{};
    bool critical{};
};

// Immutable, shared rule tables. The caller owns simulation time, hit
// eligibility, critical rolls and applying the result to world state.
class Damage {
public:
    explicit Damage(std::filesystem::path const& directory);
    [[nodiscard]] int baseHealth() const;
    [[nodiscard]] double baseHealth(int level, int constitution) const;
    [[nodiscard]] std::string const& populationId() const;
    [[nodiscard]] int maxHealth(Character const&, Levels const&) const;
    [[nodiscard]] int enemyHealth(std::string const& base, int level) const;
    [[nodiscard]] EnemyStats enemy(std::string const& base, int level, Character const&, Levels const&, int slot) const;
    [[nodiscard]] int hit(Character const&, Levels const&, int slot, std::string const& base, int level,
                          std::string const& kind, double coefficient = 0, std::string const& element = {},
                          double own = 1, double target = 1, bool critical = false, HitDetails* details = nullptr) const;
    [[nodiscard]] double criticalChance(Item const&, Character const&, Levels const&) const;
    [[nodiscard]] std::string weapon(Item const&) const;
    [[nodiscard]] bool ranged(Item const&) const;
    [[nodiscard]] double reach() const;
    [[nodiscard]] int cooldown() const;
    [[nodiscard]] int cooldown(Item const&) const;
    [[nodiscard]] double enemyReach() const;
    [[nodiscard]] int enemyCooldown() const;
    [[nodiscard]] int respawnTicks() const;
    [[nodiscard]] int regenDelay() const;
    [[nodiscard]] double regenPerSecond() const;

private:
    struct Rules;
    std::shared_ptr<Rules const> rules_;
};

} // namespace everward
