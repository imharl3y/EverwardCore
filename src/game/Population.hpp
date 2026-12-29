#pragma once

#include "game/Geometry.hpp"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace everward {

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
};

class Population {
public:
    explicit Population(std::filesystem::path const& directory);
    // XY radius in metres, excluding other floors at least 60 m away.
    std::vector<Spawn> nearby(Vec3 center, double radius) const;
    Spawn get(std::int64_t key) const;
    std::string identity() const;
    double visionAdjustment(int gap) const;

private:
    struct Index;
    std::shared_ptr<Index const> index_;
};

} // namespace everward
