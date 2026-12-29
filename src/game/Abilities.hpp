#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace everward {

// A direct strike against one selected target. Range and projectile speed are
// metres and metres per second. Delays start at cast commitment.
struct AbilityHit {
    double coefficient{};
    std::string element;
    int delayTicks{};
    double reach{}, speed{}, threshold{}, bonus{1};

    int travelTicks(double distance) const;
    double scale(int current, int maximum) const;
};

struct AbilityPlan {
    int cooldownTicks{}, mana{};
    double reach{};
    std::vector<AbilityHit> hits;
    bool shield{};
};

class Abilities {
    using Upgrades = std::vector<std::string>;
    std::map<std::string, std::map<Upgrades, AbilityPlan>> rules_;
public:
    explicit Abilities(std::filesystem::path const& directory);
    AbilityPlan plan(std::string const& name, Upgrades const& upgrades = {}) const;
    std::size_t size() const { return rules_.size(); }
};

} // namespace everward
