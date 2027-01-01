#pragma once

#include "game/Abilities.hpp"
#include "game/Battle.hpp"
#include "game/Damage.hpp"
#include "game/Encounters.hpp"
#include "game/Mastery.hpp"
#include "game/World.hpp"

#include <functional>
#include <optional>
#include <random>
#include <set>

namespace everward {
class Quests;

// A straight, authored-speed strike. Coordinates use the same feet-relative
// convention as PhysicalMap::clear, which raises both ends to chest height.
struct ProjectilePath {
    Vec3 origin{}, direction{};
    double travelled{};
    [[nodiscard]] Vec3 at(double range) const;
    [[nodiscard]] std::optional<double> contact(Vec3 feet,double end) const;
    [[nodiscard]] bool pass(PhysicalMap const* map,double end) const;
};

// Feedback is transient. Numeric damage, targeting and contact timing are
// still decided by the simulation, including when a hit lands in a later tick.
struct CombatNotice {
    CombatId player{}, enemy{};
    double dealt{}, remaining{}, full{};
    HitDetails details{};
    std::string ability{};
    bool incoming{};
    // Captured at cast time, consumed only by a resolved damaging hit.
    bool screamFortify{};
    bool periodic{};
    std::string status{};
    double periodicBase{};
    EnemyImpact impact{};
};

// Commands run on the world thread. Only the checkpoint contains mutable
// gameplay state, including strikes that cross a save boundary.
class Combat {
public:
    using Events = std::function<void(std::string const&, std::string const&)>;
    Combat(World&, std::map<CombatId, Character>&, Battle&, std::filesystem::path const&, Events, bool population = false);
    Encounters& encounters();
    void sync();
    void tick();
    void spawn(Entity const&, int level);
    void requireAlive(CombatId) const;
    void attack(CombatId actor, CombatId target, int slot, std::string const& kind);
    void swing(CombatId actor, std::vector<CombatId> const& targets, int slot, std::string const& kind);
    bool strikeStructure(CombatId actor,int slot,std::string const& kind,double yaw,
                         std::function<void()> const& authorize);
    [[nodiscard]] bool meleeContact(CombatId actor,CombatId target) const {
        return reachable(actor,target,damage_.reach());
    }
    void observe(std::function<void(CombatNotice const&)> sink) { observer_=std::move(sink); }
    // What a player's own session knows: block and dodge, gear, effects, and
    // which creatures their client has. One entry each, so nobody who joins
    // takes them from somebody else. Without an entry the defaults apply.
    void defend(CombatId player,std::function<bool(CombatId,CombatId,int&)> guard) { sides_[player].defend=std::move(guard); }
    void defendingHand(CombatId player,std::function<int(CombatId,int)> hand) { sides_[player].hand=std::move(hand); }
    void visibleTarget(CombatId player,std::function<bool(CombatId,CombatId)> visible) { sides_[player].visible=std::move(visible); }
    void armorBonus(CombatId player,std::function<double(CombatId,CombatId,bool)> bonus) { sides_[player].armor=std::move(bonus); }
    struct Bonuses {
        double chance{}, damage{}, critical{}, cooldownReduction{};
        std::vector<std::pair<std::string,double>> elements;
    };
    using Modifiers=std::function<Bonuses(CombatId,int,std::string_view,std::string_view,std::string const&,double,double,double)>;
    void modifiers(CombatId player,Modifiers fn) { sides_[player].modifiers=std::move(fn); }
    void onCast(CombatId player,std::function<void(CombatId,int)> fn) { sides_[player].cast=std::move(fn); }
    // Their session ends. Its functions must not be called any more.
    void release(CombatId player) { sides_.erase(player); }
    int abilityCooldown(CombatId actor,int slot,int ticks) const;
    void cast(CombatId actor, CombatId target, int slot, int index);
    using ContactTarget=std::function<CombatId(Vec3,double)>;
    void cast(CombatId actor, std::vector<CombatId> const& candidates, int slot, int index,
              std::optional<Vec3> aim = {}, ContactTarget atContact = {});
    void bindContacts(sqlite3* db) { abilities_.bindContacts(db); }
    bool nativeAim(CombatId actor,std::uint32_t pool,std::string const& name) const;
    void cancelContacts(CombatId actor,bool keepLaunched=false);
    bool awaitingImpact() const { return !contacts_.empty() || !battle_.pending.empty(); }
    void respawn(CombatId);
    void respawn(CombatId, Vec3);
    // Somebody helped them up: alive again where they lie, with a share of the full health.
    void helpUp(CombatId, double share);
    // Getting up (r_DeathsDoorRecover) has 2 s without any harm. When it ends,
    // Status_Common_Revive_DmgRed halves all damage for 2 s more.
    static constexpr CombatId unhurtFor=2*World::ticksPerSecond, guardedFor=2*World::ticksPerSecond;
    static constexpr double guardedShare=.5;
    [[nodiscard]] bool unhurt(CombatId id) const {
        auto it=raised_.find(id);
        return it!=raised_.end() && after()-it->second<unhurtFor;
    }
    EnemyStrike const* enemyStrike(CombatId source) const;
    void periodicDamage(CombatId actor,CombatId source,double amount,std::string const& element,double factor,
                        std::string const& effect={});
    int maximum(CombatId) const;
    int level(CombatId id) const { return levels_.level(characters_.at(id)); }
    void attach(Quests& quests) { quests_ = &quests; }
    void resize(CombatId, int oldMaximum);
    std::uint32_t pool(CombatId, int slot) const;
    Mastery const& mastery() const { return mastery_; }
    Damage const& damage() const { return damage_; }
    Levels const& levels() const { return levels_; }
    std::size_t abilityCount() const { return abilities_.size(); }
    void visitContacts(CombatId who,auto visit) const {
        for (auto const& c:contacts_) if (c.actor==who)
            visit(c.name,c.aim,c.due,c.hit);
    }

private:
    friend class Encounters;
    std::unique_ptr<Encounters> encounters_;
    World& world_;
    std::map<CombatId, Character>& characters_;
    Battle& battle_;
    Levels levels_;
    struct Side {
        std::function<bool(CombatId,CombatId,int&)> defend{};
        std::function<int(CombatId,int)> hand{};
        std::function<bool(CombatId,CombatId)> visible{};
        std::function<double(CombatId,CombatId,bool)> armor{};
        Modifiers modifiers{};
        std::function<void(CombatId,int)> cast{};
    };
    std::map<CombatId,Side> sides_;
    std::map<CombatId,CombatId> raised_; // helped up, and the tick of it
    Side const& side(CombatId player) const {
        static Side const none{};
        auto it=sides_.find(player);
        return it==sides_.end() ? none : it->second;
    }
    bool sees(CombatId player,CombatId target) const {
        auto const& visible=side(player).visible;
        return !visible || visible(player,target);
    }
    Damage damage_;
    Mastery mastery_;
    Abilities abilities_;
    Events emit_;
    std::function<void(CombatNotice const&)> observer_;
    std::vector<std::pair<Impact,CombatNotice>> notices_;
    struct Contact {
        CombatId actor{},due{},weaponCandidate{};
        std::uint32_t pool{};
        int slot{};
        Vec3 aim{};
        std::string name,instance;
        AbilityHit hit;
        std::string shield{};
        std::set<CombatId> struck{};
        bool screamFortify{};
        ContactTarget atContact{};
        std::optional<ProjectilePath> flight{};
    };
    std::vector<Contact> contacts_;
    bool land(Contact&);
    bool fly(Contact&);
    Quests* quests_{};
    // Recompute on import, character edits and XP awards, never per idle tick.
    std::map<CombatId,int> maxima_;
    std::mt19937 random_{std::random_device{}()};
    CombatId after(CombatId ticks = 0) const;
    double distance(CombatId, CombatId) const;
    bool reachable(CombatId, CombatId, double reach) const;
    Item const& weapon(CombatId, int slot) const;
    int roll(CombatId, CombatId target, int slot, std::string const& kind, AbilityHit const&, HitDetails&,
             std::optional<double> travelled={});
    void resolve();
    void strike(Impact const&, CombatNotice = {});
    void retaliate(CombatId, Enemy&);
    void hurt(CombatNotice);
};

} // namespace everward
