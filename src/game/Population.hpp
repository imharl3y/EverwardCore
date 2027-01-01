#pragma once

#include "game/Geometry.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace everward {

struct CreatureMotion {
    double ambientSpeed{},ambientTurn{},runTurn{},wanderMin{},wanderMax{};
    double wanderSpeed{},fleeSpeed{},leashSpeed{};
};

struct GroupAggro {
    double distance{};
    int shareCap{};
};
struct CreatureMoves {
    std::size_t first{},count{};
};

// How a kind finishes off a fallen player, from its slice. Times in ticks.
// Without a range it strikes from where its ordinary attacks do.
struct Finisher {
    unsigned fragment{},action{}; // zero: its ordinary attack
    int blow{},soonest{},latest{};
    double range{};
    explicit operator bool() const { return latest>0; }
};

// An authored placement. Angles are radians to either side of forward.
// Zero for a missing speed, vision profile, leash or timer supplies no rule.
struct Spawn {
    std::int64_t key{};
    std::string base;
    int level{};
    Vec3 home;
    std::vector<Vec3> patrol;
    bool hostile{}, prey{}, civilian{};
    double yaw{}, walk{}, run{}, sight{}, cone{}, combatSight{}, combatCone{}, leash{}, ambientLeash{};
    int respawnTicks{}, windupTicks{}, alertTicks{}, pathMode{-1};
    std::string behavior;
    CreatureMotion motion{};
    GroupAggro group{};
    CreatureMoves moves{};
    double radius{};
    Finisher finisher{};
};

class Population {
public:
    explicit Population(std::filesystem::path const& directory);
    // XY radius in metres, excluding other floors at least 60 m away.
    std::vector<Spawn> nearby(Vec3 center, double radius) const;
    // Lower priorities sort first. Ties have the same distance/ID ordering
    // as nearby(). Handles hold immutable placements across overlapping views.
    using Placement = std::shared_ptr<Spawn const>;
    std::vector<Placement> ranked(Vec3 center, double radius, std::size_t limit,
                                  std::function<double(Spawn const&)> const& priority) const;
    Spawn get(std::int64_t key) const;
    std::string identity() const;
    double visionAdjustment(int gap) const;
    // What kills a player without letting them lie down first: an attacker so
    // many levels above, or the damage of an effect.
    bool outright(int gap) const;
    bool outright(std::string const& effect) const;

private:
    struct Index;
    std::shared_ptr<Index const> index_;
};

} // namespace everward
