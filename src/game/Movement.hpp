#pragma once

#include "game/Collision.hpp"
#include "game/Scene.hpp"
#include "game/Terrain.hpp"

#include <memory>
#include <optional>

namespace everward {

class CaveLayers;
class Hydrology;

struct WaterContact {
    bool swimming{}, waterfall{}, wet{}, volume{};
    double level{}, bottom{};
    Vec3 flow{};
    [[nodiscard]] bool floating(Vec3 feet) const;
    // Depth at the feet in the steps the client uses. 0 is dry.
    [[nodiscard]] std::uint8_t depthStep(Vec3 feet) const {
        auto depth=wet ? level-feet.z : 0.;
        return depth>=1.8 ? 3 : depth>=.9 ? 2 : depth>=.2 ? 1 : 0;
    }
};

struct Kinematics {
    Vec3 feet, velocity;
    bool grounded{}, blocked{}, ceiling{};
    // One swept step towards a measured height. No stored launch impulse.
    std::optional<double> followHeight{};
    Stature stature{};
};

// Fixed-step controller for terrain, water and collision. Mutable caches
// belong to one world thread. Velocity and contact state are transient.
class PhysicalMap {
public:
    explicit PhysicalMap(std::filesystem::path const& terrain,
                         std::filesystem::path const& scene = {},
                         std::vector<Box> boxes = {});
    [[nodiscard]] Kinematics place(Vec3 feet,Stature const& stature={}) const;
    [[nodiscard]] bool underground(Vec3 feet) const;
    [[nodiscard]] WaterContact water(Vec3 feet,Stature const& stature={}) const;
    [[nodiscard]] std::size_t caveLayerCount() const;
    [[nodiscard]] bool clear(Vec3 from, Vec3 to) const;
    enum class Descent { followTreads, freeFall };
    static constexpr double worldStep = 1.0/30;
    // Seconds default to the world step. A client record brings its own.
    [[nodiscard]] Kinematics advance(Kinematics state,Descent descent=Descent::followTreads,
                                     double seconds=worldStep) const;
    [[nodiscard]] std::optional<Vec3> stepUp(Vec3 feet, Vec3 goal, double stride,
                                             Stature const& stature={}) const;
    [[nodiscard]] bool cutClear(Vec3 start,Vec3 end,double budget) const;
    [[nodiscard]] std::optional<Vec3> descentLanding(Vec3 feet,Vec3 goal,double budget) const;
    [[nodiscard]] std::optional<Vec3> vaultLanding(Vec3 feet,Vec3 peak,Vec3 goal,double budget) const;
    [[nodiscard]] std::optional<Vec3> obstacleTop(Vec3 feet,Vec3 peak,Vec3 goal,double budget) const;
    [[nodiscard]] bool leavingObstacle(Vec3 feet,Vec3 next,Vec3 goal) const;
    // A body on a mesh above the ground that takes this stride falls no
    // further than a jump and lands on something solid.
    [[nodiscard]] bool offObstacle(Vec3 feet,Vec3 velocity) const;
    [[nodiscard]] bool climbClear(Vec3 feet,Vec3 landing,double budget) const;
    // The height where this body's foot rests on the bare ground. A creature's
    // foot is a point, a player's is round: on a slope its middle is higher.
    [[nodiscard]] double ground(double x,double y,Stature const& stature) const;
    [[nodiscard]] Terrain const& terrain() const { return terrain_; }
    [[nodiscard]] Scene const* scene() const { return scene_.get(); }
    [[nodiscard]] std::string identity() const;
    static constexpr double jumpSpeed = 5.0;
    static constexpr double swimSpeed = 2.5;
    // m over the feet, from here on a player swims. INFERRED from one recorded
    // swim: it began between 1.16 and 1.43 m and ended between 1.32 and 1.29,
    // and nobody was seen on the bed deeper than 1.29.
    static constexpr double wadeDepth = 1.3;

private:
    [[nodiscard]] SweepResult trace(Vec3 p, Vec3 delta,SweepMode mode=SweepMode::slide,
                                    Stature const& stature={}) const;
    [[nodiscard]] Kinematics travel(Kinematics state,Descent descent,double seconds) const;
    [[nodiscard]] std::optional<Vec3> supportBelow(Vec3 start,double drop,Stature const& stature={}) const;
    Terrain terrain_;
    std::unique_ptr<Scene> scene_;
    std::vector<Box> boxes_;
    std::shared_ptr<CaveLayers const> caves_;
    std::shared_ptr<Hydrology const> water_;
    [[nodiscard]] double floorAt(Vec3 feet,Stature const& stature={}) const;
};

} // namespace everward
