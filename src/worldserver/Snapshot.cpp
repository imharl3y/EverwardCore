#include "worldserver/Snapshot.hpp"
#include "worldserver/QuestImport.hpp"
#include "common/Accounts.hpp"
#include "game/Inventory.hpp"
#include "game/Levels.hpp"
#include "game/Combat.hpp"
#include "game/Trades.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Query = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Query prepare(sqlite3* db, char const* text) {
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, text, -1, &stmt, nullptr) != SQLITE_OK)
        throw std::runtime_error("Not a supported standalone world snapshot");
    return Query(stmt, sqlite3_finalize);
}

bool next(sqlite3_stmt* stmt) {
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_DONE) return false;
    if (rc != SQLITE_ROW) throw std::runtime_error("Cannot read snapshot row");
    return true;
}

double number(sqlite3_stmt* row, int col) {
    int type = sqlite3_column_type(row, col);
    if (type != SQLITE_INTEGER && type != SQLITE_FLOAT)
        throw std::runtime_error("Invalid position coordinate");
    return sqlite3_column_double(row, col);
}
std::string field(sqlite3_stmt* row, int column) {
    if (sqlite3_column_type(row, column) != SQLITE_TEXT)
        throw std::runtime_error("Missing or invalid character field");
    auto text = reinterpret_cast<char const*>(sqlite3_column_text(row, column));
    auto size = sqlite3_column_bytes(row, column);
    if (!text || size <= 0 || size > 16 * 1024 * 1024)
        throw std::runtime_error("Empty or oversized character field");
    std::string value(text, static_cast<std::size_t>(size));
    if (value.find('\0') != value.npos) throw std::runtime_error("Invalid character text");
    return value;
}

Vitals readVitals(sqlite3* db, Character const& c, int maximum) {
    auto spawn = prepare(db, "SELECT json_extract(spawn,'$.x'),json_extract(spawn,'$.y'),"
                            "json_extract(spawn,'$.z') FROM local_runtime_state WHERE singleton=1");
    if (!next(spawn.get())) throw std::runtime_error("Missing spawn");
    Vitals v;
    v.home = {number(spawn.get(),0),number(spawn.get(),1),number(spawn.get(),2)};
    v.health = maximum;
    auto exists = prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='local_combat'");
    if (!next(exists.get())) return v;
    auto supported = prepare(db,"SELECT json_extract(state,'$.version')=1 AND json_type(state,'$.players')='object'"
                                " FROM local_combat WHERE singleton=1");
    if (!next(supported.get()) || sqlite3_column_int(supported.get(),0) != 1)
        throw std::runtime_error("Invalid local combat state");
    auto q = prepare(db,R"sql(
        SELECT json_extract(p.value,'$.health'),json_extract(p.value,'$.cooldown'),
               json_extract(p.value,'$.respawn_tick'),json_extract(p.value,'$.heal_tick'),
               json_extract(p.value,'$.kills'),json_extract(p.value,'$.deaths')
        FROM local_combat c, json_each(c.state,'$.players') p WHERE c.singleton=1 AND p.key=?
    )sql");
    auto row = q.get();
    if (sqlite3_bind_text(row,1,c.uuid.c_str(),-1,SQLITE_TRANSIENT) != SQLITE_OK)
        throw std::runtime_error("Cannot query vitals");
    if (!next(row)) return v;
    auto counter = [&](int col) {
        if (sqlite3_column_type(row,col) != SQLITE_INTEGER || sqlite3_column_int64(row,col) < 0)
            throw std::runtime_error("Invalid combat counter");
        return sqlite3_column_int64(row,col);
    };
    v.health = number(row,0);
    v.attackReady = counter(1);
    v.respawn = counter(2);
    v.healAt = counter(3);
    v.kills = counter(4);
    v.deaths = counter(5);
    if (next(row) || !(v.health >= 0 && v.health < 1e7)) throw std::runtime_error("Invalid player vitals");
    return v;
}

