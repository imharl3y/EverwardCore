#include "worldserver/QuestImport.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Key = std::uint32_t;
using Instance = std::uint64_t;

void check(bool ok) {
    if (!ok) throw std::invalid_argument("Malformed or unsupported saved quest progression");
}

struct Row {
    sqlite3_stmt* stmt;
    std::int64_t number(int column, std::int64_t maximum=INT64_MAX) const {
        check(sqlite3_column_type(stmt,column)==SQLITE_INTEGER);
        auto value = sqlite3_column_int64(stmt,column);
        check(value>=0 && value<=maximum);
        return value;
    }
    int integer(int column, int maximum=INT32_MAX) const {
        return static_cast<int>(number(column,maximum));
    }
    Key key(int column) const { return static_cast<Key>(number(column,UINT32_MAX)); }
    // Instance IDs are unsigned 64-bit values. Reading JSON through a
    // floating-point SQLite column would alias adjacent large identifiers.
    Instance instance(int column) const {
        check(sqlite3_column_type(stmt,column)==SQLITE_TEXT);
        auto p = reinterpret_cast<char const*>(sqlite3_column_text(stmt,column));
        check(p!=nullptr);
        auto end = p+sqlite3_column_bytes(stmt,column);
        Instance value{};
        auto [next,error] = std::from_chars(p,end,value);
        check(error==std::errc{} && next==end);
        return value;
    }
};

class Document {
public:
    explicit Document(std::string const& json) : json_(json) {
        check(json.size()<=32*1024*1024 && json.find('\0')==json.npos);
        sqlite3* db{};
        int rc = sqlite3_open(":memory:",&db);
        db_.reset(db);
        check(rc==SQLITE_OK);
        rows(R"(SELECT json_valid(?1) AND json_type(?1)='object' AND NOT EXISTS
                (SELECT parent,key FROM json_tree(?1) GROUP BY parent,key HAVING count(*)>1))",
             [](Row r){ check(r.integer(0)==1); });
    }
    void rows(char const* sql, auto visit) const {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(db_.get(),sql,-1,&stmt,nullptr)==SQLITE_OK);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(stmt,sqlite3_finalize);
        check(sqlite3_bind_text(stmt,1,json_.data(),static_cast<int>(json_.size()),SQLITE_STATIC)==SQLITE_OK);
        int rc;
        while ((rc=sqlite3_step(stmt))==SQLITE_ROW) visit(Row{stmt});
        check(rc==SQLITE_DONE);
    }

private:
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db_{nullptr,sqlite3_close};
    std::string const& json_;
};
}

