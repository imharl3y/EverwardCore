#pragma once

#include "game/Geometry.hpp"

#include <span>
#include <stdexcept>
#include <vector>

namespace everward {

struct SolidOverlap final : std::invalid_argument {
    SolidOverlap() : std::invalid_argument("Starting position penetrates a solid") {}
};

struct SweepResult {
    Vec3 position;
    bool grounded{}, ceiling{}, blocked{};
    std::vector<Vec3> normals;
};

// A support probe stops where the body touches the surface. Movement
// consumes the remaining displacement by sliding along that surface.
enum class SweepMode { slide, firstContact };
enum class BodyShape { box, capsule };

// How wide a body is, and how steep a contact may be and still carry it: the
// upward part of its normal. The default is a creature's, .707 for 45 degrees.
struct Stature {
    double radius{.35}, footing{.707};
    // A led player walks on the bed up to PhysicalMap::wadeDepth. Everything
    // else floats in less water than that.
    bool wades{};
    // In water of that depth over the feet this one swims as the client does:
    // nothing pulls it up or down.
    bool swims{};
    bool operator==(Stature const&) const = default;
};

// Feet denote the bottom of the body. Mesh queries can use an upright
// capsule or a box. Explicit box constraints retain square boundaries.
// Supply all geometry reachable by a slide of length |delta|.
// Initial penetration throws std::invalid_argument, even for a stationary test.
// Flags describe inward contacts during the sweep. Probe down for resting support.
[[nodiscard]] SweepResult sweep(Vec3 feet, Vec3 delta, std::span<Triangle const> faces,
                                std::span<Box const> boxes = {}, double radius = 0.35,
                                double height = 1.8, SweepMode mode = SweepMode::slide,
                                BodyShape shape = BodyShape::box,
                                double footing = Stature{}.footing);

} // namespace everward
