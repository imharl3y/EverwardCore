#include "database/BattleStore.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>
#include <utility>

namespace everward::db {
namespace {
using I = std::int64_t;
using U = std::uint32_t;
constexpr auto catalog = "SELECT singleton,catalog_id,loot_id,next_bag FROM everward_population";
constexpr auto participants = "SELECT entity_id FROM everward_participants";
constexpr auto actors = "SELECT entity_id,home_x,home_y,home_z,yaw,intent,waypoint_index,due_tick FROM everward_actors";
constexpr auto dormant = "SELECT entity_id,health,respawn_tick,attack_ready,waypoint_index FROM everward_dormant";
constexpr auto drops = "SELECT bag_id,ordinal_id,owner_id,expires_tick,x,y,z,definition_id,quantity,gear_score FROM everward_loot";
constexpr auto mastery = "SELECT entity_id,pool_id,rank_value,xp,slot0,slot1,slot2,purchased FROM everward_mastery";
constexpr auto vitals = "SELECT entity_id,health,mana,attack_ready,respawn_tick,heal_tick,mana_tick,kills,deaths,"
                        "home_x,home_y,home_z FROM everward_vitals";
constexpr auto enemies = "SELECT entity_id,creature,enemy_level,health,target_id,attack_ready,respawn_tick,weapon_slot "
                         "FROM everward_enemies";
constexpr auto timers = "SELECT entity_id,ability,ready_tick FROM everward_cooldowns";
constexpr auto impacts = "SELECT ordinal_id,source_id,target_id,due_tick,pool_id,weapon_slot,damage,reach,threshold_value,"
                         "bonus FROM everward_impacts";

void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid combat checkpoint");
}

template<class T = I>
T integer(Value const& v) {
    auto n = std::get<I>(v);
    require(n >= 0 && std::in_range<T>(n));
    return static_cast<T>(n);
}

double real(Value const& v) { return std::get<double>(v); }
std::string const& text(Value const& v) { return std::get<std::string>(v); }

std::vector<U> decode(std::string_view list) {
    std::vector<U> result;
    while (!list.empty()) {
        U n{};
        auto end = list.data()+list.size();
        auto [last, code] = std::from_chars(list.data(),end,n);
        require(code == std::errc{} && (last == end || (*last == ',' && last+1 != end)) && result.size() < 256);
        result.push_back(n);
        if (last == end) break;
        list.remove_prefix(static_cast<std::size_t>(last-list.data())+1);
    }
    return result;
}

std::string encode(std::vector<U> const& ids) {
    std::string s;
    for (auto n : ids) {
        if (!s.empty()) s += ',';
        s += std::to_string(n);
    }
    return s;
}

bool weapon(int slot) { return slot == 24 || slot == 25; }

void readPopulation(Driver& db, PopulationState& p) {
    for (auto& r : db.query(catalog)) {
        require(integer(r[0]) == 1 && p.catalog.empty());
        p.catalog = text(r[1]);
        p.loot = text(r[2]);
        p.nextBag = integer(r[3]);
        require(!p.catalog.empty());
    }
    for (auto& r : db.query(participants)) require(p.participants.insert(integer(r[0])).second);
    for (auto& r : db.query(actors)) {
        Brain b{{real(r[1]),real(r[2]),real(r[3])},real(r[4]),static_cast<Intent>(integer<int>(r[5])),
                 integer(r[6]),integer(r[7])};
        require(p.active.emplace(integer(r[0]),b).second);
    }
    for (auto& r : db.query(dormant)) {
        Dormant d{integer<int>(r[1]),integer(r[2]),integer(r[3]),integer(r[4])};
        require(p.asleep.emplace(integer(r[0]),d).second);
    }
    for (auto& r : db.query(std::string(drops)+" ORDER BY bag_id,ordinal_id")) {
        auto& bag = p.bags[integer(r[0])];
        require(integer<std::size_t>(r[1]) == bag.items.size());
        Vec3 pos{real(r[4]),real(r[5]),real(r[6])};
        if (bag.items.empty()) bag = {integer(r[2]),integer(r[3]),pos,{}};
        require(bag.owner == integer(r[2]) && bag.expires == integer(r[3]) && bag.position == pos);
        bag.items.push_back({integer<int>(r[7]),integer<int>(r[8]),integer<int>(r[9])});
    }
}

void checkPopulation(Battle const& battle, PopulationState const& previous, std::set<I> const& ids) {
    auto const& p = battle.population;
    if (!previous.catalog.empty())
        require(p.catalog == previous.catalog && p.loot == previous.loot && p.nextBag >= previous.nextBag);
    if (p.catalog.empty()) {
        require(p == PopulationState{});
        return;
    }
    require(validUuid(p.catalog) && validUuid(p.loot) && p.nextBag > 0 && p.active.size() <= awakePerPlayer*std::max<std::size_t>(1,p.participants.size()));
    for (auto id : p.participants) require(battle.players.contains(id));
    for (auto id : ids) require(id < spawnBase || p.active.contains(id));
    for (auto& [id,b] : p.active) {
        require(id > spawnBase && ids.contains(id) && !battle.players.contains(id) &&
                std::isfinite(b.yaw) && std::isfinite(b.home.z) && b.waypoint >= 0 && b.due >= 0 &&
                b.mode >= Intent::idle && b.mode <= Intent::civilian);
        (void)World::regionAt(b.home.x,b.home.y);
        auto e = battle.enemies.find(id);
        require((e == battle.enemies.end()) == (b.mode == Intent::civilian));
        if (e != battle.enemies.end()) {
            require((b.mode == Intent::dead) == (e->second.health == 0));
            if (e->second.target) require(p.participants.contains(e->second.target));
        }
    }
    for (auto& [id,d] : p.asleep)
        require(id > spawnBase && !ids.contains(id) && d.health >= 0 && d.ready >= 0 && d.respawn >= 0 &&
                d.waypoint >= 0 && (d.health == 0) == (d.respawn != 0));
    for (auto& [id,b] : p.bags) {
        require(id > 0 && id < p.nextBag && battle.players.contains(b.owner) && b.expires > 0 &&
                std::isfinite(b.position.z) && !b.items.empty());
        (void)World::regionAt(b.position.x,b.position.y);
        for (auto& item : b.items) require(item.definition > 0 && item.count > 0 && item.score >= 0);
        if (id < previous.nextBag) require(previous.bags.contains(id) && previous.bags.at(id) == b);
    }
}

void writePopulation(Driver& db, PopulationState const& old, PopulationState const& p) {
    if (old.catalog != p.catalog || old.nextBag != p.nextBag) {
        db.exec("DELETE FROM everward_population");
        db.prepare("INSERT INTO everward_population (singleton,catalog_id,loot_id,next_bag) VALUES (1,?,?,?)")
            ->execute({p.catalog,p.loot,p.nextBag});
    }
    if (old.participants != p.participants) {
        db.exec("DELETE FROM everward_participants");
        auto join = db.prepare("INSERT INTO everward_participants (entity_id) VALUES (?)");
        for (auto id : p.participants) join->execute({id});
    }
    if (old.active != p.active) {
        db.exec("DELETE FROM everward_actors");
        auto insert = db.prepare("INSERT INTO everward_actors (entity_id,home_x,home_y,home_z,yaw,intent,waypoint_index,"
                                 "due_tick) VALUES (?,?,?,?,?,?,?,?)");
        for (auto& [id,b] : p.active)
            insert->execute({id,b.home.x,b.home.y,b.home.z,b.yaw,static_cast<I>(b.mode),b.waypoint,b.due});
    }
    if (old.asleep != p.asleep) {
        auto erase = db.prepare("DELETE FROM everward_dormant WHERE entity_id=?");
        auto insert = db.prepare("INSERT INTO everward_dormant (entity_id,health,respawn_tick,attack_ready,waypoint_index)"
                                 " VALUES (?,?,?,?,?)");
        for (auto& [id,d] : old.asleep)
            if (!p.asleep.contains(id) || p.asleep.at(id) != d) erase->execute({id});
        for (auto& [id,d] : p.asleep)
            if (!old.asleep.contains(id) || old.asleep.at(id) != d)
                insert->execute({id,I{d.health},d.respawn,d.ready,d.waypoint});
    }
    if (old.bags != p.bags) {
        auto erase = db.prepare("DELETE FROM everward_loot WHERE bag_id=?");
        for (auto& [id,b] : old.bags) if (!p.bags.contains(id)) erase->execute({id});
        auto insert = db.prepare("INSERT INTO everward_loot (bag_id,ordinal_id,owner_id,expires_tick,x,y,z,definition_id,"
                                 "quantity,gear_score) VALUES (?,?,?,?,?,?,?,?,?,?)");
        for (auto& [id,b] : p.bags) {
            if (old.bags.contains(id)) continue;
            I n = 0;
            for (auto& item : b.items)
                insert->execute({id,n++,b.owner,b.expires,b.position.x,b.position.y,b.position.z,
                                 I{item.definition},I{item.count},I{item.score}});
        }
    }
}
} // namespace

