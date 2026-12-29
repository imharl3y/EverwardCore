#include "worldserver/Snapshot.hpp"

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
} // namespace

Checkpoint readSnapshot(std::filesystem::path const& file) {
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
    // No account, session, equipment, capture or authentication fields are exported.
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
    return result;
}
} // namespace everward
