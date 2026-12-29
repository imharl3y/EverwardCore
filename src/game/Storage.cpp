#include "game/Storage.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace everward {
namespace {
void require(bool valid, char const* message = "Invalid storage document") {
    if (!valid) throw std::invalid_argument(message);
}

struct Row {
    sqlite3_stmt* stmt;
    std::string text(int i) const {
        require(sqlite3_column_type(stmt,i) == SQLITE_TEXT);
        auto p = reinterpret_cast<char const*>(sqlite3_column_text(stmt,i));
        if (!p) throw std::bad_alloc();
        std::string value(p,static_cast<std::size_t>(sqlite3_column_bytes(stmt,i)));
        require(!value.empty() && value.find('\0') == value.npos);
        return value;
    }
    double coordinate(int i) const {
        auto kind = sqlite3_column_type(stmt,i);
        require(kind == SQLITE_FLOAT || kind == SQLITE_INTEGER);
        double n = sqlite3_column_double(stmt,i);
        require(std::isfinite(n));
        return n;
    }
    bool valid(int i) const {
        return sqlite3_column_type(stmt,i) == SQLITE_INTEGER && sqlite3_column_int64(stmt,i) == 1;
    }
};

struct Json {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr,sqlite3_close};
    Json() {
        sqlite3* raw = nullptr;
        int rc = sqlite3_open(":memory:",&raw);
        db.reset(raw);
        if (rc != SQLITE_OK) throw std::runtime_error("Cannot initialize storage parser");
    }

    void query(std::string const& doc, char const* sql, auto visit) const {
        require(doc.size() <= 32*1024*1024 && doc.find('\0') == doc.npos);
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db.get(),sql,-1,&raw,nullptr) != SQLITE_OK)
            throw std::runtime_error("Storage requires SQLite JSON support");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
        require(sqlite3_bind_text(raw,1,doc.data(),static_cast<int>(doc.size()),SQLITE_STATIC) == SQLITE_OK);
        int rc;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) visit(Row{raw});
        require(rc == SQLITE_DONE);
    }
};

bool matches(Item const& a, Item const& b) {
    return std::tie(a.definition,a.durability,a.score,a.flags,a.perks,a.x32) ==
           std::tie(b.definition,b.durability,b.score,b.flags,b.perks,b.x32);
}

double distance(Vec3 p, Shed const& shed) {
    return std::hypot(p.x - shed.position.x, p.y - shed.position.y);
}
} // namespace

Storage::Storage(std::filesystem::path const& dir) : equipment_(dir / "equipment.json") {
    auto path = dir / "stations.json";
    auto size = std::filesystem::file_size(path);
    require(size && size <= 32*1024*1024,"Invalid station catalog size");
    std::string doc(static_cast<std::size_t>(size),'\0');
    std::ifstream input(path,std::ios::binary);
    if (!input.read(doc.data(),static_cast<std::streamsize>(size)))
        throw std::runtime_error("Cannot read station catalog");
    Json parser;
    parser.query(doc,R"(
        SELECT json_type(?1,'$.format')='integer' AND json_extract(?1,'$.format')=1
           AND json_type(?1,'$.settlements')='array'
           AND NOT EXISTS (SELECT key FROM json_each(?1) GROUP BY key HAVING count(*)>1)
    )", [](Row r){ require(r.valid(0),"Invalid settlement catalog"); });
    parser.query(doc,R"(
        SELECT json_extract(value,'$.key'),json_extract(value,'$.name'),
           type='object' AND json_type(value,'$.sheds')='array'
           AND NOT EXISTS (SELECT key FROM json_each(s.value) GROUP BY key HAVING count(*)>1),
           json_extract(value,'$.x'),json_extract(value,'$.y'),json_extract(value,'$.z')
        FROM json_each(?1,'$.settlements') s
    )", [&](Row r){
        auto key = r.text(0);
        require(r.valid(2) && key.size()==32 && key.find_first_not_of("0123456789abcdef")==key.npos &&
                names_.emplace(key,r.text(1)).second,"Invalid or duplicate settlement");
        if (sqlite3_column_type(r.stmt,3)!=SQLITE_NULL)
            markers_.emplace(key,Vec3{r.coordinate(3),r.coordinate(4),r.coordinate(5)});
    });
    parser.query(doc,R"(
        SELECT json_extract(s.value,'$.key'),json_extract(p.value,'$[0]'),json_extract(p.value,'$[1]'),
               json_extract(p.value,'$[2]'), p.type='array' AND json_array_length(p.value)=3
               AND NOT EXISTS (SELECT 1 FROM json_each(p.value) WHERE type NOT IN ('real','integer'))
        FROM json_each(?1,'$.settlements') s, json_each(s.value,'$.sheds') p
    )", [&](Row r){
        auto key = r.text(0);
        require(r.valid(4),"Invalid storage shed");
        sheds_.push_back({key,name(key),{r.coordinate(1),r.coordinate(2),r.coordinate(3)}});
    });
}

