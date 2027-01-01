#include "game/Population.hpp"
#include "game/CreatureMotion.hpp"
#include "game/Character.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <tuple>
#include <cmath>
#include <fstream>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {

void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid population catalog");
}

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Connection openCatalog(std::filesystem::path const& directory) {
    auto path = directory / "population.sqlite";
    check(std::filesystem::is_regular_file(path));
    sqlite3* raw{};
    auto file = std::filesystem::absolute(path).u8string();
    check(file.find(u8'\0') == file.npos);
    auto result = sqlite3_open_v2(reinterpret_cast<char const*>(file.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
    Connection db(raw, sqlite3_close);
    check(result == SQLITE_OK);
    check(sqlite3_exec(raw, "PRAGMA trusted_schema=OFF; BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK);
    return db;
}

class Query {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr,sqlite3_finalize};
public:
    Query(Connection const& db, std::string const& sql) {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(db.get(),sql.c_str(),-1,&stmt,nullptr) == SQLITE_OK);
        stmt_.reset(stmt);
    }

    void key(std::int64_t id) const {
        sqlite3_reset(stmt_.get());
        check(sqlite3_bind_int64(stmt_.get(),1,id) == SQLITE_OK);
    }

    void catalog(std::string const& data) const {
        check(sqlite3_bind_text(stmt_.get(),1,data.data(),static_cast<int>(data.size()),SQLITE_STATIC)==SQLITE_OK);
    }

    void region(Vec3 center, double radius) const {
        sqlite3_reset(stmt_.get());
        int i = 0;
        for (double v : {center.x-radius,center.x+radius,center.y-radius,center.y+radius})
            check(sqlite3_bind_double(stmt_.get(),++i,v) == SQLITE_OK);
    }

    bool next() const {
        int rc = sqlite3_step(stmt_.get());
        check(rc == SQLITE_DONE || rc == SQLITE_ROW);
        return rc == SQLITE_ROW;
    }

    std::string text(int i) const {
        auto* s = stmt_.get();
        check(sqlite3_column_type(s,i) == SQLITE_TEXT);
        auto bytes = sqlite3_column_bytes(s,i);
        auto* str = reinterpret_cast<char const*>(sqlite3_column_text(s,i));
        check(str && bytes > 0 && bytes <= 255);
        std::string value(str,static_cast<std::size_t>(bytes));
        check(value.find('\0') == value.npos);
        return value;
    }

    std::int64_t id() const {
        check(sqlite3_column_type(stmt_.get(),0) == SQLITE_INTEGER);
        auto value = sqlite3_column_int64(stmt_.get(),0);
        check(value > 0);
        return value;
    }

    int integer(int i, int low, int high) const {
        check(sqlite3_column_type(stmt_.get(),i) == SQLITE_INTEGER);
        auto value = sqlite3_column_int64(stmt_.get(),i);
        check(value >= low && value <= high);
        return static_cast<int>(value);
    }

    double number(int i, double low, double high) const {
        int type = sqlite3_column_type(stmt_.get(),i);
        check(type == SQLITE_FLOAT || type == SQLITE_INTEGER);
        auto value = sqlite3_column_double(stmt_.get(),i);
        check(value >= low && value <= high);
        return value;
    }

    Vec3 position(int i) const {
        return {number(i,-1e7,1e7), number(i+1,-1e7,1e7), number(i+2,-1e7,1e7)};
    }
};

std::string const fields =
    "SELECT s.id,base,level,x,y,z,hostile,prey,civilian,yaw,walk,run,sight,cone,combatSight,combatCone,"
    "leash,ambientLeash,respawnTicks,windupTicks,alertTicks,pathMode,behavior ";

} // namespace

// The world thread reuses the same read transaction and prepared statements.
// Only routes in the selected region are materialized.
struct Population::Index {
    Connection db;
    Query byId, region, route;
    std::string identity;
    std::map<int,double> adjustments;
    std::optional<int> deadlyGap;
    std::set<std::string> deadlyEffects;
    struct Variant { CreatureMotion motion; GroupAggro group; CreatureMoves moves; double radius{}; Finisher finisher{}; };
    std::map<std::int64_t,Variant> profiles;
    // Catalog data is immutable for this read transaction. Cache only checked
    // placements (including patrol routes). A collision replaces one entry,
    // while any current observer still owns its selected placements.
    mutable std::array<Placement,512> cache{};

    explicit Index(std::filesystem::path const& directory)
        : db(openCatalog(directory)),
          byId(db,fields + "FROM spawns s WHERE s.id=?"),
          region(db,fields + "FROM bounds b CROSS JOIN spawns s ON s.id=b.id "
                 "WHERE b.x1>=? AND b.x0<=? AND b.y1>=? AND b.y0<=?"),
          route(db,"SELECT seq,x,y,z FROM waypoints WHERE spawn=? ORDER BY seq") {
        Query meta(db,"SELECT format,id FROM metadata LIMIT 2");
        check(meta.next() && meta.integer(0,1,1) == 1);
        identity = meta.text(1);
        check(validUuid(identity) && !meta.next());
        Query vision(db,"SELECT gap,delta FROM vision");
        while (vision.next())
            check(adjustments.emplace(vision.integer(0,-1000,1000),vision.number(1,-1000,1000)).second);
        readOutright(directory/"outright.json");
        // The simulator and NativeActors must select the same variant.
        // Read once at startup. No asset scans or parsing in the AI tick.
        auto root=directory.lexically_normal();
        auto path=root/"creatures.json";
        if (!std::filesystem::exists(path) && root.filename()=="phase9-rules")
            path=(std::filesystem::absolute(root)/"../../../data/local/geometry/creatures.json").lexically_normal();
        if (!std::filesystem::exists(path)) return;
        auto size=std::filesystem::file_size(path);
        check(size>0 && size<=32*1024*1024);
        std::string data(static_cast<std::size_t>(size),'\0');
        std::ifstream in(path,std::ios::binary);
        check(bool(in.read(data.data(),static_cast<std::streamsize>(size))));
        // m_groupAggroDistance and m_groupAggroShareCap belong to the
        // selected slice. Absent or disabled settings never enable sharing.
        std::map<std::string,GroupAggro> groups;
        Query senses(db,R"sql(
            SELECT key,json_extract(value,'$.sense.group[0]'),json_extract(value,'$.sense.group[1]')
            FROM json_each(?1,'$.slices')
            WHERE type='object' AND json_type(value,'$.sense.group[0]') IN ('integer','real')
                AND json_type(value,'$.sense.group[1]')='integer'
        )sql");
        senses.catalog(data);
        while (senses.next())
            groups.emplace(senses.text(0),GroupAggro{senses.number(1,0,512),senses.integer(2,0,1000)});
        std::map<std::string,double> radii;
        Query shapes(db,R"sql(
            SELECT key,json_extract(value,'$.radius') FROM json_each(?1,'$.slices')
            WHERE type='object' AND json_type(value,'$.radius') IN ('integer','real')
        )sql");
        shapes.catalog(data);
        while (shapes.next()) radii.emplace(shapes.text(0),shapes.number(1,0,512));
        auto finishers=finishing(path.parent_path(),root);
        Query variants(db,R"sql(
            SELECT CAST(key AS INTEGER),json_extract(value,'$[' ||
                (CAST(key AS INTEGER) % json_array_length(value)) || ']')
            FROM json_each(?1,'$.spawns') WHERE type='array' AND json_array_length(value)>0
        )sql");
        variants.catalog(data);
        while (variants.next()) {
            auto name=variants.text(1);
            Variant v{creatureMotion(name),{},creatureMoves(name)};
            if (auto i=groups.find(name);i!=groups.end()) v.group=i->second;
            if (auto i=radii.find(name);i!=radii.end()) v.radius=i->second;
            if (auto i=finishers.find(name);i!=finishers.end()) v.finisher=i->second;
            if (v.motion.ambientSpeed>0 || v.group.distance>0 || v.moves.count || v.radius>0 || v.finisher)
                profiles.emplace(variants.id(),v);
        }
    }

    // tools/outright_rules.py writes it. Without the file everybody lies down first.
    void readOutright(std::filesystem::path const& path) {
        if (!std::filesystem::exists(path)) return;
        auto size=std::filesystem::file_size(path);
        check(size>0 && size<=1024*1024);
        std::string data(static_cast<std::size_t>(size),'\0');
        std::ifstream in(path,std::ios::binary);
        check(bool(in.read(data.data(),static_cast<std::streamsize>(size))));
        Query levels(db,"SELECT json_extract(?1,'$.format'),json_extract(?1,'$.levels')");
        levels.catalog(data);
        check(levels.next() && levels.integer(0,1,1)==1);
        deadlyGap=levels.integer(1,1,1000);
        Query effects(db,"SELECT value FROM json_each(?1,'$.effects')");
        effects.catalog(data);
        while (effects.next()) deadlyEffects.insert(effects.text(0));
    }

    // tools/finisher_rules.py writes them. Without the file every creature
    // leaves a fallen player alone.
    std::map<std::string,Finisher> finishing(std::filesystem::path const& beside,std::filesystem::path const& root) const {
        std::map<std::string,Finisher> out;
        auto path=root/"finishers.json";
        if (!std::filesystem::exists(path)) path=beside/"finishers.json";
        if (!std::filesystem::exists(path)) return out;
        auto size=std::filesystem::file_size(path);
        check(size>0 && size<=4*1024*1024);
        std::string data(static_cast<std::size_t>(size),'\0');
        std::ifstream in(path,std::ios::binary);
        check(bool(in.read(data.data(),static_cast<std::streamsize>(size))));
        // 134 kinds name their move and not how long they wait. What the game
        // then takes is in its server's files. ESTIMATE: what most kinds say.
        constexpr double soonest=3,latest=6;
        Query rows(db,R"sql(
            SELECT key,ifnull(json_extract(value,'$.fragment'),0),ifnull(json_extract(value,'$.action'),0),
                ifnull(json_extract(value,'$.blow'),0),ifnull(json_extract(value,'$.min'),-1),
                ifnull(json_extract(value,'$.max'),-1),ifnull(json_extract(value,'$.range'),0)
            FROM json_each(?1,'$.slices') WHERE type='object'
        )sql");
        rows.catalog(data);
        while (rows.next()) {
            auto ticks=[](double seconds) { return static_cast<int>(std::lround(seconds*30)); };
            auto least=rows.number(4,-1,60),most=rows.number(5,-1,60);
            if (least<0) least=most<0 ? soonest : std::min(soonest,most);
            if (most<0) most=std::max(least,latest);
            Finisher f{static_cast<unsigned>(rows.integer(1,0,65535)),static_cast<unsigned>(rows.integer(2,0,65535)),
                       ticks(rows.number(3,0,10)),ticks(std::min(least,most)),std::max(1,ticks(std::max(least,most))),
                       rows.number(6,0,64)};
            out.emplace(rows.text(0),f);
        }
        return out;
    }

    Spawn read(Query const& row) const {
        constexpr double tau = 2 * std::numbers::pi;
        Spawn s;
        s.key = row.id();
        if (auto it=profiles.find(s.key);it!=profiles.end()) {
            s.motion=it->second.motion;
            s.group=it->second.group;
            s.moves=it->second.moves;
            s.radius=it->second.radius;
            s.finisher=it->second.finisher;
        }
        s.base = row.text(1);
        s.level = row.integer(2,0,1000);
        s.home = row.position(3);
        s.hostile = row.integer(6,0,1) != 0;
        s.prey = row.integer(7,0,1) != 0;
        s.civilian = row.integer(8,0,1) != 0;
        s.yaw = row.number(9,-tau,tau);
        s.walk = row.number(10,0,100);
        s.run = row.number(11,0,100);
        s.sight = row.number(12,0,512);
        s.cone = row.number(13,0,tau);
        s.combatSight = row.number(14,0,512);
        s.combatCone = row.number(15,0,tau);
        s.leash = row.number(16,0,1000);
        s.ambientLeash = row.number(17,0,1000);
        s.respawnTicks = row.integer(18,0,30*86400);
        s.windupTicks = row.integer(19,0,120);
        s.alertTicks = row.integer(20,0,36000);
        s.pathMode = row.integer(21,-1,3);
        s.behavior = row.text(22);
        check((s.level == 0) == s.civilian && !(s.hostile && s.prey));
        check(!s.civilian || (!s.hostile && !s.prey && s.behavior == "stand"));
        check(s.behavior == "stand" || s.behavior == "patrol" || s.behavior == "wander");
        if (s.behavior == "patrol") {
            route.key(s.key);
            while (route.next()) {
                check(route.integer(0,0,255) == static_cast<int>(s.patrol.size()));
                s.patrol.push_back(route.position(1));
            }
            check(!s.patrol.empty());
        }
        return s;
    }

    Placement placement(Query const& row) const {
        auto key = row.id();
        auto& entry = cache[static_cast<std::size_t>(key) % cache.size()];
        if (!entry || entry->key != key) entry = std::make_shared<Spawn const>(read(row));
        return entry;
    }

    void scan(Vec3 center, double radius, auto visit) const {
        if (!(radius > 0 && radius <= 512) || !std::isfinite(center.x) ||
            !std::isfinite(center.y) || !std::isfinite(center.z))
            throw std::invalid_argument("Expected finite coordinates and a population radius in (0,512]");
        region.region(center,radius);
        while (region.next()) {
            // RTree boxes are rounded outwards to floats. Recheck exact doubles.
            auto home = region.position(3);
            auto x = home.x-center.x, y = home.y-center.y;
            auto squared = x*x+y*y;
            if (std::abs(home.z-center.z) < 60 && squared <= radius*radius)
                visit(placement(region),squared);
        }
    }
};

Population::Population(std::filesystem::path const& directory) : index_(std::make_shared<Index>(directory)) {}

std::string Population::identity() const { return index_->identity; }

double Population::visionAdjustment(int gap) const {
    auto it = index_->adjustments.find(gap);
    return it == index_->adjustments.end() ? 0 : it->second;
}

bool Population::outright(int gap) const { return index_->deadlyGap && gap>=*index_->deadlyGap; }
bool Population::outright(std::string const& effect) const { return index_->deadlyEffects.contains(effect); }

Spawn Population::get(std::int64_t key) const {
    auto& row = index_->byId;
    row.key(key);
    if (!row.next()) throw std::invalid_argument("Unknown spawn key");
    auto spawn = index_->placement(row);
    check(!row.next());
    return *spawn;
}

std::vector<Spawn> Population::nearby(Vec3 center, double radius) const {
    std::vector<Spawn> result;
    index_->scan(center,radius,[&](Placement const& placement,double) {
        result.push_back(*placement);
    });
    auto squared = [&](Vec3 p) {
        auto x = p.x-center.x, y = p.y-center.y;
        return x*x+y*y;
    };
    std::ranges::sort(result,{},[&](Spawn const& s){ return std::pair{squared(s.home),s.key}; });
    return result;
}
std::vector<Population::Placement> Population::ranked(Vec3 center, double radius, std::size_t limit,
                                                      std::function<double(Spawn const&)> const& priority) const {
    if (!limit || !priority) throw std::invalid_argument("Expected a positive limit and a spawn priority");
    struct Candidate {
        double priority, squared;
        Placement spawn;
        auto order() const { return std::tuple{priority,squared,spawn->key}; }
    };
    // Evaluate activity and distance once per row. Only keep the best
    // admission window, with its worst candidate at the heap root.
    std::vector<Candidate> best;
    index_->scan(center,radius,[&](Placement spawn,double squared) {
        auto score = priority(*spawn);
        if (!std::isfinite(score)) throw std::invalid_argument("Invalid spawn priority");
        Candidate candidate{score,squared,std::move(spawn)};
        if (best.size() == limit) {
            if (candidate.order() >= best.front().order()) return;
            std::ranges::pop_heap(best,{},&Candidate::order);
            best.pop_back();
        }
        best.push_back(std::move(candidate));
        std::ranges::push_heap(best,{},&Candidate::order);
    });
    std::ranges::sort_heap(best,{},&Candidate::order);
    std::vector<Placement> result;
    result.reserve(best.size());
    for (auto& candidate : best) result.push_back(std::move(candidate.spawn));
    return result;
}
} // namespace everward
