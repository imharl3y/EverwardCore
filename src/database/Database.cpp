#include "database/Driver.hpp"
#include "database/Profiles.hpp"
#include "database/BattleStore.hpp"
#include "database/TradeStore.hpp"
#include "database/QuestStore.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>

namespace everward {
namespace {

using namespace db;
using Integer = std::int64_t;

struct Transaction {
    Driver& driver;
    bool active = true;

    explicit Transaction(Driver& db, bool writing = true) : driver(db) {
        db.exec(db.mysql() ? "START TRANSACTION" : (writing ? "BEGIN IMMEDIATE" : "BEGIN"));
    }
    void commit() {
        driver.exec("COMMIT");
        active = false;
    }
    ~Transaction() {
        if (active) try { driver.exec("ROLLBACK"); } catch (...) {}
    }
};

struct Migration {
    std::string name, sql, checksum;
};

std::vector<Migration> scripts(std::filesystem::path const& root) {
    std::vector<std::filesystem::path> paths;
    for (auto const& entry : std::filesystem::directory_iterator(root))
        if (entry.is_regular_file() && entry.path().extension() == ".sql") paths.push_back(entry.path());
    std::sort(paths.begin(), paths.end());
    if (paths.size() < 28) throw std::runtime_error("Missing core migrations");
    std::vector<Migration> result;
    for (auto const& path : paths) {
        auto name = path.filename().string();
        auto prefix = std::to_string(1001 + result.size()).substr(1) + "_";
        if (result.size() >= 999 || !name.starts_with(prefix) || name.size() > 120)
            throw std::runtime_error("Nonconsecutive or invalid migration: " + name);
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Cannot read " + name);
        std::string sql(std::istreambuf_iterator<char>{input}, {});
        // Check accidental drift across builds while accepting Windows checkouts.
        for (std::size_t i = 0; (i = sql.find("\r\n", i)) != std::string::npos; ++i)
            sql.erase(i, 1);
        if (sql.find('\0') != std::string::npos || sql.find_first_not_of(" \t\n\r") == std::string::npos)
            throw std::runtime_error("Invalid migration: " + name);
        std::uint64_t hash = 14695981039346656037ULL;
        for (char c : sql) hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
        result.push_back({name, std::move(sql), std::to_string(hash)});
    }
    return result;
}

std::pair<Integer, Integer> state(Driver& db, bool lock = false) {
    std::string sql = "SELECT tick, revision FROM everward_world WHERE singleton = 1";
    auto rows = db.query(sql + (lock && db.mysql() ? " FOR UPDATE" : ""));
    if (rows.size() != 1) throw std::runtime_error("Missing world state");
    auto tick = std::get<Integer>(rows[0][0]);
    auto revision = std::get<Integer>(rows[0][1]);
    if (tick < 0 || revision < 0) throw std::runtime_error("Invalid world state");
    return {tick, revision};
}

bool checkMap(Driver& db, std::string const& map) {
    auto rows = db.query("SELECT singleton, asset_ids FROM everward_map");
    if (rows.empty()) return false;
    if (rows.size() != 1 || rows.front() != Row{Integer{1}, map})
        throw std::runtime_error("World requires its original terrain and collision scene");
    return true;
}

} // namespace

void db::checkTables(Rows const& tables) {
    std::set<std::string> names;
    for (auto const& row : tables) names.insert(std::get<std::string>(row.at(0)));
    if (names.empty()) return;
    if (names.erase("everward_migrations")) {
        names.erase("everward_world");
        names.erase("everward_entities");
        names.erase("everward_map");
        names.erase("everward_characters");
        names.erase("everward_items");
        for (auto table : {"everward_mastery","everward_vitals","everward_enemies","everward_cooldowns","everward_impacts",
                           "everward_population","everward_participants","everward_actors","everward_dormant","everward_loot",
                           "everward_trade_world","everward_trades","everward_recipes","everward_storage",
                           "everward_depleted","everward_jobs","everward_quest_world","everward_journals",
                           "everward_quests","everward_quest_tasks","everward_achievements","everward_standing"})
            names.erase(table);
        if (names.empty()) return;
    }
    throw std::runtime_error("Refusing non-Everward database. Use a separate, empty database.");
}

struct Database::Impl {
    std::unique_ptr<Driver> connection;
    std::filesystem::path root;
    Integer revision = 0;
    bool ready = false;
    std::string mapId{};
    Profiles saved{};
    Battle battle{};
    bool loaded{};

