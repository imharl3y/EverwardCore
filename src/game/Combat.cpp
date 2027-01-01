#include "game/Combat.hpp"
#include "game/CreatureMotion.hpp"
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

Vec3 ProjectilePath::at(double range) const {
    return {origin.x+range*direction.x,origin.y+range*direction.y,origin.z+range*direction.z};
}

std::optional<double> ProjectilePath::contact(Vec3 feet,double end) const {
    // Retain the existing direct-shot corridor and height tolerance, including
    // for level shots. A creature on another floor must not catch a flat ray.
    double flat=std::hypot(direction.x,direction.y);
    if (flat<1e-6) return {};
    double dx=feet.x-origin.x,dy=feet.y-origin.y;
    double along=(dx*direction.x+dy*direction.y)/(flat*flat);
    if (along<=travelled || along>end || std::abs(dx*direction.y-dy*direction.x)>.9*flat) return {};
    double height=origin.z+direction.z*along;
    if (height<feet.z-1.5 || height>feet.z+3.5) return {};
    return along;
}

bool ProjectilePath::pass(PhysicalMap const* map,double end) const {
    if (!map) return true;
    auto from=at(travelled),to=at(end);
    return map->terrain().contains(from.x,from.y) && map->terrain().contains(to.x,to.y) &&
           map->clear(from,to);
}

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

int Combat::abilityCooldown(Id id,int slot,int ticks) const {
    auto const& modifiers=side(id).modifiers;
    if (!modifiers || ticks<=0) return ticks;
    auto reduction=modifiers(id,slot,"cooldown",{},{},0.,battle_.players.at(id).health/maximum(id),1.).cooldownReduction;
    return std::max(1,static_cast<int>(std::ceil(ticks*(1.-std::clamp(reduction,0.,1.))-1e-9)));
}

int Combat::roll(Id id, Id target, int slot, std::string const& kind, AbilityHit const& hit, HitDetails& details,
                 std::optional<double> travelled) {
    auto& c = characters_.at(id);
    auto const& e=battle_.enemies.at(target);
    auto own=battle_.players.at(id).health/maximum(id);
    auto remaining=double(e.health)/damage_.enemyHealth(e.base,e.level);
    Bonuses bonus;
    if (auto const& modifiers=side(id).modifiers) {
        auto element=kind=="ability" ? hit.element : damage_.basicElement(weapon(id,slot),kind);
        bonus=modifiers(id,slot,kind,element,e.base,travelled ? *travelled : distance(id,target),own,remaining);
    }
    double chance = std::clamp(damage_.criticalChance(weapon(id,slot),c,levels_)+bonus.chance,0.,1.);
    bool critical = std::bernoulli_distribution(chance)(random_);
    auto total=damage_.hit(c,levels_,slot,e.base,e.level,kind,hit.coefficient,hit.element,
        own,remaining,critical,&details,bonus.damage+(critical ? bonus.critical : 0.));
    // A charge is separate weapon damage with its own elemental resistance.
    // Keep one strike so it cannot fire another round of on-hit effects.
    for (auto const& [element,coefficient]:bonus.elements)
        total+=damage_.hit(c,levels_,slot,e.base,e.level,"ability",coefficient,element,own,remaining);
    return total;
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
    auto amount = roll(id,target,slot,kind,{},notice.details);
    Impact hit{id,target,after(),pool(id,slot),slot,amount,damage_.reach()};
    v.attackReady = ready;
    strike(hit,std::move(notice));
    resolve();
}

bool Combat::strikeStructure(Id id,int slot,std::string const& kind,double yaw,
                             std::function<void()> const& authorize) {
    auto map=world_.map();
    if (!map || !map->scene()) return false;
    auto feet=world_.body(id).feet;
    auto contact=map->scene()->meleeStructure(feet,yaw,damage_.reach());
    if (!contact || !map->clear(feet,contact->point)) return false;
    requireAlive(id);
    encounters().requireParticipant(id);
    auto& player=battle_.players.at(id);
    if (player.attackReady>after() || damage_.ranged(weapon(id,slot))) return false;
    constexpr auto base="WB_TreeSoftwoodMedium";
    int hp=damage_.enemyHealth(base,1);
    auto amount=damage_.hit(characters_.at(id),levels_,slot,base,1,kind,0,{},
                            player.health/maximum(id),double(hp-contact->damage)/hp);
    auto ready=after(std::min(9,damage_.cooldown(weapon(id,slot))));
    authorize();
    if (!map->scene()->damageStructure(contact->id,amount,hp)) return false;
    player.attackReady=ready;
    emit_("structure.hit","instance="+std::to_string(contact->id)+" damage="+std::to_string(amount)+
          " remaining="+std::to_string(std::max(0,hp-contact->damage-amount)));
    return true;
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
        auto amount = roll(id,target,slot,kind,{},notice.details);
        hits.emplace_back(Impact{id,target,after(),pool(id,slot),slot,amount,damage_.reach()},std::move(notice));
    }
    if (hits.empty()) return;
    v.attackReady = ready;
    for (auto& [hit,notice] : hits) strike(hit,std::move(notice));
    resolve();
}

