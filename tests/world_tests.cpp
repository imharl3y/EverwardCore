#include "game/World.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using everward::Entity;
using everward::Region;
using everward::World;

void check(bool ok, std::source_location line = std::source_location::current()) {
    if (!ok)
        throw std::runtime_error("world test failed at line " + std::to_string(line.line()));
}

template<class Error = std::invalid_argument, class Action>
void rejects(Action action, std::source_location line = std::source_location::current()) {
    try {
        action();
    } catch (Error const&) {
        return;
    }
    check(false, line);
}

void lifecycle() {
    World world;
    check(world.tick() == 0 && world.size() == 0 && world.regionCount() == 0);
    check(World::regionAt(-0.01, -256) == Region{-1, -1});
    check(World::regionAt(-256.01, 256) == Region{-2, 1});
    Entity a{4, "Aster", -0.2, 255, 12};
    Entity b{2, "Sable", -5, 125, 42};
    world.spawn(a);
    world.spawn(b);
    check(world.regionCount() == 1);
    check(world.snapshot() == std::vector<Entity>{b, a});
    auto before = world.snapshot();
    rejects([&] { world.spawn({4, "Different", 800, 800, 0}); });
    check(world.snapshot() == before && world.regionCount() == 1);
    world.move(4, 512, -0.1, 1);
    check(world.regionCount() == 2);
    check(world.inRegion({-1, 0}) == std::vector<Entity>{b});
    check(world.inRegion({2, -1}).at(0).id == 4);
    world.despawn(4);
    check(world.regionCount() == 1 && world.inRegion({2, -1}).empty());
    world.despawn(2);
    check(world.regionCount() == 0 && world.snapshot().empty());
    check(before == std::vector<Entity>{b, a});
    rejects<std::out_of_range>([&] { world.despawn(2); });
    rejects<std::out_of_range>([&] { world.move(2, 0, 0, 0); });
    rejects<std::out_of_range>([&] { world.setVelocity(2, 0, 0, 0); });
}

void acrossRegions() {
    World world;
    Entity left{9, "Left", 253, -4, 0};
    Entity right{5, "Right", 259, 0, 4};
    world.spawn(left);
    world.spawn(right);
    world.spawn({3, "Above", 256, 0, 6});
    // Inclusive distance, sorted by ID even across both axes of a region corner.
    check(world.nearby(256, 0, 0, 5) == std::vector<Entity>{right, left});
    check(world.nearby(256, 0, 0, 4.99).empty());
    check(world.nearby(253, -4, 0, 0) == std::vector<Entity>{left});
    check(world.nearby(0, 0, 0, (std::numeric_limits<double>::max)()) == world.snapshot());
    rejects([&] { (void)world.nearby(0, 0, 0, -0.1); });

    world.setVelocity(9, 90, 120, 0);
    world.step();
    check(world.regionCount() == 1);
    check(world.nearby(256, 0, 0, 0).at(0).id == 9);
    world.setVelocity(9, 0, 0, 0);
    world.step();
    check(world.nearby(256, 0, 0, 0).at(0).id == 9);

    world.setVelocity(5, -120, 0, 30);
    world.move(5, 0, 0, 0);
    world.step();
    check(world.nearby(0, 0, 0, 0).at(0).id == 5);
    world.setVelocity(5, 44, 1, 1);
    world.despawn(5);
    world.spawn(right);
    world.step();
    check(world.nearby(259, 0, 4, 0) == std::vector<Entity>{right});
}

