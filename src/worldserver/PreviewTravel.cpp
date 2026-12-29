#include "worldserver/PreviewTravel.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Id = std::int64_t;
using Reply = std::optional<std::string>;
constexpr Id recallEvery = 900 * 30; // local_travel.RECALL_EVERY in simulation ticks
constexpr Id limit = 4096;

void check(bool ok) {
    if (!ok) throw std::runtime_error("Preview travel database failure");
}

struct Statement {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt{nullptr,sqlite3_finalize};
    Statement(sqlite3* db, char const* sql) {
        sqlite3_stmt* s{};
        auto rc = sqlite3_prepare_v2(db,sql,-1,&s,nullptr);
        stmt.reset(s);
        check(rc==SQLITE_OK);
    }
    void bind(int index, Id n) { check(sqlite3_bind_int64(stmt.get(),index,n)==SQLITE_OK); }
    void bind(int index, std::string_view s) {
        check(sqlite3_bind_text(stmt.get(),index,s.data(),static_cast<int>(s.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    }
    bool row() {
        auto rc = sqlite3_step(stmt.get());
        if (rc==SQLITE_CONSTRAINT) throw PreviewConstraint{};
        check(rc==SQLITE_ROW || rc==SQLITE_DONE);
        return rc==SQLITE_ROW;
    }
    Id number(int index) const { return sqlite3_column_int64(stmt.get(),index); }
    std::string text(int index) const {
        auto s = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(),index));
        check(s!=nullptr);
        return {s,static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(),index))};
    }
};

Reply home(sqlite3* db, std::string const& doc, Id tick) {
    // Only return a well-formed v1 document. Optional locations are null,
    // and each location must have exactly the fields of its particular kind.
    Statement query(db,R"sql(
        SELECT json_set(?1,'$.now',?2,'$.recall_every',?3)
        WHERE json_type(?1)='object' AND json_type(?1,'$.version')='integer'
          AND json_extract(?1,'$.version')=1 AND (SELECT count(*) FROM json_each(?1))=4
          AND json_type(?1,'$.inn') IN ('object','null') AND json_type(?1,'$.camp') IN ('object','null')
          AND (json_type(?1,'$.recalled')='null' OR
               (json_type(?1,'$.recalled')='integer' AND typeof(json_extract(?1,'$.recalled'))='integer'
                AND json_extract(?1,'$.recalled')>=0))
    )sql");
    query.bind(1,doc);
    query.bind(2,tick);
    query.bind(3,recallEvery);
    if (!query.row()) return {};
    Statement places(db,R"sql(
        SELECT key,value FROM json_each(?1) WHERE key IN ('inn','camp') AND type='object'
    )sql");
    places.bind(1,doc);
    while (places.row()) {
        Statement valid(db,R"sql(
            SELECT 1 WHERE (SELECT count(*) FROM json_each(?1))=4
              AND json_type(?1,'$.tick')='integer' AND typeof(json_extract(?1,'$.tick'))='integer'
              AND json_extract(?1,'$.tick')>=0 AND json_type(?1,'$.ref')='text'
              AND length(json_extract(?1,'$.ref'))=32 AND json_extract(?1,'$.ref') NOT GLOB '*[^0-9a-fA-F]*'
              AND json_type(?1,'$.position')='array' AND json_array_length(?1,'$.position')=3
              AND ((?2='inn' AND json_type(?1,'$.name')='text' AND length(json_extract(?1,'$.name'))<=64)
                OR (?2='camp' AND json_type(?1,'$.at')='array' AND json_array_length(?1,'$.at')=3))
              AND NOT EXISTS (
                SELECT 1 FROM json_each(?1) v,json_each(v.value) n
                WHERE v.key IN ('position','at') AND
                  (n.type NOT IN ('integer','real') OR abs(CAST(n.value AS REAL))>1.7976931348623157e308))
        )sql");
        valid.bind(1,places.text(1));
        valid.bind(2,places.text(0));
        if (!valid.row()) return {};
    }
    return query.text(0);
}

