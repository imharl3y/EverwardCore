#include "database/TradeStore.hpp"
#include "game/Storage.hpp"

#include <cmath>
#include <utility>

namespace everward::db {
namespace {
using I = std::int64_t;
using Key = std::uint32_t;
using Text = std::string;
constexpr auto catalog = "SELECT catalog_id FROM everward_trade_world WHERE singleton=1";
constexpr auto skills = "SELECT entity_id,skill_id,rank_value,xp FROM everward_trades";
constexpr auto recipes = "SELECT entity_id,recipe_id,has_crafted,used_count,resets_at FROM everward_recipes";
constexpr auto storage = "SELECT entity_id,settlement,slot_id,instance_uuid,definition_id,quantity,durability,"
    "gear_score,item_flags,perk0,perk1,perk2,perk3,perk4,appearance FROM everward_storage";
constexpr auto nodes = "SELECT node_id,ready_tick FROM everward_depleted";
constexpr auto jobs = "SELECT entity_id,node_id,due_tick,tool_uuid,origin_x,origin_y,origin_z,fishing,"
    "cast_x,cast_y,definition_id,skill_xp,duration FROM everward_jobs";

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid trade checkpoint");
}

template<class T=int> T number(Value const& v) {
    auto n = std::get<I>(v);
    require(std::in_range<T>(n));
    return static_cast<T>(n);
}
bool flag(Value const& v) {
    int n = number(v);
    require(n == 0 || n == 1);
    return n == 1;
}
} // namespace

void verifyTradeSchema(Driver& db) {
    db.query(Text(catalog)+" AND 1=0");
    for (auto query : {skills,recipes,storage,nodes,jobs}) db.query(Text(query)+" WHERE 1=0");
}

void readTrades(Driver& db, Checkpoint& s) {
    auto& w = s.battle.work;
    for (auto& r : db.query(catalog)) w.catalog = std::get<Text>(r[0]);
    for (auto& r : db.query(skills))
        require(s.profiles.at(std::get<I>(r[0])).trades.emplace(number<Key>(r[1]),
                TradeProgress{number(r[2]),std::get<I>(r[3])}).second);
    for (auto& r : db.query(recipes)) {
        auto& c = s.profiles.at(std::get<I>(r[0]));
        auto key = number<Key>(r[1]);
        if (flag(r[2])) require(c.firstCrafts.insert(key).second);
        int count = number(r[3]);
        I reset = std::get<I>(r[4]);
        if (count || reset) require(c.craftCooldowns.try_emplace(key,count,reset).second);
        else require(flag(r[2]));
    }
    for (auto& r : db.query(storage)) {
        Item item{std::get<Text>(r[3]),number(r[4]),number(r[5]),number(r[6]),number(r[7]),number(r[8])};
        for (std::size_t i=0; i<5; ++i) item.perks[i] = number(r[9+i]);
        item.x32 = std::get<I>(r[14]);
        auto& town = s.profiles.at(std::get<I>(r[0])).storage[std::get<Text>(r[1])];
        require(town.emplace(number(r[2]),std::move(item)).second);
    }
    for (auto& r : db.query(nodes)) require(w.depleted.emplace(std::get<I>(r[0]),std::get<I>(r[1])).second);
    for (auto& r : db.query(jobs))
        require(w.jobs.emplace(std::get<I>(r[0]),WorkOrder{std::get<I>(r[1]),std::get<I>(r[2]),std::get<Text>(r[3]),
            {std::get<double>(r[4]),std::get<double>(r[5]),std::get<double>(r[6])},flag(r[7]),
            std::get<double>(r[8]),std::get<double>(r[9]),number(r[10]),number(r[11]),number(r[12])}).second);
}

void checkTrades(Checkpoint const& s, WorkState const& previous) {
    auto& w = s.battle.work;
    require(previous.catalog.empty() || previous.catalog == w.catalog);
    require(w.catalog.empty() ? w.jobs.empty() && w.depleted.empty() : validUuid(w.catalog));
    std::set<std::string_view> ids;
    auto remember = [&](auto const& items) {
        for (auto& [slot,item] : items)
            if (!ids.insert(item.instance).second) throw std::invalid_argument("Duplicate item across containers");
    };
    for (auto& [id,c] : s.profiles) {
        remember(c.inventory.bag);
        remember(c.inventory.worn);
        remember(c.inventory.reserve);
        for (auto& [key,items] : c.storage) {
            require(key.size()==32 && key.find_first_not_of("0123456789abcdef")==Text::npos);
            require(!items.empty() && items.rbegin()->first < Storage::limit);
            Inventory inv;
            inv.bag = items;
            validateInventory(inv);
            remember(items);
        }
        for (auto& [key,t] : c.trades) require(key && t.rank>=0 && t.xp>=0);
        for (auto& [key,t] : c.craftCooldowns) require(key && t.first>0 && t.second>=0);
        require(!c.firstCrafts.contains(0));
    }
    auto now = static_cast<I>(s.tick);
    for (auto& [node,ready] : w.depleted) require(node>0 && ready>now);
    std::set<I> busy;
    for (auto& [id,j] : w.jobs) {
        require(s.profiles.contains(id) && s.battle.population.participants.contains(id) &&
                s.battle.players.at(id).health>0 && j.due>now && j.due-now<=j.ticks);
        require((j.tool.empty() || validUuid(j.tool)) && std::isfinite(j.origin.x) &&
                std::isfinite(j.origin.y) && std::isfinite(j.origin.z));
        if (j.fishing) require(!j.node && !j.tool.empty() && std::isfinite(j.x) && std::isfinite(j.y) &&
                               j.definition>=0 && j.xp>=0 && (j.definition || !j.xp));
        else require(j.node>0 && busy.insert(j.node).second && !w.depleted.contains(j.node) &&
                     !j.definition && !j.xp && !j.x && !j.y);
    }
}

