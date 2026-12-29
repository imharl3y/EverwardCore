#include "game/Interest.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace everward;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
void check(bool ok, char const* error) {
    if (!ok) throw std::runtime_error(error);
}
void reject(auto action) {
    try { action(); } catch (std::exception const&) { return; }
    throw std::runtime_error("Invalid physics action accepted");
}
bool close(double a, double b) { return std::abs(a - b) < 1e-7; }

struct Grid {
    fs::path root = fs::temp_directory_path() /
        ("ew-map-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path path = root / "test.terrain";
    Grid() {
        check(fs::create_directory(root), "Failed to create test directory");
        std::ofstream out(path, std::ios::binary);
        std::string header = R"({"version":1,"id":"00000000-0000-0000-0000-000000000001","size":16,"columns":1,"rows":1,"spacing":1,"scale":0.5,"offset_x":250,"offset_y":0,"ocean":0})";
        header.resize(4096, ' ');
        out << header;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                // Flat, then a 50% grade, then a cliff.
                out.put(static_cast<char>(x <= 7 ? 4 : x < 11 ? x - 3 : 20));
                out.put(0);
            }
        check(out.good(), "Failed to write terrain");
    }
    ~Grid() { std::error_code ec; fs::remove_all(root, ec); }
};

void movement(fs::path const& path) {
    auto map = std::make_shared<PhysicalMap>(path, fs::path{}, std::vector<Box>{
        {{253, 1, 0}, {254, 4, 7}}, {{251, 6, 4}, {253, 7, 5}}, {{251, 10, 2}, {254, 13, 3}}
    });
    World world(map);
    check(!map->clear({251,2,2},{256,2,2}), "Combat ray crossed a wall");
    check(map->clear({251,5,2},{256,5,2}), "Open combat ray rejected");
    check(!map->clear({257,5,2},{263,5,2}), "Combat ray crossed a hill");
    world.spawn({1, "Scout", 251, 2, -10});
    check(world.body(1).grounded && world.entity(1).z == 2, "Placement below terrain");
    reject([&] { world.move(1, 253, 2, 2); });
    reject([&] { world.spawn({2, "Outside", 249, 4, 20}); });
    check(world.size() == 1 && world.entity(1).x == 251, "Invalid placement changed world");

    world.walk(1, 180, 3);
    world.step();
    check(close(world.entity(1).x, 252.65) && world.entity(1).y > 2 && world.body(1).blocked,
          "Wall collision and slide");
    world.move(1, 252, 6, 2);
    world.walk(1, 0, 0, true);
    reject([&] { world.walk(1, 0, 0, true); });
    world.step();
    world.step();
    check(world.body(1).ceiling && close(world.entity(1).z, 2.2), "Ceiling contact");
    for (int i = 0; i < 12; ++i) world.step();
    check(world.body(1).grounded && close(world.entity(1).z, 2), "Landing");

    world.move(1, 252, 11, 9);
    for (int i = 0; i < 60; ++i) world.step();
    check(close(world.entity(1).z, 3) && world.body(1).grounded, "Landing on platform");
    world.walk(1, 4, 0);
    for (int i = 0; i < 18; ++i) world.step();
    check(!world.body(1).grounded, "Falling off platform");
    for (int i = 0; i < 12; ++i) world.step();
    check(close(world.entity(1).z, 3.0 - 9.81 * 78 / 900), "Incorrect free fall");
    world.step();
    world.step();
    check(close(world.entity(1).z, 2), "Landing beyond platform");

    world.move(1, 255, 9, 2);
    world.walk(1, 3, 0);
    for (int i = 0; i < 40; ++i) world.step();
    check(close(world.entity(1).z, 3) && world.body(1).grounded && world.inRegion({0, 0}).empty(),
          "Uphill across a region boundary");
    for (int i = 0; i < 30; ++i) world.step();
    check(world.entity(1).x <= 260.000001 && world.body(1).velocity.x == 0, "Cliff traversal");
    world.walk(1, -3, 0);
    for (int i = 0; i < 15; ++i) world.step();
    check(world.body(1).grounded && close(world.entity(1).z, 2.75), "Downhill contact");
    world.walk(1, -400, 0);
    world.step();
    check(close(world.entity(1).x, 250), "Terrain edge");

    world.spawn({2, "Other", 251, 1, 5});
    world.walk(1, 1, 0, true);
    auto before = world.snapshot();
    auto tick = world.tick();
    world.setVelocity(2, 1e100, 0, 0);
    reject([&] { world.advance(100ms); });
    check(world.tick() == tick && world.snapshot() == before, "Partial simulation committed");
    world.restore(tick, before);
    check(world.body(1).velocity == Vec3{} && !world.body(2).grounded, "Restored contacts");
    world.despawn(2);
    world.spawn({2, "New", 255, 5, 2});
    check(world.body(2).grounded, "Stale body on respawn");
    World paced(map);
    paced.restore(tick, world.snapshot());
    for (auto* w : {&world, &paced}) w->walk(2, 2, 0, true);
    for (int i = 0; i < 60; ++i) world.step();
    for (int i = 0; i < 20; ++i) paced.advance(100ms);
    check(world.snapshot() == paced.snapshot() && world.tick() == paced.tick(), "Catch-up diverged");
}

void visibility() {
    World world;
    world.spawn({1, "Eye", 255, 0, 0});
    world.spawn({2, "Near", 257, 0, 0});
    world.spawn({3, "Far", 257, 0, 10});
    Interest a(1, 2), b(2, 1);
    check(a.poll(world).entered.at(0).id == 2 && b.poll(world).entered.empty(), "Observer radius");
    check(a.poll(world).updated.empty(), "Unchanged entity streamed");
    world.move(2, 256, 0, 0);
    check(a.poll(world).updated.at(0).id == 2 && b.poll(world).entered.at(0).id == 1, "Move delta");
    world.move(1, 251, 0, 0);
    check(a.poll(world).left.at(0) == 2, "Range exit");
    world.move(1, 256, 0, 0);
    check(a.poll(world).entered.size() == 1, "Range reentry");
    world.despawn(2);
    check(a.poll(world).left.at(0) == 2, "Despawn delta");
    reject([&] { (void)b.poll(world); });
    reject([] { Interest bad(1, std::numeric_limits<double>::infinity()); });
}
} // namespace

int main() {
    try {
        Grid grid;
        movement(grid.path);
        visibility();
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
