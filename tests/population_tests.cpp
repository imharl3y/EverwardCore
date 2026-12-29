#include "game/Population.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void check(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Population test failed at line " + std::to_string(loc.line()));
}

void rejects(auto test, std::source_location loc = std::source_location::current()) {
    try { test(); }
    catch (std::runtime_error const&) { return; }
    catch (std::invalid_argument const&) { return; }
    check(false,loc);
}

struct Fixture {
    fs::path dir = fs::temp_directory_path() /
        ("ew-pop-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path file = dir / "population.sqlite";
    Fixture() { check(fs::create_directory(dir)); }
    ~Fixture() { std::error_code ec; fs::remove_all(dir,ec); }

    void write(char const* sql) const {
        auto name = file.u8string();
        sqlite3* raw{};
        int rc = sqlite3_open(reinterpret_cast<char const*>(name.c_str()),&raw);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        check(rc == SQLITE_OK);
        if (sqlite3_exec(raw,sql,nullptr,nullptr,nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(raw));
    }
};

void synthetic() {
    Fixture f;
    rejects([&]{ Population p(f.dir); });
    check(!fs::exists(f.file));
    f.write(R"(
        CREATE TABLE metadata(format,id);
        INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000001');
        CREATE TABLE spawns(id INTEGER PRIMARY KEY,base,level,x,y,z,hostile,prey,civilian,yaw,walk,run,
            sight,cone,combatSight,combatCone,leash,ambientLeash,respawnTicks,windupTicks,alertTicks,pathMode,behavior);
        INSERT INTO spawns VALUES
            (1,'Wolf',3,-3,4,2,1,0,0,-1,2,5,10,1,12,2,40,20,300,7,4,1,'patrol'),
            (2,'Stag',1,0,-5,0,0,1,0,1,1,7,8,2,9,3,30,10,0,0,0,-1,'wander'),
            (3,'Trader',0,1,0,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,-1,'stand'),
            (4,'Guard',4,1,1,60,1,0,0,0,1,2,3,1,4,1,30,10,0,0,0,-1,'stand'),
            (5,'Wolf',3,4,4,0,1,0,0,0,1,2,3,1,4,1,30,10,0,0,0,-1,'stand');
        CREATE VIRTUAL TABLE bounds USING rtree(id,x0,x1,y0,y1);
        INSERT INTO bounds SELECT id,x,x,y,y FROM spawns;
        CREATE TABLE waypoints(spawn,seq,x,y,z);
        INSERT INTO waypoints VALUES(1,1,-5,8,2),(1,0,-3,6,2);
        CREATE TABLE vision(gap,delta);
        INSERT INTO vision VALUES(-4,-3.5),(3,2);
    )");
    auto before = fs::last_write_time(f.file);
    {
        Population p(f.dir);
        check(p.identity() == "00000000-0000-0000-0000-000000000001");
        check(p.visionAdjustment(-4) == -3.5 && p.visionAdjustment(3) == 2 && p.visionAdjustment(1) == 0);
        auto rows = p.nearby({},5);
        check(rows.size() == 3 && rows[0].civilian && rows[0].key == 3);
        check(rows[1].key == 1 && rows[1].hostile && rows[2].key == 2 && rows[2].prey);
        auto wolf = p.get(1);
        check(wolf.key == 1 && wolf.base == "Wolf" && wolf.level == 3 && wolf.yaw == -1);
        check(wolf.patrol == std::vector<Vec3>{{-3,6,2},{-5,8,2}} && wolf.pathMode == 1);
        check(wolf.respawnTicks == 300 && wolf.alertTicks == 4 && wolf.windupTicks == 7);
        check(wolf.sight == 10 && wolf.cone == 1 && wolf.combatSight == 12 && wolf.combatCone == 2);
        check(p.nearby({100,100,0},5).empty());
        check(p.nearby({1,1,60},0.5).at(0).key == 4);
        rejects([&]{ p.get(0); });
        rejects([&]{ p.nearby({},513); });
        rejects([&]{ p.nearby({},0); });
        rejects([&]{ p.nearby({0,0,std::numeric_limits<double>::quiet_NaN()},1); });
        check(p.get(2).patrol.empty());
    }
    check(fs::last_write_time(f.file) == before);
    f.write("DELETE FROM waypoints WHERE seq=0; UPDATE spawns SET hostile=1 WHERE id=3;");
    rejects([&]{ Population(f.dir).get(1); });
    rejects([&]{ Population(f.dir).get(3); });
    f.write("UPDATE metadata SET id='invalid';");
    rejects([&]{ Population p(f.dir); });
}
} // namespace

int main(int argc, char** argv) try {
    synthetic();
    if (argc == 2) {
        Population catalog(argv[1]);
        auto first = catalog.get(1);
        check(!catalog.nearby(first.home,10).empty());
        std::cout << "Loaded local population " << catalog.identity() << '\n';
    }
    return 0;
} catch (std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
