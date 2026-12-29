#include "game/Collision.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {
using namespace everward;

void check(bool ok, std::source_location line = std::source_location::current()) {
    if (!ok)
        throw std::runtime_error("Collision test failed at line " + std::to_string(line.line()));
}

template<class Action>
void rejects(Action action, std::source_location line = std::source_location::current()) {
    try {
        action();
    } catch (std::invalid_argument const&) {
        return;
    }
    check(false, line);
}

bool near(Vec3 a, Vec3 b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) < 1e-8;
}

void boxes() {
    std::array wall{Box{{2, -10, -1}, {2.00000001, 10, 2}}};
    auto hit = sweep({}, {10000, 3, 0}, {}, wall);
    check(hit.blocked && !hit.grounded && !hit.ceiling);
    check(near(hit.position, {1.65, 3, 0}) && hit.normals.size() == 1);
    check(near(sweep(hit.position, {-1, 0, 0}, {}, wall).position, {0.65, 3, 0}));
    check(sweep(hit.position, {0, 1, 0}, {}, wall).normals.empty());
    check(sweep({1.65, 0, 0}, {1, 0, 0}, {}, wall).blocked);
    check(sweep({}, {1.65, 0, 0}, {}, wall).blocked);
    check(near(sweep({5, 0, 0}, {-5, 0, 0}, {}, wall).position, {2.35000001, 0, 0}));

    std::array corner{Box{{2, 2, -1}, {3, 3, 2}}};
    hit = sweep({}, {4, 4, 0}, {}, corner);
    check(near(hit.position, {1.65, 1.65, 0}) && hit.normals.size() == 2);
    // A pure edge graze does not block either axis.
    check(sweep({0, 3.3, 0}, {3.3, -3.3, 0}, {}, corner).normals.empty());
    std::array floor{Box{{-5, -5, -2}, {5, 5, 0}}};
    check(sweep({}, {0, 0, -1e-7}, {}, floor).grounded);
    check(sweep({}, {}, {}, floor).normals.empty());
    rejects([&] { (void)sweep({0, 0, -0.01}, {}, {}, floor); });
    rejects([&] { (void)sweep({2, 0, 1}, {20, 0, 0}, {}, wall); });
}

void triangles() {
    std::array floor{Triangle{{-4, -4, 0}, {4, 4, 0}, {4, -4, 0}},
                     Triangle{{-4, -4, 0}, {4, 4, 0}, {-4, 4, 0}}};
    auto hit = sweep({0, 0, 10}, {0, 0, -1000}, floor);
    check(hit.grounded && !hit.blocked && !hit.ceiling && near(hit.position, {}));
    check(hit.normals.size() == 1 && near(hit.normals.front(), {0, 0, 1}));
    check(sweep({}, {4, 0, 0}, floor).normals.empty());
    hit = sweep({0, 0, -3}, {0, 0, 5}, floor);
    check(hit.ceiling && !hit.grounded && near(hit.position, {0, 0, -1.8}));
    rejects([&] { (void)sweep({0, 0, -0.1}, {}, floor); });
    rejects([&] { (void)sweep({0, 0, -0.1}, {0, 0, 1}, floor); });
    std::array degenerate{Triangle{{1, 0, 0}, {1, 0, 1}, {1, 0, 2}}};
    check(near(sweep({}, {2, 0, 0}, degenerate).position, {2, 0, 0}));
    // AABB overlap alone is insufficient for a triangular platform.
    check(sweep({-3, 3, 1}, {0, 0, -2}, std::span{floor}.first(1)).normals.empty());

    std::array wall{Triangle{{2, -8, -3}, {2, 8, -3}, {2, 0, 8}}};
    hit = sweep({}, {10000, 2, 0}, wall);
    check(hit.blocked && near(hit.position, {1.65, 2, 0}));
    check(sweep(hit.position, {-4, 0, 0}, wall).normals.empty());
    std::array ramp{Triangle{{-5, -10, -5}, {5, -10, 5}, {0, 10, 0}}};
    hit = sweep({0, 0, 0.35}, {1, 0, 0}, ramp);
    check(hit.grounded && near(hit.position, {0.5, 0, 0.85}));
    check(sweep(hit.position, {1, 0, 1}, ramp).normals.empty());
    hit = sweep({0, 0, 3}, {0, 0, -2.65}, ramp);
    check(hit.grounded && near(hit.position, {0, 0, 0.35}));
}

void mixed() {
    std::array solids{Box{{-1, -1, -2}, {8, 8, 0}}, Box{{-1, 4, -2}, {8, 5, 8}}};
    std::array wall{Triangle{{2, -10, -5}, {2, 10, -5}, {2, 0, 10}}};
    auto hit = sweep({0, 0, 0.5}, {5, 5, -2}, wall, solids);
    check(near(hit.position, {1.65, 3.65, 0}));
    check(hit.normals.size() == 3 && hit.grounded && hit.blocked);
    auto probe = sweep(hit.position, {0.1, 0.1, -1e-7}, wall, solids);
    check(probe.normals.size() == 3 && near(hit.position, probe.position));
    std::array diagonal{Triangle{{-6, 8, -3}, {8, -6, -3}, {1, 1, 9}}};
    hit = sweep({}, {2, 0, 0}, diagonal);
    check(hit.blocked && near(hit.position, {1.65, -0.35, 0}));
    // Secondary motion leaves the original swept AABB and hits another wall.
    std::array barrier{Box{{-1, -1, -1}, {4, -0.55, 3}}};
    hit = sweep({}, {2, 0, 0}, diagonal, barrier);
    check(hit.blocked && near(hit.position, {1.5, -0.2, 0}));
}

void wallSeam() {
    // Two triangles must behave like one wall, including on the shared edge.
    // Repeat at a map offset to exercise precision away from the origin.
    for (double x : {0.0, 16'372.39}) {
        Vec3 a{x, -8, -3}, b{x, 8, -3}, c{x, 8, 5}, d{x, -8, 5};
        std::array faces{Triangle{a, b, c}, Triangle{a, c, d}};
        std::array wall{Box{a, {x + 0.001, 8, 5}}};
        for (int i = -60; i <= 60; ++i) {
            Vec3 start{x - 1, i / 10.0, 0.1}, delta{1.3, -i / 20.0, 0};
            auto flat = sweep(start, delta, {}, wall);
            auto mesh = sweep(start, delta, faces);
            check(mesh.blocked && near(flat.position, mesh.position));
            check(sweep(mesh.position, {0, 1, 0}, faces).normals.empty());
        }
    }
}

void validation() {
    double nan = std::numeric_limits<double>::quiet_NaN();
    rejects([&] { (void)sweep({nan, 0, 0}, {}, {}); });
    rejects([&] { (void)sweep({}, {0, 0, nan}, {}); });
    rejects([&] { (void)sweep({}, {}, {}, {}, 0); });
    rejects([&] { (void)sweep({}, {}, {}, {}, 1, -2); });
    std::array invalid{Triangle{{0, nan, 0}, {}, {}}};
    rejects([&] { (void)sweep({}, {}, invalid); });
    std::array empty{Box{{0, 0, 0}, {1, 0, 1}}};
    rejects([&] { (void)sweep({}, {}, {}, empty); });
}
} // namespace

int main() {
    boxes();
    triangles();
    mixed();
    wallSeam();
    validation();
    std::cout << "Continuous collision checks passed\n";
}
