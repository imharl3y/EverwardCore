#include "game/Collision.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace everward {
namespace {

constexpr std::array<Vec3, 3> basis{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
constexpr double infinity = std::numeric_limits<double>::infinity();

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double magnitude(Vec3 p) {
    return std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
}

void validate(Vec3 p) {
    // Keep even the cross products and their squared lengths representable.
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || magnitude(p) > 1e70)
        throw std::invalid_argument("Invalid collision coordinate");
}

struct Body {
    Vec3 center, half, delta;
    double speed, tolerance;
    Vec3 low, high;
};

// Clip the time interval over which the moving body overlaps every separating
// axis. Express each obstacle relative to the body center to retain precision.
struct Window {
    Body const& body;
    double enter = -infinity, leave = infinity;
    std::array<Vec3, 3> normals{};
    unsigned count = 0;

    bool clip(Vec3 axis, double low, double high, bool box = false) {
        auto const& half = body.half;
        double extent = std::abs(axis.x) * half.x + std::abs(axis.y) * half.y + std::abs(axis.z) * half.z;
        low -= extent;
        high += extent;
        double rate = dot(axis, body.delta);
        if (std::abs(rate) <= std::max(1e-13, body.speed * 1e-14))
            return low < -body.tolerance && high > body.tolerance; // Parallel grazing is free.
        if (rate < 0) {
            rate = -rate;
            axis = scale(axis, -1);
            std::swap(low, high);
            low = -low;
            high = -high;
        }
        if (high <= body.tolerance)
            return false; // Leaving contact.
        double first = std::abs(low) <= body.tolerance ? 0 : low / rate;
        if (first > 1 && low - rate <= body.tolerance)
            first = 1;
        // Prefer the triangle normal at a face/edge tie. A solid box can
        // block two or three independent axes at the same corner.
        bool tied = count && std::abs(first - enter) * body.speed <= body.tolerance;
        if (first > enter && !tied)
            count = 0;
        if (!count || (box && tied))
            normals[count++] = scale(axis, -1);
        enter = std::max(enter, first);
        leave = std::min(leave, high / rate);
        return enter <= 1 && enter < leave;
    }
};

bool intersects(Window& w, Box const& box) {
    Vec3 a = sub(box.min, w.body.center), b = sub(box.max, w.body.center);
    return w.clip(basis[0], a.x, b.x, true) && w.clip(basis[1], a.y, b.y, true)
           && w.clip(basis[2], a.z, b.z, true);
}

bool intersects(Window& w, Triangle const& face) {
    // Scene queries include room for secondary slides. Cull that excess on
    // every pass before building the triangle's separating axes.
    auto lo = w.body.low, hi = w.body.high;
    auto outside = [](double x, double y, double z, double lower, double upper) {
        return (x < lower && y < lower && z < lower) || (x > upper && y > upper && z > upper);
    };
    if (outside(face.a.x, face.b.x, face.c.x, lo.x, hi.x) ||
        outside(face.a.y, face.b.y, face.c.y, lo.y, hi.y) ||
        outside(face.a.z, face.b.z, face.c.z, lo.z, hi.z))
        return false;
    Vec3 a = sub(face.a, w.body.center), b = sub(face.b, w.body.center), c = sub(face.c, w.body.center);
    Vec3 ab = sub(face.b, face.a), ac = sub(face.c, face.a), bc = sub(face.c, face.b);
    Vec3 normal = cross(ab, ac);
    if (magnitude(normal) == 0)
        return false;
    auto test = [&](Vec3 axis) {
        auto length = std::hypot(axis.x, axis.y, axis.z);
        if (!length)
            return true;
        Vec3 n{axis.x / length, axis.y / length, axis.z / length};
        auto [lo, hi] = std::minmax({dot(n, a), dot(n, b), dot(n, c)});
        return w.clip(n, lo, hi);
    };
    // One triangle normal, three body normals and nine edge cross products.
    if (!test(normal))
        return false;
    for (auto axis : basis)
        if (!test(axis) || !test(cross(ab, axis)) || !test(cross(ac, axis)) || !test(cross(bc, axis)))
            return false;
    return true;
}

void registerContact(SweepResult& out, Vec3 n) {
    if (std::ranges::any_of(out.normals, [&](Vec3 other) { return dot(n, other) > 1 - 1e-12; }))
        return;
    out.normals.push_back(n);
    if (n.z >= 0.707)
        out.grounded = true;
    else if (n.z <= -0.707)
        out.ceiling = true;
    else
        out.blocked = true;
}

} // namespace

SweepResult sweep(Vec3 feet, Vec3 delta, std::span<Triangle const> faces,
                  std::span<Box const> boxes, double radius, double height) {
    validate(feet);
    validate(delta);
    validate({radius, radius, height});
    double scaleMax = std::max({magnitude(feet), magnitude(delta), radius, height});
    double tolerance = std::max(1e-9, 8 * std::numeric_limits<double>::epsilon() * scaleMax);
    if (radius <= tolerance || height <= 2 * tolerance)
        throw std::invalid_argument("Body size must be positive and resolvable at this scale");
    for (auto const& box : boxes) {
        validate(box.min);
        validate(box.max);
        if (box.min.x >= box.max.x || box.min.y >= box.max.y || box.min.z >= box.max.z)
            throw std::invalid_argument("Expected positive box extents");
    }
    for (auto const& face : faces) {
        validate(face.a);
        validate(face.b);
        validate(face.c);
    }

    SweepResult out{feet, false, false, false, {}};
    std::vector<Vec3> hits;
    // Re-sweep the projected displacement after each impact. Deep wedges can
    // alternate between planes, so stop at the last checked point after eight.
    for (int pass = 0; pass < 8; ++pass) {
        Vec3 p = out.position, q = add(p, delta);
        Body body{add(out.position, {0, 0, height / 2}), {radius, radius, height / 2},
                  delta, std::hypot(delta.x, delta.y, delta.z), tolerance,
                  {std::min(p.x, q.x) - radius - tolerance, std::min(p.y, q.y) - radius - tolerance,
                   std::min(p.z, q.z) - tolerance},
                  {std::max(p.x, q.x) + radius + tolerance, std::max(p.y, q.y) + radius + tolerance,
                   std::max(p.z, q.z) + height + tolerance}};
        hits.clear();
        double first = infinity;
        auto consider = [&](auto const& obstacle) {
            Window w{body};
            if (!intersects(w, obstacle))
                return;
            if (w.enter < 0)
                throw std::invalid_argument("Starting position penetrates a solid");
            if ((w.leave - w.enter) * body.speed <= tolerance)
                return;
            if ((first - w.enter) * body.speed > tolerance)
                hits.clear();
            first = std::min(first, w.enter);
            if ((w.enter - first) * body.speed <= tolerance)
                for (unsigned i = 0; i < w.count; ++i)
                    hits.push_back(w.normals[i]);
        };
        for (auto const& box : boxes)
            consider(box);
        for (auto const& face : faces)
            consider(face);
        if (hits.empty()) {
            out.position = add(out.position, delta);
            break;
        }
        out.position = add(out.position, scale(delta, first));
        delta = scale(delta, 1 - first);
        std::ranges::sort(hits, [](Vec3 a, Vec3 b) {
            return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
        });
        for (auto n : hits) {
            registerContact(out, n);
            double inward = dot(delta, n);
            if (inward < 0)
                delta = sub(delta, scale(n, inward));
        }
        if (magnitude(delta) <= tolerance)
            break;
    }
    return out;
}

} // namespace everward
