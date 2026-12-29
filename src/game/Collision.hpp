#pragma once

#include "game/Geometry.hpp"

#include <span>
#include <vector>

namespace everward {

struct SweepResult {
    Vec3 position;
    bool grounded{}, ceiling{}, blocked{};
    std::vector<Vec3> normals;
};

// Feet are the center of the bottom face. As in the Python controller, the body
// is an upright box with half-width radius on both X and Y, including against
// triangles. Supply all geometry reachable by a slide of length |delta|.
// Initial penetration throws std::invalid_argument, even for a stationary test.
// Flags describe inward contacts during the sweep. Probe down for resting support.
[[nodiscard]] SweepResult sweep(Vec3 feet, Vec3 delta, std::span<Triangle const> faces,
                                std::span<Box const> boxes = {}, double radius = 0.35,
                                double height = 1.8);

} // namespace everward
