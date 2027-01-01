#pragma once

#include "game/Character.hpp"
#include "game/StatusEffects.hpp"
#include <algorithm>
#include <cmath>

namespace everward {

// One instance per player session. Gameplay uses stable status names. Only
// the native projection translates names into build-specific tray indices.
class PlayerEffects {
    using Tick=StatusEffects::Tick;
    using Key=StatusEffects::Key;
    static constexpr StatusEffects::Source swordSource=tradeKey("ability_sword_finalstand");
    static constexpr Key finalStand=tradeKey("Status_Ability_Sword_FinalStand");
    Key stand_=finalStand;
    static constexpr Key damageReduction=tradeKey("BaseDamageReduction");
    static constexpr Key guardReduction=tradeKey("BlockDamageReduction");
    static constexpr StatusEffects::Source campfire=tradeKey("Camp");
    std::string sword_,shield_;
public:
    static constexpr std::array<Key,5> attributes{
        tradeKey("MODConstitution"),tradeKey("MODFocus"),tradeKey("MODStrength"),
        tradeKey("MODDexterity"),tradeKey("MODIntelligence")
    };
    static constexpr Key manaRate=tradeKey("ManaRate");
    static constexpr Key screamFortify=tradeKey("VoidGauntlet_Scream_Fortify");
    static constexpr Key armor=tradeKey("ArmorFortify");
    static constexpr Key restoration=tradeKey("Status_Ability_Sword_FinalStand_Heal");
    static constexpr Key restorationHeal=tradeKey("Status_Ability_Sword_FinalStand_Heal_Heal");
    static constexpr StatusEffects::Source consumable=tradeKey("Consumable");
    static constexpr Key resting=tradeKey("CampRegenL0");
    // For an effect that lasts until it is taken off. The client is told 0.
    static constexpr Tick endless=Tick{1}<<40;
    StatusEffects statuses;

    bool fortify(Tick now,Tick duration,unsigned stacks,double amount) {
        if (!(amount>0 && amount<=1)) return false;
        StatusEffects::Spec spec;
        spec.id=screamFortify;
        spec.duration=duration;
        spec.maxStacks=stacks;
        spec.categories={tradeKey("Buff"),armor};
        spec.modifiers={{armor,amount}};
        spec.refreshDuration=false;
        spec.shown=true;
        return statuses.apply(spec,tradeKey("Upgrade_VoidGauntlet_Scream_FortifyPerHit"),
                              now,StatusEffects::Mode::Stack);
    }

    // "Resting", the one camp effect the level sheet names, for all levels: 3 %
    // of the health and a little mana each second while at the fire.
    void rest(bool there,Tick now) {
        bool on=statuses.active().contains({resting,campfire});
        if (!there) { if (on) statuses.remove(resting,campfire); return; }
        if (on) return;
        StatusEffects::Spec spec;
        spec.id=resting;
        spec.duration=endless;
        spec.period=30;
        spec.percent=.03;
        spec.modifiers={{manaRate,1}};
        spec.shown=spec.light=true;
        statuses.apply(spec,campfire,now);
    }

    bool startStand(Character const& c,Tick start,Tick duration,double damage,double guard,double restore=0) {
        auto const& worn=c.inventory.worn;
        if (!worn.contains(24) || !worn.contains(27) || !(damage>0 && damage<1 && guard>0 && guard<1) ||
            !(restore>=0 && restore<=1))
            return false;
        StatusEffects::Spec spec;
        spec.id=finalStand;
        spec.duration=duration;
        spec.categories={tradeKey("Buff"),tradeKey("LastStand")};
        spec.modifiers={{damageReduction,damage},{guardReduction,guard}};
        if (restore>0) {
            spec.id=restoration;
            spec.period=duration; // one payout on natural expiry, none on death or gear cancellation
            spec.modifiers.emplace(restorationHeal,restore);
        }
        spec.shown=true;
        spec.onDeath=true;
        if (!statuses.apply(spec,swordSource,start,StatusEffects::Mode::Replace)) return false;
        if (stand_!=spec.id) statuses.remove(stand_,swordSource);
        stand_=spec.id;
        sword_=worn.at(24).instance;
        shield_=worn.at(27).instance;
        return true;
    }
    void endStand() {
        statuses.remove(stand_,swordSource);
        sword_.clear();
        shield_.clear();
    }
    void checkGear(Character const& c,int hand,Tick now) {
        if (sword_.empty()) return;
        auto const& worn=c.inventory.worn;
        auto it=statuses.active().find({stand_,swordSource});
        // The timeline consumes the final pulse before expiring Restoration.
        if (hand!=24 || it==statuses.active().end() || (stand_==finalStand && it->second.end<=now) ||
            !worn.contains(24) || !worn.contains(27) ||
            worn.at(24).instance!=sword_ || worn.at(27).instance!=shield_) endStand();
    }
    [[nodiscard]] int damageTaken(int damage,Tick now) const {
        if (damage<=0) return damage;
        auto part=statuses.total(damageReduction,now);
        return std::max(1,static_cast<int>(std::round(damage*(1.-part))));
    }
    [[nodiscard]] double blockCost(double cost,Tick now) const {
        return cost*(1.-statuses.total(guardReduction,now));
    }
    bool project(Character& c,Tick now) const {
        std::array<int,5> points{};
        for (std::size_t i=0;i<points.size();++i)
            points[i]=static_cast<int>(std::clamp(statuses.total(attributes[i],now),0.,500.));
        auto rate=statuses.total(manaRate,now);
        bool changed=c.foodBonus!=points || c.foodManaRate!=rate;
        c.foodBonus=points;
        c.foodManaRate=rate;
        return changed;
    }
};

} // namespace everward
