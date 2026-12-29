#include "game/Terrain.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <source_location>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using everward::Terrain;
using everward::Vec3;

void check(bool ok, std::source_location line = std::source_location::current()) {
    if (!ok)
        throw std::runtime_error("Terrain test failed at line " + std::to_string(line.line()));
}

template<class Error, class Action>
void rejects(Action action, std::source_location line = std::source_location::current()) {
    try {
        action();
    } catch (Error const&) {
        return;
    }
    check(false, line);
}

constexpr auto header = R"({"version":1,"id":"10000000-2222-AABB-4444-555555555555",
    "size":2,"columns":2,"rows":2,"spacing":0.5,"scale":0.25,
    "offset_x":-1,"offset_y":-0.5,"ocean":0})";

struct Fixture {
    fs::path folder = fs::temp_directory_path() / ("everward-terrain-" + std::to_string(std::random_device{}()));
    fs::path path = folder / "grid.terrain";

    Fixture() { check(fs::create_directory(folder)); }
    ~Fixture() {
        std::error_code ec;
        fs::remove(path, ec);
        fs::remove(folder, ec);
    }

    void write(std::string json = header) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        json.resize(4096, ' ');
        file << json;
        // Four tiles of a 4x4 grid, increasing across columns then rows.
        for (unsigned n : {0u, 1u, 4u, 5u, 2u, 3u, 6u, 7u,
                           8u, 9u, 12u, 13u, 10u, 11u, 14u, 65535u}) {
            file.put(static_cast<char>(n & 255));
            file.put(static_cast<char>(n >> 8));
        }
        file.close();
        check(file.good());
    }
};

void sample(Fixture const& f) {
    f.write();
    Terrain t(f.path);
    check(t.spacing() == 0.5 && t.id() == "10000000-2222-aabb-4444-555555555555");
    check(t.contains(-1, -0.5) && t.contains(0.5, 1));
    check(!t.contains(-1.1, 0) && !t.contains(0.5, 1.01));
    check(t.clampXY({-2, 3, 4}) == Vec3{-1, 1, 4});
    check(t.clampXY({10, -10, -2}) == Vec3{0.5, -0.5, -2});
    check(t.cachedTiles() == 0 && t.loads() == 0);
    check(t.height(-1, -0.5) == 0);
    check(t.height(-0.5, 0) == 1.25);
    check(t.cachedTiles() == 1 && t.loads() == 1);
    check(t.height(-0.25, 0) == 1.375);   // horizontal seam
    check(t.height(-0.5, 0.25) == 1.75);  // vertical seam
    check(t.height(-0.25, 0.25) == 1.875); // four-tile corner
    check(t.height(0.5, 1) == 65535 * 0.25);
    check(t.height(0.5, 0.25) == 2.25);
    check(t.height(-0.25, 1) == 3.375);
    check(t.loads() == 4 && t.cachedTiles() == 4);

    auto nan = std::numeric_limits<double>::quiet_NaN();
    check(!t.contains(nan, 0));
    rejects<std::out_of_range>([&] { (void)t.height(nan, 0); });
    rejects<std::out_of_range>([&] { (void)t.height(0, std::nextafter(1., 2.)); });
    rejects<std::invalid_argument>([&] { (void)t.clampXY({0, nan, 0}); });
    check(t.loads() == 4);
}

void eviction(Fixture const& f) {
    Terrain t(f.path, 2);
    check(t.height(-1, -0.5) == 0);
    check(t.height(0, -0.5) == 0.5);
    check(t.height(-1, -0.5) == 0); // first tile is now most recently used
    check(t.height(-1, 0.5) == 2);
    check(t.height(-1, -0.5) == 0);
    check(t.loads() == 3 && t.cachedTiles() == 2);
    check(t.height(0, -0.5) == 0.5);
    check(t.loads() == 4);
    Terrain one(f.path, 1);
    check(one.height(-0.25, 0.25) == 1.875);
    check(one.loads() == 4 && one.cachedTiles() == 1);
    rejects<std::invalid_argument>([&] { Terrain invalid(f.path, 0); });
}

void invalid(Fixture const& f) {
    auto bad = [&] { rejects<std::runtime_error>([&] { Terrain invalid(f.path); }); };
    for (auto change : std::array<std::pair<std::string, std::string>, 10>{{
        {"\"version\":1", "\"version\":2"}, {"\"size\":2", "\"size\":2.0"},
        {"\"rows\":2", "\"rows\":2147483647"}, {"\"columns\":2", "\"columns\":0"},
        {"\"offset_x\":-1", "\"offset_x\":false"}, {"\"ocean\":0", "\"ocean\":\"0\""},
        {"AABB", "AAXX"}, {"\"scale\":0.25", "\"scale\":1e500"},
        {"\"spacing\":0.5", "\"spacing\":0"}, {"\"version\":1", "\"version\":1,\"version\":1"}
    }}) {
        std::string edited = header;
        edited.replace(edited.find(change.first), change.first.size(), change.second);
        f.write(edited);
        bad();
    }
    f.write("{");
    bad();
    f.write();
    for (auto length : {4129, 4127, 2048}) {
        fs::resize_file(f.path, static_cast<std::uintmax_t>(length));
        bad();
    }
}
} // namespace

int main() {
    try {
        Fixture fixture;
        sample(fixture);
        eviction(fixture);
        invalid(fixture);
        std::cout << "Terrain tests passed\n";
        return 0;
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
