#include "game/Fishing.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <stdexcept>

namespace everward {
namespace {
void require(bool ok, char const* reason = "Invalid fishing rules") {
    if (!ok) throw std::invalid_argument(reason);
}

struct Row {
    sqlite3_stmt* stmt;
    int integer(int col, int limit = 100000) const {
        auto n = sqlite3_column_int64(stmt,col);
        require(sqlite3_column_type(stmt,col) == SQLITE_INTEGER && n >= 0 && n <= limit);
        return static_cast<int>(n);
    }
    double number(int col) const {
        int kind = sqlite3_column_type(stmt,col);
        double n = sqlite3_column_double(stmt,col);
        require((kind == SQLITE_FLOAT || kind == SQLITE_INTEGER) && std::isfinite(n) && std::abs(n) <= 1e6);
        return n;
    }
};

// Barycentric height for the sloped river triangles, even-odd containment
// for the horizontal lake rings. Vertical waterfall sheets are not exported.
std::optional<double> level(std::vector<Vec3> const& ring, double x, double y) {
    if (ring.size() == 3) {
        auto [a,b,c] = std::array{ring[0],ring[1],ring[2]};
        double det = (b.y-c.y)*(a.x-c.x)+(c.x-b.x)*(a.y-c.y);
        if (std::abs(det) < 1e-12) return {};
        double u = ((b.y-c.y)*(x-c.x)+(c.x-b.x)*(y-c.y))/det;
        double v = ((c.y-a.y)*(x-c.x)+(a.x-c.x)*(y-c.y))/det;
        double w = 1-u-v;
        if (std::min({u,v,w}) < -1e-9) return {};
        return u*a.z+v*b.z+w*c.z;
    }
    bool inside = false;
    Vec3 a = ring.back();
    for (auto b : ring) {
        if (x >= std::min(a.x,b.x) && x <= std::max(a.x,b.x) &&
            y >= std::min(a.y,b.y) && y <= std::max(a.y,b.y) &&
            std::abs((b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x)) < 1e-9)
            return a.z;
        if ((a.y > y) != (b.y > y) && x < (b.x-a.x)*(y-a.y)/(b.y-a.y)+a.x)
            inside = !inside;
        a = b;
    }
    if (inside) return a.z;
    return {};
}
} // namespace

Fishing::Fishing(std::filesystem::path const& dir, World const& world)
    : world_(world), equipment_(dir/"equipment.json") {
    require(world.map(), "Fishing requires an attached terrain");
    sqlite3* raw = nullptr;
    auto path = (dir/"fishing.sqlite").u8string();
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    require(rc == SQLITE_OK,"Cannot read fishing rules");
    require(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr) == SQLITE_OK);
    auto query = [&](char const* sql, auto visit) {
        sqlite3_stmt* stmt = nullptr;
        require(sqlite3_prepare_v2(raw,sql,-1,&stmt,nullptr) == SQLITE_OK);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> clean(stmt,sqlite3_finalize);
        int status;
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) visit(Row{stmt});
        require(status == SQLITE_DONE);
    };
    query("SELECT version,terrain,ocean,first,last FROM config", [&](Row r) {
        require(!first_ && r.integer(0) == 1 && sqlite3_column_type(r.stmt,1) == SQLITE_TEXT);
        auto id = reinterpret_cast<char const*>(sqlite3_column_text(r.stmt,1));
        require(id && sqlite3_column_bytes(r.stmt,1) == 36 && world.map()->terrain().id() == id,
                "Fishing rules belong to another terrain");
        ocean_ = r.number(2);
        first_ = r.integer(3);
        last_ = r.integer(4);
        require(first_ > 0 && first_ <= last_);
    });
    query("SELECT definition,minimum,maximum,reel FROM poles", [&](Row r) {
        int id = r.integer(0);
        Pole pole{r.number(1),r.number(2),r.integer(3)};
        require(id && equipment_.stack(id)==1 && pole.minimum > 0 && pole.minimum <= pole.maximum &&
                pole.maximum <= 100 && pole.reel && poles_.emplace(id,pole).second);
    });
    query("SELECT rank,bonus FROM skills", [&](Row r) {
        double bonus = r.number(1);
        require(bonus >= 0 && bonus <= 100 && bonus_.emplace(r.integer(0),bonus).second);
    });
    query("SELECT salt,lo,hi,small,large,definition,xp FROM drops ORDER BY 1,2,4,6", [&](Row r) {
        Drop d{r.integer(0,1)!=0,r.integer(1),r.integer(2),r.integer(3),r.integer(4),r.integer(5),r.integer(6)};
        require(d.low < d.high && d.small < d.large && d.definition > 0 && equipment_.stack(d.definition) &&
                d.xp && drops_.size() < 10000);
        drops_.push_back(d);
    });
    require(first_ && !poles_.empty() && bonus_.contains(0) && !drops_.empty());
    std::size_t vertices = 0;
    query("SELECT surface,ordinal,x,y,z FROM vertices ORDER BY 1,2", [&](Row r) {
        auto id = static_cast<std::size_t>(r.integer(0));
        auto ordinal = static_cast<std::size_t>(r.integer(1,4096));
        if (id == surfaces_.size()) surfaces_.emplace_back();
        require(id+1 == surfaces_.size() && ordinal == surfaces_.back().size() && ++vertices <= 1000000);
        surfaces_.back().push_back({r.number(2),r.number(3),r.number(4)});
    });
    std::size_t entries = 0;
    for (std::size_t i = 0; i < surfaces_.size(); ++i) {
        auto const& ring = surfaces_[i];
        require(ring.size() >= 3);
        auto left = World::regionAt(ring.front().x,ring.front().y), right = left;
        for (Vec3 p : ring) {
            require(ring.size()==3 || p.z==ring.front().z);
            auto cell = World::regionAt(p.x,p.y);
            left.x = std::min(left.x,cell.x);
            left.y = std::min(left.y,cell.y);
            right.x = std::max(right.x,cell.x);
            right.y = std::max(right.y,cell.y);
        }
        for (auto x = left.x; x <= right.x; ++x)
            for (auto y = left.y; y <= right.y; ++y) {
                require(++entries <= 1000000);
                cells_[{x,y}].push_back(i);
            }
    }
}