void Combat::cast(Id id, Id target, int slot, int index) {
    cast(id,std::vector<Id>{target},slot,index);
}

bool Combat::nativeAim(Id id,std::uint32_t key,std::string const& name) const {
    try {
        auto plan=abilities_.plan(name,mastery_.upgrades(characters_.at(id),key));
        return std::ranges::all_of(plan.hits,[](auto const& h) {
            return !h.contacts.empty() && !h.contacts.front().weapon;
        });
    } catch (std::invalid_argument const&) {
        return false; // Effect-only or unsupported ability.
    }
}

void Combat::cancelContacts(Id actor,bool keepLaunched) {
    // Swapping a weapon cancels the windup, not a shot already in flight.
    std::erase_if(contacts_,[&](auto const& c){return c.actor==actor && !(keepLaunched && c.flight);});
}

void Combat::cast(Id id, std::vector<Id> const& candidates, int slot, int index, std::optional<Vec3> aim,
                  ContactTarget atContact) {
    requireAlive(id);
    if (encounters_ && std::ranges::any_of(candidates,[](Id n){ return n>=spawnBase; }))
        encounters_->requireParticipant(id);
    auto& c = characters_.at(id);
    auto& v = battle_.players.at(id);
    auto key = pool(id,slot);
    auto name = mastery_.ability(c,key,index);
    check(!name.empty(), "Empty ability slot");
    check(!v.cooldowns.contains(name) || v.cooldowns.at(name) <= after(), "Ability on cooldown");
    auto upgrades=mastery_.upgrades(c,key);
    auto plan = abilities_.plan(name,upgrades);
    bool screamFortify=name=="ability_voidgauntlet_scream" && std::ranges::any_of(upgrades,[](auto const& upgrade) {
        return tradeKey(upgrade)==tradeKey("Upgrade_VoidGauntlet_Scream_FortifyPerHit");
    });
    check(!plan.shield || (slot == 24 && c.inventory.worn.contains(27)), "Shield required");
    check(v.mana >= plan.mana, "Insufficient mana");
    auto direction=aim;
    // The strike defines flight. A melee weapon may also throw a spear,
    // hatchet or dagger, so the weapon's ranged-basic flag is insufficient.
    bool fired=direction &&
        std::ranges::any_of(plan.hits,[](auto const& h){return h.speed>0 && h.contacts.empty();});
    if (fired) {
        encounters().requireParticipant(id);
        auto norm=std::hypot(direction->x,direction->y,direction->z);
        check(std::isfinite(norm) && norm>1e-6,"Expected projectile aim");
        direction=Vec3{direction->x/norm,direction->y/norm,direction->z/norm};
    }
    bool volumes=aim && std::ranges::any_of(plan.hits,[](auto const& hit){return !hit.contacts.empty();});
    bool live=aim && atContact && plan.liveExecutioner(name);
    if (volumes || live) {
        encounters().requireParticipant(id);
        double flat=std::hypot(aim->x,aim->y);
        check(std::isfinite(flat) && flat>1e-6,"Expected horizontal aim");
        *aim={aim->x/flat,aim->y/flat,0};
    }
    // An empty swing still spends resources. An explicit candidate must
    // be alive and reachable, and a stale first candidate must not hide
    // another valid contact. Direct plans strike only one target.
    auto selected=std::ranges::find_if(candidates,[&](Id n){
        auto foe=battle_.enemies.find(n);
        return foe!=battle_.enemies.end() && foe->second.health &&
               (!direction || sees(id,n)) && reachable(id,n,plan.reach);
    });
    check(fired || volumes || live || candidates.empty() || selected!=candidates.end(), "No living target in reach");
    if (auto const& started=side(id).cast) started(id,slot);
    std::vector<std::pair<Impact,CombatNotice>> hits;
    std::vector<Contact> contacts;
    for (auto const& hit : plan.hits) {
        if (fired && hit.speed>0 && hit.contacts.empty()) {
            contacts.push_back({id,after(hit.delayTicks),0,key,slot,*direction,name,weapon(id,slot).instance,hit});
        } else if (live || (volumes && !hit.contacts.empty())) {
            Id blade=!live && hit.contacts.front().weapon && selected!=candidates.end() ? *selected : 0;
            contacts.push_back({id,after(hit.delayTicks),blade,key,slot,*aim,name,weapon(id,slot).instance,hit});
            if (live) contacts.back().atContact=std::move(atContact);
            contacts.back().screamFortify=screamFortify;
            if (plan.shield) contacts.back().shield=c.inventory.worn.at(27).instance;
        } else if (selected!=candidates.end()) {
            Id target=*selected;
            auto range=distance(id,target);
            if (range > hit.reach) continue;
            auto due = after(hit.delayTicks + hit.travelTicks(range));
            CombatNotice notice;
            notice.ability = name;
            notice.screamFortify=screamFortify;
            auto amount = roll(id,target,slot,"ability",hit,notice.details);
            hits.emplace_back(Impact{id,target,due,key,slot,amount,hit.reach,hit.threshold,hit.bonus},std::move(notice));
        }
    }
    auto ready=after(abilityCooldown(id,slot,plan.cooldownTicks));
    for (auto& contact : contacts) contacts_.push_back(std::move(contact));
    for (auto& entry : hits) {
        battle_.pending.push_back(entry.first);
        if (observer_) notices_.push_back(std::move(entry));
    }
    v.cooldowns[name] = ready;
    if (plan.mana) {
        v.mana -= plan.mana;
        v.manaAt = after(v.mana == 0 ? 60 : 0);
    }
    emit_("combat.cast","id="+to_string(id)+" ability="+name+" ready="+to_string(v.cooldowns.at(name)));
    resolve();
}

