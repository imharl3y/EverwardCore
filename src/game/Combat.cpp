#include "game/Combat.hpp"
#include "game/Quests.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
using Id = CombatId;
using std::to_string;
Vec3 point(Entity const& e) { return {e.x,e.y,e.z}; }

void check(bool condition, char const* message) {
    if (!condition) throw std::invalid_argument(message);
}

void increment(Id& count) {
    check(count < std::numeric_limits<Id>::max(), "Counter exhausted");
    ++count;
}
} // namespace

Combat::Combat(World& world, std::map<Id, Character>& characters, Battle& battle,
               std::filesystem::path const& dir, Events emit, bool population)
    : world_(world), characters_(characters), battle_(battle), levels_(dir / "levels.json"),
      damage_(dir), mastery_(dir), abilities_(dir), emit_(std::move(emit)) {
    if (population) encounters_ = std::make_unique<Encounters>(*this,dir);
    else check(battle.population.catalog.empty(),"World requires population=on");
    sync();
}

Encounters& Combat::encounters() {
    check(bool(encounters_), "Enable population in the world config");
    return *encounters_;
}

Id Combat::after(Id ticks) const {
    Id now = static_cast<Id>(world_.tick());
    check(ticks >= 0 && ticks <= std::numeric_limits<Id>::max()-now, "Combat clock exhausted");
    return now + ticks;
}

int Combat::maximum(Id id) const { return maxima_.at(id); }

void Combat::resize(Id id, int before) {
    auto& v = battle_.players.at(id);
    int top = maxima_[id] = damage_.maxHealth(characters_.at(id),levels_);
    if (before != top) v.health = v.health >= before ? top : v.health * top / before;
}

void Combat::sync() {
    if (encounters_) encounters_->sync();
    for (auto const& [id,c] : characters_) {
        mastery_.validate(c);
        levels_.validate(c);
        maxima_[id] = damage_.maxHealth(c,levels_);
        auto [it,added] = battle_.players.try_emplace(id);
        auto& v = it->second;
        if (added) {
            v.home = point(world_.entity(id));
            v.health = maximum(id);
        } else v.health = std::min(v.health, double(maximum(id)));
    }
    for (auto const& [id,e] : battle_.enemies) {
        check(world_.entity(id).name == e.base && e.health <= damage_.enemyHealth(e.base,e.level),
              "Enemy state incompatible with combat rules");
    }
    for (auto const& hit : battle_.pending) {
        check(hit.due > after() && battle_.players.at(hit.source).health > 0 &&
              battle_.enemies.at(hit.target).health > 0, "Invalid pending strike");
        (void)mastery_.unspent(characters_.at(hit.source),hit.pool);
    }
}

void Combat::spawn(Entity const& entity, int level) {
    check(!encounters_ || entity.id < spawnBase, "ID reserved for population");
    Enemy e{entity.name,level,damage_.enemyHealth(entity.name,level)};
    world_.spawn(entity);
    battle_.enemies.emplace(entity.id,std::move(e));
}

void Combat::requireAlive(Id id) const {
    check(battle_.players.contains(id) && battle_.players.at(id).health > 0, "Expected living character");
}

double Combat::distance(Id a, Id b) const {
    auto& p = world_.entity(a);
    auto& q = world_.entity(b);
    return std::hypot(p.x-q.x,p.y-q.y,p.z-q.z);
}

bool Combat::reachable(Id a, Id b, double reach) const {
    return distance(a,b) <= reach &&
        (!world_.map() || world_.map()->clear(point(world_.entity(a)),point(world_.entity(b))));
}

Item const& Combat::weapon(Id id, int slot) const {
    auto& worn = characters_.at(id).inventory.worn;
    check((slot == 24 || slot == 25) && worn.contains(slot), "Equip a weapon in slot 24 or 25");
    return worn.at(slot);
}

std::uint32_t Combat::pool(Id id, int slot) const {
    auto key = mastery_.poolFor(weapon(id,slot));
    check(key != 0, "Weapon has no mastery rules");
    return key;
}

int Combat::roll(Id id, Enemy const& e, int slot, std::string const& kind, AbilityHit const& hit, HitDetails& details) {
    auto& c = characters_.at(id);
    double chance = damage_.criticalChance(weapon(id,slot),c,levels_);
    bool critical = std::bernoulli_distribution(chance)(random_);
    return damage_.hit(c,levels_,slot,e.base,e.level,kind,hit.coefficient,hit.element,
        battle_.players.at(id).health/maximum(id),double(e.health)/damage_.enemyHealth(e.base,e.level),critical,&details);
}

void Combat::attack(Id id, Id target, int slot, std::string const& kind) {
    requireAlive(id);
    if (encounters_ && target >= spawnBase) encounters_->requireParticipant(id);
    auto& v = battle_.players.at(id);
    check(v.attackReady <= after(), "Weapon on cooldown");
    check(battle_.enemies.contains(target) && battle_.enemies.at(target).health, "Expected living enemy");
    check(reachable(id,target,damage_.reach()), "Target out of reach or obstructed");
    auto ready = after(damage_.cooldown(weapon(id,slot)));
    CombatNotice notice;
    auto amount = roll(id,battle_.enemies.at(target),slot,kind,{},notice.details);
    Impact hit{id,target,after(),pool(id,slot),slot,amount,damage_.reach()};
    v.attackReady = ready;
    strike(hit,std::move(notice));
    resolve();
}

