#include "game/Loot.hpp"
#include "game/Inventory.hpp"
#include "game/Levels.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>

namespace everward {
namespace {
void check(bool ok, char const* reason = "Invalid loot rules") {
    if (!ok) throw std::invalid_argument(reason);
}

// Parse local JSON documents at startup only. A roll never executes SQL.
struct Row {
    sqlite3_stmt* stmt;
    bool missing(int col) const { return sqlite3_column_type(stmt,col) == SQLITE_NULL; }
    int integer(int col, int low, int high) const {
        auto n = sqlite3_column_int64(stmt,col);
        check(sqlite3_column_type(stmt,col) == SQLITE_INTEGER && n >= low && n <= high);
        return static_cast<int>(n);
    }
    double chance(int col) const {
        auto kind = sqlite3_column_type(stmt,col);
        auto n = sqlite3_column_double(stmt,col);
        check((kind == SQLITE_INTEGER || kind == SQLITE_FLOAT) && n > 0 && n <= 1);
        return n;
    }
    std::string text(int col) const {
        check(sqlite3_column_type(stmt,col) == SQLITE_TEXT);
        auto value = reinterpret_cast<char const*>(sqlite3_column_text(stmt,col));
        check(value && *value && std::char_traits<char>::length(value) ==
              static_cast<std::size_t>(sqlite3_column_bytes(stmt,col)));
        return value;
    }
    int key() const {
        auto s = text(0);
        int n{};
        auto [end,ec] = std::from_chars(s.data(),s.data()+s.size(),n);
        check(ec == std::errc{} && end == s.data()+s.size() && n > 0 && s == std::to_string(n));
        return n;
    }
};

struct Document {
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db{nullptr,sqlite3_close};
    std::string bytes;
    explicit Document(std::filesystem::path const& path) {
        auto n = std::filesystem::file_size(path);
        check(n && n <= 32*1024*1024);
        bytes.resize(static_cast<std::size_t>(n));
        std::ifstream in(path,std::ios::binary);
        check(in.read(bytes.data(),static_cast<std::streamsize>(n)) && bytes.find('\0') == bytes.npos);
        sqlite3* raw{};
        int rc = sqlite3_open(":memory:",&raw);
        db.reset(raw);
        check(rc == SQLITE_OK,"Cannot open loot parser");
    }
    void rows(char const* sql, auto read) const {
        sqlite3_stmt* raw{};
        check(sqlite3_prepare_v2(db.get(),sql,-1,&raw,nullptr) == SQLITE_OK,"Loot requires SQLite JSON support");
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
        check(sqlite3_bind_text(raw,1,bytes.data(),static_cast<int>(bytes.size()),SQLITE_STATIC) == SQLITE_OK);
        int rc;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) read(Row{raw});
        check(rc == SQLITE_DONE,"Malformed loot document");
    }
};

using Tags = std::set<std::string>;
struct Source {
    std::string table;
    double chance{};
    Tags tags;
    std::set<int> levels;
};
struct Entry {
    std::string target;
    int threshold{}, low{}, high{};
};
struct Table {
    bool choose{};
    int maximum{};
    std::string condition;
    std::vector<Entry> entries;
};
struct Candidate {
    int definition{}, count{}, low{}, high{}, playerLow{}, playerHigh{};
    Tags tags;
};
struct ItemRule {
    int stack{}, score{};
    bool fixed{};
};

template<typename T>
T const& choose(std::vector<T> const& choices, std::mt19937& rng) {
    return choices[std::uniform_int_distribution<std::size_t>(0,choices.size()-1)(rng)];
}
} // namespace

struct Loot::Rules {
    Levels levels;
    EquipmentRules inventory;
    std::string id, source;
    std::map<std::string,Source> creatures;
    std::map<std::string,Table> tables;
    std::map<std::string,std::vector<Candidate>> buckets;
    std::map<std::string,int> names;
    std::map<int,ItemRule> items;
    std::map<int,int> scores;

