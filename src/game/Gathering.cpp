#include "game/Gathering.hpp"
#include "game/Inventory.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
using Id = std::int64_t;
using Skill = std::uint32_t;
constexpr Id wild = Id{1} << 40, carcass = Id{1} << 41;
constexpr int hz = static_cast<int>(World::ticksPerSecond);

void check(bool valid, char const* error = "Invalid gathering catalog") {
    if (!valid) throw std::invalid_argument(error);
}

using Connection = std::unique_ptr<sqlite3,decltype(&sqlite3_close)>;
Connection open(std::filesystem::path const& file) {
    auto path = file.u8string();
    sqlite3* raw{};
    int result = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    Connection db(raw,sqlite3_close);
    check(result == SQLITE_OK, "Cannot open gathering.sqlite");
    check(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr) == SQLITE_OK);
    return db;
}

struct Query {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt{nullptr,sqlite3_finalize};
    Query(Connection const& db, char const* sql) {
        sqlite3_stmt* raw{};
        check(sqlite3_prepare_v2(db.get(),sql,-1,&raw,nullptr) == SQLITE_OK);
        stmt.reset(raw);
    }
    void bind(int i, Id key) const {
        check(sqlite3_bind_int64(stmt.get(),i,key) == SQLITE_OK);
    }
    bool next() const {
        int result = sqlite3_step(stmt.get());
        check(result == SQLITE_ROW || result == SQLITE_DONE);
        return result == SQLITE_ROW;
    }
    bool missing(int i) const { return sqlite3_column_type(stmt.get(),i) == SQLITE_NULL; }
    Id id(int i, Id low, Id high) const {
        check(sqlite3_column_type(stmt.get(),i) == SQLITE_INTEGER);
        auto n = sqlite3_column_int64(stmt.get(),i);
        check(n >= low && n <= high);
        return n;
    }
    Skill skill(int i) const { return static_cast<Skill>(id(i,0,std::numeric_limits<Skill>::max())); }
    int integer(int i, int low=0, int high=10000000) const { return static_cast<int>(id(i,low,high)); }
    double number(int i, double low, double high) const {
        auto type = sqlite3_column_type(stmt.get(),i);
        auto n = sqlite3_column_double(stmt.get(),i);
        check((type == SQLITE_INTEGER || type == SQLITE_FLOAT) && n >= low && n <= high);
        return n;
    }
    std::string text(int i) const {
        check(sqlite3_column_type(stmt.get(),i) == SQLITE_TEXT);
        auto value = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(),i));
        auto length = sqlite3_column_bytes(stmt.get(),i);
        check(value && length <= 255 && std::char_traits<char>::length(value) == std::size_t(length));
        return value;
    }
};

struct Rule {
    std::string name;
    Skill skill{};
    int rank{};
    double seconds{};
    int slot{}, xp{};
    std::string event;
    int root{};
    double low{}, high{};
};
struct Tool {
    int slot{};
    double speed{};
    int wear{};
};
struct Entry { int threshold, target, low, high; };
struct Table {
    bool choose{}, level{};
    int maximum{};
    std::vector<Entry> entries;
};
struct Site {
    Id id{};
    Rule const& rule;
    Vec3 position;
    int level{};
    Id respawn{};
    Resource resource() const { return {id,rule.name,position,rule.skill,rule.rank,rule.slot}; }
};

Vec3 point(Entity const& e) { return {e.x,e.y,e.z}; }
double distance(Vec3 a, Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
int draw(int low, int high, std::mt19937& rng) { return std::uniform_int_distribution<int>(low,high)(rng); }

// Only the low node namespace contains physical scene instance IDs.
// A planted resource, distribution ID or carcass can never stand in for one.
Scene const* physicalNode(PhysicalMap const* map, Id id) {
    if (!map || id <= 0 || id >= wild) return nullptr;
    auto scene = map->scene();
    return scene && scene->hasHarvestable(id) ? scene : nullptr;
}

bool occupied(Scene const& scene, Id id, bool depleted, std::vector<Entity> const& bodies) {
    return std::ranges::any_of(bodies,[&](Entity const& e) {
        return scene.harvestableOverlaps(id,point(e),depleted);
    });
}
} // namespace

void HarvestCollision::restore(PhysicalMap const* map, WorkState const& work) {
    if (!map || !map->scene()) return;
    map->scene()->resetHarvested();
    for (auto const& [node,due] : work.depleted) {
        if (node >= wild) break;
        if (auto scene = physicalNode(map,node)) scene->setHarvested(node,true);
    }
}

