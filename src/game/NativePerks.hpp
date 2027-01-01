#pragma once

#include "game/PlayerEffects.hpp"
#include "game/World.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace everward {

// The installed 1,821-trait catalogue uses NativeGear's one-based indices.
// Sources: javelindata_perks*, ability_perks{,2025}, ability_gemperks,
// affixstats and statuseffects_perks{,2025}. Values are fractions, before
// the score multiplier. Only the caller with a matching catalogue opts in.
class NativePerks {
    using Tick=StatusEffects::Tick;
    using Key=StatusEffects::Key;

    // Keep the strongest N contributions to *one* authored ability. Distinct
    // abilities (even identically named I and II perks) have separate caps.
    template<std::size_t N> struct Stack {
        std::array<double,N> values{};
        void add(double value) {
            for (double& smaller:values) if (value>smaller) std::swap(value,smaller);
        }
        double sum() const {
            double value=0;
            for (double part:values) value+=part;
            return value;
        }
    };

    static constexpr double modern(int score) {
        return 1+.00365*(std::max(0,score-725)/5*5);
    }
    static constexpr double legacy(int score,double rate,int knee=550) {
        return 1+rate*(std::clamp(score,100,knee)-100);
    }
    static constexpr double swapped(int score) {
        return .01*(1+.008*((std::clamp(score,600,726)-600)/5*5));
    }

    struct Affix { std::string_view type; int charm,ringII,ring,armor; };
    // Void damage uses DMGCorruption. The old thrust ring is spelled DmgThurst.
    static constexpr std::array<Affix,9> affixes{{
        {"Slash",871,929,1470,0},{"Strike",1096,1060,1215,0},{"Thrust",996,1055,1272,0},
        {"Arcane",898,1048,1331,1814},{"Fire",963,943,1337,1434},{"Ice",882,885,1266,1218},
        {"Nature",1021,860,1680,1591},{"Lightning",1061,865,1338,1548},{"Corruption",877,945,1274,1522}
    }};
    // Ward gems I-IV, amulet, shield, shared amulet/shield II status.
    // Same channel order as affixes. Acid has only broad elemental wards.
    struct Protection { std::array<int,4> gems; int amulet,shield,shared; };
    static constexpr std::array<Protection,9> protections{{
        {{442,225,234,95},1767,1746,1066}, {{329,167,330,257},1678,1181,1104},
        {{302,152,62,316},1184,1430,974},  {{51,331,296,55},1226,1578,1058},
        {{194,304,355,189},1254,1185,1028},{{429,139,196,29},1361,1610,1081},
        {{150,68,326,12},1351,1248,946},    {{385,276,26,177},1783,1528,981},
        {{388,128,422,360},1694,1428,1005}
    }};

public:
    // Feed every name in the final one-based order, including duplicates,
    // before inserting into a dictionary. Index changes must fail closed
    // even when the number of definitions has stayed the same.
    class Catalog {
        std::uint64_t hash_=14695981039346656037ULL;
        std::size_t count_{};
    public:
        constexpr void add(std::string_view name) {
            for (char c:name) {
                unsigned char byte=static_cast<unsigned char>(c);
                if (byte>='A' && byte<='Z') byte=static_cast<unsigned char>(byte-'A'+'a');
                hash_=(hash_^byte)*1099511628211ULL;
            }
            hash_*=1099511628211ULL; // NUL delimiter
            ++count_;
        }
        [[nodiscard]] constexpr bool matches() const {
            return count_==1821 && hash_==0x55cf2d17c647316cULL;
        }
    };

    // markUnsetCondition distinguishes legacy imported condition from
    // an explicit zero remainder. A broken item grants no passive effect.
    static bool usable(Item const& item) {
        return item.count==1 && (item.durability>0 || item.unsetCondition) &&
               item.score>=0 && item.score<=1000;
    }

    // javelindata_itemperkswaps, ItemClass mappings. Resolve the same affix
    // separately for each slot. Never replace stored instance data on read.
    static constexpr int resolve(int id,int slot) {
        if (slot==24 || slot==25) {
            switch (id) {
            case 1188: case 1250: case 1270: case 1294: case 1313: case 1384: case 1386:
            case 1390: case 1435: case 1446: case 1458: case 1523: case 1546: case 1553:
            case 1554: case 1555: case 1600: case 1617: case 1646: case 1686: case 1720:
            case 1776: case 1796: case 1802: return 1675; // Acutely Keen
            case 1167: case 1696: return 1432; // outgoing healing
            case 1211: case 1295: case 1296: case 1311: case 1358: case 1374: case 1421:
            case 1452: case 1454: case 1459: case 1464: case 1510: case 1512: case 1527:
            case 1556: case 1562: case 1583: case 1604: case 1615: case 1616: case 1633:
            case 1665: case 1743: case 1781: case 1785: case 1789: case 1811: case 1821:
                return 1203; // Acutely Empowered
            default: return id;
            }
        }
        if (slot<0 || slot>7) return id;
        switch (id) {
        case 1421: case 1604: case 1789: case 1811: return 1488; // highest attribute
        // Migrated pre-swap jewelry may have a two-hand stat (rows 85-99).
        case 1358: case 1616: case 1781: case 1167: case 1615:
            if (slot<5) return id;
            [[fallthrough]];
        case 1186: case 1187: case 1196: case 1229: case 1255: case 1262: case 1280:
        case 1299: case 1306: case 1308: case 1330: case 1349: case 1367: case 1382:
        case 1395: case 1416: case 1418: case 1468: case 1476: case 1501: case 1534:
        case 1579: case 1736: case 1740: case 1765:
            return slot==7 ? 1203 : slot==6 ? 1356 : 1488;
        default: return id;
        }
    }

