#pragma once

#include "game/Levels.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace everward {

struct EnemyStats {
    int maxHealth{}, damage{}, xp{};
    double armorShare{1};
    double periodicBase{};
};

// Optional reaction data belonging to the same strike as the damage rule.
// A row of zero is valid. Legacy rules leave the whole descriptor zeroed.
struct EnemyImpact {
    std::uint32_t table{};
    std::uint16_t row{};
    std::array<double,3> distance{};
    double stun{};
};

// Catalog entries remain tied to an exact creature damage table. Only
// actions with independent movement/timing rules can select a strike.
struct EnemyStrike {
    std::string name, element;
    double coefficient{}, flat{};
    EnemyImpact impact;
    std::string status, tableName, kind;
    std::optional<std::array<double,3>> blockDistance{};
    std::optional<double> blockStaminaMod{};
};

struct HitDetails {
    std::string element;
    double factor{};
    bool critical{};
    std::string kind{};
    int slot{};
    std::string instance{}, weapon{};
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
    [[nodiscard]] std::string_view enemyElement(std::string const& base,std::int64_t spawn=0) const;
    [[nodiscard]] EnemyImpact const& enemyImpact(std::string const& base,std::int64_t spawn=0) const;
    // 'spawn' is the raw placement key. A single vitals ID can be used by
    // several different slices. Zero selects only unambiguous catalogs.
    [[nodiscard]] std::vector<EnemyStrike> const& enemyStrikes(std::string const& base,std::int64_t spawn=0) const;
    [[nodiscard]] EnemyStrike const* enemyDefault(std::string const& base,std::int64_t spawn=0) const;
    [[nodiscard]] bool elementalAttack(std::string const& base,std::int64_t spawn=0,
                                       EnemyStrike const* strike=nullptr) const;
    [[nodiscard]] EnemyStats enemy(std::string const& base, int level, Character const&, Levels const&, int slot,
                                   double armorBonus=0, EnemyStrike const* strike=nullptr,
                                   std::int64_t spawn=0) const;
    [[nodiscard]] int hit(Character const&, Levels const&, int slot, std::string const& base, int level,
                          std::string const& kind, double coefficient = 0, std::string const& element = {},
                          double own = 1, double target = 1, bool critical = false, HitDetails* details = nullptr,
                          double damageBonus = 0) const;
    [[nodiscard]] double criticalChance(Item const&, Character const&, Levels const&) const;
    [[nodiscard]] std::string weapon(Item const&) const;
    [[nodiscard]] std::string basicElement(Item const&,std::string_view kind) const;
    [[nodiscard]] bool supportsShield(Item const&) const;
    [[nodiscard]] bool towerShield(Item const&) const;
    [[nodiscard]] double contactTime(Item const&, bool charged) const;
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
