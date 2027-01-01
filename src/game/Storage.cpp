#include "game/Storage.hpp"
#include "game/ShedTransport.hpp"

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
#include <string_view>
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

// SharedDataStrm, coatlicue/newworld_vitaeeterna/regions/*/region.metadata.
// For each type-4 landmark, join its territory to the type-1 settlement key.
// Traverse regions by Y then X, retaining landmark order within each region.
// The siege slice origin, town centre and shed positions are different points.
struct FortSite {
    int territory;
    std::uint32_t visitPoi; // type-1 landmark's settlement POI, not its region
    std::string_view settlement;
    Vec3 position;
};
constexpr FortSite forts[]{
    {10,30044,"7b10936eff13ec580000000000000000",{6851.209961,1330.677612,62.924438}},
    {12,30155,"93bb43756160f2e00000000000000000",{6305.369629,3352.355713,53.653294}},
    { 6,40186,"2bb560aa58eb88810000000000000000",{8928.185547,3289.110107,70.321953}},
    { 5,50155,"9bb27bfb3cd932130000000000000000",{10986.032227,2357.097900,46.180897}},
    { 8,30253,"b325909b3cc6434f0000000000000000",{5902.479492,5428.118164,57.516472}},
    {17,20333,"9362ff0ee4934f100000000000000000",{4344.523438,4873.730957,120.192154}},
    { 2,40352,"1b3702b8a5b9b9e20000000000000000",{8913.230469,5783.515137,168.272629}},
    { 4,40300,"032ca12c446dc5820000000000000000",{8461.228516,4877.272461,180.431091}},
    {13,50257,"9b39127802edefe40000000000000000",{11017.300781,5906.705078,146.002228}},
    {15,60241,"ab2fe73ff72d84c00000000000000000",{14046.733398,4820.699219,57.624416}},
    {16,30434,"9331abf7dae54c770000000000000000",{5805.467285,7387.455566,71.078003}},
    {11,60353,"63e5ce001ef466680000000000000000",{13694.403320,6314.965332,45.882137}},
    {14,53010,"ebcae09badaee63b0000000000000000",{11507.563477,8964.926758,418.562653}}
};

bool isSettlement(std::string_view name) {
    constexpr std::string_view suffix="_settlement_01";
    return name.size()>=suffix.size() && std::ranges::equal(name.substr(name.size()-suffix.size()),suffix,
        [](char a,char b){return (a>='A' && a<='Z' ? a+32 : a)==b;});
}
} // namespace

static std::string catalog(std::filesystem::path const& path) {
    auto size = std::filesystem::file_size(path);
    require(size && size <= 32*1024*1024,"Invalid station catalog size");
    std::string doc(static_cast<std::size_t>(size),'\0');
    std::ifstream input(path,std::ios::binary);
    if (!input.read(doc.data(),static_cast<std::streamsize>(size)))
        throw std::runtime_error("Cannot read station catalog");
    return doc;
}

SettlementPhases::SettlementPhases(std::filesystem::path const& directory) {
    auto dir=std::filesystem::absolute(directory).lexically_normal();
    auto path=dir/"settlement-phases.json";
    if (dir.filename()=="phase9-rules" && !std::filesystem::exists(path))
        path=(dir/"../../../data/local/geometry/settlement-phases.json").lexically_normal();
    if (!std::filesystem::exists(path)) return;
    auto doc=catalog(path);
    Json parser;
    parser.query(doc,R"(
        SELECT json_extract(value,'$.id'),json_extract(value,'$.vertices'),
               json_extract(?1,'$.format')=1 AND json_type(?1,'$.regions')='array'
               AND json_type(value,'$.id')='integer' AND json_extract(value,'$.id') BETWEEN 1 AND 65535
               AND json_type(value,'$.vertices')='array' AND json_array_length(value,'$.vertices')>=3
        FROM json_each(?1,'$.regions')
    )",[&](Row row){
        require(row.valid(2),"Invalid settlement phase");
        auto [it,unique]=regions_.try_emplace(sqlite3_column_int(row.stmt,0));
        require(unique,"Duplicate settlement phase");
        auto& points=it->second;
        parser.query(row.text(1),R"(
            SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),type='array' AND json_array_length(value)=2
            FROM json_each(?1)
        )",[&](Row p){
            require(p.valid(2),"Invalid settlement footprint");
            points.emplace_back(p.coordinate(0),p.coordinate(1));
        });
        double area{};
        auto last=points.back();
        for (auto point:points) {
            area+=last.first*point.second-last.second*point.first;
            last=point;
        }
        require(std::isfinite(area) && area!=0,"Empty settlement footprint");
    });
    require(!regions_.empty(),"Missing settlement phases");
}

