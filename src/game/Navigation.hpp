#pragma once

#include "game/Movement.hpp"

#include <optional>
#include <memory>
#include <deque>
#include <vector>

namespace everward {

// Local paths are disposable. The world thread owns the map and must recheck
// each stride with step() before moving an actor along a route.
class Navigation {
public:
    explicit Navigation(PhysicalMap const* map) : map_(map) {}
    static constexpr double range = 64;
    [[nodiscard]] std::optional<Vec3> stand(Vec3 marker) const;
    // Resolve an intermediate destination on the current layer for a
    // long patrol, pursuit or return. Never snap a cave leg to the sky.
    [[nodiscard]] std::optional<Vec3> leg(Vec3 start,Vec3 goal,double length) const;
    // Update an existing chase endpoint only on the same walkable surface.
    [[nodiscard]] std::optional<Vec3> retarget(Vec3 endpoint,Vec3 marker,Vec3 target) const;
    // Excludes start. Empty means already in range, ungrounded, unreachable
    // within the planning budget, or outside the local search radius.
    [[nodiscard]] std::vector<Vec3> route(Vec3 start, Vec3 goal, double stopDistance) const;
    // A live actor can spread the same search over multiple simulation ticks.
    // A nonempty cursor means the search yielded, not that no route exists.
    struct Search;
    using Cursor=std::shared_ptr<Search>;
    [[nodiscard]] std::vector<Vec3> resume(Cursor&,Vec3 start,Vec3 goal,double stopDistance,
                                          unsigned edges=12) const;
    [[nodiscard]] Vec3 step(Vec3 start, Vec3 waypoint, double metres) const;
    // Consume at most one tick's distance, carrying any fraction left at
    // a corner onto the next checked edge. Never bank unused speed.
    [[nodiscard]] Vec3 follow(Vec3 start, std::deque<Vec3>& steps, double metres,
                              double* travelled=nullptr) const;

private:
    [[nodiscard]] Vec3 stride(Vec3 start,Vec3 waypoint,double metres,double& cost) const;
    PhysicalMap const* map_;
};

} // namespace everward