void writeTrades(Driver& db, Profiles const& before, WorkState const& old, Checkpoint const& s) {
    auto& w = s.battle.work;
    if (w.catalog != old.catalog)
        db.prepare("INSERT INTO everward_trade_world(singleton,catalog_id) VALUES (1,?)")->execute({w.catalog});
    if (w.depleted != old.depleted) {
        auto clear = db.prepare("DELETE FROM everward_depleted WHERE node_id=?");
        auto add = db.prepare("INSERT INTO everward_depleted(node_id,ready_tick) VALUES (?,?)");
        for (auto [node,due] : old.depleted)
            if (!w.depleted.contains(node) || w.depleted.at(node)!=due) clear->execute({node});
        for (auto [node,due] : w.depleted)
            if (!old.depleted.contains(node) || old.depleted.at(node)!=due) add->execute({node,due});
    }
    if (w.jobs != old.jobs) {
        db.exec("DELETE FROM everward_jobs");
        auto add = db.prepare("INSERT INTO everward_jobs(entity_id,node_id,due_tick,tool_uuid,origin_x,origin_y,"
            "origin_z,fishing,cast_x,cast_y,definition_id,skill_xp,duration) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)");
        for (auto& [id,j] : w.jobs)
            add->execute({id,j.node,j.due,j.tool,j.origin.x,j.origin.y,j.origin.z,I{j.fishing},j.x,j.y,
                          I{j.definition},I{j.xp},I{j.ticks}});
    }
    Character empty;
    for (auto& [id,c] : s.profiles) {
        auto& prior = before.contains(id) ? before.at(id) : empty;
        if (prior.trades != c.trades) {
            db.prepare("DELETE FROM everward_trades WHERE entity_id=?")->execute({id});
            auto add = db.prepare("INSERT INTO everward_trades(entity_id,skill_id,rank_value,xp) VALUES (?,?,?,?)");
            for (auto& [key,t] : c.trades) add->execute({id,I{key},I{t.rank},t.xp});
        }
        if (prior.firstCrafts != c.firstCrafts || prior.craftCooldowns != c.craftCooldowns) {
            db.prepare("DELETE FROM everward_recipes WHERE entity_id=?")->execute({id});
            auto add = db.prepare("INSERT INTO everward_recipes(entity_id,recipe_id,has_crafted,used_count,resets_at)"
                                  " VALUES (?,?,?,?,?)");
            for (auto& [key,t] : c.craftCooldowns)
                add->execute({id,I{key},I{c.firstCrafts.contains(key)},I{t.first},t.second});
            for (auto key : c.firstCrafts)
                if (!c.craftCooldowns.contains(key)) add->execute({id,I{key},I{1},I{0},I{0}});
        }
        if (prior.storage == c.storage) continue;
        auto clear = db.prepare("DELETE FROM everward_storage WHERE entity_id=? AND settlement=?");
        auto add = db.prepare("INSERT INTO everward_storage(entity_id,settlement,slot_id,instance_uuid,definition_id,"
            "quantity,durability,gear_score,item_flags,perk0,perk1,perk2,perk3,perk4,appearance)"
            " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
        for (auto& [key,items] : prior.storage)
            if (!c.storage.contains(key) || c.storage.at(key)!=items) clear->execute({id,key});
        for (auto& [key,items] : c.storage) {
            if (prior.storage.contains(key) && prior.storage.at(key)==items) continue;
            for (auto& [slot,i] : items) {
                Row r{id,key,I{slot},i.instance,I{i.definition},I{i.count},I{i.durability},I{i.score},I{i.flags}};
                for (int p : i.perks) r.emplace_back(I{p});
                r.emplace_back(i.x32);
                add->execute(r);
            }
        }
    }
}

} // namespace everward::db
