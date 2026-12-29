#include "game/Fishing.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;
namespace {
void check(bool ok) {
    if (!ok) throw std::runtime_error("Fishing invariant failed");
}
void reject(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid fishing action accepted");
}

struct Fixture {
    fs::path root = fs::temp_directory_path()/newUuid();
    fs::path path = root/"map.terrain";

    Fixture() {
        check(fs::create_directory(root));
        std::ofstream out(path,std::ios::binary);
        std::string header = R"({"version":1,"id":"00000000-0000-0000-0000-000000000001","size":16,"columns":1,"rows":1,"spacing":1,"scale":1,"offset_x":0,"offset_y":0,"ocean":1})";
        header.resize(4096,' ');
        out << header;
        for (int y=0; y<16; ++y) {
            for (int x=0; x<16; ++x) {
                out.put(x>=8 && y<=7 ? 0 : 2);
                out.put(0);
            }
        }
        check(out.good());
        std::ofstream(root/"equipment.json") << R"({"format":1,"items":{
            "7":{"durability":1000,"slots":[37],"binds":false,"artifact":false,"stack":1}}})";
        std::ofstream(root/"fishing-items.json") << R"({"version":1,"items":[
            {"index":8,"stack":2},{"index":9,"stack":10}]})";
        sql(R"(
            CREATE TABLE config(version,terrain,ocean,first,last);
            INSERT INTO config VALUES(1,'00000000-0000-0000-0000-000000000001',1,480,495);
            CREATE TABLE poles(definition,minimum,maximum,reel);
            INSERT INTO poles VALUES(7,5,10,240);
            CREATE TABLE skills(rank,bonus);
            INSERT INTO skills VALUES(0,0),(1,2);
            CREATE TABLE drops(salt,lo,hi,small,large,definition,xp);
            INSERT INTO drops VALUES(0,0,100000,0,100000,8,110),(1,0,50000,0,100000,9,120);
            CREATE TABLE vertices(surface,ordinal,x,y,z);
            INSERT INTO vertices VALUES(0,0,8,8,3),(0,1,11,8,4),(0,2,8,11,3),
                                       (1,0,8,11,3),(1,1,11,11,3),(1,2,11,14,3),(1,3,8,14,3);
        )");
    }
    void sql(char const* query) const {
        sqlite3* db = nullptr;
        auto name = (root/"fishing.sqlite").u8string();
        check(sqlite3_open(reinterpret_cast<char const*>(name.c_str()),&db)==SQLITE_OK);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> close(db,sqlite3_close);
        check(sqlite3_exec(db,query,nullptr,nullptr,nullptr)==SQLITE_OK);
    }
    ~Fixture() { std::error_code ec; fs::remove_all(root,ec); }
};

void synthetic() {
    Fixture f;
    World world(std::make_shared<PhysicalMap>(f.path));
    world.spawn({1,"Angler",3,7,2});
    Fishing rules(f.root,world);
    std::mt19937 rng(7);
    Character c;
    c.id=1;
    auto cast = [&](double x,double y){ return rules.plan(c,x,y,rng); };
    reject([&]{cast(9,9);});
    auto uuid = newUuid();
    c.inventory.worn[37] = Item{uuid,7,1,1000};
    reject([&]{cast(3,1);}); // dry
    reject([&]{cast(6,6);}); // too close
    reject([&]{cast(14,7);}); // too far
    reject([&]{cast(std::numeric_limits<double>::quiet_NaN(),7);});
    c.trades[tradeKey("Fishing")].rank=1;
    (void)cast(14,7);
    auto points = rules.nearby(c);
    check(!points.empty());
    for (auto p : points) (void)cast(p.x,p.y);

    auto catch1 = cast(9,9); // sloped stream
    check(catch1.ticks >= 720 && catch1.ticks <= 735 && catch1.tool==uuid &&
          catch1.definition==8 && catch1.xp==110);
    auto before = c;
    auto forged = catch1;
    forged.xp++;
    reject([&]{rules.finish(c,9,9,forged);});
    forged = catch1;
    forged.ticks = 719;
    reject([&]{rules.validate(c,9,9,forged);});
    reject([&]{rules.finish(c,9,7,catch1);}); // wrong water
    c.inventory.worn.at(37).instance = newUuid();
    reject([&]{rules.finish(c,9,9,catch1);});
    c.inventory.worn.at(37).instance = uuid;
    c.inventory.worn.at(37).durability = 0;
    reject([&]{rules.finish(c,9,9,catch1);});
    c.inventory.worn.at(37).durability = 1000;
    check(c==before);

    rules.finish(c,9,9,catch1);
    rules.finish(c,9,12,cast(9,12)); // flat lake
    check(c.inventory.bag.size()==1 && c.inventory.bag.at(0).count==2);
    bool empty = false, caught = false;
    for (int n=0;n<64 && !(empty && caught);++n) {
        auto ocean = cast(9,7);
        auto old = c;
        rules.finish(c,9,7,ocean);
        if (!ocean.definition) {
            check(!ocean.xp && old==c);
            empty = true;
        } else {
            check(ocean.definition==9 && ocean.xp==120);
            caught = true;
        }
    }
    check(empty && caught);

    world.move(1,0,0,2);
    reject([&]{rules.validate(c,9,9,catch1);});
    f.sql("UPDATE config SET terrain='different'");
    reject([&]{Fishing invalid(f.root,world);});
}
} // namespace

int main() {
    try {
        synthetic();
        std::cout << "Fishing tests passed\n";
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
