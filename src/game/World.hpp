#pragma once

#include "game/Movement.hpp"

#include <chrono>
#include <compare>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace everward {

struct Entity {
    std::int64_t id{};
    std::string name;
    double x{}, y{}, z{};

    bool operator==(Entity const&) const = default;
};

struct Region {
    std::int32_t x{}, y{};

    auto operator<=>(Region const&) const = default;
};

struct AdvanceResult {
    std::uint64_t steps{}, dropped{};
};

// One writer owns the simulation. Callers receive independent, ID-ordered
// snapshots and can serialize them without retaining references into the world.
class World {
public:
    static constexpr std::uint64_t ticksPerSecond = 30;
    static constexpr std::uint64_t maxCatchUp = 5;
    static constexpr std::uint64_t maxTick = (std::numeric_limits<std::int64_t>::max)();
    static constexpr double regionSize = 256.0;

    World() = default;
    explicit World(std::shared_ptr<PhysicalMap> map) : map_(std::move(map)) {}
    [[nodiscard]] PhysicalMap const* map() const { return map_.get(); }
    [[nodiscard]] Entity const& entity(std::int64_t id) const { return entities_.at(id); }
    [[nodiscard]] Kinematics const& body(std::int64_t id) const;
    // Applies only to an authored collision instance. Never restore a solid
    // through a body already occupying its volume.
    bool setStructureActive(std::int64_t instance,bool active);
    // A camp appears around whoever is there: its maker stands where its steps
    // come up. Lifts them onto it, or moves them beside it.
    bool setCamp(std::int64_t owner,int tier,Vec3 at,double turn);
    // Whoever stood on it falls to the ground below.
    void dropCamp(std::int64_t owner);
    void walk(std::int64_t id, double vx, double vy, bool jump = false);
    void followHeight(std::int64_t id,double z);

    static void validate(Entity const& entity);
    void spawn(Entity entity);
    void despawn(std::int64_t id);
    void move(std::int64_t id, double x, double y, double z, Stature const& stature = {});
    // Metres per second. Gravity and contacts modify velocity on a physical map.
    void setVelocity(std::int64_t id, double vx, double vy, double vz);
    [[nodiscard]] std::vector<Entity> snapshot() const;
    void restore(std::uint64_t tick, std::vector<Entity> entities);

    [[nodiscard]] static Region regionAt(double x, double y);
    [[nodiscard]] std::vector<Entity> inRegion(Region region) const;
    [[nodiscard]] std::vector<Entity> nearby(double x, double y, double z, double radius) const;
    [[nodiscard]] std::size_t regionCount() const noexcept { return regions_.size(); }
    [[nodiscard]] std::size_t size() const noexcept { return entities_.size(); }

    // step() is the deterministic manual clock. advance() translates elapsed
    // time into steps, limiting catch-up while retaining the fractional tick.
    void step();
    AdvanceResult advance(std::chrono::nanoseconds elapsed, std::function<void()> const& afterStep = {});
    [[nodiscard]] std::chrono::nanoseconds untilNextStep() const noexcept;
    [[nodiscard]] std::uint64_t tick() const noexcept { return tick_; }

private:
    struct Point {
        double x, y, z;
    };
    struct Motion {
        std::uint64_t since;
        Point origin;
        Point velocity;
        Point next{};
    };

    void attach(std::int64_t id, Region region);
    void detach(std::int64_t id, Region region);
    void relocate(Entity& entity, Point destination);
    void simulate(std::uint64_t steps);

    std::uint64_t tick_{};
    std::uint64_t collisionRevision_{}; // support last tested by the world thread
    std::uint64_t phase_{}; // numerator of the fractional tick over 1,000,000,000
    std::map<std::int64_t, Entity> entities_;
    std::map<Region, std::set<std::int64_t>> regions_;
    std::map<std::int64_t, Motion> motion_;
    std::shared_ptr<PhysicalMap> map_;
    std::map<std::int64_t, Kinematics> bodies_;
};

} // namespace everward
