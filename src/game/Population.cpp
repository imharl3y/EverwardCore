#include "game/Population.hpp"
#include "game/Character.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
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
    }

    Spawn read(Query const& row) const {
        constexpr double tau = 2 * std::numbers::pi;
        Spawn s;
        s.key = row.id();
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
};

Population::Population(std::filesystem::path const& directory) : index_(std::make_shared<Index>(directory)) {}

std::string Population::identity() const { return index_->identity; }

double Population::visionAdjustment(int gap) const {
    auto it = index_->adjustments.find(gap);
    return it == index_->adjustments.end() ? 0 : it->second;
}

Spawn Population::get(std::int64_t key) const {
    auto& row = index_->byId;
    row.key(key);
    if (!row.next()) throw std::invalid_argument("Unknown spawn key");
    auto spawn = index_->read(row);
    check(!row.next());
    return spawn;
}

std::vector<Spawn> Population::nearby(Vec3 center, double radius) const {
    if (!(radius > 0 && radius <= 512) || !std::isfinite(center.x) ||
        !std::isfinite(center.y) || !std::isfinite(center.z))
        throw std::invalid_argument("Expected finite coordinates and a population radius in (0,512]");
    auto& rows = index_->region;
    rows.region(center,radius);
    std::vector<Spawn> result;
    auto squared = [&](Vec3 p) {
        auto x = p.x-center.x, y = p.y-center.y;
        return x*x+y*y;
    };
    while (rows.next()) {
        // RTree boxes are rounded outwards to floats. Recheck exact doubles.
        auto home = rows.position(3);
        if (std::abs(home.z-center.z) < 60 && squared(home) <= radius*radius)
            result.push_back(index_->read(rows));
    }
    std::ranges::sort(result,{},[&](Spawn const& s){ return std::pair{squared(s.home),s.key}; });
    return result;
}
} // namespace everward
