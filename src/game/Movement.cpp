#include "game/Movement.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
constexpr double epsilon = 1e-7;
constexpr double gravity = 9.81;
constexpr double maxGrade = 1.0;
constexpr double radius = 0.35, height = 1.8;

void project(Vec3& v, std::vector<Vec3> const& normals) {
    for (auto n : normals) {
        double inward = std::min(0.0, v.x * n.x + v.y * n.y + v.z * n.z);
        v.x -= inward * n.x;
        v.y -= inward * n.y;
        v.z -= inward * n.z;
    }
}
} // namespace

PhysicalMap::PhysicalMap(std::filesystem::path const& terrain,
                         std::filesystem::path const& scene, std::vector<Box> boxes)
    : terrain_(terrain), scene_(scene.empty() ? nullptr : std::make_unique<Scene>(scene)),
      boxes_(std::move(boxes)) {}

std::string PhysicalMap::identity() const {
    return terrain_.id() + "/" + (scene_ ? scene_->id() : "none");
}

SweepResult PhysicalMap::trace(Vec3 p, Vec3 delta) const {
    std::vector<Triangle> faces;
    if (scene_) {
        // A collision can redirect the remaining motion in any direction.
        double reach = std::hypot(delta.x, delta.y, delta.z) + epsilon;
        double side = radius + reach;
        faces = scene_->nearby({p.x - side, p.y - side, p.z - reach},
                               {p.x + side, p.y + side, p.z + height + reach});
    }
    return sweep(p, delta, faces, boxes_, radius, height);
}

// Chest-height sight line, with a narrow swept probe for static collision.
bool PhysicalMap::clear(Vec3 a, Vec3 b) const {
    a.z += 1;
    b.z += 1;
    Vec3 d{b.x-a.x,b.y-a.y,b.z-a.z};
    auto distance = std::hypot(d.x,d.y,d.z);
    if (!(distance <= World::regionSize)) return false;
    int samples = static_cast<int>(std::ceil(distance * 4));
    for (int i = 1; i < samples; ++i) {
        auto f = static_cast<double>(i) / samples;
        if (terrain_.height(a.x+f*d.x,a.y+f*d.y) > a.z+f*d.z) return false;
    }
    std::vector<Triangle> faces;
    constexpr double pad = 0.01;
    if (scene_)
        faces = scene_->nearby({std::min(a.x,b.x)-pad,std::min(a.y,b.y)-pad,std::min(a.z,b.z)-pad},
                               {std::max(a.x,b.x)+pad,std::max(a.y,b.y)+pad,std::max(a.z,b.z)+pad});
    try {
        return sweep(a,d,faces,boxes_,pad,pad).normals.empty();
    } catch (std::invalid_argument const&) {
        return false;
    }
}

Kinematics PhysicalMap::place(Vec3 p) const {
    if (!std::isfinite(p.z))
        throw std::invalid_argument("Expected a finite altitude");
    double floor = terrain_.height(p.x, p.y);
    p.z = std::max(p.z, floor);
    auto probe = trace(p, {0, 0, -epsilon});
    return {p, {}, probe.grounded || p.z <= floor + epsilon};
}

Kinematics PhysicalMap::advance(Kinematics state) const {
    auto& [p, v, grounded, blocked, ceiling] = state;
    blocked = ceiling = false;
    constexpr double tick = 1.0 / World::ticksPerSecond;
    double cells = std::hypot(v.x, v.y) * tick / terrain_.spacing();
    if (!std::isfinite(cells) || cells > 1024 || !std::isfinite(v.z) || std::abs(v.z) * tick > 1024)
        throw std::invalid_argument("Displacement exceeds physics sampling budget");
    // Sample at least four times per horizontal grid spacing. Limit vertical
    // sweeps too so a fast fall never requests a world-sized mesh query.
    int count = static_cast<int>(std::ceil(std::max({1.0, cells * 4, std::abs(v.z) * tick})));
    double dt = tick / count;
    for (int i = 0; i < count; ++i) {
        v.z -= gravity * dt;
        Vec3 goal{p.x + v.x * dt, p.y + v.y * dt, p.z + v.z * dt};
        Vec3 bounded = terrain_.clampXY(goal);
        if (bounded.x != goal.x) { v.x = 0; blocked = true; }
        if (bounded.y != goal.y) { v.y = 0; blocked = true; }
        Vec3 delta{bounded.x - p.x, bounded.y - p.y, v.z * dt};
        double rise = terrain_.height(bounded.x, bounded.y) - p.z;
        if (rise > std::max(delta.z, maxGrade * std::hypot(delta.x, delta.y)) + epsilon) {
            delta.x = delta.y = v.x = v.y = 0;
            blocked = true;
        }

        bool vertical = v.x == 0 && v.y == 0;
        auto contact = trace(p, delta);
        auto q = contact.position;
        project(v, contact.normals);
        blocked |= contact.blocked;
        ceiling |= contact.ceiling;
        if (!terrain_.contains(q.x, q.y))
            return {p, {}, grounded, true, ceiling};
        double floor = terrain_.height(q.x, q.y);
        double stride = std::hypot(q.x - p.x, q.y - p.y);
        bool follow = grounded && v.z <= 0 && std::abs(p.z - floor) <= maxGrade * stride + epsilon;
        bool support = contact.grounded;
        if (q.z <= floor || (follow && !support)) {
            // Sweep the floor correction as well. Never push through a low
            // ceiling, and stop a downhill snap on top of a platform.
            auto correction = trace(q, {0, 0, floor - q.z});
            auto adjusted = correction.position;
            if (std::hypot(adjusted.x - q.x, adjusted.y - q.y) > epsilon || adjusted.z < floor - epsilon)
                return {p, {}, grounded, true, ceiling || correction.ceiling};
            q.z = std::max(adjusted.z, floor);
            v.z = 0;
            support = true;
        }
        if (support && q.z > floor + epsilon)
            support = trace(q, {0, 0, -epsilon}).grounded;
        // A vertical landing on walkable sloped geometry must not turn
        // gravity into persistent sideways input on subsequent ticks.
        if (vertical && support) v = {};
        p = q;
        grounded = support;
    }
    return state;
}
} // namespace everward
