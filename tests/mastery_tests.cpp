#include "game/Mastery.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

namespace {
using namespace everward;
namespace fs = std::filesystem;

void check(bool ok, char const* error) {
    if (!ok) throw std::runtime_error(error);
}
void rejects(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid input accepted");
}

struct Fixture {
    fs::path root = fs::temp_directory_path() /
        ("ew-mastery-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    Fixture() { check(fs::create_directory(root), "Cannot create test directory"); }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    void run(char const* sql) const {
        auto path = (root / "mastery.sqlite").u8string();
        sqlite3* raw{};
        auto code = sqlite3_open(reinterpret_cast<char const*>(path.c_str()), &raw);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        check(code == SQLITE_OK && sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK,
              "Cannot write synthetic rules");
    }
};

void progression(Mastery const& rules) {
    Character c;
    Item item;
    item.definition = 7;
    check(rules.poolFor(item) == 123 && !rules.poolFor(Item{}), "Weapon mapping");
    check(!rules.unspent(c, 123) && rules.available(c, 123).empty() && rules.ability(c, 123, 0).empty(),
          "New characters start empty");
    rejects([&] { rules.buy(c, 123, 1); });
    rejects([&] { rules.award(c, 0, 10); });
    rejects([&] { rules.award(c, 123, 0); });
    check(c.mastery.empty(), "Failed operations changed progress");
    rules.award(c, 123, 9);
    check(c.mastery.at(123).xp == 9 && !rules.unspent(c, 123), "Partial XP");
    rules.award(c, 123, 22);
    check(rules.unspent(c, 123) == 3 && c.mastery.at(123).xp == 1, "XP carry");
    check(rules.available(c, 123).size() == 10, "Initial node choices");
    auto before = c;
    rejects([&] { rules.buy(c, 123, 10); });   // Missing prerequisite.
    rejects([&] { rules.buy(c, 123, 12); });   // Disabled.
    rejects([&] { rules.buy(c, 123, 13); });   // Other pool.
    rejects([&] { rules.buy(c, 123, 15); });   // Other side, no preceding row.
    rejects([&] { rules.assign(c, 123, 0, 1); });
    check(c == before, "Invalid purchase changed progress");
    rules.buy(c, 123, 1);
    rejects([&] { rules.buy(c, 123, 1); });
    rules.buy(c, 123, 10);
    rejects([&] { rules.assign(c, 123, 1, 10); });
    check(rules.upgrades(c, 123) == std::vector<std::string>{"Upgrade_First"}, "Case-sensitive upgrade");
    check(rules.ability(c, 123, 0) == "ability_first", "Automatic first slot");
    rules.buy(c, 123, 2);
    rejects([&] { rules.buy(c, 123, 3); });
    rules.award(c, 123, std::numeric_limits<int>::max());
    check(c.mastery.at(123).rank == 12 && !c.mastery.at(123).xp && rules.unspent(c, 123) == 9, "Rank cap");
    before = c;
    rules.award(c, 123, 20);
    check(c == before, "XP gained at cap");
    for (auto id : {3u, 4u, 5u, 6u, 7u, 8u, 14u}) rules.buy(c, 123, id);
    rejects([&] { rules.buy(c, 123, 11); }); // Ten points, but one is on the opposite side.
    rules.buy(c, 123, 9);
    rules.buy(c, 123, 11);
    check(!rules.unspent(c, 123) && rules.ability(c, 123, 2) == "ability_third", "Full bar retained");
    rules.assign(c, 123, 0, 3);
    check(rules.ability(c, 123, 2) == "ability_first", "Swap slots");
    rules.assign(c, 123, 0, 0);
    check(rules.ability(c, 123, 0).empty(), "Clear slot");
    rules.assign(c, 123, 0, 4);
    check(rules.ability(c, 123, 0) == "ability_fourth", "Replace ability");
    rejects([&] { rules.assign(c, 123, 3, 2); });
    rejects([&] { (void)rules.ability(c, 123, -1); });
    rules.validate(c);
}

void imports(Mastery const& rules) {
    Character c;
    c.xp = 99;
    auto skills = R"({"progress":{"123":[2,10],"4294967295":[1,0],"999":[55,300]}})";
    rules.read(c, skills, R"({"version":1,"bought":{"4294967295":[13],"123":[1,10]},
        "slots":{"123":[0,1,0]},"chosen":[123],"reset":[]})");
    check(c.mastery.size() == 2 && rules.ability(c, 123, 1) == "ability_first" &&
          rules.ability(c, 4294967295u, 0).empty() && c.xp == 99, "Saved bars");
    rules.award(c, 123, 1);
    check(c.mastery.at(123).rank == 3 && c.mastery.at(123).xp == 1, "Saved XP at threshold");
    auto before = c;
    for (auto json : {"invalid", "[]", R"({"progress":{"123":[true,0]}})", R"({"progress":{"123":[1,-1]}})",
                      R"({"progress":{"123":[1,11]}})", R"({"progress":{"123":[12,1]}})",
                      R"({"progress":{"123":[13,0]}})", R"({"progress":{"123":[1,0],"123":[1,0]}})"})
        rejects([&] { rules.read(c, json, ""); });
    for (auto json : {R"({"version":1,"bought":{"123":[1,2,3]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[1,true]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[10,1]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[1,1]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[1],"123":[2]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[13]},"slots":{}})",
                      R"({"version":1,"bought":{"123":[1]},"slots":{"123":[1,0,1]}})",
                      R"({"version":1,"bought":{"123":[1,10]},"slots":{"123":[10,0,0]}})",
                      R"({"version":1,"bought":{},"slots":{"123":[1,0,0]}})",
                      R"({"version":1,"bought":{},"slots":{"123":[0,0]}})",
                      R"({"version":1,"bought":{},"slots":{},"chosen":[123]})"})
        rejects([&] { rules.read(c, skills, json); });
    check(c == before, "Failed import changed profile");
    rules.read(c, "", "");
    check(c.mastery.empty() && c.xp == 99, "Cleared only mastery");
}
} // namespace