std::string const& Storage::name(std::string const& key) const {
    auto town = names_.find(key);
    require(town != names_.end(),"Unknown settlement");
    return town->second;
}

std::vector<Shed> Storage::nearby(Vec3 p, double radius) const {
    require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
            radius >= 0 && std::isfinite(radius),"Invalid shed search");
    std::vector<Shed> result;
    for (auto& shed : sheds_) if (distance(p,shed) <= radius) result.push_back(shed);
    std::ranges::stable_sort(result,{},[&](Shed const& shed){ return distance(p,shed); });
    return result;
}

void Storage::validate(Character const& c) const {
    equipment_.validate(c.inventory);
    std::set<std::string_view> ids;
    auto remember = [&](auto const& items) {
        for (auto& [slot,item] : items)
            require(ids.insert(item.instance).second,"Duplicate stored item instance");
    };
    remember(c.inventory.bag);
    remember(c.inventory.worn);
    remember(c.inventory.reserve);
    for (auto& [key,items] : c.storage) {
        (void)name(key);
        require(!items.empty() && items.rbegin()->first < limit,"Invalid storage slot");
        equipment_.validate(Inventory{items,{},{}});
        remember(items);
    }
}

void Storage::read(Character& c, std::string const& doc) const {
    if (doc.empty()) return;
    Json parser;
    parser.query(doc,R"(
        SELECT json_type(?1)='object' AND json_type(?1,'$.storages')='object'
            AND json_extract(?1,'$.item_index')='current'
            AND NOT EXISTS (SELECT key FROM json_each(?1) GROUP BY key HAVING count(*)>1)
            AND NOT EXISTS (SELECT key FROM json_each(?1,'$.storages') GROUP BY key HAVING count(*)>1)
    )", [](Row r){require(r.valid(0),"Expected current storage item numbering");});

    // Reuse the inventory decoder, normalizing the storage location (-1)
    // to the actual slot index only after checking the original field.
    Character next = c;
    next.storage.clear();
    parser.query(doc,R"(
        SELECT key,value,type='array' AND json_array_length(value)<=500
        FROM json_each(?1,'$.storages')
    )", [&](Row r){
        require(r.valid(2));
        auto key = r.text(0);
        (void)name(key);
        std::string bag = R"({"version":1,"owned":{},"bag":[)";
        bool first = true;
        parser.query(r.text(1),R"(
            SELECT json_set(value,'$.c502',key),
                   type='object' AND json_type(value,'$.c502')='integer' AND json_extract(value,'$.c502')=-1
            FROM json_each(?1) ORDER BY key
        )", [&](Row item){
            require(item.valid(1),"Invalid stored item position");
            if (!first) bag += ',';
            first = false;
            bag += item.text(0);
        });
        auto items = readInventory(bag + "]}",{}).bag;
        if (!items.empty()) next.storage.emplace(key,std::move(items));
    });
    validate(next);
    c.storage.swap(next.storage);
}

void Storage::move(Character& c, Vec3 p, std::string const& key, int slot, int count,
                   std::string const& expected, bool deposit) const {
    require(std::ranges::any_of(nearby(p),[&](Shed const& s){return s.key == key;}),"Storage out of reach");
    validate(c);
    Character next = c;
    auto& storage = next.storage[key];
    auto& bag = next.inventory.bag;
    auto& from = deposit ? bag : storage;
    auto& to = deposit ? storage : bag;
    auto src = from.find(slot);
    require(src != from.end() && src->second.instance == expected,"Item is no longer there");
    auto item = src->second;
    int cap = equipment_.stack(item.definition);
    require(count > 0 && count <= item.count,"Invalid transfer quantity");
    if (count < item.count) {
        require(cap > 1,"Cannot split item without a stack rule");
        src->second.count -= count;
        item.instance = newUuid();
    } else from.erase(src);

    // Merge only stacks whose instance-independent metadata all agree.
    // Unknown definitions can move intact but never gain a guessed stack cap.
    if (cap > 1) {
        for (auto& [index,dest] : to) {
            if (!count) break;
            if (!matches(item,dest)) continue;
            auto n = std::min(count,cap-dest.count);
            count -= n;
            dest.count += n;
        }
    }
    if (count) {
        int free = 0;
        while (to.contains(free)) ++free;
        require(free < (deposit ? limit : 501),deposit ? "Storage is full" : "Bag is full");
        item.count = count;
        to.emplace(free,std::move(item));
    }
    if (storage.empty()) next.storage.erase(key);
    validate(next);
    c.inventory.bag.swap(next.inventory.bag);
    c.storage.swap(next.storage);
}

void Storage::deposit(Character& c, Vec3 p, std::string const& key, int slot, int count, std::string const& id) const {
    move(c,p,key,slot,count,id,true);
}

void Storage::withdraw(Character& c, Vec3 p, std::string const& key, int slot, int count, std::string const& id) const {
    move(c,p,key,slot,count,id,false);
}

} // namespace everward