Fishing::Cast Fishing::rod(Character const& c) const {
    equipment_.validate(c.inventory);
    auto skill = c.trades.find(tradeKey("Fishing"));
    auto bonus = bonus_.find(skill == c.trades.end() ? 0 : skill->second.rank);
    require(bonus != bonus_.end(),"Unknown fishing skill rank");
    for (auto const& [slot,item] : c.inventory.worn) {
        auto found = poles_.find(item.definition);
        if (found == poles_.end()) continue;
        require(item.durability > 0,"Broken fishing pole");
        require(item.perks == std::array<int,5>{},"Fishing pole perks are unsupported");
        Cast cast{item.instance,found->second};
        cast.pole.maximum += bonus->second;
        return cast;
    }
    throw std::invalid_argument("Equip a supported unmodified fishing pole");
}

std::optional<Fishing::Water> Fishing::water(Entity const& p, Pole const& pole, double x, double y) const {
    auto map = world_.map();
    if (!map->terrain().contains(x,y)) return {};
    double range = std::hypot(p.x-x,p.y-y);
    if (range+1e-9 < pole.minimum || range > pole.maximum+1e-9) return {};
    Water result{ocean_,true};
    auto cell = cells_.find(World::regionAt(x,y));
    if (cell != cells_.end()) {
        for (auto id : cell->second) {
            auto z = level(surfaces_[id],x,y);
            if (z && *z > result.z) result = {*z,false};
        }
    }
    if (result.z <= map->terrain().height(x,y) ||
        !map->clear({p.x,p.y,p.z},{x,y,result.z})) return {};
    return result;
}

std::vector<Vec3> Fishing::nearby(Character const& c) const {
    auto pole = rod(c).pole;
    auto const& p = world_.entity(c.id);
    std::vector<Vec3> points;
    // Operator hints only. Direct casts are never snapped to these samples.
    for (int i=0; i<16; ++i) {
        double angle = i*std::numbers::pi/8;
        for (double r=pole.minimum;; r=std::min(r+1,pole.maximum)) {
            double x = p.x+r*std::cos(angle), y = p.y+r*std::sin(angle);
            if (auto hit = water(p,pole,x,y)) {
                points.push_back({x,y,hit->z});
                break;
            }
            if (r == pole.maximum) break;
        }
    }
    return points;
}

FishPlan Fishing::plan(Character const& c, double x, double y, std::mt19937& rng) const {
    auto cast = rod(c);
    auto hit = water(world_.entity(c.id),cast.pole,x,y);
    require(hit.has_value(),"Cast must reach visible water within pole range");
    FishPlan result{cast.pole.reel + std::uniform_int_distribution<int>(first_,last_)(rng),cast.instance};
    std::uniform_int_distribution<int> roll(0,99999);
    int rarity = roll(rng), size = roll(rng);
    std::vector<Drop const*> pool;
    for (auto const& d : drops_) {
        if (d.salt == hit->salt && rarity >= d.low && rarity < d.high && size >= d.small && size < d.large)
            pool.push_back(&d);
    }
    if (!pool.empty()) {
        auto drop = pool[std::uniform_int_distribution<std::size_t>(0,pool.size()-1)(rng)];
        result.definition = drop->definition;
        result.xp = drop->xp;
    }
    return result;
}

void Fishing::validate(Character const& c, double x, double y, FishPlan const& pending) const {
    auto cast = rod(c);
    require(cast.instance == pending.tool,"Fishing pole changed");
    auto hit = water(world_.entity(c.id),cast.pole,x,y);
    require(hit.has_value(),"Cast no longer reaches water");
    require(pending.ticks >= first_+cast.pole.reel && pending.ticks <= last_+cast.pole.reel,
            "Invalid fishing duration");
    if (pending.definition == 0 && pending.xp == 0) return;
    require(std::ranges::any_of(drops_,[&](Drop const& d) {
        return d.salt == hit->salt && d.definition == pending.definition && d.xp == pending.xp;
    }),"Invalid fishing reward");
}

void Fishing::finish(Character& c, double x, double y, FishPlan const& pending) const {
    validate(c,x,y,pending);
    if (pending.definition) equipment_.grant(c.inventory,pending.definition,1);
}

} // namespace everward
