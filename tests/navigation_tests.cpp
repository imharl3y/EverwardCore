#include "game/Navigation.hpp"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void check(bool ok, char const* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Grid {
    fs::path root = fs::temp_directory_path() /
        ("ew-nav-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path path = root / "world.terrain";
    Grid() {
        check(fs::create_directory(root), "Cannot create temporary directory");
        std::ofstream out(path,std::ios::binary);
        std::string header = R"({"version":1,"id":"00000000-0000-0000-0000-000000000001","size":32,"columns":1,"rows":1,"spacing":1,"scale":0.5,"offset_x":0,"offset_y":0,"ocean":0})";
        header.resize(4096,' ');
        out << header;
        // Flat at 2 m until x=16, then a 50% incline and a tall cliff.
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x) {
                out.put(static_cast<char>(x <= 16 ? 4 : x <= 24 ? x-12 : 30));
                out.put(0);
            }
        check(out.good(), "Cannot write terrain");
    }
    ~Grid() { std::error_code ec; fs::remove_all(root,ec); }
};

double distance(Vec3 a, Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }

void follow(Navigation const& nav, Vec3 p, std::vector<Vec3> const& path) {
    for (auto waypoint : path) {
        for (int i = 0; i < 500 && distance(p,waypoint) > 1e-6; ++i) {
            auto q = nav.step(p,waypoint,0.13);
            check(q != p && distance(p,q) <= 0.130001, "Invalid stride");
            p = q;
        }
        check(distance(p,waypoint) < 1e-6,"Unreachable waypoint");
    }
}

void navigation(fs::path const& terrain) {
    PhysicalMap map(terrain,{},{
        {{6,2,0},{6.001,7,5}},   // thin wall
        {{5,10,2},{7,12,3}},     // platform
        {{2,20,0},{3,21,7}}      // too tall for a spawn
    });
    Navigation nav(&map);
    auto p = nav.stand({1,1,2.7});
    check(p && *p == Vec3{1,1,2},"Ground marker");
    check(distance(nav.stand({6,11,2}).value(),{6,11,3}) < 1e-6,"Embedded marker");
    check(distance(nav.stand({6,11,4}).value(),{6,11,3}) < 1e-6,"Raised support");
    check(!nav.stand({2.5,20.5,2}) && !nav.stand({4,1,4}) && !nav.stand({-1,0,0}),
          "Unsupported spawn accepted");
    Vec3 from{3,5,2}, to{10,5,2};
    check(nav.step(from,to,10) == from,"Tunneled through wall");
    auto detour = nav.route(from,to,0);
    check(detour.size() > 1 && detour.back() == to && detour == nav.route(from,to,0),
          "Missing or unstable detour");
    follow(nav,from,detour);
    check(nav.route(from,{3,6,2},1).empty(),"Moved while in reach");
    Vec3 near{5.5,5,2}, across{6.5,5,2};
    auto around = nav.route(near,across,1.2);
    check(!around.empty() && distance(around.back(),across) <= 1.2 && map.clear(around.back(),across),
          "Accepted range through cover");
    follow(nav,near,around);
    auto approach = nav.route(from,{3,15,2},2);
    check(approach.size() == 1 && std::abs(approach.back().y-13) < 1e-6, "Ignored stopping range");
    Vec3 slopeTarget{19,10,3.5};
    auto edge = nav.route({15,10,2},slopeTarget,2);
    check(edge.size() == 1 && distance(edge.back(),slopeTarget) <= 2 &&
          distance(edge.back(),slopeTarget) > 1.8, "Lost stopping gap at a change in grade");
    follow(nav,{15,10,2},edge);
    auto uphill = nav.route({16,10,2},{24,10,6},0);
    check(uphill.size() == 1 && distance(uphill.back(),{24,10,6}) < 1e-6,"Slope unreachable");
    follow(nav,{16,10,2},uphill);
    follow(nav,{24,10,6},{{16,10,2}});
    check(nav.route({24,10,6},{26,10,15},0).empty(),"Climbed cliff");
    check(nav.route({26,10,15},{24,10,6},0).empty(),"Walked off cliff");
    // A short final lip with a grade above one starts at x=24. A single
    // stride from x=23.82 to the goal would average it with the gentle slope.
    auto lip = nav.route({23.82,10,5.91},{24.0021,10,6.0189},0);
    check(lip.size() != 1,"Short steep lip hidden by average grade");
    check(nav.route(from,{40,2,2},0).empty(),"Walked beyond terrain");
    check(nav.route({3,5,8},to,0).empty(),"Planned from midair");
    check(nav.step({6,11,3},{9,11,2},4) == Vec3{6,11,3},"Walked off raised platform");
    check(nav.route(from,to,-1).empty() && nav.step(from,to,-1) == from,"Negative distances");
}

void linear() {
    Navigation nav(nullptr);
    Vec3 p{1,2,3}, q{4,6,3};
    auto path = nav.route(p,q,2.5);
    check(path.size() == 1 && path.front() == Vec3{2.5,4,3},"Linear stopping point");
    follow(nav,p,path);
    check(nav.route(q,q,0).empty() && nav.step(p,q,100) == q,"Overshoot");
    check(nav.stand(p) == p && nav.step(p,q,std::numeric_limits<double>::infinity()) == p,
          "Invalid linear navigation");
}
} // namespace

int main() try {
    Grid grid;
    navigation(grid.path);
    linear();
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