bool Combat::fly(Contact& cast) {
    auto id=cast.actor;
    if (!battle_.population.participants.contains(id)) return false;
    if (!cast.flight) {
        auto const& worn=characters_.at(id).inventory.worn;
        if (!worn.contains(cast.slot) || worn.at(cast.slot).instance!=cast.instance) return false;
        cast.flight=ProjectilePath{point(world_.entity(id)),cast.aim};
        return true; // no free travel on the launch tick
    }
    auto& path=*cast.flight;
    auto const& hit=cast.hit;
    double end=std::min(hit.reach,hit.speed*double(after()-cast.due)/World::ticksPerSecond);
    if (end<=path.travelled) return true;
    Id target{};
    for (auto const& [other,enemy]:battle_.enemies) {
        if (other<=spawnBase || !enemy.health) continue;
        auto q=point(world_.entity(other));
        auto along=path.contact(q,end);
        if (!along || (target && *along>=end) || !sees(id,other)) continue;
        target=other;
        end=*along;
    }
    if (!path.pass(world_.map(),end)) {
        emit_("combat.miss","id="+to_string(id)+" reason=projectile-cover");
        return false;
    }
    if (!target) {
        path.travelled=end;
        return end<hit.reach;
    }
    // Check lateral clearance from the actual contact to the target too.
    auto q=point(world_.entity(target));
    auto map=world_.map();
    if (map && !map->clear(path.at(end),q)) return false;
    auto const& worn=characters_.at(id).inventory.worn;
    if (!worn.contains(cast.slot) || worn.at(cast.slot).instance!=cast.instance) return false;
    CombatNotice notice;
    notice.ability=cast.name;
    auto amount=roll(id,target,cast.slot,"ability",hit,notice.details,end);
    strike({id,target,after(),cast.pool,cast.slot,amount,hit.reach,hit.threshold,hit.bonus},std::move(notice));
    return false;
}