void HarvestCollision::checkDepletion(World const& world, Id node) {
    if (auto scene = physicalNode(world.map(),node))
        check(!occupied(*scene,node,true,world.snapshot()),"Depleted resource would intersect a body");
}

void HarvestCollision::deplete(World const& world, WorkState& work, Id node, Id ready) {
    work.depleted[node] = ready;
    if (auto scene = physicalNode(world.map(),node)) scene->setHarvested(node,true);
}

void HarvestCollision::regrow(World const& world, WorkState& work) {
    const auto now = static_cast<Id>(world.tick());
    std::optional<std::vector<Entity>> bodies;
    for (auto it = work.depleted.begin(); it != work.depleted.end();) {
        auto& [node,due] = *it;
        if (due > now) { ++it; continue; }
        if (auto scene = physicalNode(world.map(),node)) {
            // Do not materialize a tree through an actor. Keep the old
            // shape and its matching client state until the first clear tick.
            if (!bodies) bodies = world.snapshot();
            if (occupied(*scene,node,false,*bodies)) {
                if (now == (std::numeric_limits<Id>::max)())
                    throw std::overflow_error("Resource clock exhausted");
                due = now+1;
                ++it;
                continue;
            }
            scene->setHarvested(node,false);
        }
        it = work.depleted.erase(it);
    }
}

struct Gathering::Catalog {
    World const& world;
    Battle const& battle;
    Connection db;
    EquipmentRules equipment;
    std::string identity;
    std::map<int,Rule> rules;
    std::map<int,Tool> tools;
    std::map<Skill,std::vector<double>> bonuses;
    std::map<int,Table> tables;
    std::map<Id,int> skins;

    Catalog(std::filesystem::path const& dir, World const& w, Battle const& b)
        : world(w), battle(b), db(open(dir / "gathering.sqlite")), equipment(dir / "equipment.json") {
        Query meta(db,"SELECT format,id FROM metadata");
        check(meta.next() && meta.integer(0) == 1);
        identity = meta.text(1);
        check(validUuid(identity) && !meta.next());
        Query speed(db,"SELECT skill,rank,speed FROM efficiency ORDER BY skill,rank");
        while (speed.next()) {
            auto& rates = bonuses[speed.skill(0)];
            check(speed.integer(1,0,1000) == static_cast<int>(rates.size()));
            rates.push_back(speed.number(2,0,1000));
        }
        Query tool(db,"SELECT definition,slot,speed,wear FROM tools");
        while (tool.next()) {
            Tool t{tool.integer(1,33,36),tool.number(2,.001,1000),tool.integer(3,0,100000)};
            check(tools.emplace(tool.integer(0,1,1048575),t).second);
        }
        Query roll(db,"SELECT id,choose,level,maximum FROM rolls");
        while (roll.next()) {
            Table table{roll.integer(1,0,1) != 0,roll.integer(2,0,1) != 0,roll.integer(3,0,100000000),{}};
            check(tables.emplace(roll.integer(0,1),table).second);
        }
        Query entry(db,"SELECT parent,threshold,target,low,high FROM entries ORDER BY rowid");
        while (entry.next()) {
            auto& entries = tables.at(entry.integer(0,1)).entries;
            int low = entry.integer(3,0,10000);
            int target = entry.integer(2,-10000000,1048575);
            check(entries.size() < 256 && (target >= 0 || tables.contains(-target)));
            entries.push_back({entry.integer(1,0,100000000),target,low,entry.integer(4,low,10000)});
        }
        for (auto& [key,table] : tables) {
            int budget = 10000;
            validate(table,0,budget);
        }
        Query rule(db,"SELECT id,name,skill,required,seconds,slot,xp,event,root,low,high FROM rules");
        while (rule.next()) {
            Rule r{rule.text(1),rule.skill(2),rule.integer(3,0,1000),rule.number(4,.001,1000),
                   rule.integer(5,0,36),rule.integer(6),rule.text(7),rule.integer(8,1),
                   rule.number(9,0,86400),rule.number(10,0,86400)};
            check(!r.name.empty() && tables.contains(r.root) && r.low <= r.high);
            check(!r.slot || (r.slot >= 33 && std::ranges::any_of(tools,[&](auto& pair){ return pair.second.slot == r.slot; })));
            check(r.skill ? bonuses.contains(r.skill) && std::size_t(r.rank) < bonuses.at(r.skill).size() : !r.rank && !r.xp);
            check(rules.emplace(rule.integer(0,1),std::move(r)).second);
        }
        check(!rules.empty());
        // A matching scene UUID alone does not prove that this gathering
        // export refers to the same nodes. Check the indexed ID range once,
        // without scanning the much larger wild distribution.
        auto scene = world.map() ? world.map()->scene() : nullptr;
        if (scene && scene->harvestableCount()) {
            Query sites(db,"SELECT id,rule,x,y,z FROM nodes WHERE id<?");
            sites.bind(1,wild);
            std::size_t matches = 0;
            while (sites.next()) {
                auto id = sites.id(0,1,wild-1);
                if (!scene->hasHarvestable(id)) continue;
                auto site = node(sites);
                check(!sites.missing(4) && scene->matchesHarvestable(id,site.rule.name,site.position),
                      "Collision instance differs from gathering node");
                ++matches;
            }
            check(matches == scene->harvestableCount(),"Missing gathering nodes for collision instances");
        }
        Query skin(db,"SELECT spawn,rule FROM skins");
        while (skin.next()) {
            auto key = skin.integer(1,1);
            check(rules.contains(key) && rules.at(key).slot == 35);
            check(skins.emplace(skin.id(0,1,carcass-1),key).second);
        }
    }