void clockAndMotion() {
    World world;
    check(world.untilNextStep() == 33'333'334ns);
    check(world.advance(33'333'333ns).steps == 0);
    check(world.untilNextStep() == 1ns);
    check(world.advance(1ns).steps == 1);
    check(world.untilNextStep() == 33'333'333ns);
    check(world.advance(66'666'666ns).steps == 2);
    check(world.tick() == 3);
    rejects([&] { world.advance(-1ns); });
    std::uint64_t seen = world.tick();
    auto gap = world.advance(1010ms,[&]{ check(world.tick() == ++seen); });
    check(seen == 8);
    check(gap.steps == 5 && gap.dropped == 25 && world.tick() == 8);
    check(world.untilNextStep() == 23'333'334ns);
    check(world.advance(0ns).steps == 0);
    auto pause = world.advance(std::chrono::nanoseconds::max());
    check(pause.steps == 5 && pause.dropped == 276'701'161'100ULL);

    World manual, paced;
    for (World* w : {&manual, &paced}) {
        w->spawn({100, "Runner", -128, 0, 10});
        w->setVelocity(100, 3.25, -8, 0.25);
    }
    for (int i = 0; i < 1800; ++i)
        manual.step();
    for (int i = 0; i < 600; ++i) {
        paced.advance(17ms);
        paced.advance(83ms);
    }
    check(paced.tick() == 1800 && manual.snapshot() == paced.snapshot());
    check(paced.snapshot().at(0) == Entity{100, "Runner", 67, -480, 25});
}

void spatialIndex() {
    World world;
    for (int id = 1; id <= 256; ++id) {
        world.spawn({id, "Test", 90.0 * (id % 16 - 8), 90.0 * (id / 16 - 8), 1.0 * id});
        world.setVelocity(id, 30.0 * (id % 7 - 3), 30.0 * (id % 11 - 5), 0);
    }
    for (int i = 0; i < 180; ++i) {
        if (i % 3 == 0)
            world.despawn(i + 1);
        world.step();
        double x = 8.0 * (i - 90), y = -x;
        auto expected = world.snapshot();
        std::erase_if(expected, [&](Entity const& e) {
            return std::hypot(e.x - x, e.y - y, e.z) > 300;
        });
        check(world.nearby(x, y, 0, 300) == expected);
    }
    for (auto const& entity : world.snapshot())
        world.despawn(entity.id);
    check(world.regionCount() == 0);
}

void recovery() {
    World world;
    world.spawn({2, "Runner", 0, 100, 0});
    world.setVelocity(2, -3, 5, 0);
    world.advance(42ms);
    auto snapshot = world.snapshot();
    auto phase = world.untilNextStep();
    rejects([&] { world.restore(100, {snapshot.front(), snapshot.front()}); });
    rejects([&] { world.restore(World::maxTick + 1, {}); });
    check(world.tick() == 1 && world.snapshot() == snapshot && world.untilNextStep() == phase);
    world.step();
    check(world.snapshot() != snapshot);
    world.restore(1, snapshot);
    check(world.tick() == 1 && world.untilNextStep() == 33'333'334ns);
    world.step();
    check(world.snapshot() == snapshot && world.tick() == 2 && world.regionCount() == 1);
    world.restore(World::maxTick - 1, {});
    rejects<std::overflow_error>([&] { world.advance(100ms); });
    check(world.tick() == World::maxTick - 1 && world.size() == 0);
    world.step();
    rejects<std::overflow_error>([&] { world.step(); });
    check(world.tick() == World::maxTick);
}

void invalidInput() {
    World world;
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    constexpr double inf = std::numeric_limits<double>::infinity();
    rejects([&] { world.spawn({0, "Zero"}); });
    rejects([&] { world.spawn({-5, "Negative"}); });
    for (auto name : {"", "  ", "Tab\t", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x80", "\x80"})
        rejects([&] { world.spawn({1, name}); });
    rejects([&] { world.spawn({1, std::string(256, 'a')}); });
    rejects([&] { world.spawn({1, std::string("x\0y", 3)}); });
    rejects([&] { world.spawn({1, "Far", 1e30, 1, 0}); });
    rejects([&] { world.spawn({1, "Bad", 1, nan, 0}); });
    rejects([&] { world.spawn({1, "Bad", 1, 0, inf}); });
    check(world.size() == 0 && world.regionCount() == 0);
    world.spawn({1, "A\xc3\xa9\xe6\xb5\xb7\xf0\x9f\x8c\x8a"});
    world.spawn({2, std::string(255, 'a')});
    auto before = world.snapshot();
    rejects([&] { world.move(1, 300, -80, nan); });
    rejects([&] { world.setVelocity(1, 0, 0, inf); });
    world.setVelocity(1, 10, 0, 0);
    world.setVelocity(2, 1e30, 0, 0);
    rejects([&] { world.advance(100ms); });
    check(world.snapshot() == before && world.regionCount() == 1 && world.tick() == 0);
}
} // namespace

int main() {
    try {
        lifecycle();
        acrossRegions();
        clockAndMotion();
        spatialIndex();
        recovery();
        invalidInput();
        std::cout << "World lifecycle, regions, clock, motion, recovery and validation passed\n";
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