void verifyBattleSchema(Driver& db) {
    for (auto sql : {mastery,vitals,enemies,timers,impacts,catalog,participants,actors,dormant,drops})
        db.query(std::string(sql)+" WHERE 1=0");
}

void readBattle(Driver& db, Checkpoint& save) {
    auto& state = save.battle;
    readPopulation(db,state.population);
    for (auto const& r : db.query(mastery)) {
        auto& pools = save.profiles.at(integer(r[0])).mastery;
        MasteryState m{integer<int>(r[2]), integer(r[3]), decode(text(r[7])),
                       {integer<U>(r[4]),integer<U>(r[5]),integer<U>(r[6])}};
        require(pools.emplace(integer<U>(r[1]), std::move(m)).second);
    }
    for (auto const& r : db.query(vitals)) {
        Vitals v{real(r[1]), real(r[2]), integer(r[3]), integer(r[4]), integer(r[5]), integer(r[6]),
                 integer(r[7]), integer(r[8]), {real(r[9]),real(r[10]),real(r[11])}, {}};
        require(state.players.emplace(integer(r[0]), std::move(v)).second);
    }
    for (auto const& r : db.query(timers))
        require(state.players.at(integer(r[0])).cooldowns.emplace(text(r[1]),integer(r[2])).second);
    for (auto const& r : db.query(enemies)) {
        Enemy e{text(r[1]), integer<int>(r[2]), integer<int>(r[3]), integer(r[4]),
                integer(r[5]),integer(r[6]),integer<int>(r[7])};
        require(state.enemies.emplace(integer(r[0]), std::move(e)).second);
    }
    for (auto const& r : db.query(std::string(impacts)+" ORDER BY ordinal_id")) {
        require(integer<std::size_t>(r[0]) == state.pending.size());
        state.pending.push_back({integer(r[1]),integer(r[2]),integer(r[3]),integer<U>(r[4]),
                                 integer<int>(r[5]),integer<int>(r[6]),real(r[7]),real(r[8]),real(r[9])});
    }
}