    // A cycle or exponential fan-out must fail when loading the catalog,
    // before a single command can reserve the resource.
    void validate(Table const& table, int depth, int& budget) const {
        check(depth <= 8 && !table.entries.empty());
        for (auto& e : table.entries) {
            check(--budget >= 0);
            if (e.target < 0)
                for (int i=0; i<e.high; ++i) validate(tables.at(-e.target),depth+1,budget);
        }
    }

    Site node(Query const& row) const {
        auto id = row.id(0,1,carcass-1);
        auto x = row.number(2,-1e7,1e7), y = row.number(3,-1e7,1e7);
        double z;
        if (row.missing(4)) {
            auto map = world.map();
            check(map && map->terrain().contains(x,y), "Wild resource requires terrain");
            z = map->terrain().height(x,y);
        } else z = row.number(4,-1e7,1e7);
        return {id,rules.at(row.integer(1,1)),{x,y,z}};
    }

    Site get(Id id) const {
        if (id >= carcass) {
            auto key = id-carcass;
            check(skins.contains(key),"Unknown carcass");
            auto target = spawnBase+key;
            auto it = battle.enemies.find(target);
            check(it != battle.enemies.end() && battle.population.active.contains(target) &&
                  battle.population.active.at(target).mode == Intent::dead &&
                  !it->second.health && it->second.respawn > static_cast<Id>(world.tick()),"No active carcass");
            return {id,rules.at(skins.at(key)),point(world.entity(target)),it->second.level,it->second.respawn};
        }
        Query row(db,"SELECT id,rule,x,y,z FROM nodes WHERE id=?");
        row.bind(1,id);
        check(row.next(),"Unknown resource");
        return node(row);
    }

    GatherPlan plan(Character const& c, Site const& site) const {
        auto p = point(world.entity(c.id));
        auto q = site.position;
        if (world.map()) check(world.body(c.id).grounded,"Ground contact required");
        if (site.id >= wild && site.id < carcass)
            check(std::hypot(p.x-q.x,p.y-q.y) <= 5 && std::abs(p.z-q.z) <= 12,"Resource out of reach");
        else check(distance(p,q) <= 3,"Resource out of reach");
        auto& r = site.rule;
        int rank = c.trades.contains(r.skill) ? c.trades.at(r.skill).rank : 0;
        check(rank >= r.rank,"Gathering skill too low");
        std::string instance;
        double speed = 1;
        if (r.slot) {
            auto it = c.inventory.worn.find(r.slot);
            check(it != c.inventory.worn.end(),"Required gathering tool is not equipped");
            auto& item = it->second;
            auto found = tools.find(item.definition);
            check(found != tools.end() && found->second.slot == r.slot && item.count == 1,"Wrong gathering tool");
            check(item.durability > 0 && item.durability >= found->second.wear,"Broken gathering tool");
            instance = item.instance;
            speed = found->second.speed;
        }
        if (r.skill) {
            auto& rates = bonuses.at(r.skill);
            speed += rates[std::min(std::size_t(rank),rates.size()-1)];
        }
        return {std::max(1,static_cast<int>(std::ceil(r.seconds * hz / speed))),instance,r.seconds,speed};
    }