void importProfiles(sqlite3* db, Checkpoint& result, ImportRules const& rules) {
    auto identity = prepare(db, "SELECT id,uuid,owner FROM characters WHERE deleted_at IS NULL ORDER BY id");
    auto records = prepare(db, R"sql(
        SELECT system,data,
            CASE WHEN system='inventory' THEN json_type(data,'$.currency') END,
            CASE WHEN system='inventory' THEN json_extract(data,'$.currency') END
        FROM character_state WHERE character_id=? AND (system IN ('inventory','loadouts','tradeskill','attributes')
              OR (? AND system='abilities') OR (? AND system IN ('storage','crafting'))
              OR (? AND system='objectives'))
    )sql");
    for (auto const& e : result.entities) {
        auto row = identity.get();
        if (!next(row) || sqlite3_column_int64(row, 0) != e.id)
            throw std::runtime_error("Inconsistent character snapshot");
        Character c;
        c.id = e.id;
        c.uuid = field(row, 1);
        c.owner = field(row, 2);
        c.accountRef = rules.accounts.binding(c.owner);
        auto state = records.get();
        if (sqlite3_reset(state) != SQLITE_OK || sqlite3_bind_int64(state, 1, e.id) != SQLITE_OK ||
            sqlite3_bind_int(state, 2, rules.combat ? 1 : 0) != SQLITE_OK ||
            sqlite3_bind_int(state, 3, rules.trades ? 1 : 0) != SQLITE_OK ||
            sqlite3_bind_int(state, 4, rules.quests ? 1 : 0) != SQLITE_OK)
            throw std::runtime_error("Cannot query character records");
        std::map<std::string, std::string> docs;
        while (next(state)) {
            auto system = field(state, 0);
            if (!docs.emplace(system, field(state, 1)).second)
                throw std::runtime_error("Duplicate character record");
            if (system == "inventory" && sqlite3_column_type(state, 2) != SQLITE_NULL) {
                auto kind = field(state, 2);
                if (kind == "integer" && sqlite3_column_type(state, 3) == SQLITE_INTEGER)
                    c.currency = sqlite3_column_int64(state, 3);
                else if (kind != "null") throw std::runtime_error("Invalid currency");
            }
        }
        c.inventory = readInventory(docs["inventory"], docs["loadouts"]);
        rules.equipment.initializeLegacyTools(c.inventory,docs["inventory"]);
        readProgress(c, docs["tradeskill"], docs["attributes"]);
        if (rules.quests) {
            readQuestProgress(c,docs["objectives"],rules.quests);
            readQuestCurrencies(c,docs["tradeskill"]);
        }
        validateCharacter(c);
        rules.levels.validate(c);
        rules.equipment.validate(c.inventory);
        if (rules.combat) {
            rules.combat->mastery().read(c,docs["tradeskill"],docs["abilities"],
                                          rules.trades ? &rules.trades->skills() : nullptr);
            if (rules.trades) {
                rules.trades->storage().read(c,docs["storage"]);
                rules.trades->crafting().read(c,docs["crafting"]);
            }
            result.battle.players.emplace(c.id,readVitals(db,c,rules.combat->damage().maxHealth(c,rules.levels)));
        }
        if (!result.profiles.emplace(c.id, std::move(c)).second)
            throw std::runtime_error("Duplicate profile");
    }
    if (next(identity.get())) throw std::runtime_error("Unexpected character record");
}
} // namespace

Checkpoint readSnapshot(std::filesystem::path const& file, ImportRules const* rules) {
    namespace fs = std::filesystem;
    if (!fs::is_regular_file(file)) throw std::runtime_error("Expected a closed SQLite snapshot");
    for (auto suffix : {"-shm", "-wal", "-journal"}) {
        auto sidecar = file;
        sidecar += suffix;
        if (fs::exists(sidecar)) throw std::runtime_error("Use a standalone backup without sidecars");
    }
    auto path = fs::absolute(file).u8string();
    sqlite3* raw = nullptr;
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    if (rc != SQLITE_OK || sqlite3_exec(raw, "PRAGMA trusted_schema=OFF; BEGIN;", nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("Cannot open snapshot read-only");
    auto clock = prepare(raw, R"sql(
        SELECT tick FROM local_runtime_state, local_world
        WHERE local_runtime_state.format=1 AND local_runtime_state.singleton=1
          AND local_world.format=1 AND local_world.singleton=1
    )sql");
    if (!next(clock.get()) || sqlite3_column_type(clock.get(), 0) != SQLITE_INTEGER
        || sqlite3_column_int64(clock.get(), 0) < 0)
        throw std::runtime_error("Missing or invalid world clock");
    Checkpoint result{static_cast<std::uint64_t>(sqlite3_column_int64(clock.get(), 0)), {}};
    if (next(clock.get())) throw std::runtime_error("Ambiguous world clock");

    // Use the same spawn default as the source world for characters without a saved position.
    // Profiles are opt-in and must resolve against a trusted local account store.
    auto rows = prepare(raw, R"sql(
        WITH current AS (
            SELECT c.id,c.name,CASE WHEN p.character_id IS NULL THEN w.spawn ELSE p.data END AS pos
            FROM characters c CROSS JOIN local_runtime_state w
            LEFT JOIN character_state p ON p.character_id=c.id AND p.system='local_position'
            WHERE c.deleted_at IS NULL AND w.singleton=1
        )
        SELECT id,name,json_extract(pos,'$.x'),json_extract(pos,'$.y'),json_extract(pos,'$.z'),
               (json_type(pos,'$.version')='integer' AND json_extract(pos,'$.version')=1
                 AND json_type(pos,'$.x') IN ('integer','real')
                 AND json_type(pos,'$.y') IN ('integer','real')
                 AND json_type(pos,'$.z') IN ('integer','real')
                 AND (SELECT count(*) FROM json_each(pos))=4)
        FROM current ORDER BY id
    )sql");
    auto row = rows.get();
    while (next(row)) {
        if (sqlite3_column_type(row, 0) != SQLITE_INTEGER || sqlite3_column_type(row, 1) != SQLITE_TEXT
                || sqlite3_column_int(row, 5) != 1)
            throw std::runtime_error("Invalid character or position document");
        auto text = reinterpret_cast<char const*>(sqlite3_column_text(row, 1));
        if (!text) throw std::bad_alloc();
        result.entities.push_back({sqlite3_column_int64(row, 0),
            std::string(text, static_cast<std::size_t>(sqlite3_column_bytes(row, 1))),
            number(row, 2), number(row, 3), number(row, 4)});
    }
    if (rules) importProfiles(raw, result, *rules);
    return result;
}
} // namespace everward