void Combat::swing(Id id, std::vector<Id> const& targets, int slot, std::string const& kind) {
    requireAlive(id);
    encounters().requireParticipant(id);
    auto& v = battle_.players.at(id);
    check(v.attackReady <= after(), "Weapon on cooldown");
    check(!targets.empty() && targets.size()<=8 &&
          std::set<Id>(targets.begin(),targets.end()).size()==targets.size(), "Invalid swing");
    // The application orders a swing at animation contact. Match the
    // existing local_combat.SWUNG_TICKS guard once, not once per target.
    auto ready = after(std::min(9,damage_.cooldown(weapon(id,slot))));
    std::vector<std::pair<Impact,CombatNotice>> hits;
    for (auto target : targets) {
        auto enemy = battle_.enemies.find(target);
        if (target<spawnBase || enemy==battle_.enemies.end() || !enemy->second.health ||
            !reachable(id,target,damage_.reach())) continue;
        CombatNotice notice;
        auto amount = roll(id,enemy->second,slot,kind,{},notice.details);
        hits.emplace_back(Impact{id,target,after(),pool(id,slot),slot,amount,damage_.reach()},std::move(notice));
    }
    if (hits.empty()) return;
    v.attackReady = ready;
    for (auto& [hit,notice] : hits) strike(hit,std::move(notice));
    resolve();
}

void Combat::cast(Id id, Id target, int slot, int index) {
    requireAlive(id);
    if (encounters_ && target >= spawnBase) encounters_->requireParticipant(id);
    check(battle_.enemies.contains(target) && battle_.enemies.at(target).health, "Expected living enemy");
    auto& c = characters_.at(id);
    auto& v = battle_.players.at(id);
    auto key = pool(id,slot);
    auto name = mastery_.ability(c,key,index);
    check(!name.empty(), "Empty ability slot");
    check(!v.cooldowns.contains(name) || v.cooldowns.at(name) <= after(), "Ability on cooldown");
    auto plan = abilities_.plan(name,mastery_.upgrades(c,key));
    check(!plan.shield || (slot == 24 && c.inventory.worn.contains(27)), "Shield required");
    check(v.mana >= plan.mana, "Insufficient mana");
    check(reachable(id,target,plan.reach), "Target out of reach or obstructed");
    auto range = distance(id,target);
    std::vector<std::pair<Impact,CombatNotice>> hits;
    for (auto const& hit : plan.hits) {
        if (range > hit.reach) continue;
        auto due = after(hit.delayTicks + hit.travelTicks(range));
        CombatNotice notice;
        notice.ability = name;
        auto amount = roll(id,battle_.enemies.at(target),slot,"ability",hit,notice.details);
        hits.emplace_back(Impact{id,target,due,key,slot,amount,hit.reach,hit.threshold,hit.bonus},std::move(notice));
    }
    for (auto& entry : hits) {
        battle_.pending.push_back(entry.first);
        if (observer_) notices_.push_back(std::move(entry));
    }
    v.cooldowns[name] = after(plan.cooldownTicks);
    if (plan.mana) {
        v.mana -= plan.mana;
        v.manaAt = after(v.mana == 0 ? 60 : 0);
    }
    emit_("combat.cast","id="+to_string(id)+" ability="+name+" ready="+to_string(v.cooldowns.at(name)));
    resolve();
}

void Combat::resolve() {
    if (battle_.pending.empty()) return;
    auto queued = std::exchange(battle_.pending,{});
    for (auto const& hit : queued) {
        if (!battle_.players.at(hit.source).health || !battle_.enemies.at(hit.target).health) continue;
        if (hit.due > after()) battle_.pending.push_back(hit);
        else if (reachable(hit.source,hit.target,hit.reach)) {
            auto notice = std::ranges::find_if(notices_,[&](auto const& entry){return entry.first==hit;});
            if (notice==notices_.end()) strike(hit);
            else {
                auto report=std::move(notice->second);
                notices_.erase(notice);
                strike(hit,std::move(report));
            }
        }
        else emit_("combat.miss","target="+to_string(hit.target)+" reason=range-or-cover");
    }
    std::erase_if(battle_.pending,[&](auto const& p){ return !battle_.enemies.at(p.target).health; });
}

