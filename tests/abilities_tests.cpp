#include "game/Abilities.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <iostream>
#include <stdexcept>

namespace {
using namespace everward;
namespace fs = std::filesystem;

void check(bool ok, char const* error) {
    if (!ok) throw std::runtime_error(error);
}

void rejects(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid attack or rule accepted");
}

struct Fixture {
    fs::path dir = fs::temp_directory_path() /
        ("ew-abilities-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() {
        check(fs::create_directory(dir), "Cannot reserve temporary directory");
    }
    void write(char const* sql) const {
        auto file = (dir / "ability-rules.sqlite").u8string();
        sqlite3* db = nullptr;
        int rc = sqlite3_open(reinterpret_cast<char const*>(file.c_str()), &db);
        if (rc == SQLITE_OK) rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        sqlite3_close(db);
        check(rc == SQLITE_OK, "Cannot create temporary rules");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void synthetic() {
    Fixture fixture;
    fixture.write(R"(
        CREATE TABLE casts(name TEXT, upgrades TEXT, cooldown INTEGER, mana INTEGER);
        CREATE TABLE strikes(name TEXT, upgrades TEXT, delay INTEGER, coefficient REAL,
                             element TEXT, reach REAL, speed REAL, threshold REAL, bonus REAL);
        INSERT INTO casts VALUES ('bolt','',90,5), ('bolt','A',85,5),
                                 ('bolt','A,B',85,3), ('bolt','A,B,C',0,0);
        INSERT INTO strikes VALUES
         ('bolt','',9,1.5,'Fire',3,0,0.5,2), ('bolt','',1,1.25,'Ice',12,50,0,1),
         ('bolt','A',1,1.25,'Ice',12,50,0,1), ('bolt','B,A',1,2,'Ice',12,50,0,1);
    )");
    Abilities abilities(fixture.dir);
    auto plan = abilities.plan("bolt", {"B"});
    check(abilities.size() == 1 && plan.reach == 12 && plan.mana == 5 && plan.cooldownTicks == 90 && !plan.shield,
          "Base plan or incomplete prerequisite");
    check(plan.hits.size() == 2 && plan.hits[0].delayTicks == 1 && plan.hits[0].element == "Ice",
          "Wrong hit order or damage element");
    auto const& early = plan.hits[0];
    auto const& late = plan.hits[1];
    check(early.travelTicks(0) == 0 && early.travelTicks(10) == 6 && early.travelTicks(10.1) == 7,
          "Projectile travel rounded down");
    check(late.reach == 3 && late.travelTicks(3) == 0 && late.scale(50,100) == 1 && late.scale(49,100) == 2,
          "Per-strike reach or strict low health threshold");
    check(abilities.plan("bolt", {"A", "A"}).cooldownTicks == 85, "Single upgrade");
    auto upgraded = abilities.plan("bolt", {"B", "other", "A"});
    check(upgraded.mana == 3 && upgraded.hits.at(0).coefficient == 2 && upgraded.hits.size() == 1,
          "Most specific upgrade must replace base strikes");
    rejects([&] { abilities.plan("unknown"); });
    rejects([&] { abilities.plan("bolt", {"C", "A", "B"}); });
    rejects([&] { early.travelTicks(-1); });
    for (auto sql : {
             "UPDATE strikes SET coefficient=0",
             "UPDATE strikes SET delay=-1",
             "UPDATE strikes SET threshold=1.1",
             "UPDATE strikes SET speed=NULL",
             "UPDATE strikes SET reach=1e999",
             "DELETE FROM strikes WHERE upgrades='A'",
             "DELETE FROM casts WHERE upgrades=''",
             "INSERT INTO casts VALUES ('bolt','B,A',12,3)"}) {
        // Each corruption is isolated. Keep the loaded snapshot immutable.
        Fixture invalid;
        auto path = "ability-rules.sqlite";
        fs::copy_file(fixture.dir / path, invalid.dir / path);
        invalid.write(sql);
        rejects([&] { Abilities broken(invalid.dir); });
    }
    fixture.write("ALTER TABLE casts ADD COLUMN shield INTEGER DEFAULT 1");
    check(Abilities(fixture.dir).plan("bolt", {"A"}).shield, "Missing shield requirement");
    fixture.write("UPDATE casts SET shield=2");
    rejects([&] { Abilities broken(fixture.dir); });
}
} // namespace

int main(int argc, char** argv) try {
    synthetic();
    if (argc == 2) {
        Abilities local(argv[1]);
        std::cout << local.size() << " local attacks loaded\n";
    }
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