    Driver& checked() const {
        if (!ready) throw std::logic_error("Call migrate before loading or saving");
        return *connection;
    }
};

Database::Database(std::filesystem::path sqliteFile, std::filesystem::path root)
    : impl_(std::make_unique<Impl>(db::sqlite(sqliteFile), root / "sqlite")) {}

Database::Database(MySqlOptions opts, std::filesystem::path root)
    : impl_(std::make_unique<Impl>(db::mysql(opts), root / "mysql")) {}

Database::~Database() = default;

std::size_t Database::migrate(bool allowUpgrade) {
    impl_->ready = false;
    impl_->loaded = false;
    auto& driver = *impl_->connection;
    auto files = scripts(impl_->root);
    // SQLite holds a single transaction for the full upgrade. MySQL DDL
    // implicitly commits, so its CREATE TABLE steps are independently
    // repeatable. The seed INSERT and its ledger record commit together.
    std::unique_ptr<Transaction> sqliteUpgrade;
    if (!driver.mysql()) sqliteUpgrade = std::make_unique<Transaction>(driver);
    driver.verifyOwnership();
    if (allowUpgrade) driver.exec(std::string("CREATE TABLE IF NOT EXISTS everward_migrations ("
                            "version BIGINT PRIMARY KEY, filename VARCHAR(120) NOT NULL, "
                            "checksum VARCHAR(20) NOT NULL)") + (driver.mysql() ? " ENGINE=InnoDB" : ""));
    auto installed = driver.query("SELECT version, filename, checksum FROM everward_migrations ORDER BY version");
    if (installed.size() > files.size()) throw std::runtime_error("Database is newer than this build");
    if (!allowUpgrade && installed.size() < files.size())
        throw std::runtime_error("Migrate this world before starting a session");
    for (std::size_t i = 0; i < installed.size(); ++i) {
        if (installed[i] != Row{static_cast<Integer>(i + 1), files[i].name, files[i].checksum})
            throw std::runtime_error("Migration history mismatch at " + files[i].name);
    }
    for (std::size_t i = installed.size(); i < files.size(); ++i) {
        std::unique_ptr<Transaction> mysqlStep;
        if (driver.mysql()) mysqlStep = std::make_unique<Transaction>(driver);
        driver.exec(files[i].sql);
        driver.prepare("INSERT INTO everward_migrations (version, filename, checksum) VALUES (?, ?, ?)")
            ->execute({static_cast<Integer>(i + 1), files[i].name, files[i].checksum});
        if (mysqlStep) mysqlStep->commit();
    }
    driver.verifyOwnership();
    state(driver);
    driver.query("SELECT id, name, x, y, z FROM everward_entities WHERE 1 = 0");
    db::verifyProfileSchema(driver);
    db::verifyBattleSchema(driver);
    db::verifyTradeSchema(driver);
    db::verifyQuestSchema(driver);
    if (sqliteUpgrade) sqliteUpgrade->commit();
    impl_->ready = true;
    return files.size() - installed.size();
}

Checkpoint Database::load(std::string const& mapId) {
    auto& driver = impl_->checked();
    Transaction reader(driver, false);
    auto [tick, revision] = state(driver);
    checkMap(driver, mapId);
    Checkpoint snapshot{static_cast<std::uint64_t>(tick), {}};
    for (auto& row : driver.query("SELECT id, name, x, y, z FROM everward_entities ORDER BY id")) {
        auto& entity = snapshot.entities.emplace_back(std::get<Integer>(row[0]), std::get<std::string>(row[1]),
                                                       std::get<double>(row[2]), std::get<double>(row[3]),
                                                       std::get<double>(row[4]));
        World::validate(entity);
    }
    snapshot.profiles = db::readProfiles(driver);
    db::readBattle(driver, snapshot);
    db::readTrades(driver, snapshot);
    db::readQuests(driver, snapshot);
    db::checkQuests(snapshot, {}, {});
    db::checkTrades(snapshot,{});
    db::checkBattle(snapshot, {});
    db::checkProfiles(snapshot, {});
    reader.commit();
    impl_->saved = snapshot.profiles;
    impl_->battle = snapshot.battle;
    impl_->mapId = mapId;
    impl_->revision = revision;
    impl_->loaded = true;
    return snapshot;
}

void Database::save(Checkpoint const& snapshot) {
    auto& driver = impl_->checked();
    if (!impl_->loaded) throw std::logic_error("Load the world before saving");
    db::checkProfiles(snapshot, impl_->saved);
    db::checkBattle(snapshot, impl_->battle);
    db::checkTrades(snapshot,impl_->battle.work);
    db::checkQuests(snapshot,impl_->saved,impl_->battle.questCatalog);
    auto nextBattle = snapshot.battle;
    auto next = snapshot.profiles;
    if (snapshot.tick > World::maxTick) throw std::invalid_argument("Tick out of range");
    for (auto const& entity : snapshot.entities) World::validate(entity);
    Transaction writer(driver);
    auto [tick, revision] = state(driver, true);
    if (revision != impl_->revision) throw std::runtime_error("Stale checkpoint. Reload before saving.");
    if (revision == (std::numeric_limits<Integer>::max)()) throw std::overflow_error("Revision overflow");
    if (snapshot.tick < static_cast<std::uint64_t>(tick)) throw std::invalid_argument("World tick cannot decrease");
    if (!checkMap(driver, impl_->mapId) && !impl_->mapId.empty())
        driver.prepare("INSERT INTO everward_map (singleton, asset_ids) VALUES (1, ?)")->execute({impl_->mapId});
    driver.exec("DELETE FROM everward_entities");
    auto insert = driver.prepare("INSERT INTO everward_entities (id, name, x, y, z) VALUES (?, ?, ?, ?, ?)");
    for (auto const& e : snapshot.entities) insert->execute({e.id, e.name, e.x, e.y, e.z});
    db::writeProfiles(driver, impl_->saved, next);
    db::writeBattle(driver, impl_->saved, impl_->battle, snapshot);
    db::writeTrades(driver,impl_->saved,impl_->battle.work,snapshot);
    db::writeQuests(driver,impl_->saved,impl_->battle.questCatalog,snapshot);
    driver.prepare("UPDATE everward_world SET tick = ?, revision = ? WHERE singleton = 1")
        ->execute({static_cast<Integer>(snapshot.tick), revision + 1});
    driver.checkpoint(static_cast<Integer>(snapshot.tick),revision+1,static_cast<Integer>(snapshot.entities.size()));
    writer.commit();
    impl_->saved.swap(next);
    impl_->battle = std::move(nextBattle);
    ++impl_->revision;
}

} // namespace everward