    explicit Rules(std::filesystem::path const& dir)
        : levels(dir / "levels.json"), inventory(dir / "equipment.json") {
        Document doc(dir / "loot.json");
        doc.rows(R"(SELECT json_extract(?1,'$.id'),json_extract(?1,'$.source'),
            json_type(?1,'$.version')='integer' AND json_extract(?1,'$.version')=1
            AND json_type(?1,'$.tables')='object' AND json_type(?1,'$.buckets')='object'
            AND json_type(?1,'$.rules')='object' AND json_type(?1,'$.items')='array'
            AND NOT EXISTS (SELECT key FROM json_tree(?1) GROUP BY parent,key HAVING count(*)>1))",
            [&](Row r) {
                id = r.text(0);
                source = r.text(1);
                check(validUuid(id) && validUuid(source) && r.integer(2,0,1) == 1,"Invalid loot catalog");
            });
        doc.rows(R"(SELECT json_extract(value,'$.item'),json_extract(value,'$.index'),
                    json_extract(value,'$.stack') FROM json_each(?1,'$.items'))", [&](Row r) {
            auto name = r.text(0);
            int index = r.integer(1,1,1048575);
            check(!name.starts_with('[') && names.emplace(name,index).second);
            check(items.emplace(index,ItemRule{r.integer(2,1,10000)}).second);
        });
        readGear(Document(dir / "gear.json"));
        readBuckets(doc);
        readTables(doc);
        readSources(doc);
        check(!creatures.empty() && !tables.empty() && !items.empty());
    }

    void readGear(Document const& gear) {
        gear.rows(R"(SELECT key,json_extract(value,'$.score'),json_extract(value,'$.fixed')
                     FROM json_each(?1,'$.items'))", [&](Row r) {
            auto it = items.find(r.key());
            if (it == items.end()) return;
            auto& item = it->second;
            item.score = r.integer(1,0,1000);
            item.fixed = !r.missing(2) && r.integer(2,0,1);
            check(!item.score || item.stack == 1);
        });
        gear.rows(R"(SELECT key,json_extract(value,'$.loot') FROM json_each(?1,'$.levels'))", [&](Row r) {
            check(scores.emplace(r.key(),r.integer(1,1,1000)).second);
        });
        check(!scores.empty() && scores.rbegin()->first - scores.begin()->first + 1 == static_cast<int>(scores.size()),
              "Missing gear drop scores");
    }

    void readSources(Document const& doc) {
        doc.rows(R"(SELECT key,json_extract(value,'$.table'),json_extract(value,'$.chance'),
                    json_type(value,'$.tags')='array' AND json_type(value,'$.levels')='array'
                    AND json_array_length(value,'$.levels')>0 AND json_type(value,'$.chance') IN ('real','integer')
                    FROM json_each(?1,'$.rules'))", [&](Row r) {
            auto& rule = creatures[r.text(0)];
            rule.table = r.text(1);
            rule.chance = r.chance(2);
            check(r.integer(3,0,1) && tables.contains(rule.table));
        });
        doc.rows(R"(SELECT c.key,t.value,t.type FROM json_each(?1,'$.rules') c,json_each(c.value,'$.tags') t)",
            [&](Row r) {
                check(r.text(2) == "text");
                creatures.at(r.text(0)).tags.insert(r.text(1));
            });
        doc.rows(R"(SELECT c.key,l.value,l.type FROM json_each(?1,'$.rules') c,json_each(c.value,'$.levels') l)",
            [&](Row r) {
                check(r.text(2) == "integer");
                creatures.at(r.text(0)).levels.insert(r.integer(1,1,1000));
            });
    }

    void readBuckets(Document const& doc) {
        doc.rows("SELECT key,type FROM json_each(?1,'$.buckets')", [&](Row r) {
            check(r.text(1) == "array");
            buckets.try_emplace(r.text(0));
        });
        doc.rows(R"(SELECT b.key,json_extract(e.value,'$.item'),json_extract(e.value,'$.count'),
            json_extract(e.value,'$.low'),json_extract(e.value,'$.high'),
            json_extract(e.value,'$.player[0]'),json_extract(e.value,'$.player[1]'),
            json_type(e.value,'$.tags')='array' AND (json_type(e.value,'$.player') IS NULL
              OR json_array_length(e.value,'$.player')=2)
            FROM json_each(?1,'$.buckets') b,json_each(b.value) e ORDER BY b.key,e.key)", [&](Row r) {
            auto& item = buckets.at(r.text(0)).emplace_back();
            check(r.integer(7,0,1) && names.contains(r.text(1)));
            item.definition = names.at(r.text(1));
            item.count = r.integer(2,1,100);
            item.low = r.integer(3,0,1000);
            item.high = r.integer(4,item.low,1000);
            item.playerLow = r.missing(5) ? 0 : r.integer(5,0,1000);
            item.playerHigh = r.missing(6) ? 1000 : r.integer(6,item.playerLow,1000);
        });
        doc.rows(R"(SELECT b.key,e.key,t.value,t.type FROM json_each(?1,'$.buckets') b,
                    json_each(b.value) e,json_each(e.value,'$.tags') t)", [&](Row r) {
            check(r.text(3) == "text");
            auto index = static_cast<std::size_t>(r.integer(1,0,1000000));
            buckets.at(r.text(0)).at(index).tags.insert(r.text(2));
        });
    }

    void readTables(Document const& doc) {
        doc.rows(R"(SELECT key,json_extract(value,'$.mode'),json_extract(value,'$.maximum'),
                    json_extract(value,'$.condition'),json_type(value,'$.entries')='array'
                    AND json_array_length(value,'$.entries') BETWEEN 1 AND 64
                    FROM json_each(?1,'$.tables'))", [&](Row r) {
            auto& table = tables[r.text(0)];
            table.choose = r.text(1) == "OR";
            check((table.choose || r.text(1) == "AND") && r.integer(4,0,1));
            table.maximum = r.integer(2,0,100000000);
            if (!r.missing(3)) table.condition = r.text(3);
        });
        doc.rows(R"(SELECT t.key,json_extract(e.value,'$.target'),json_extract(e.value,'$.threshold'),
                    json_extract(e.value,'$.low'),json_extract(e.value,'$.high'),
                    json_type(e.value,'$.target') IN ('null','text')
                    FROM json_each(?1,'$.tables') t,json_each(t.value,'$.entries') e ORDER BY t.key,e.key)", [&](Row r) {
            auto& table = tables.at(r.text(0));
            auto& e = table.entries.emplace_back();
            e.threshold = r.integer(2,0,table.maximum ? table.maximum : 1000);
            e.low = r.integer(3,1,100);
            e.high = r.integer(4,e.low,100);
            check(r.integer(5,0,1));
            if (r.missing(1)) return; // A null outcome still occupies its roll interval.
            e.target = r.text(1);
            if (names.contains(e.target)) return;
            check(e.high == 1 && ((e.target.starts_with("[LTID]") && tables.contains(e.target.substr(6))) ||
                                  (e.target.starts_with("[LBID]") && buckets.contains(e.target.substr(6)))),
                  "Unresolved loot link");
        });
        for (auto const& [key,table] : tables) {
            int remaining = 64;
            validate(table,0,remaining);
        }
    }

    // Bound both emitted rows and total traversal, including cyclic data.
    int validate(Table const& table, int depth, int& remaining) const {
        check(depth <= 8 && --remaining >= 0,"Excessive loot branches or cycle");
        int size = 0;
        for (auto const& e : table.entries) {
            if (e.target.empty()) continue;
            int n = e.target.starts_with("[LTID]") ? validate(tables.at(e.target.substr(6)),depth+1,remaining) : 1;
            size = table.choose ? std::max(size,n) : size+n;
        }
        check(size <= 64,"Excessive drop count");
        return size;
    }

    int score(int index, int level) const {
        auto& item = items.at(index);
        if (!item.score || item.fixed) return item.score;
        return scores.at(std::clamp(level,scores.begin()->first,scores.rbegin()->first));
    }

    void visit(Table const& table, Tags const& tags, int level, int player,
               std::mt19937& rng, std::vector<Drop>& result) const {
        auto& condition = table.condition;
        auto threshold = [&]() {
            if (condition == "Level") return player;
            if (condition == "EnemyLevel" || condition == "MinContLevel") return level;
            return table.maximum ? std::uniform_int_distribution<int>(0,table.maximum-1)(rng) : 0;
        };
        if (!condition.empty() && condition != "GlobalMod" && condition != "Level" &&
            condition != "EnemyLevel" && condition != "MinContLevel" && !tags.contains(condition)) return;

        std::vector<Entry const*> hits;
        if (table.choose) {
            int draw = threshold(), best = -1;
            for (auto& e : table.entries) {
                if (e.threshold > draw || e.threshold < best) continue;
                if (e.threshold > best) hits.clear();
                best = e.threshold;
                hits.push_back(&e);
            }
            if (hits.size() > 1) hits = {choose(hits,rng)};
        } else {
            for (auto& e : table.entries)
                if (e.threshold <= threshold()) hits.push_back(&e);
        }
        for (auto* e : hits) {
            auto& target = e->target;
            if (target.empty()) continue;
            if (target.starts_with("[LTID]")) {
                visit(tables.at(target.substr(6)),tags,level,player,rng,result);
            } else if (target.starts_with("[LBID]")) {
                std::vector<Candidate const*> eligible;
                for (auto& row : buckets.at(target.substr(6))) {
                    if (level >= row.low && level <= row.high && player >= row.playerLow && player <= row.playerHigh &&
                        std::ranges::includes(tags,row.tags)) eligible.push_back(&row);
                }
                if (!eligible.empty()) {
                    auto* row = choose(eligible,rng);
                    result.push_back({row->definition,row->count,score(row->definition,level)});
                }
            } else {
                auto index = names.at(target);
                result.push_back({index,std::uniform_int_distribution<int>(e->low,e->high)(rng),score(index,level)});
            }
        }
    }
};

