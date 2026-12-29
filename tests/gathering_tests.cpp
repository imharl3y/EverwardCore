#include "game/Gathering.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("Gathering test failed");
}
void rejects(auto action) {
    try { action(); }
    catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Expected rejection");
}
struct Fixture {
    fs::path path = fs::temp_directory_path()/newUuid();
    void execute(char const* sql) const {
        auto file = (path/"gathering.sqlite").u8string();
        sqlite3* raw{};
        int ok = sqlite3_open(reinterpret_cast<char const*>(file.c_str()),&raw);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        require(ok == SQLITE_OK && sqlite3_exec(raw,sql,nullptr,nullptr,nullptr) == SQLITE_OK);
    }
    Fixture() {
        require(fs::create_directory(path));
        std::ofstream(path/"equipment.json") << R"({"format":1,"items":{
          "7":{"slots":[33],"durability":5,"stack":1,"binds":false,"artifact":false},
          "8":{"slots":[35],"durability":5,"stack":1,"binds":false,"artifact":false}}})";
        std::ofstream(path/"gathering-items.json") << R"({"version":1,"items":[{"index":9,"stack":10}]})";
        execute(R"(
          CREATE TABLE metadata(format,id);
          INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000001');
          CREATE TABLE rules(id INTEGER PRIMARY KEY,name,skill,required,seconds,slot,xp,event,root,low,high);
          INSERT INTO rules VALUES(1,'Bush',123,0,1,0,5,'',1,10,10),
            (2,'Tree',123,1,4,33,17,'Cut',1,20,20),(3,'Hide',123,0,1,35,3,'',2,0,0);
          CREATE TABLE tools(definition INTEGER PRIMARY KEY,slot,speed,wear);
          INSERT INTO tools VALUES(7,33,1.5,1),(8,35,1,0);
          CREATE TABLE efficiency(skill,rank,speed);
          INSERT INTO efficiency VALUES(123,0,0.0),(123,1,0.5);
          CREATE TABLE rolls(id INTEGER PRIMARY KEY,choose,level,maximum);
          INSERT INTO rolls VALUES(1,0,0,1),(2,1,1,0);
          CREATE TABLE entries(parent,threshold,target,low,high);
          INSERT INTO entries VALUES(1,0,9,1,1),(2,0,-1,1,1),(2,5,-1,3,3);
          CREATE TABLE nodes(id INTEGER PRIMARY KEY,rule,x,y,z);
          INSERT INTO nodes VALUES(1,1,0.5,0,0),(2,2,-1,0,0),(3,1,4,0,0),
              (4,1,0,0,50),(1099511627777,1,0,0,NULL);
          CREATE TABLE skins(spawn INTEGER PRIMARY KEY,rule);
          INSERT INTO skins VALUES(11,3);
        )");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(path,ec);
    }
};

void exercise(Fixture const& f, World& w, Battle& b) {
    std::mt19937 rng(9);
    Character c;
    c.id = 1;
    w.spawn({1,"Test",0,0,0});
    Gathering g(f.path,w,b);
    auto sites = g.nearby({},3);
    require(sites.size() == 2 && sites.front().name == "Bush" && sites.back().id == 2);
    rejects([&]{ (void)g.get(1099511627777); });
    rejects([&]{ (void)g.plan(c,3); });
    require(g.plan(c,1).ticks == 30);
    auto first = g.finish(c,1,"",rng);
    require(first.skill == 123 && first.regrowTick == 300 && c.inventory.bag.at(0).count == 1);

    rejects([&]{ (void)g.plan(c,2); });
    c.trades[123].rank = 1;
    rejects([&]{ (void)g.plan(c,2); });
    Item& axe = c.inventory.worn[33];
    axe = {newUuid(),7,1,0};
    rejects([&]{ (void)g.plan(c,2); });
    axe.durability = 1;
    auto job = g.plan(c,2);
    require(job.ticks == 60 && job.tool == axe.instance);
    rejects([&]{ (void)g.finish(c,2,newUuid(),rng); });
    w.move(1,4,0,0);
    rejects([&]{ (void)g.finish(c,2,job.tool,rng); });
    w.move(1,0,0,0);
    auto full = c;
    for (int i=0; i<501; ++i) full.inventory.bag[i] = {newUuid(),9,10};
    auto before = full;
    rejects([&]{ (void)g.finish(full,2,job.tool,rng); });
    require(before == full);
    auto second = g.finish(c,2,job.tool,rng);
    require(second.event == "Cut" && second.xp == 17 && second.regrowTick == 600);
    require(c.inventory.worn.at(33).durability == 0 && c.inventory.bag.at(0).count == 2);

    constexpr auto victim = spawnBase+11, skin = (std::int64_t{1}<<41)+11;
    w.spawn({victim,"Beast",1,0,0});
    b.enemies[victim] = {"Beast",5,1};
    b.population.active[victim] = {};
    rejects([&]{ (void)g.plan(c,skin); });
    b.enemies[victim] = {"Beast",5,0,0,0,90};
    b.population.active[victim].mode = Intent::dead;
    require(g.nearby({},3).size() == 3);
    c.inventory.worn[35] = {newUuid(),8,1,1};
    auto knife = g.plan(c,skin).tool;
    auto hide = g.finish(c,skin,knife,rng);
    require(hide.regrowTick == 90 && c.inventory.bag.at(0).count == 5);
    b.population.active.clear();
    rejects([&]{ (void)g.finish(c,skin,knife,rng); });
}
} // namespace

int main(int argc, char** argv) {
    Fixture f;
    World w;
    Battle b;
    exercise(f,w,b);
    f.execute("UPDATE entries SET target=-1 WHERE parent=1");
    rejects([&]{ Gathering broken(f.path,w,b); });
    if (argc == 3) {
        World live(std::make_shared<PhysicalMap>(argv[2]));
        Battle empty;
        Gathering g(argv[1],live,empty);
        auto sites = g.nearby({5691.8,9639.7,300.95},50);
        require(!sites.empty());
        for (auto& site : sites) require(g.get(site.id).name == site.name);
        std::cout << sites.size() << " nearby gathering sites\n";
    }
    std::cout << "Gathering tests passed\n";
}