int main() try {
    Fixture f;
    rejects([&] { Mastery m(f.root); });
    check(!fs::exists(f.root / "mastery.sqlite"), "Created missing data");
    f.run(R"(
        CREATE TABLE pools(id,cap);
        INSERT INTO pools VALUES(123,12),(4294967295,1);
        CREATE TABLE costs(rank,xp);
        WITH RECURSIVE ranks(i) AS (VALUES(0) UNION ALL SELECT i+1 FROM ranks WHERE i<11)
        INSERT INTO costs SELECT i,10 FROM ranks;
        CREATE TABLE weapons(definition,pool);
        INSERT INTO weapons VALUES(7,123),(8,4294967295);
        CREATE TABLE nodes(id,pool,name,side,row_index,prerequisite,active,enabled);
        INSERT INTO nodes VALUES
            (1,123,'Ability_First',0,0,0,1,1),(2,123,'Ability_Second',0,0,0,1,1),
            (3,123,'Ability_Third',0,0,0,1,1),(4,123,'Ability_Fourth',0,0,0,1,1),
            (5,123,'Passive_A',0,0,0,0,1),(6,123,'Passive_B',0,0,0,0,1),
            (7,123,'Passive_C',0,0,0,0,1),(8,123,'Passive_D',0,0,0,0,1),
            (9,123,'Passive_E',0,0,0,0,1),(10,123,'Upgrade_First',0,1,1,0,1),
            (11,123,'Final',0,2,10,0,1),(12,123,'Unavailable',0,0,0,1,0),
            (13,4294967295,'Ability_Other',0,0,0,1,1),(14,123,'Other_Side',1,0,0,0,1),
            (15,123,'Other_Side_Second',1,1,0,1,1),(16,123,'Other_Side_Final',1,2,0,0,1);
    )");
    Mastery rules(f.root);
    progression(rules);
    imports(rules);
    f.run("UPDATE nodes SET prerequisite=13 WHERE id=1");
    rejects([&] { Mastery m(f.root); });
    f.run("UPDATE nodes SET prerequisite=0 WHERE id=1; DELETE FROM costs WHERE rank=2");
    rejects([&] { Mastery m(f.root); });
    return 0;
} catch (std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