Shrines::Shrines(std::filesystem::path const& directory) {
    auto dir=std::filesystem::absolute(directory).lexically_normal();
    auto path=dir/"respawns.json";
    if (dir.filename()=="phase9-rules" && !std::filesystem::exists(path))
        path=(dir/"../../../data/local/geometry/respawns.json").lexically_normal();
    if (!std::filesystem::exists(path)) return;
    auto doc=catalog(path);
    Json parser;
    parser.query(doc,R"(
        SELECT json_extract(value,'$.id'),json_extract(value,'$.x'),json_extract(value,'$.y'),json_extract(value,'$.z'),
               json_extract(?1,'$.format')=1 AND json_type(?1,'$.points')='array'
               AND json_type(value,'$.id')='integer' AND json_extract(value,'$.id')>0
        FROM json_each(?1,'$.points')
    )",[&](Row row){
        require(row.valid(4),"Invalid respawn point");
        places_.push_back({static_cast<std::uint64_t>(sqlite3_column_int64(row.stmt,0)),
                           {row.coordinate(1),row.coordinate(2),row.coordinate(3)}});
    });
}

Shrines::Place const* Shrines::nearest(Vec3 p,double reach) const {
    auto away=[&](Place const& place){ return std::hypot(place.position.x-p.x,place.position.y-p.y); };
    auto it=std::ranges::min_element(places_,{},away);
    return it!=places_.end() && away(*it)<=reach ? &*it : nullptr;
}

Shrines::Place const* Shrines::at(std::uint64_t id) const {
    auto it=std::ranges::find(places_,id,&Place::id);
    return it==places_.end() ? nullptr : &*it;
}

std::uint32_t SettlementPhases::at(Vec3 p) const {
    std::uint32_t found{};
    for (auto const& [id,points]:regions_) {
        bool inside=false;
        auto [ax,ay]=points.back();
        for (auto [bx,by]:points) {
            if (p.x>=std::min(ax,bx) && p.x<=std::max(ax,bx) &&
                p.y>=std::min(ay,by) && p.y<=std::max(ay,by) &&
                std::abs((bx-ax)*(p.y-ay)-(by-ay)*(p.x-ax))<1e-9) {
                inside=true;
                break;
            }
            if ((ay>p.y)!=(by>p.y) && p.x<(bx-ax)*(p.y-ay)/(by-ay)+ax) inside=!inside;
            ax=bx;
            ay=by;
        }
        if (!inside) continue;
        if (found) return 0; // No verified tie-breaker for overlapping zones.
        found=id;
    }
    return found;
}

