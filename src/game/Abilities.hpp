#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
namespace everward {

struct ContactShape {
    enum class Kind { sphere, capsule, box, hook, shield };
    Kind kind{};
    double ahead{}, length{}, radius{}, halfHeight{};
    bool weapon{};
    bool contains(double along, double across, double dz) const;
};

// A direct strike against one selected target. Range and projectile speed are
// metres and metres per second. Delays start at cast commitment.
struct AbilityHit {
    double coefficient{};
    std::string element;
    int delayTicks{};
    double reach{}, speed{}, threshold{}, bonus{1};
    std::vector<ContactShape> contacts{};
    int activeTicks{1};

    int travelTicks(double distance) const;
    double scale(int current, int maximum) const;
};

struct AbilityPlan {
    int cooldownTicks{}, mana{};
    double reach{};
    std::vector<AbilityHit> hits;
    bool shield{};

    bool liveExecutioner(std::string_view name) const {
        // The installed GreatAxe_Executioner damage event is a single
        // direct melee contact at tick 20 in all three upgrade rows.
        return name=="ability_greataxe_executioner" && hits.size()==1 &&
               hits.front().delayTicks==20 && hits.front().speed==0 &&
               hits.front().contacts.empty() && hits.front().activeTicks==1;
    }
};

class Abilities {
    using Upgrades = std::vector<std::string>;
    std::map<std::string, std::map<Upgrades, AbilityPlan>> rules_;
public:
    explicit Abilities(std::filesystem::path const& directory);
    void bindContacts(sqlite3*);
    AbilityPlan plan(std::string const& name, Upgrades const& upgrades = {}) const;
    std::size_t size() const { return rules_.size(); }
};

} // namespace everward