    // Quick Revive II on a helmet, PerkID_Fixed_Head_QuickRevive: the part of
    // the time saved when helping somebody up, and when being helped up.
    static double quickRevive(Character const& c) {
        auto it=c.inventory.worn.find(0);
        if (it==c.inventory.worn.end() || !usable(it->second) ||
            std::ranges::find(it->second.perks,1000)==it->second.perks.end()) return 0;
        return std::min(1.,.3142*modern(it->second.score));
    }

    struct Totals {
        double criticalChance{},criticalDamage{},basicDamage{},abilityDamage{},heavyDamage{};
        double basicReduction{},abilityReduction{},cooldownReduction{},armor{};
        double outgoingHealing{},staminaDamage{};
        double keenEmpower{},keenEmpowerII{};
        double leechRing{},leechWeapon{},leechRingII{},leechWeaponII{};
        std::array<double,9> typed{};
        std::array<double,9> wards{};
        double physicalWard{},elementalWard{},siegeWard{};
        [[nodiscard]] double typedDamage(std::string_view type) const {
            for (std::size_t i=0;i<affixes.size();++i)
                if (affixes[i].type==type) return typed[i];
            return 0.;
        }
        [[nodiscard]] double typedReduction(std::string_view type) const {
            // DiminishReturns applies to these ABS columns. Only the linear
            // portion through PositiveStartValue is known for this ruleset.
            if (type=="Siege") return siegeWard;
            if (type=="Acid") return std::min(.30,elementalWard);
            if (type=="Standard") type="Slash";
            for (std::size_t i=0;i<affixes.size();++i)
                if (affixes[i].type==type)
                    return std::min(.30,wards[i]+(i<3 ? physicalWard : elementalWard));
            return 0.;
        }
    };

private:
    static void wardGem(Totals& out,int id) {
        constexpr std::array physical{251,206,264,299},elemental{172,158,295,433};
        constexpr std::array wilderness{370,96,183,1},spectral{137,141,134,178};
        constexpr std::array single{.006,.01,.015,.02};
        constexpr std::array major{.004,.0075,.01125,.015},minor{.00125,.0025,.00375,.005};
        for (std::size_t n=0;n<single.size();++n) {
            if (id==physical[n]) out.physicalWard+=single[n];
            if (id==elemental[n]) out.elementalWard+=single[n];
            if (id==wilderness[n]) { out.physicalWard+=major[n]; out.elementalWard+=minor[n]; }
            if (id==spectral[n]) { out.physicalWard+=minor[n]; out.elementalWard+=major[n]; }
            for (std::size_t i=0;i<protections.size();++i)
                if (id==protections[i].gems[n]) out.wards[i]+=.01*static_cast<double>(n+1);
        }
    }

public:
    // Called at combat resolution with the actual hand and fractions before
    // the strike. Slot zero is the armor/jewelry-only view.
    static Totals evaluate(Character const& c,int slot=0,bool shield=false,double own=1,double target=1) {
        Totals out;
        Stack<5> keenII,viciousII,enchantedII,skilledII,wardII,leechII,sacrifice;
        Stack<3> refreshing,base,crit,healing;
        Stack<2> stamina;
        Stack<1> keen,vicious,enchanted,trenchant,vengeance;
        std::array<Stack<1>,9> sharedWards{};
        double damage=0,ward=0;
        for (auto const& [position,item]:c.inventory.worn) {
            bool weapon=(slot==24 || slot==25) && position==slot;
            bool offhand=shield && position==27 && (slot==24 || slot==25);
            if (!weapon && !offhand && (position<0 || position>7)) continue;
            if (!usable(item)) continue;
            int score=item.score;
            double scale=modern(score);
            std::array<int,5> seen{};
            std::size_t used=0;
            for (int raw:item.perks) {
                int id=resolve(raw,position);
                if (!id || std::ranges::find(seen,id)!=seen.end()) continue;
                seen[used++]=id;
                switch (id) {
                case 1203: base.add(swapped(score)); break;
                case 1675: crit.add(swapped(score)); break;
                case 1432: healing.add(swapped(score)); break;
                case 1356: stamina.add(swapped(score)); break;
                // Keen, Vicious, Enchanted and Trenchant Strikes.
                case 1198: keen.add(.015*legacy(score,.0019)); break;
                case 1757: vicious.add(.015*legacy(score,.0019)); break;
                case 1787: enchanted.add(.015*legacy(score,.000635)); break;
                case 1461: trenchant.add(.016*legacy(score,.0109090909090909)); break;
                case 970:  out.heavyDamage+=.118*scale; break;
                case 1193: out.criticalChance+=.03*legacy(score,.0019); break;
                case 1012: keenII.add(.0315*scale); break;
                case 1031: viciousII.add(.0235*scale); break;
                case 1062: enchantedII.add(.018*scale); break;
                case 1110: skilledII.add(.012*scale); break;
                case 1612: refreshing.add(.02*legacy(score,.0008)); break;
                case 950:  out.cooldownReduction+=.0786*scale; break;
                case 1419: ward+=.01*legacy(score,.00167); break;
                case 852:  wardII.add(.016*scale); break;
                // Shield passives are valid only when the offhand is active.
                case 954:  if (offhand) out.abilityReduction+=.0314*scale; break;
                case 1277: if (offhand) out.abilityReduction+=.01*legacy(score,.00667); break;
                case 1113: if (offhand) damage+=.0314*scale; break;
                case 1485: if (offhand) damage+=.01*legacy(score,.00667); break;
                case 990:  if (offhand) out.cooldownReduction+=.0314*scale; break;
                case 1502: if (offhand) out.cooldownReduction+=.01*legacy(score,.00667,470); break;
                case 994:  vengeance.add(.0393*scale); break;
                case 1007: sacrifice.add(scale); break;
                // Ring trade-offs affect opposing attack types with opposite signs.
                case 859: out.abilityDamage+=.0393*scale; out.basicDamage-=.0786*scale; break;
                case 884: out.abilityDamage-=.0393*scale; out.basicDamage+=.0786*scale; break;
                case 938: damage+=.0157*scale; break;
                case 1093: out.abilityDamage+=.0196*scale; break;
                case 1115: out.basicDamage+=.0236*scale; break;
                case 1777: out.keenEmpower=.08; break;
                case 939:  out.keenEmpowerII=std::max(out.keenEmpowerII,.10*scale); break;
                case 1618: out.leechRing+=.01*legacy(score,.0100952380952381); break;
                case 1165: out.leechWeapon=std::max(out.leechWeapon,.01*legacy(score,.0101)); break;
                case 872:  out.leechWeaponII=std::max(out.leechWeaponII,.043*scale); break;
                case 1106: leechII.add(.0315*scale); break;
                // The two matching gem thresholds are inclusive in ability_gemperks.
                case 151: case 412: case 93: case 253:
                case 10: case 208: case 222: case 267: case 286: case 291: case 312:
                case 321: case 343: case 367: case 406:
                    if (weapon && target<=.5) {
                        damage+=id==151 ? .07 : id==412 ? .10 : id==93 ? .13 : .16;
                        out.outgoingHealing+=id==151 ? .01 : id==412 ? .02 : id==93 ? .035 : .05;
                    }
                    break;
                case 252: case 428: case 164: case 346:
                    if (weapon && target>=.70) damage+=id==252 ? .12 : id==428 ? .15 : id==164 ? .18 : .20;
                    break;
                case 100: case 213: case 171: case 303:
                    if (weapon && own==1.) {
                        double rally=id==100 ? .06 : id==213 ? .09 : id==171 ? .12 : .15;
                        out.outgoingHealing+=rally;
                        damage+=rally;
                    }
                    break;
                default:
                    if (id>0 && id<=442 && !weapon) wardGem(out,id);
                    for (std::size_t i=0;i<affixes.size();++i) {
                        auto const& a=affixes[i];
                        if (id==a.armor) out.typed[i]+=.01*legacy(score,.00167);
                        if (id==a.ring) out.typed[i]+=.03*legacy(score,.00125);
                        if (id==a.charm) out.typed[i]+=.0236*scale;
                        if (id==a.ringII) out.typed[i]+=.063*scale;
                        auto const& p=protections[i];
                        if (id==p.shared && (position==5 || offhand))
                            sharedWards[i].add(.0785*scale);
                        if ((position==5 && id==p.amulet) || (offhand && id==p.shield)) {
                            double amount=.03*legacy(score,.00333);
                            out.wards[i]+=amount;
                            // Additional columns on these two legacy rows.
                            if (id==1254) out.wards[3]+=amount;
                            if (id==1181) out.siegeWard+=amount;
                        }
                    }
                }
            }
        }
        damage+=base.sum()+.0118*sacrifice.sum();
        damage+=vengeance.sum()*((own<.75)+(own<.50)+(own<.25));
        if (own<.50) out.armor-=.0079*sacrifice.sum();
        out.criticalChance+=crit.sum()+keen.sum()+keenII.sum();
        out.criticalDamage=vicious.sum()+viciousII.sum();
        out.heavyDamage+=trenchant.sum();
        out.basicDamage+=damage+enchanted.sum()+enchantedII.sum();
        out.abilityDamage+=damage+skilledII.sum();
        out.basicReduction=out.abilityReduction+ward+wardII.sum();
        out.cooldownReduction+=refreshing.sum();
        out.outgoingHealing+=healing.sum();
        out.staminaDamage=stamina.sum();
        out.leechRingII=leechII.sum();
        for (std::size_t i=0;i<sharedWards.size();++i) out.wards[i]+=sharedWards[i].sum();
        return out;
    }

private:
public:
    // Status_ItemPerk_Head_Revive_Uninterruptible.
    static void steady(PlayerEffects& effects,Tick now,bool on) {
        constexpr Key id=tradeKey("Status_ItemPerk_Head_Revive_Uninterruptible");
        constexpr Key source=tradeKey("Ability_Perk_Head_QuickRevive");
        if (!on) { effects.statuses.remove(id,source); return; }
        StatusEffects::Spec spec;
        spec.id=id;
        spec.duration=5*World::ticksPerSecond;
        spec.categories={tradeKey("Buff"),tradeKey("Uninterruptible"),tradeKey("Grit")};
        spec.shown=true;
        effects.statuses.apply(spec,source,now,StatusEffects::Mode::Replace);
    }
private:
    static constexpr Key bonusKey=tradeKey("perk.keenlyEmpowered.damage");
    static constexpr Tick second=World::ticksPerSecond;