bool Combat::land(Contact& cast) {
    if (cast.hit.speed>0 && cast.hit.contacts.empty() && !cast.atContact) return fly(cast);
    auto id=cast.actor;
    auto const& worn=characters_.at(id).inventory.worn;
    if (!battle_.players.at(id).health || !battle_.population.participants.contains(id) ||
        !worn.contains(cast.slot) || worn.at(cast.slot).instance!=cast.instance ||
        (!cast.shield.empty() && (!worn.contains(27) || worn.at(27).instance!=cast.shield))) return false;
    auto const& p=world_.entity(id);
    auto const& hit=cast.hit;
    auto apply=[&](Id target,double reach) {
        CombatNotice notice;
        notice.ability=cast.name;
        notice.screamFortify=cast.screamFortify;
        auto amount=roll(id,target,cast.slot,"ability",hit,notice.details);
        if (hit.activeTicks>1) cast.struck.insert(target);
        strike({id,target,after(),cast.pool,cast.slot,amount,reach,hit.threshold,hit.bonus},std::move(notice));
    };
    if (cast.atContact) {
        // A press starts the cooldown once. Only this simulation tick
        // may resolve the direct blow, even when nobody was in reach then.
        double reach=std::min(damage_.reach(),hit.reach);
        Id target=cast.atContact(cast.aim,reach);
        auto enemy=battle_.enemies.find(target);
        if (target>spawnBase && enemy!=battle_.enemies.end() && enemy->second.health>0 &&
            reachable(id,target,reach)) apply(target,reach);
        return false;
    }
    // Use current bodies at the contact tick. Each creature takes a single
    // hit even when the weapon and supplemental volume overlap.
    auto const& first=hit.contacts.front();
    double reach=first.kind==ContactShape::Kind::hook ? first.length : hit.reach;
    for (auto const& [target,enemy] : battle_.enemies) {
        if (target<=spawnBase || !enemy.health || cast.struck.contains(target)) continue;
        auto const& q=world_.entity(target);
        double x=q.x-p.x,y=q.y-p.y,z=q.z-p.z;
        double along=x*cast.aim.x+y*cast.aim.y, across=x*cast.aim.y-y*cast.aim.x;
        bool blade=cast.weaponCandidate==target && distance(id,target)<=damage_.reach();
        if (!blade && !std::ranges::any_of(hit.contacts,[&](auto const& shape) {
                return shape.contains(along,across,z);
            })) continue;
        // A volume can reach actors outside this peer's acknowledged view.
        // Revalidate visibility at the damage frame, just like melee.
        if (!sees(id,target) || !reachable(id,target,reach)) continue;
        apply(target,reach);
    }
    return after()-cast.due < static_cast<Id>(hit.activeTicks-1);
}