    void visit(int key, int level, std::mt19937& rng, std::map<int,int>& totals) const {
        auto& table = tables.at(key);
        if (table.level && !level) return;
        int roll = table.level ? level : table.maximum ? draw(0,table.maximum-1,rng) : 0;
        int best = -1;
        std::vector<Entry const*> hits;
        for (auto& entry : table.entries) {
            if (roll < entry.threshold || (table.choose && entry.threshold < best)) continue;
            if (table.choose && entry.threshold > best) {
                best = entry.threshold;
                hits.clear();
            }
            hits.push_back(&entry);
        }
        if (table.choose && hits.size() > 1)
            hits = {hits[std::uniform_int_distribution<std::size_t>(0,hits.size()-1)(rng)]};
        for (auto entry : hits) {
            int n = draw(entry->low,entry->high,rng);
            if (entry->target < 0) {
                for (int i=0; i<n; ++i) visit(-entry->target,level,rng,totals);
            } else if (entry->target && n) totals[entry->target] += n;
        }
    }
};

Gathering::Gathering(std::filesystem::path const& dir, World const& w, Battle const& b)
    : catalog_(std::make_shared<Catalog>(dir,w,b)) {}
std::string Gathering::identity() const { return catalog_->identity; }
Resource Gathering::get(Id id) const { return catalog_->get(id).resource(); }

std::vector<Resource> Gathering::nearby(Vec3 p, double radius) const {
    check(radius > 0 && radius <= 192 && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
          std::abs(p.x) <= 1e7 && std::abs(p.y) <= 1e7,"Expected a valid gathering search");
    auto& data = *catalog_;
    std::vector<Resource> result;
    Query rows(data.db,"SELECT id,rule,x,y,z FROM nodes WHERE CAST(x/32 AS INTEGER) BETWEEN ? AND ? "
                       "AND CAST(y/32 AS INTEGER) BETWEEN ? AND ? AND x BETWEEN ? AND ? AND y BETWEEN ? AND ?");
    int i=0;
    for (double x : {p.x-radius,p.x+radius,p.y-radius,p.y+radius}) rows.bind(++i,static_cast<Id>(x/32));
    for (double x : {std::floor(p.x-radius),std::ceil(p.x+radius),std::floor(p.y-radius),std::ceil(p.y+radius)})
        rows.bind(++i,static_cast<Id>(x));
    while (rows.next()) {
        auto x = rows.number(2,-1e7,1e7), y = rows.number(3,-1e7,1e7);
        if (std::hypot(p.x-x,p.y-y) > radius) continue;
        if (rows.missing(4) && (!data.world.map() || !data.world.map()->terrain().contains(x,y))) continue;
        auto site = data.node(rows);
        if (std::abs(site.position.z-p.z) <= 12) result.push_back(site.resource());
    }
    for (auto& [target,brain] : data.battle.population.active) {
        if (brain.mode != Intent::dead || target <= spawnBase || !data.skins.contains(target-spawnBase)) continue;
        auto enemy = data.battle.enemies.find(target);
        if (enemy == data.battle.enemies.end() || enemy->second.health ||
            enemy->second.respawn <= static_cast<Id>(data.world.tick())) continue;
        auto site = data.get(carcass+(target-spawnBase));
        if (distance(p,site.position) <= radius) result.push_back(site.resource());
    }
    std::ranges::sort(result,{},[&](auto const& r){ return std::pair{distance(p,r.position),r.id}; });
    return result;
}

GatherPlan Gathering::plan(Character const& c, Id id) const { return catalog_->plan(c,catalog_->get(id)); }

GatherResult Gathering::finish(Character& c, Id id, std::string const& expectedTool, std::mt19937& rng) const {
    auto& data = *catalog_;
    auto site = data.get(id);
    auto& r = site.rule;
    check(data.plan(c,site).tool == expectedTool,"Gathering tool changed");
    auto next = c.inventory;
    if (r.slot) {
        auto& tool = next.worn.at(r.slot);
        tool.durability -= data.tools.at(tool.definition).wear;
    }
    std::map<int,int> totals;
    data.visit(r.root,site.level,rng,totals);
    for (auto [definition,count] : totals) data.equipment.grant(next,definition,count);
    Id tick = static_cast<Id>(data.world.tick());
    Id regrow = site.respawn;
    if (!regrow) {
        double seconds = std::uniform_real_distribution<double>(r.low,r.high)(rng);
        auto delay = std::max<Id>(1,std::llround(seconds*hz));
        check(tick <= std::numeric_limits<Id>::max()-delay,"Resource clock exhausted");
        regrow = tick+delay;
    }
    c.inventory = std::move(next);
    auto& source = id >= carcass ? data.battle.enemies.at(spawnBase+(id-carcass)).base : r.name;
    return {r.skill,r.xp,regrow,r.event,source,std::move(totals)};
}

} // namespace everward