Storage::Storage(std::filesystem::path const& dir) : equipment_(dir / "equipment.json") {
    auto doc=catalog(dir/"stations.json");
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

    // A town's streaming POI, its display territory and the shed actor are
    // different identities. Join the installed marker export by actor and
    // check every physical site before publishing a destination directory.
    auto path=dir/"storage-destinations.json";
    if (!std::filesystem::exists(path)) return;
    auto directory=catalog(path);
    std::set<int> ids;
    parser.query(directory,R"(
        SELECT json_extract(value,'$.key'),json_extract(value,'$.name'),json_extract(value,'$.territory'),
               json_type(?1)='array' AND type='object' AND json_type(value,'$.territory')='integer'
               AND json_extract(value,'$.territory') BETWEEN 1 AND 65535
               AND json_type(value,'$.sheds')='array' AND json_array_length(value,'$.sheds')>0
               AND NOT EXISTS (SELECT key FROM json_each(d.value) GROUP BY key HAVING count(*)>1)
        FROM json_each(?1) d
    )",[&](Row r){
        auto key=r.text(0), label=r.text(1);
        int id=sqlite3_column_int(r.stmt,2);
        require(r.valid(3) && names_.contains(key) && ids.insert(id).second &&
                label.size()>1 && label.size()<=128 && label.front()=='@' &&
                label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_",1)==label.npos &&
                destinations_.emplace(key,Destination{id,label}).second,"Invalid storage destination");
    });
    auto remaining=sheds_;
    parser.query(directory,R"(
        SELECT json_extract(d.value,'$.key'),json_extract(p.value,'$[0]'),json_extract(p.value,'$[1]'),
               json_extract(p.value,'$[2]'),p.type='array' AND json_array_length(p.value)=3
        FROM json_each(?1) d,json_each(d.value,'$.sheds') p
    )",[&](Row r){
        auto key=r.text(0);
        Vec3 p{r.coordinate(1),r.coordinate(2),r.coordinate(3)};
        // stations.json rounds the source coordinates to the nearest mm.
        auto it=std::ranges::find_if(remaining,[&](Shed const& s) {
            return s.key==key && std::abs(s.position.x-p.x)<=0.000501 &&
                std::abs(s.position.y-p.y)<=0.000501 && std::abs(s.position.z-p.z)<=0.000501;
        });
        require(r.valid(4) && it!=remaining.end(),"Storage destination site mismatch");
        remaining.erase(it);
    });
    require(remaining.empty() && !destinations_.empty(),"Incomplete storage destination directory");

    // The type-22 outpost in region metadata has no type-12 shed. The
    // selector still sends its actor ID, even though the physical-site
    // export (and the proximity index above) deliberately exclude it.
    const std::string village="eba8eb63621a4a2f0000000000000000";
    if (auto it=names_.find(village); it!=names_.end() && it->second=="@ui_poi_abandoned_village_40062" &&
        !destinations_.contains(village) && !ids.contains(40062))
        destinations_.emplace(village,Destination{40062,it->second,false});

    // A custom catalog may reuse a territory ID for another town. Keep the
    // claim, but only attach the installed fort if both identifiers match.
    std::map<int,std::string_view> towns;
    for (auto& [key,place]:destinations_) {
        if (isSettlement(name(key))) towns.emplace(place.territory,key);
        else if (place.physical && place.territory>=10000)
            place.visitPoi=static_cast<std::uint32_t>(place.territory); // outpost label is the POI
    }
    for (auto const& site:forts) {
        auto it=towns.find(site.territory);
        if (it==towns.end() || it->second!=site.settlement) continue;
        destinations_.at(std::string(site.settlement)).visitPoi=site.visitPoi;
        claims_.push_back({site.territory,site.position});
        towns.erase(it);
    }
    for (auto const& town:towns) claims_.push_back({town.first,std::nullopt});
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

void Storage::move(Character& c, Vec3 p, std::string const& physical,std::string const& key, int slot, int count,
                   std::string const& expected, bool deposit) const {
    require(std::ranges::any_of(nearby(p),[&](Shed const& s){return s.key == physical;}),"Storage out of reach");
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
    move(c,p,key,key,slot,count,id,true);
}

void Storage::withdraw(Character& c, Vec3 p, std::string const& key, int slot, int count, std::string const& id) const {
    move(c,p,key,key,slot,count,id,false);
}

void Storage::transfer(Character& c,Vec3 p,ShedTransport const& session,bool deposit,
                       int slot,int count,std::string const& expected) const {
    require(session.canTransfer() && session.belongsTo(c),"Inactive storage selection");
    if (session.physical()!=session.shown()) {
        auto town=destinations_.find(session.shown());
        require(town!=destinations_.end() && town->second.physical,"Inaccessible destination");
    }
    move(c,p,session.physical(),session.shown(),slot,count,expected,deposit);
}

} // namespace everward
