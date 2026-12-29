#pragma once

#include "game/Collision.hpp"
#include "game/Scene.hpp"
#include "game/Terrain.hpp"

#include <memory>

namespace everward {

struct Kinematics {
    Vec3 feet, velocity;
    bool grounded{}, blocked{}, ceiling{};
};

// Fixed-step controller for dry terrain and static geometry. Mutable caches
// belong to one world thread. Velocity and contact state are transient.
class PhysicalMap {
public:
    explicit PhysicalMap(std::filesystem::path const& terrain,
                         std::filesystem::path const& scene = {},
                         std::vector<Box> boxes = {});
    [[nodiscard]] Kinematics place(Vec3 feet) const;
    [[nodiscard]] bool clear(Vec3 from, Vec3 to) const;
    [[nodiscard]] Kinematics advance(Kinematics state) const;
    [[nodiscard]] Terrain const& terrain() const { return terrain_; }
    [[nodiscard]] Scene const* scene() const { return scene_.get(); }
    [[nodiscard]] std::string identity() const;
    static constexpr double jumpSpeed = 5.0;

private:
    [[nodiscard]] SweepResult trace(Vec3 p, Vec3 delta) const;
    Terrain terrain_;
    std::unique_ptr<Scene> scene_;
    std::vector<Box> boxes_;
};

} // namespace everward