void readQuestProgress(Character& c, std::string const& json, QuestRules const* rules) {
    if (json.empty()) return;
    Document doc(json);
    QuestState next;
    next.azoth=c.quests.azoth;
    next.standing=c.quests.standing;
    doc.rows(R"sql(
        SELECT json_type(?1,'$.format')='integer' AND json_extract(?1,'$.format')=1
           AND json_type(?1,'$.tracked')='array' AND json_type(?1,'$.completed')='array'
           AND json_type(?1,'$.active')='array' AND json_type(?1,'$.tasks')='array'
           AND coalesce(json_type(?1,'$.done'),'array')='array'
           AND coalesce(json_type(?1,'$.achievements'),'array')='array'
           AND coalesce(json_type(?1,'$.autopin'),'null') IN ('array','null')
           AND coalesce(json_array_length(?1,'$.autopin'),0) IN (0,36)
           AND coalesce(json_array_length(?1,'$.held'),0)=0
           AND coalesce(json_array_length(?1,'$.owed'),0)=0
           AND (json_array_length(?1,'$.completed')=0 OR json_array_length(?1,'$.done')>0)
    )sql",[](Row r){ check(r.integer(0)==1); });
    doc.rows("SELECT value,type='integer' FROM json_each(?1,'$.autopin') WHERE key IS NOT NULL ORDER BY key",
             [&](Row r){ check(r.integer(1)); next.autopin.push_back(r.integer(0,1)); });
    doc.rows("SELECT value,type='integer' FROM json_each(?1,'$.done')",[&](Row r){
        auto key = r.key(0);
        check(r.integer(1) && key && rules && rules->quests.contains(key) && next.completed.insert(key).second);
    });
    doc.rows("SELECT value,type='integer' FROM json_each(?1,'$.achievements')",[&](Row r){
        auto id = r.integer(0);
        check(r.integer(1) && rules && rules->achievements.contains(id));
        check(next.achievements.insert(rules->achievements.at(id)).second);
    });
    std::map<Instance,Key> instances;
    // Native quests are keyed by objective, so mission-board instances,
    // recipe trackers and community goals cannot be flattened into this map.
    doc.rows(R"sql(
        SELECT json_extract(value,'$[0]'),value -> '$[1]',
               type='array' AND json_array_length(value)=13 AND json_type(value,'$[0]')='integer'
               AND json_type(value,'$[1]')='integer' AND json_extract(value,'$[2]')=0
               AND json_extract(value,'$[3]')='00000000000000000000000000000000'
               AND json_extract(value,'$[4]')=0 AND json_extract(value,'$[5]')=0
               AND json_extract(value,'$[6]')='01' AND json_extract(value,'$[7]')='00'
               AND json_extract(value,'$[8]')='00' AND json_extract(value,'$[9]')='00'
               AND json_extract(value,'$[10]')=0 AND json_extract(value,'$[11]')='00'
               AND json_type(value,'$[12]')='array' AND json_array_length(value,'$[12]')=0
        FROM json_each(?1,'$.active')
    )sql",[&](Row r){
        auto id = r.key(0);
        check(r.integer(2)==1 && rules && rules->quests.contains(id));
        check(instances.emplace(r.instance(1),id).second && next.active.try_emplace(id).second);
    });
    std::set<std::pair<Key,int>> seen;
    doc.rows(R"sql(
        SELECT value -> '$[0]',json_extract(value,'$[1]'),json_extract(value,'$[2]'),
               json_extract(value,'$[3]'),json_extract(value,'$[4]'),
               type='array' AND json_array_length(value)=5
               AND NOT EXISTS(SELECT 1 FROM json_each(task.value) WHERE type!='integer')
        FROM json_each(?1,'$.tasks') task
    )sql",[&](Row r){
        auto instance=r.instance(0);
        check(rules && instances.contains(instance) && r.integer(5)==1);
        auto key=instances.at(instance);
        int index=r.integer(1,255);
        auto& tasks=rules->quests.at(key).tasks;
        check(std::size_t(index)<tasks.size() && seen.emplace(key,index).second);
        auto& task=tasks[std::size_t(index)];
        int count=r.integer(3), state=r.integer(4,3);
        check(state>=1 && r.key(2)==tradeKey(task.id));
        // Containers are recomputed from child progress by the quest engine.
        if (task.children.empty()) next.active.at(key)[index]=state==1 ? std::min(count,task.quantity) : task.quantity;
    });
    std::set<Key> pins;
    doc.rows(R"(SELECT ?1 -> ('$.tracked[' || key || ']'),type='integer'
                FROM json_each(?1,'$.tracked') ORDER BY key)",[&](Row r){
        auto instance = r.instance(0);
        check(r.integer(1) && instances.contains(instance) && pins.size()<8);
        auto key = instances.at(instance);
        check(pins.insert(key).second);
        next.pinned.push_back(key);
    });
    c.quests=std::move(next);
}

void readQuestCurrencies(Character& c, std::string const& json) {
    if (json.empty()) return;
    Document doc(json);
    auto next = c.quests;
    // Numeric categorical progression keys from the local rules. Preserve
    // rank and points verbatim, including historical progression for area 9.
    std::map<Key,int> territories;
    for (int id : {2,4,5,6,8,9,10,11,12,13,14,15,16,17,74,75})
        territories.emplace(tradeKey(std::to_string(id)),id);
    doc.rows("SELECT coalesce(json_type(?1,'$.progress'),'object')='object'",[](Row r){check(r.integer(0));});
    doc.rows(R"sql(
        SELECT key,json_extract(value,'$[0]'),json_extract(value,'$[1]'),
               type='array' AND json_array_length(value)=2
               AND json_type(value,'$[0]')='integer' AND json_type(value,'$[1]')='integer'
        FROM json_each(?1,'$.progress')
    )sql",[&](Row r){
        auto raw = r.instance(0);
        check(raw<=UINT32_MAX);
        auto key = static_cast<Key>(raw);
        if (key==tradeKey("azoth_currency")) {
            check(r.integer(3)==1 && r.integer(1)==0);
            next.azoth=r.number(2);
        } else if (territories.contains(key)) {
            check(r.integer(3)==1);
            next.standing[territories.at(key)]={r.integer(1),r.number(2)};
        }
    });
    c.quests=std::move(next);
}

} // namespace everward
