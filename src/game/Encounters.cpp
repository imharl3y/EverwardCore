#include "game/Encounters.hpp"
#include "game/Combat.hpp"
#include "game/Quests.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
using Id = CombatId;
using std::to_string;
constexpr double radius = 192;
constexpr std::size_t capacity = 16;
// Local host policy for unattended bags. No traffic or wall clock dependency.
constexpr Id lifetime = 3 * 60 * World::ticksPerSecond;

void require(bool ok, char const* message) {
    if (!ok) throw std::invalid_argument(message);
}

double distance(Vec3 a, Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
Id entityId(Spawn const& s) {
    require(s.key > 0 && s.key <= std::numeric_limits<Id>::max()-spawnBase,"Invalid spawn key");
    return spawnBase + s.key;
}
} // namespace

std::string_view Encounters::modeName(Intent mode) {
    static constexpr std::array names{"idle","patrol","wander","chase","flee","return","attack","dead","alert","civilian"};
    return names.at(static_cast<std::size_t>(mode));
}

Encounters::Encounters(Combat& combat, std::filesystem::path const& dir)
    : combat_(combat), state_(combat.battle_.population), population_(dir), nav_(combat.world_.map()), loot_(dir) {
    require(loot_.source() == population_.identity() &&
            (combat.damage_.populationId().empty() || combat.damage_.populationId() == population_.identity()),
            "Combat, population and loot sources disagree");
}

Vec3 Encounters::position(Id id) const {
    auto const& e = combat_.world_.entity(id);
    return {e.x,e.y,e.z};
}

void Encounters::sync() {
    if (state_.catalog.empty()) {
        state_.catalog = population_.identity();
        state_.loot = loot_.identity();
    }
    require(state_.catalog == population_.identity() && state_.loot == loot_.identity(),
            "Population or loot catalog changed");
    for (auto& entity : combat_.world_.snapshot())
        require(entity.id < spawnBase || state_.active.contains(entity.id),"ID reserved for population");
    for (auto& [id,b] : state_.active) {
        auto s = population_.get(id-spawnBase);
        require(entityId(s) == id && combat_.world_.entity(id).name == s.base &&
                (b.mode == Intent::civilian) == s.civilian &&
                (s.civilian || combat_.battle_.enemies.at(id).level == s.level),"Saved spawn changed");
        sources_.insert_or_assign(id,std::move(s));
    }
    for (auto& hit : combat_.battle_.pending)
        if (hit.target >= spawnBase) requireParticipant(hit.source);
}

void Encounters::requireParticipant(Id actor) const {
    require(state_.participants.contains(actor),"Enter the population simulation first");
}

void Encounters::enter(Id actor) {
    combat_.requireAlive(actor);
    state_.participants.insert(actor);
    refresh();
}

void Encounters::leave(Id actor) {
    requireParticipant(actor);
    clearTarget(actor);
    state_.participants.erase(actor);
    std::erase_if(combat_.battle_.pending,[&](auto& p){ return p.source == actor && p.target >= spawnBase; });
    refresh();
}

void Encounters::clearTarget(Id player) {
    for (auto& [id,b] : state_.active) {
        if (b.mode == Intent::civilian) continue;
        auto& enemy = combat_.battle_.enemies.at(id);
        if (enemy.target != player) continue;
        enemy.target = 0;
        change(id,b,Intent::returning);
    }
}

void Encounters::retire(Id id) {
    stunned_.erase(id);
    auto& battle = combat_.battle_;
    auto& b = state_.active.at(id);
    if (b.mode != Intent::civilian) {
        auto& e = battle.enemies.at(id);
        if (e.respawn || e.health < combat_.damage_.enemyHealth(e.base,e.level) ||
            e.attackReady > combat_.after() || b.waypoint)
            state_.asleep[id] = {e.health,e.respawn,e.attackReady,b.waypoint};
        battle.enemies.erase(id);
        std::erase_if(battle.pending,[&](auto& p){ return p.target == id; });
    }
    combat_.world_.despawn(id);
    state_.active.erase(id);
    sources_.erase(id);
    paths_.erase(id);
}

bool Encounters::activate(Spawn const& s) {
    auto id = entityId(s);
    // Keep the authored layer. Try nearby support when static geometry or
    // another resident occupies the exact marker.
    constexpr double d = .8 / std::numbers::sqrt2;
    constexpr std::pair<double,double> offsets[]{{0,0},{.8,0},{-.8,0},{0,.8},{0,-.8},
                                                 {d,d},{-d,d},{d,-d},{-d,-d}};
    for (auto [dx,dy] : offsets) {
        auto home = nav_.stand({s.home.x+dx,s.home.y+dy,s.home.z});
        if (!home || distance(*home,s.home) > 1.8) continue;
        if (std::ranges::any_of(state_.active,[&](auto& pair){ return distance(pair.second.home,*home) < .7; }))
            continue;
        Brain b{*home,s.yaw,s.civilian ? Intent::civilian : Intent::idle};
        Entity entity{id,s.base,home->x,home->y,home->z};
        if (s.civilian) combat_.world_.spawn(entity);
        else {
            int top = combat_.damage_.enemyHealth(s.base,s.level);
            Enemy e{s.base,s.level,top};
            if (auto old = state_.asleep.find(id); old != state_.asleep.end()) {
                auto& saved = old->second;
                require(saved.health <= top,"Dormant creature health exceeds rules");
                b.waypoint = saved.waypoint;
                if (!saved.respawn || saved.respawn > combat_.after()) {
                    e.health = saved.health;
                    e.respawn = saved.respawn;
                    e.attackReady = saved.ready;
                    if (!e.health) b.mode = Intent::dead;
                }
                state_.asleep.erase(old);
            }
            combat_.world_.spawn(entity);
            combat_.battle_.enemies.emplace(id,e);
        }
        state_.active.emplace(id,b);
        sources_.emplace(id,s);
        return true;
    }
    return false;
}