    // Store private ability cooldowns on the session timeline. The hidden
    // entries carry no modifiers or categories and cannot enter the tray.
    static bool start(PlayerEffects& effects,Key id,Tick now,Tick delay) {
        auto const& entries=effects.statuses.active();
        auto it=entries.find({id,id});
        if (it!=entries.end() && it->second.activeAt(now)) return false;
        StatusEffects::Spec marker;
        marker.id=id;
        marker.duration=delay;
        return effects.statuses.apply(marker,id,now,StatusEffects::Mode::Replace);
    }

public:
    // Call after a successful direct crit, so the triggering hit does not
    // benefit from its own Empower. Both effects have five-second durations.
    static bool onCritical(PlayerEffects& effects,Character const& c,int slot,bool shield,Tick now) {
        auto perk=evaluate(c,slot,shield);
        auto apply=[&](double amount,Key source,Key status,Tick cooldown) {
            if (!amount || !start(effects,source,now,cooldown)) return false;
            StatusEffects::Spec buff;
            buff.id=status;
            buff.duration=second*5;
            buff.categories={tradeKey("Buff"),tradeKey("Empower")};
            buff.modifiers={{bonusKey,amount}};
            buff.shown=true;
            return effects.statuses.apply(buff,source,now,StatusEffects::Mode::Replace);
        };
        bool first=apply(perk.keenEmpower,tradeKey("Global_Weapon_EmpowerOnCrit"),
                         tradeKey("Status_Perk_Weapon_OnCritEmpower"),10*second);
        bool secondTier=apply(perk.keenEmpowerII,tradeKey("Ability_Perk_Weapon_EmpowerOnCrit"),
                              tradeKey("Status_ItemPerk_Weapon_OnCritEmpower"),7*second);
        return first || secondTier;
    }

    static double empower(PlayerEffects const& effects,Tick now) {
        return effects.statuses.total(bonusKey,now);
    }

    // Direct hit damage only, after mitigation. Each authored trigger has
    // its own cooldown. A multi-target swing therefore heals once per perk.
    static double leech(PlayerEffects& effects,Character const& c,int slot,bool shield,Tick now,double dealt) {
        if (!(dealt>0) || !std::isfinite(dealt)) return 0;
        auto perk=evaluate(c,slot,shield);
        double fraction=0;
        auto trigger=[&](double amount,Key key,Tick delay) {
            if (amount && start(effects,key,now,delay)) fraction+=amount;
        };
        trigger(perk.leechWeapon,tradeKey("Global_Weapon_HealOnDmg"),second/2);
        trigger(perk.leechRing,tradeKey("Global_Ring_HealperDmg"),second/10);
        trigger(perk.leechWeaponII,tradeKey("Ability_Perk_Weapon_HealOnDmg"),second/10);
        trigger(perk.leechRingII,tradeKey("Ability_Perk_Ring_HealperDmg"),second/10);
        return fraction*dealt;
    }
};

} // namespace everward
