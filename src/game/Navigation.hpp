#pragma once

#include "game/Movement.hpp"

#include <optional>
#include <vector>

namespace everward {

// Local paths are disposable. The world thread owns the map and must recheck
// each stride with step() before moving an actor along a route.
class Navigation {
public:
    explicit Navigation(PhysicalMap const* map) : map_(map) {}
    static constexpr double range = 64;
    [[nodiscard]] std::optional<Vec3> stand(Vec3 marker) const;
    // Excludes start. Empty means already in range, ungrounded, unreachable
    // within the planning budget, or outside the local search radius.
    [[nodiscard]] std::vector<Vec3> route(Vec3 start, Vec3 goal, double stopDistance) const;
    [[nodiscard]] Vec3 step(Vec3 start, Vec3 waypoint, double metres) const;

private:
    PhysicalMap const* map_;
};

} // namespace everward