void Encounters::refresh() {
    centers_.clear();
    auto now = combat_.after();
    std::erase_if(rejected_,[&](auto& r){return r.second <= now;});
    std::vector<std::vector<Spawn>> lists;
    for (auto actor : state_.participants) {
        auto p = centers_[actor] = position(actor);
        auto rows = population_.nearby(p,radius);
        auto priority = [&](Spawn const& s) {
            return distance(p,s.home) - (state_.active.contains(entityId(s)) ? 3 : 0);
        };
        std::stable_sort(rows.begin(),rows.end(),[&](auto& a,auto& b){ return priority(a) < priority(b); });
        lists.push_back(std::move(rows));
    }
    std::set<Id> wanted;
    // Keep living pursuits and in-flight attacks from flickering at the cap.
    for (auto& [id,b] : state_.active) {
        if (b.mode == Intent::civilian || state_.participants.empty()) continue;
        auto target = combat_.battle_.enemies.at(id).target;
        if (target && distance(position(target),b.home) <= radius) wanted.insert(id);
    }
    for (auto& hit : combat_.battle_.pending) if (hit.target >= spawnBase) wanted.insert(hit.target);
    // Round-robin admission across players. A blocked marker costs no slot.
    std::set<Id> tried;
    for (std::size_t i = 0; i < capacity*3 && wanted.size() < capacity; ++i) {
        for (auto& list : lists) {
            if (i >= list.size() || wanted.size() == capacity) continue;
            auto& s = list[i];
            Id id = entityId(s);
            if (!tried.insert(id).second || rejected_.contains(id)) continue;
            if (state_.active.contains(id) || activate(s)) wanted.insert(id);
            else rejected_[id] = combat_.after(30 * World::ticksPerSecond);
        }
    }
    std::vector<Id> outgoing;
    for (auto& [id,b] : state_.active) if (!wanted.contains(id)) outgoing.push_back(id);
    for (auto id : outgoing) retire(id);
}

void Encounters::hit(Id target, Id source) {
    auto& b = state_.active.at(target);
    auto& e = combat_.battle_.enemies.at(target);
    if (e.target == source && b.mode == Intent::attack) return;
    change(target,b,sources_.at(target).prey ? Intent::flee : Intent::chase);
    if (e.target != source) paths_.erase(target);
}

void Encounters::kill(Id target, Id source) {
    stunned_.erase(target);
    auto& e = combat_.battle_.enemies.at(target);
    change(target,state_.active.at(target),Intent::dead);
    int respawn = sources_.at(target).respawnTicks;
    if (respawn) e.respawn = combat_.after(respawn);
    auto items = loot_.roll(e.base,e.level,combat_.characters_.at(source),combat_.random_);
    if (items.empty()) return;
    require(state_.nextBag < std::numeric_limits<Id>::max(),"Loot IDs exhausted");
    auto id = state_.nextBag++;
    state_.bags.emplace(id,Bag{source,combat_.after(lifetime),position(target),std::move(items)});
    combat_.emit_("loot.drop","id="+to_string(source)+" bag="+to_string(id));
}

void Encounters::pickup(Id player, Id id) {
    combat_.requireAlive(player);
    requireParticipant(player);
    auto it = state_.bags.find(id);
    require(it != state_.bags.end() && it->second.owner == player && it->second.expires > combat_.after(),
            "Personal drop unavailable");
    auto from = position(player), to = it->second.position;
    auto map = combat_.world_.map();
    require(distance(from,to) <= 3 && (!map || map->clear(from,to)),"Drop too far away or obstructed");
    loot_.take(combat_.characters_.at(player),it->second.items);
    if (combat_.quests_) combat_.quests_->refresh(combat_.characters_.at(player));
    state_.bags.erase(it);
    combat_.emit_("loot.pickup","id="+to_string(player)+" bag="+to_string(id));
}

Encounters::Id Encounters::stagger(Id actor, int ticks) {
    require(ticks>0 && ticks<=150 && state_.active.contains(actor) &&
            combat_.battle_.enemies.contains(actor) && combat_.battle_.enemies.at(actor).health>0,
            "Expected a living creature and an authored stagger duration");
    auto& until=stunned_[actor];
    until=std::max(until,combat_.after(ticks));
    state_.active.at(actor).due=0;
    paths_.erase(actor);
    combat_.world_.setVelocity(actor,0,0,0);
    return until;
}

void Encounters::tick() {
    auto now = combat_.after();
    std::erase_if(stunned_,[&](auto const& p){return p.second<=now;});
    std::erase_if(state_.bags,[&](auto& pair){return pair.second.expires <= now;});
    if (state_.participants.empty()) return;
    if (centers_.empty() || now % 15 == 0) {
        for (auto actor : state_.participants) {
            if (!centers_.contains(actor) || distance(centers_.at(actor),position(actor)) >= 2 || now%900 == 0) {
                refresh();
                break;
            }
        }
    }
    // Bound route searches across the whole population and rotate priority.
    // Every NPC still moves and checks attack contact on every world tick.
    auto& active = state_.active;
    auto it = active.upper_bound(lastPlanner_);
    searches_ = 2;
    for (auto left = active.size(); left; --left) {
        if (it == active.end()) it = active.begin();
        auto& [id,b] = *it++;
        if (b.mode != Intent::civilian && !stunned_.contains(id))
            update(id,b,sources_.at(id),combat_.battle_.enemies.at(id));
    }
}
} // namespace everward