void checkBattle(Checkpoint const& save, Battle const& previous) {
    auto const& state = save.battle;
    for (auto const& [id,v] : previous.players)
        require(state.players.contains(id) && state.players.at(id).home == v.home);
    for (auto const& [id,c] : save.profiles) {
        for (auto const& [pool,m] : c.mastery) {
            require(pool && m.rank >= 0 && m.xp >= 0 && m.bought.size() <= 256);
            std::set<U> purchased, assigned;
            for (auto node : m.bought) require(node && purchased.insert(node).second);
            for (auto node : m.slots)
                if (node) require(purchased.contains(node) && assigned.insert(node).second);
        }
    }
    for (auto const& [id,v] : state.players) {
        require(save.profiles.contains(id) && v.health >= 0 && v.health < 1e7 && v.mana >= 0 && v.mana <= 100 &&
                (v.health == 0) == (v.respawn != 0) && v.attackReady >= 0 && v.respawn >= 0 && v.healAt >= 0 &&
                v.manaAt >= 0 && v.kills >= 0 && v.deaths >= 0 && std::isfinite(v.home.z));
        (void)World::regionAt(v.home.x,v.home.y);
        for (auto const& [key,tick] : v.cooldowns) require(!key.empty() && key.size() <= 255 && tick >= 0);
    }
    std::set<I> ids;
    for (auto const& e : save.entities) ids.insert(e.id);
    checkPopulation(state,previous.population,ids);
    for (auto const& [id,e] : state.enemies)
        require(ids.contains(id) && !save.profiles.contains(id) && !e.base.empty() && e.base.size() <= 255 &&
                e.level > 0 && e.health >= 0 && e.attackReady >= 0 && e.respawn >= 0 && weapon(e.slot) &&
                (e.health == 0) == (e.respawn != 0) && (!e.target || (e.health && state.players.contains(e.target))));
    for (auto const& hit : state.pending)
        require(state.players.contains(hit.source) && state.enemies.contains(hit.target) && hit.pool &&
                weapon(hit.slot) && hit.due > 0 && hit.damage > 0 && hit.reach > 0 && std::isfinite(hit.reach) &&
                std::isfinite(hit.threshold) && std::isfinite(hit.bonus) && hit.bonus > 0);
}

