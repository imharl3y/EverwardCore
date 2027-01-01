#pragma once

#include "game/Combat.hpp"
#include "game/NativePerks.hpp"
#include "game/NativeSets.hpp"

namespace everward {

// Calculate from the exact hand used by the attack. A second equipped
// weapon, a shield on the back and items in bags must not add their perks.
inline bool activeShield(Damage const& damage,Character const& c,int hand) {
    auto const& worn=c.inventory.worn;
    return hand==24 && worn.contains(24) && worn.contains(27) && damage.supportsShield(worn.at(24));
}

inline Combat::Bonuses nativeBonuses(Damage const& damage,Character const& c,NativeSets& sets,
        PlayerEffects& effects,CombatId now,int slot,std::string_view kind,std::string_view element,
        double range,double own,double target) {
    auto const& item=c.inventory.worn.at(slot);
    auto perks=NativePerks::evaluate(c,slot,activeShield(damage,c,slot),own,target);
    Combat::Bonuses out;
    out.cooldownReduction=perks.cooldownReduction;
    if (kind=="cooldown") return out;
    out.chance=perks.criticalChance;
    out.critical=perks.criticalDamage;
    out.elements=sets.elements(effects,now,damage.weapon(item));
    out.damage=(kind=="ability" ? perks.abilityDamage : perks.basicDamage)
        +perks.typedDamage(element)+NativePerks::empower(effects,now)
        +sets.bonus(effects,now,range,own,kind,damage.weapon(item));
    if ((kind=="heavy" || kind=="charged") && !damage.ranged(item))
        out.damage+=perks.heavyDamage;
    return out;
}

} // namespace everward