void Combat::resolve() {
    if (!contacts_.empty()) {
        auto pending=std::exchange(contacts_,{});
        for (auto& cast : pending) {
            if (!battle_.players.at(cast.actor).health) continue;
            // A moving shield keeps testing the current bodies during its
            // authored window, with one damage application per creature.
            if (cast.due>after() || land(cast)) contacts_.push_back(std::move(cast));
        }
    }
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

EnemyStrike const* Combat::enemyStrike(Id id) const {
    auto brain=battle_.population.active.find(id);
    if (brain==battle_.population.active.end() || id<=spawnBase) return nullptr;
    auto const& base=battle_.enemies.at(id).base;
    auto const& list=damage_.enemyStrikes(base,id-spawnBase);
    auto attack=creatureAttack(base,brain->second.action);
    if (attack) {
        auto it=std::ranges::find(list,attack->name,&EnemyStrike::name);
        if (it!=list.end()) return &*it;
        return nullptr;
    }
    return damage_.enemyDefault(base,id-spawnBase);
}

void Combat::retaliate(Id id, Enemy& e) {
    auto actor = e.target;
    bool managed = encounters_ && id >= spawnBase;
    if (!actor || (!managed && after() < e.attackReady) ||
        (managed && !sees(actor,id)) ||
        !reachable(id,actor,damage_.enemyReach())) return;
    if (unhurt(actor)) { // the swing passes through them, as through a dodge
        if (!managed) e.attackReady=after(damage_.enemyCooldown());
        return;
    }
    auto spawn=managed ? id-spawnBase : 0;
    auto const* strike=enemyStrike(id);
    auto const& own=side(actor);
    auto bonus=own.armor ? own.armor(actor,after(),damage_.elementalAttack(e.base,spawn,strike)) : 0.;
    // The last swing against this enemy may have used a different weapon.
    auto hand=own.hand ? own.hand(actor,e.slot) : e.slot;
    auto stats = damage_.enemy(e.base,e.level,characters_.at(actor),levels_,hand,bonus,strike,spawn);
    if (own.defend && own.defend(actor,id,stats.damage)) {
        if (!managed) e.attackReady=after(damage_.enemyCooldown());
        return;
    }
    CombatNotice notice{actor,id,0,0,double(stats.damage),{}, {},true};
    notice.details.factor=stats.armorShare;
    notice.details.slot=hand;
    notice.details.element=strike ? std::string_view(strike->element) : damage_.enemyElement(e.base,spawn);
    notice.impact=strike ? strike->impact : damage_.enemyImpact(e.base,spawn);
    if (strike) {
        notice.status=strike->status;
        notice.ability=strike->name;
        notice.periodicBase=stats.periodicBase;
    }
    if (!managed) e.attackReady = after(damage_.enemyCooldown());
    hurt(std::move(notice));
}

void Combat::periodicDamage(Id actor,Id source,double amount,std::string const& element,double factor,
                            std::string const& effect) {
    if (!std::isfinite(amount) || amount<=0 || source<=spawnBase || !battle_.players.contains(actor)) return;
    CombatNotice pulse{actor,source,0,0,amount,{}, {},true};
    pulse.periodic=true;
    pulse.status=effect;
    pulse.details.element=element;
    pulse.details.factor=factor;
    hurt(std::move(pulse));
}

void Combat::hurt(CombatNotice notice) {
    auto actor=notice.player;
    auto& v=battle_.players.at(actor);
    if (v.health<=0 || notice.full<=0 || unhurt(actor)) return;
    if (raised_.contains(actor)) notice.full=std::max(1.,std::round(notice.full*(1-guardedShare)));
    notice.dealt=std::min(v.health,notice.full);
    v.health=std::max(0.,v.health-notice.full);
    notice.remaining=v.health;
    v.healAt=after(damage_.regenDelay());
    if (observer_) observer_(notice);
    emit_(notice.periodic ? "combat.periodic" : "combat.incoming",
          "id="+to_string(actor)+" source="+to_string(notice.enemy)+" damage="+to_string(notice.full));
    if (v.health > 0) return;
    increment(v.deaths);
    if (quests_) quests_->died(characters_.at(actor));
    v.respawn = after(damage_.respawnTicks());
    world_.setVelocity(actor,0,0,0);
    // Only an effect's own damage counts for the effect, not the blow that left it.
    bool outright=encounters_ && encounters_->outright(actor,notice.enemy,notice.periodic ? notice.status : std::string{});
    if (encounters_) encounters_->fell(actor,outright);
    for (auto& [key,enemy] : battle_.enemies)
        if (enemy.target == actor && !(encounters_ && encounters_->finishing(key))) enemy.target = enemy.attackReady = 0;
    std::erase_if(battle_.pending,[&](auto const& p){ return p.source == actor; });
    emit_("combat.death","id="+to_string(actor)+" respawn="+to_string(v.respawn)+(outright ? " outright=1" : ""));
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
    if (encounters_) {
        encounters_->stood(id);
        encounters_->refresh();
    }
    emit_("combat.respawn","id="+to_string(id));
}

void Combat::helpUp(Id id, double share) {
    auto& v = battle_.players.at(id);
    check(v.respawn != 0, "Character is alive");
    v.health = std::max(1.,maximum(id)*share);
    v.healAt = after(damage_.regenDelay());
    v.attackReady = v.respawn = 0;
    if (encounters_) {
        encounters_->stood(id);
        encounters_->refresh();
    }
    raised_[id] = after();
    emit_("combat.helped_up","id="+to_string(id));
}

void Combat::tick() {
    std::erase_if(raised_,[&](auto const& entry){ return after()-entry.second>=unhurtFor+guardedFor; });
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
        if (v.mana < 100 && now > v.manaAt)
            v.mana = std::min(100.,v.mana + 2.*(1.+characters_.at(id).foodManaRate)/World::ticksPerSecond);
        if (now < v.healAt) continue;
        int top = maximum(id);
        if (v.health < top) {
            v.health = std::min(double(top),v.health + damage_.regenPerSecond()*top/damage_.baseHealth());
            v.healAt = after(World::ticksPerSecond);
        }
    }
}
} // namespace everward