void writeBattle(Driver& db, Profiles const& old, Battle const& previous, Checkpoint const& save) {
    for (auto const& [id,c] : save.profiles) {
        auto it = old.find(id);
        if (it == old.end() ? c.mastery.empty() : it->second.mastery == c.mastery) continue;
        db.prepare("DELETE FROM everward_mastery WHERE entity_id=?")->execute({id});
        auto insert = db.prepare("INSERT INTO everward_mastery (entity_id,pool_id,rank_value,xp,slot0,slot1,slot2,"
                                 "purchased) VALUES (?,?,?,?,?,?,?,?)");
        for (auto const& [pool,m] : c.mastery)
            insert->execute({id,I{pool},I{m.rank},m.xp,I{m.slots[0]},I{m.slots[1]},I{m.slots[2]},encode(m.bought)});
    }
    auto const& state = save.battle;
    if (previous == state) return;
    writePopulation(db,previous.population,state.population);
    // A change to the streamed population or gathering state alone does
    // not change any of the combat tables below.
    if (previous.players==state.players && previous.enemies==state.enemies &&
        previous.pending==state.pending) return;
    // The caller holds the same revision lock and transaction as the world,
    // inventory and XP writes. No strike may be credited twice after a restart.
    db.exec("DELETE FROM everward_impacts");
    db.exec("DELETE FROM everward_cooldowns");
    db.exec("DELETE FROM everward_enemies");
    db.exec("DELETE FROM everward_vitals");
    auto player = db.prepare("INSERT INTO everward_vitals (entity_id,health,mana,attack_ready,respawn_tick,heal_tick,"
                             "mana_tick,kills,deaths,home_x,home_y,home_z) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)");
    auto cooldown = db.prepare("INSERT INTO everward_cooldowns (entity_id,ability,ready_tick) VALUES (?,?,?)");
    for (auto const& [id,v] : state.players) {
        player->execute({id,v.health,v.mana,v.attackReady,v.respawn,v.healAt,v.manaAt,v.kills,v.deaths,
                         v.home.x,v.home.y,v.home.z});
        for (auto const& [name,tick] : v.cooldowns) cooldown->execute({id,name,tick});
    }
    auto enemy = db.prepare("INSERT INTO everward_enemies (entity_id,creature,enemy_level,health,target_id,attack_ready,"
                            "respawn_tick,weapon_slot) VALUES (?,?,?,?,?,?,?,?)");
    for (auto const& [id,e] : state.enemies)
        enemy->execute({id,e.base,I{e.level},I{e.health},e.target,e.attackReady,e.respawn,I{e.slot}});
    auto hit = db.prepare("INSERT INTO everward_impacts (ordinal_id,source_id,target_id,due_tick,pool_id,weapon_slot,"
                          "damage,reach,threshold_value,bonus) VALUES (?,?,?,?,?,?,?,?,?,?)");
    I index = 0;
    for (auto const& p : state.pending)
        hit->execute({index++,p.source,p.target,p.due,I{p.pool},I{p.slot},I{p.damage},p.reach,p.threshold,p.bonus});
}
} // namespace everward::db