Loot::Loot(std::filesystem::path const& dir) : rules_(std::make_shared<Rules>(dir)) {}
std::string const& Loot::identity() const { return rules_->id; }
std::string const& Loot::source() const { return rules_->source; }

std::vector<Drop> Loot::roll(std::string const& base, int level, Character const& c, std::mt19937& rng) const {
    auto it = rules_->creatures.find(base);
    if (it == rules_->creatures.end() || !it->second.levels.contains(level)) return {};
    auto& rule = it->second;
    if (!std::bernoulli_distribution(rule.chance)(rng)) return {};
    std::vector<Drop> result;
    rules_->visit(rules_->tables.at(rule.table),rule.tags,level,rules_->levels.level(c)-1,rng,result);
    return result;
}

void Loot::take(Character& c, Drop const& drop) const { take(c,std::vector<Drop>{drop}); }

void Loot::take(Character& c, std::vector<Drop> const& drops) const {
    check(!drops.empty() && drops.size() <= 64,"Missing or excessive loot");
    auto staged = c.inventory;
    for (auto& drop : drops) {
        check(rules_->items.contains(drop.definition) && drop.count > 0 && drop.count <= 100,"Invalid drop");
        auto const& item = rules_->items.at(drop.definition);
        if (item.fixed || !item.score) check(drop.score == item.score,"Invalid fixed drop score");
        else check(std::ranges::any_of(rules_->scores,[&](auto& row){ return row.second == drop.score; }),
                   "Invalid leveled drop score");

        if (!drop.score) {
            rules_->inventory.grant(staged,drop.definition,drop.count);
            continue;
        }
        // Scored equipment has a stack limit of one. Preserve all pre-existing instances.
        auto before = staged.bag;
        rules_->inventory.grant(staged,drop.definition,drop.count);
        for (auto& [slot,added] : staged.bag) {
            if (before.contains(slot)) continue;
            added.score = drop.score;
            if (initialize_) initialize_(added);
        }
    }
    rules_->inventory.validate(staged);
    c.inventory = std::move(staged);
}
} // namespace everward
