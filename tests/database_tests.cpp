#include "database/Database.hpp"
#if defined(EVERWARD_WINSQLITE)
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace everward;

namespace {
void require(bool condition, char const* error) {
    if (!condition) throw std::runtime_error(error);
}

template <class Function>
void reject(Function action, char const* message) {
    try { action(); }
    catch (std::exception const&) { return; }
    throw std::runtime_error(message);
}

struct Sandbox {
    fs::path path = fs::temp_directory_path() /
        ("everward-db-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Sandbox() {
        require(fs::create_directory(path), "Cannot create disposable DB directory");
    }
    ~Sandbox() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

std::string bytes(fs::path const& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

template <class Connection>
void roundTrip(Connection const& where, fs::path const& sqlRoot) {
    Entity a{1, "O'Brien \xc3\xa9", -0.1, 42.12345678901234, 0.0};
    Entity b{5'000'000'000LL, "Orange", 256, 0, -8.25};
    {
        Database db(where, sqlRoot);
        reject([&] { db.save({}); }, "Unmigrated writer succeeded");
        require(db.migrate() == 28, "Expected a fresh database");
        require(db.migrate() == 0, "Migrations repeated");
        require(db.load() == Checkpoint{}, "Incorrect initial state");
        db.save({3, {b, a}});
    }
    Database db(where, sqlRoot);
    require(db.migrate() == 0, "Reopen migrated twice");
    Checkpoint expected{3, {a, b}};
    require(db.load() == expected, "Incorrect reloaded data or sort order");
    reject([&] { db.save({5, {a, a}}); }, "Duplicate key accepted");
    require(db.load() == expected, "Partial save committed");
    reject([&] { db.save({2, {}}); }, "Tick regression accepted");
    reject([&] { db.save({World::maxTick + 1, {}}); }, "Tick overflow accepted");
    auto bad = a;
    bad.x = std::numeric_limits<double>::infinity();
    reject([&] { db.save({4, {bad}}); }, "Invalid coordinates accepted");
    bad = a;
    bad.id = 0;
    reject([&] { db.save({4, {bad}}); }, "Invalid entity ID accepted");
    bad = a;
    bad.name = std::string(256, 'X');
    reject([&] { db.save({4, {bad}}); }, "Oversized name accepted");
    require(db.load() == expected, "Rejected data changed snapshot");
    Database stale(where, sqlRoot);
    stale.migrate();
    require(stale.load() == expected, "Bad secondary reader");
    db.save({4, {b}});
    reject([&] { stale.save({5, {a}}); }, "Stale writer succeeded");
    require(stale.load() == Checkpoint{4, {b}}, "Deleted entity reappeared");
    // Leave room to schedule resource jobs before reaching the clock limit.
    stale.save({World::maxTick - 300, {}});
    require(db.load() == Checkpoint{World::maxTick - 300, {}}, "Failed to clear world");
    auto bound = db.load("terrain/scene");
    db.save(bound);
    reject([&] { (void)stale.load(); }, "Loaded physical world without map");
    reject([&] { (void)stale.load("terrain/another"); }, "Loaded world with wrong scene");
    require(stale.load("terrain/scene") == bound, "Bound world did not reopen");
    Character c;
    c.id = a.id;
    c.uuid = newUuid();
    c.owner = "player";
    c.accountRef = "1:1700000000";
    c.xp = 2000000;
    c.rested = 61000;
    c.currency = 8000000000LL;
    c.spent = {11, 12, 13, 14, 15};
    c.reset = true;
    Item sword{newUuid(), 22, 1, 600, 510, 1, {1,2,3,4,5}, 4294967295LL};
    c.inventory.worn.emplace(25, sword);
    c.inventory.bag.emplace(39, Item{newUuid(), 42, 31});
    c.inventory.reserve.emplace(65535, Item{newUuid(), 7, 1});
    bound.entities = {a, b};
    bound.profiles.emplace(c.id, c);
    stale.save(bound);
    require(db.load("terrain/scene") == bound, "Profile or inventory lost on reload");
    auto changed = bound;
    changed.profiles.at(a.id).accountRef = "2:1700000000";
    reject([&] { db.save(changed); }, "Account was replaced");
    changed.profiles.clear();
    reject([&] { db.save(changed); }, "Character ownership was dropped");
    changed = bound;
    changed.entities.erase(changed.entities.begin());
    reject([&] { db.save(changed); }, "Orphaned profile");
    changed = bound;
    auto other = c;
    other.id = b.id;
    other.uuid = newUuid();
    changed.profiles.emplace(b.id, other);
    changed.profiles.at(a.id).xp += 1;
    changed.entities[0].x += 1;
    reject([&] { db.save(changed); }, "Duplicate item across characters");
    require(db.load("terrain/scene") == bound, "Position or XP partially committed");
    auto& saved = bound.profiles.at(a.id);
    saved.currency -= 5000;
    saved.inventory.worn.clear();
    saved.inventory.bag.emplace(0, sword);
    db.save(bound);
    reject([&] { stale.save(bound); }, "Stale profile writer succeeded");
    require(stale.load("terrain/scene") == bound, "Unequip did not persist");
    saved.mastery[4000000000u] = {2,45,{10,3900000000u},{0,3900000000u,0}};
    auto& fight = bound.battle;
    fight.players[a.id] = {124.25,70.5,30,0,67,13,7,1,{1.25,2,3},{{"strike",314}}};
    fight.enemies[b.id] = {"Dummy",1,12,a.id,1234,0,25};
    fight.pending.push_back({a.id,b.id,207,4000000000u,25,200,3.5,0.25,1.5});
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Combat did not persist");
    changed = bound;
    changed.battle.pending[0].source = b.id;
    reject([&]{ db.save(changed); }, "Enemy claimed a character attack");
    changed = bound;
    changed.profiles.at(a.id).mastery.begin()->second.slots[0] = 33;
    reject([&]{ db.save(changed); }, "Unowned ability assigned");
    require(stale.load("terrain/scene") == bound, "Invalid battle corrupted checkpoint");
    fight.pending.clear();
    fight.players.at(a.id).cooldowns.clear();
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Resolved strike returned");

    auto& p = fight.population;
    p.catalog = newUuid();
    p.loot = newUuid();
    p.nextBag = 4;
    p.participants.insert(a.id);
    constexpr auto resident = spawnBase + 42;
    bound.entities.push_back({resident,"Dummy",2.5,1,9});
    fight.enemies[resident] = {"Dummy",2,35,a.id,75,0,24};
    p.active[resident] = {{1.25,-1,9},.25,Intent::attack,3,49};
    p.asleep[resident+1] = {0,250,0,12};
    p.bags[3] = {a.id,800,{2.5,1,9},{{22,1,510},{33,2,0}}};
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Population checkpoint failed");
    changed = bound;
    changed.battle.population.bags.at(3).items[0].count++;
    reject([&]{ db.save(changed); }, "Replaced an already rolled item");
    changed = bound;
    changed.battle.population.catalog = newUuid();
    reject([&]{ db.save(changed); }, "Accepted changed placement catalog");
    changed = bound;
    changed.battle.population.participants.clear();
    reject([&]{ db.save(changed); }, "Attacking a player outside the simulation");
    p.bags.clear();
    p.asleep.clear();
    db.save(bound);
    reject([&]{ stale.save(bound); }, "Stale writer restored a collected drop");
    require(stale.load("terrain/scene") == bound, "Loot or dormant spawn reappeared");

    auto& work = fight.work;
    work.catalog = newUuid();
    auto now = static_cast<std::int64_t>(bound.tick);
    constexpr auto resource = 1'099'511'627'777LL;
    work.depleted[resource] = now + 250;
    work.jobs[a.id] = {resource+1,now+14,"",{a.x,a.y,a.z},false,0,0,0,0,30};
    saved.trades[4'000'000'000u] = {201,6'000'000'000LL};
    saved.firstCrafts = {1,UINT32_MAX};
    saved.craftCooldowns = {{2,{1,1'700'000'000}}, {UINT32_MAX,{3,4'000'000'000LL}}};
    std::string town(32,'a');
    saved.storage[town][499] = sword;
    saved.inventory.bag.erase(0);
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Gathering, trade, recipe or storage state changed");
    changed = bound;
    changed.profiles.at(a.id).inventory.bag.emplace(0,sword);
    reject([&]{ db.save(changed); }, "Duplicate item in bag and shed");
    changed = bound;
    changed.profiles.at(a.id).storage[std::string(32,'b')][0] = sword;
    reject([&]{ db.save(changed); }, "Duplicate item in two settlements");
    changed = bound;
    changed.battle.work.jobs.at(a.id).node = resource;
    reject([&]{ db.save(changed); }, "Gathering a depleted node");
    changed = bound;
    changed.battle.work.catalog = newUuid();
    reject([&]{ db.save(changed); }, "Gathering catalog changed");
    changed = bound;
    changed.battle.work.jobs.at(a.id).due = now;
    reject([&]{ db.save(changed); }, "Already expired job");
    require(stale.load("terrain/scene") == bound, "Invalid trade state partially committed");
    work.jobs.at(a.id) = {0,now+45,newUuid(),{a.x,a.y,a.z},true,-1.25,4.5,12,60,90};
    saved.storage.clear();
    saved.inventory.bag.emplace(0,sword);
    saved.trades.begin()->second.xp++;
    saved.craftCooldowns.clear();
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Fishing job, withdrawal or skill update lost");
    bound.tick = World::maxTick;
    work.jobs.clear();
    work.depleted.clear();
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Deleted jobs or depleted nodes reappeared");
    fight.questCatalog = newUuid();
    auto& journal = saved.quests;
    journal.active = {{UINT32_MAX,{{0,1},{3,4}}},{5,{}}};
    journal.completed = {7,12};
    journal.achievements = {"bear_hunter","quest_1"};
    journal.pinned = {UINT32_MAX,5};
    journal.standing[4] = {20,1900};
    journal.azoth = 400;
    journal.autopin = {1,1,0,1};
    db.save(bound);
    require(stale.load("terrain/scene") == bound, "Quest journal lost on restart");
    changed = bound;
    changed.battle.questCatalog = newUuid();
    reject([&]{ db.save(changed); }, "Changed quest catalog");
    changed = bound;
    changed.profiles.at(a.id).quests.pinned.push_back(5);
    reject([&]{ db.save(changed); }, "Duplicate quest pin");
    changed = bound;
    changed.profiles.at(a.id).quests.completed.clear();
    reject([&]{ db.save(changed); }, "Completion history discarded");
    changed = bound;
    changed.profiles.at(a.id).quests.active[5][1] = -1;
    reject([&]{ db.save(changed); }, "Negative objective count");
    journal.active.clear();
    journal.pinned.clear();
    journal.completed.insert(UINT32_MAX);
    saved.currency += 1;
    db.save(bound);
    reject([&]{ stale.save(changed); }, "Stale journal restored");
    require(stale.load("terrain/scene") == bound, "Quest turn-in did not persist");
}

void sqliteChecks(fs::path const& root) {
    Sandbox tmp;
    auto file = tmp.path / "world.sqlite";
    roundTrip(file, root);

    fs::copy(root / "sqlite", tmp.path / "sqlite", fs::copy_options::recursive);
    auto entities = tmp.path / "sqlite/002_entities.sql";
    auto original = bytes(entities);
    {
        std::ofstream windows(entities, std::ios::binary);
        for (char c : original) {
            if (c == '\r') continue;
            if (c == '\n') windows.put('\r');
            windows.put(c);
        }
    }
    Database db(file, tmp.path);
    require(db.migrate() == 0, "Line-ending conversion reported drift");
    std::ofstream(entities, std::ios::app) << "\n-- drift\n";
    reject([&] { db.migrate(); }, "Migration checksum drift accepted");
    reject([&] { (void)db.load(); }, "Read after failed migration");

    // A failed SQLite upgrade rolls back the ledger, tables and seed.
    auto fresh = tmp.path / "fail.sqlite";
    Database retry(fresh, tmp.path);
    std::ofstream(entities) << "INVALID SQL;";
    reject([&] { retry.migrate(); }, "Failed migration silently accepted");
    std::ofstream(entities, std::ios::binary) << original;
    require(retry.migrate() >= 3 && retry.load() == Checkpoint{}, "Incomplete migration rollback");
    fs::remove(entities);
    reject([&] { retry.migrate(); }, "Missing migration accepted");

    auto foreign = tmp.path / "foreign.sqlite";
    sqlite3* raw = nullptr;
    auto name = foreign.u8string();
    require(sqlite3_open(reinterpret_cast<char const*>(name.c_str()), &raw) == SQLITE_OK, "Cannot open fixture");
    auto result = sqlite3_exec(raw, "CREATE TABLE unrelated(id INTEGER PRIMARY KEY);"
                                   "INSERT INTO unrelated VALUES (1)", nullptr, nullptr, nullptr);
    sqlite3_close(raw);
    require(result == SQLITE_OK, "Cannot insert fixture");
    auto before = bytes(foreign);
    reject([&] { Database(foreign, root).migrate(); }, "Foreign database accepted");
    require(before == bytes(foreign), "Foreign database changed");
}

std::string env(char const* name) {
    auto* value = std::getenv(name);
    if (!value) throw std::runtime_error(std::string("Missing ") + name);
    return value;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[2]) == "--mysql") {
            MySqlOptions options{env("EVERWARD_MYSQL_HOST"), env("EVERWARD_MYSQL_USER"),
                                 env("EVERWARD_MYSQL_PASSWORD"), env("EVERWARD_MYSQL_DATABASE")};
            if (std::getenv("EVERWARD_MYSQL_PORT"))
                options.port = static_cast<unsigned>(std::stoul(env("EVERWARD_MYSQL_PORT")));
            roundTrip(options, argv[1]);
            std::cout << "MySQL snapshot and migration tests passed\n";
        } else if (argc == 2) {
            sqliteChecks(argv[1]);
            std::cout << "SQLite snapshot and migration tests passed\n";
        } else {
            throw std::invalid_argument("Expected SQL root and optional --mysql");
        }
    } catch (std::exception const& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