Reply discover(sqlite3* db, Id cid, Id tick, std::string const& doc, std::string_view value) {
    Statement entry(db,R"sql(
        WITH fields AS (SELECT lower(json_extract(?1,'$.ref')) AS ref,
            lower(json_extract(?1,'$.other')) AS other, json_extract(?1,'$.territory') AS territory,
            json_extract(?1,'$.value') AS n)
        SELECT ref,json_object('ref',ref,'other',other,'territory',territory,'value',n,'tick',?2)
        FROM fields WHERE (SELECT count(*) FROM json_each(?1))=4
          AND json_type(?1,'$.ref')='text' AND length(ref)=32 AND ref NOT GLOB '*[^0-9a-f]*'
          AND json_type(?1,'$.other')='text' AND length(other)=32 AND other NOT GLOB '*[^0-9a-f]*'
          AND json_type(?1,'$.territory')='integer' AND territory BETWEEN 0 AND 65535
          AND json_type(?1,'$.value')='integer' AND n BETWEEN 0 AND 4294967295
    )sql");
    entry.bind(1,value);
    entry.bind(2,tick);
    if (!entry.row()) return {};
    Statement current(db,R"sql(
        SELECT json_array_length(?1,'$.discovered'),
               EXISTS(SELECT 1 FROM json_each(?1,'$.discovered') d
                      WHERE CASE WHEN d.type='object' THEN json_extract(d.value,'$.ref')=?2 ELSE 0 END)
        WHERE json_type(?1,'$.version')='integer' AND json_extract(?1,'$.version')=1
          AND json_type(?1,'$.discovered')='array'
          AND NOT EXISTS(SELECT 1 FROM json_each(?1,'$.discovered') d
                         WHERE CASE WHEN d.type='object' THEN json_type(d.value,'$.ref') IS NOT 'text' ELSE 1 END)
    )sql");
    current.bind(1,doc);
    current.bind(2,entry.text(0));
    if (!current.row()) return {};
    auto count = current.number(0);
    if (current.number(1)) return R"({"new":false,"discovered":)" + std::to_string(count) + "}";
    if (count>=limit) return {};
    // Some Windows SQLite builds return NULL for the localtime modifier.
    // Keep both non-null timestamps in UTC, as for preference writes.
    Statement insert(db,R"sql(
        INSERT INTO character_state(character_id,system,data,updated_at)
        VALUES(?1,'territories',json_insert(?2,'$.discovered[#]',json(?3)),CURRENT_TIMESTAMP)
        ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at
    )sql");
    insert.bind(1,cid);
    insert.bind(2,doc);
    insert.bind(3,entry.text(1));
    check(!insert.row() && sqlite3_changes(db)==1);
    Statement touch(db,"UPDATE characters SET updated_at=CURRENT_TIMESTAMP WHERE id=?1");
    touch.bind(1,cid);
    check(!touch.row() && sqlite3_changes(db)==1);
    return R"({"new":true,"discovered":)" + std::to_string(count+1) + "}";
}
} // namespace

Reply previewTravel(sqlite3* db, Id cid, Id tick, std::string_view action,
                    std::string_view type, std::string_view value) {
    bool reading = action=="home" && type=="null";
    if ((!reading && (action!="discover" || type!="object")) || cid<=0 || tick<0 || sqlite3_get_autocommit(db))
        return {};
    // Guard against accidentally using the persistent profile store.
    Statement match(db,"SELECT 1 FROM everward_preview WHERE cid=?1 AND version=6");
    match.bind(1,cid);
    if (!match.row() || match.row()) return {};
    Statement saved(db,"SELECT data,json_valid(data) FROM character_state WHERE character_id=?1 AND system=?2");
    saved.bind(1,cid);
    saved.bind(2,reading ? "home" : "territories");
    std::string doc = reading ? R"({"version":1,"inn":null,"camp":null,"recalled":null})" :
                                R"({"version":1,"discovered":[]})";
    if (saved.row()) {
        if (!saved.number(1)) return {};
        doc = saved.text(0);
        if (saved.row() || doc.find("\\u0000")!=std::string::npos) return {};
    }
    if (reading) return home(db,doc,tick);
    Statement valid(db,"SELECT json_valid(?1)");
    valid.bind(1,value);
    if (!valid.row() || !valid.number(0) || value.find("\\u0000")!=value.npos) return {};
    return discover(db,cid,tick,doc,value);
}
} // namespace everward