void Combat::strike(Impact const& hit, CombatNotice notice) {
    auto& e = battle_.enemies.at(hit.target);
    auto& c = characters_.at(hit.source);
    auto& v = battle_.players.at(hit.source);
    auto stats = damage_.enemy(e.base,e.level,c,levels_,hit.slot);
    AbilityHit scale;
    scale.threshold = hit.threshold;
    scale.bonus = hit.bonus;
    auto full = std::max(1.,std::round(hit.damage * scale.scale(e.health,stats.maxHealth)));
    auto amount = static_cast<int>(std::min(double(e.health),full));
    e.health -= amount;
    v.healAt = after(damage_.regenDelay());
    if (observer_ && !notice.details.element.empty()) {
        notice.player=hit.source;
        notice.enemy=hit.target;
        notice.dealt=amount;
        notice.remaining=e.health;
        notice.full=full;
        observer_(notice);
    }
    emit_("combat.hit","id="+to_string(hit.source)+" target="+to_string(hit.target)+
          " damage="+to_string(amount)+" remaining="+to_string(e.health));
    if (e.health) {
        if (encounters_ && hit.target >= spawnBase) encounters_->hit(hit.target,hit.source);
        else if (!e.target) e.attackReady = after(damage_.enemyCooldown());
        e.target = hit.source;
        e.slot = hit.slot;
        return;
    }
    e.target = e.attackReady = 0;
    e.respawn = after(60 * World::ticksPerSecond); // Unmarked creature default.
    if (encounters_ && hit.target >= spawnBase) encounters_->kill(hit.target,hit.source);
    increment(v.kills);
    auto before = maximum(hit.source);
    auto awarded = stats.xp > 0 ? levels_.award(c,stats.xp) : 0;
    if (stats.xp > 0) mastery_.award(c,hit.pool,stats.xp);
    if (quests_ && !c.quests.active.empty()) quests_->killed(c,e.base);
    resize(hit.source,before);
    emit_("combat.kill","id="+to_string(hit.source)+" target="+to_string(hit.target)+
          " xp="+to_string(awarded)+" base_xp="+to_string(stats.xp));
}

void Combat::retaliate(Id id, Enemy& e) {
    auto actor = e.target;
    bool managed = encounters_ && id >= spawnBase;
    if (!actor || (!managed && after() < e.attackReady) || !reachable(id,actor,damage_.enemyReach())) return;
    if (defender_ && defender_(actor,id)) {
        if (!managed) e.attackReady=after(damage_.enemyCooldown());
        return;
    }
    auto& v = battle_.players.at(actor);
    auto stats = damage_.enemy(e.base,e.level,characters_.at(actor),levels_,e.slot);
    auto taken = std::min(v.health,double(stats.damage));
    v.health = std::max(0.,v.health-stats.damage);
    if (observer_) observer_({actor,id,taken,v.health,double(stats.damage),{}, {},true});
    v.healAt = after(damage_.regenDelay());
    if (!managed) e.attackReady = after(damage_.enemyCooldown());
    emit_("combat.incoming","id="+to_string(actor)+" source="+to_string(id)+" damage="+to_string(stats.damage));
    if (v.health > 0) return;
    increment(v.deaths);
    if (quests_) quests_->died(characters_.at(actor));
    v.respawn = after(damage_.respawnTicks());
    world_.setVelocity(actor,0,0,0);
    if (encounters_) encounters_->clearTarget(actor);
    for (auto& [key,enemy] : battle_.enemies)
        if (enemy.target == actor) enemy.target = enemy.attackReady = 0;
    std::erase_if(battle_.pending,[&](auto const& p){ return p.source == actor; });
    emit_("combat.death","id="+to_string(actor)+" respawn="+to_string(v.respawn));
}

void Combat::respawn(Id id) {
    respawn(id,battle_.players.at(id).home);
}

void Combat::respawn(Id id, Vec3 destination) {
    auto& v = battle_.players.at(id);
    check(v.respawn != 0, "Character is alive");
    world_.move(id,destination.x,destination.y,destination.z);
    v.health = maximum(id);
    v.mana = 100;
    v.attackReady = v.respawn = v.healAt = v.manaAt = 0;
    if (encounters_) encounters_->refresh();
    emit_("combat.respawn","id="+to_string(id));
}

void Combat::tick() {
    resolve();
    // Discard metadata for misses, cancelled casts and despawned targets.
    std::erase_if(notices_,[&](auto const& entry){ return entry.first.due<=after(); });
    if (encounters_) encounters_->tick();
    auto now = after();
    for (auto& [id,e] : battle_.enemies) {
        if (encounters_ && id >= spawnBase) continue;
        if (e.respawn && now >= e.respawn) {
            e.health = damage_.enemyHealth(e.base,e.level);
            e.respawn = 0;
            emit_("combat.enemy_respawn","id="+to_string(id));
        } else if (e.target) retaliate(id,e);
    }
    for (auto& [id,v] : battle_.players) {
        std::erase_if(v.cooldowns,[&](auto const& entry){ return entry.second <= now; });
        if (v.respawn) {
            if (now >= v.respawn) respawn(id);
            continue;
        }
        if (quests_ && battle_.population.participants.contains(id))
            quests_->visit(characters_.at(id),point(world_.entity(id)));
        if (v.mana < 100 && now > v.manaAt) v.mana = std::min(100.,v.mana + 2./World::ticksPerSecond);
        if (now < v.healAt) continue;
        int top = maximum(id);
        if (v.health < top) {
            v.health = std::min(double(top),v.health + damage_.regenPerSecond()*top/damage_.baseHealth());
            v.healAt = after(World::ticksPerSecond);
        }
    }
}
} // namespace everward
