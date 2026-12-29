#pragma once

#include "game/Abilities.hpp"
#include "game/Battle.hpp"
#include "game/Damage.hpp"
#include "game/Encounters.hpp"
#include "game/Mastery.hpp"
#include "game/World.hpp"

#include <functional>
#include <random>

namespace everward {
class Quests;

// Feedback is transient. Numeric damage, targeting and contact timing are
// still decided by the simulation, including when a hit lands in a later tick.
struct CombatNotice {
    CombatId player{}, enemy{};
    double dealt{}, remaining{}, full{};
    HitDetails details{};
    std::string ability{};
    bool incoming{};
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
    void observe(std::function<void(CombatNotice const&)> sink) { observer_=std::move(sink); }
    void defend(std::function<bool(CombatId,CombatId)> guard) { defender_=std::move(guard); }
    void cast(CombatId actor, CombatId target, int slot, int index);
    void respawn(CombatId);
    void respawn(CombatId, Vec3);
    int maximum(CombatId) const;
    int level(CombatId id) const { return levels_.level(characters_.at(id)); }
    void attach(Quests& quests) { quests_ = &quests; }
    void resize(CombatId, int oldMaximum);
    std::uint32_t pool(CombatId, int slot) const;
    Mastery const& mastery() const { return mastery_; }
    Damage const& damage() const { return damage_; }
    Levels const& levels() const { return levels_; }
    std::size_t abilityCount() const { return abilities_.size(); }

private:
    friend class Encounters;
    std::unique_ptr<Encounters> encounters_;
    World& world_;
    std::map<CombatId, Character>& characters_;
    Battle& battle_;
    Levels levels_;
    std::function<bool(CombatId,CombatId)> defender_;
    Damage damage_;
    Mastery mastery_;
    Abilities abilities_;
    Events emit_;
    std::function<void(CombatNotice const&)> observer_;
    std::vector<std::pair<Impact,CombatNotice>> notices_;
    Quests* quests_{};
    // Recompute on import, character edits and XP awards, never per idle tick.
    std::map<CombatId,int> maxima_;
    std::mt19937 random_{std::random_device{}()};
    CombatId after(CombatId ticks = 0) const;
    double distance(CombatId, CombatId) const;
    bool reachable(CombatId, CombatId, double reach) const;
    Item const& weapon(CombatId, int slot) const;
    int roll(CombatId, Enemy const&, int slot, std::string const& kind, AbilityHit const&, HitDetails&);
    void resolve();
    void strike(Impact const&, CombatNotice = {});
    void retaliate(CombatId, Enemy&);
};

} // namespace everward
