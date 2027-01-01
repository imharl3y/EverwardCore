#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/PlayerEffects.hpp"
#include "game/World.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <array>
#include <filesystem>
#include <memory>
#include <string_view>

namespace everward {

// Session-local. Membership is looked up by client definition, never by an
// item's localized name or an apparent family of matching armor names.
class NativeSets {
    using Key=StatusEffects::Key;
    using Tick=StatusEffects::Tick;
    static constexpr Tick second=World::ticksPerSecond;
    enum Set { Enrage,SecondWind,Protector,Elemental,Overcharge,Stifling,Tenacity,Focused,Count };
    static constexpr std::array<std::string_view,Count> names{
        "SetBonus_Enrage","SetBonus_SecondWind","SetBonus_ProtectorsBlessing",
        "SetBonus_ElementallyCharged","SetBonus_Overcharged","SetBonus_Stifling",
        "SetBonus_Tenacity","SetBonus_Focused"};
    struct Piece {
        Set set;
        bool leech{},refresh{},trenchant{};
    };
    struct Rule {
        std::array<int,3> threshold{};
        std::array<Key,3> perk{};
        int level(int pieces) const {
            int n=0;
            while (n<3 && threshold[n] && pieces>=threshold[n]) ++n;
            return n;
        }
    };
    std::map<int,Piece> pieces_;
    std::array<Rule,Count> rules_{};
    std::array<int,Count> level_{};
    bool leech_{},exhausted_{},refresh_{},trenchant_{};
    Tick refreshAt_{},trenchantAt_{};
    Tick rageAt_{},leechAt_{},chargeAt_{},bleedAt_{},gritAt_{},gritHealAt_{},silenceAt_{};
    static constexpr Key rage=tradeKey("Status_SetBonus_Enrage_TrackingStacks");
    static constexpr Key charge=tradeKey("Status_SetBonus_Overcharge_Charge");
    static constexpr Key stamina=tradeKey("Status_SetBonus_Overcharge_StamRegen");
    static constexpr Key wind=tradeKey("Status_SetBonus_SecondWind_Hits_Tracker");
    static constexpr Key empower=tradeKey("Status_SetBonus_SecondWind_Empower");
    static constexpr Key lightGrit=tradeKey("Status_SetBonus_Tenacity_LightGrit");
    static constexpr Key silence=tradeKey("Status_SetBonus_Stifling_Silence");
    static constexpr Key blessing=tradeKey("Status_SetBonus_ProtectorsBlessing_BlessingStacks");
    static constexpr Key rend=tradeKey("Status_SetBonus_ProtectorsBlessing_SelfRend");
    static constexpr Key fortify=tradeKey("Status_SetBonus_ProtectorsBlessing_Fortify");
    static constexpr Key healing=tradeKey("Status_SetBonus_ProtectorsBlessing_HoT");
    Tick blessingAt_{};
    static constexpr Key source(Set set) {return tradeKey(names[set]);}

    struct Magic {
        std::string_view weapon,damage;
        Key chargeId,buffId;
    };
    static constexpr std::array<Magic,4> magic{{
        {"firestafft","Fire",tradeKey("Status_SetBonus_ElementallyCharged_Charge_Fire"),
            tradeKey("Status_SetBonus_ElementallyCharged_DamageBuff_Fire")},
        {"1helementalgauntlet_icet","Ice",tradeKey("Status_SetBonus_ElementallyCharged_Charge_Ice"),
            tradeKey("Status_SetBonus_ElementallyCharged_DamageBuff_Ice")},
        {"voidgauntlett","Corruption",tradeKey("Status_SetBonus_ElementallyCharged_Charge_Void"),
            tradeKey("Status_SetBonus_ElementallyCharged_DamageBuff_Void")},
        {"lifestafft","Nature",tradeKey("Status_SetBonus_ElementallyCharged_Charge_Nature"),
            tradeKey("Status_SetBonus_ElementallyCharged_DamageBuff_Nature")}
    }};
    static Magic const* family(std::string_view weapon) {
        for (auto const& m:magic) if (weapon.starts_with(m.weapon)) return &m;
        return nullptr;
    }
    Tick storeAt_{},spendAt_{};
    std::string buffWeapon_;

    static bool query(sqlite3* db,char const* sql,auto read) {
        sqlite3_stmt* row{};
        int rc=sqlite3_prepare_v2(db,sql,-1,&row,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(row,sqlite3_finalize);
        if (rc!=SQLITE_OK) return false;
        while ((rc=sqlite3_step(row))==SQLITE_ROW) if (!read(row)) return false;
        return rc==SQLITE_DONE;
    }
    static std::string_view text(sqlite3_stmt* r,int i) {
        auto p=sqlite3_column_text(r,i);
        return p ? std::string_view(reinterpret_cast<char const*>(p)) : std::string_view{};
    }
    bool populate(sqlite3* stage,sqlite3* data) {
        constexpr auto sql=R"sql(
            SELECT EquipmentSetId,Perk1Threshold,Perk1,Perk2Threshold,Perk2,Perk3Threshold,Perk3
            FROM "sharedassets/springboardentitites/datatables/equipmentsetbonuses/javelindata_equipmentsets"
        )sql";
        if (!query(data,sql,[&](sqlite3_stmt* r) {
            auto id=text(r,0);
            auto found=std::ranges::find(names,id);
            if (found==names.end()) return true;
            auto index=static_cast<Set>(found-names.begin());
            auto& rule=rules_[index];
            if (rule.perk[0]) return false;
            for (int i=0;i<3;++i) {
                auto perk=text(r,2+2*i);
                auto n=sqlite3_column_double(r,1+2*i);
                if (i==2 && index!=Enrage) return perk.empty() && n==0;
                auto expected="PerkID_"+std::string(index==Overcharge ? "SetBonus_Overcharge" : id)
                              +"_Perk"+std::to_string(i+1);
                if (perk!=expected || n<1 || n>10 || n!=std::floor(n) ||
                    (i && n<=rule.threshold[i-1])) return false;
                rule.threshold[i]=static_cast<int>(n);
                rule.perk[i]=tradeKey(perk);
            }
            return true;
        })) return false;
        std::map<std::string,Piece,std::less<>> table;
        if (!query(data,R"sql(
            SELECT ItemID,EquipmentSetId,Perk1
              FROM "sharedassets/springboardentitites/datatables/javelindata_itemdefinitions_master_setitems"
             WHERE EquipmentSetId IS NOT NULL
        )sql",[&](sqlite3_stmt* r) {
            auto found=std::ranges::find(names,text(r,1));
            if (found==names.end()) return true;
            auto index=static_cast<Set>(found-names.begin());
            return rules_[index].perk[0] && !text(r,0).empty() &&
                table.emplace(text(r,0),Piece{index,text(r,2)=="PerkID_SetInfix_Enrage_Perk_Ring",
                    text(r,2)=="PerkID_SetInfix_Enrage_Perk_Head",
                    text(r,2)=="PerkID_SetInfix_Enrage_Perk_Gloves"}).second;
        })) return false;
        // Validate the installed ability and status signatures. Script-only
        // conditions use the accompanying NWDB equipment set descriptions.
        if (!query(data,R"sql(
            SELECT count(*) FROM "sharedassets/springboardentitites/datatables/equipmentsetbonuses/javelindata_statuseffects_equipmentsetbonusesinfix"
            WHERE (StatusID='Status_SetBonus_Enrage_TrackingStacks' AND BaseDuration=10 AND DurationMax=15
                   AND StackMax=25 AND round(WKNStandard,5)=.005)
               OR (StatusID='Status_SetBonus_Enrage_Bleed' AND TickRate=.5 AND round(HealthModifierPercent,5)=-.05)
               OR (StatusID='Status_SetBonus_Overcharge_Charge' AND BaseDuration=20 AND StackMax=5 AND round(ABSStandard,5)=-.04)
               OR (StatusID='Status_SetBonus_Overcharge_AddCharge' AND ApplicationCooldown=5)
               OR (StatusID='Status_SetBonus_Overcharge_StamRegen' AND BaseDuration=20 AND round(StaminaRate,5)=.05)
               OR (StatusID='Status_SetBonus_SecondWind_Empower' AND BaseDuration=5 AND StackMax=5 AND round(DMGStandard,5)=.03)
               OR (StatusID='Status_SetBonus_SecondWind_Hits_Tracker' AND BaseDuration=10)
               OR (StatusID='Status_SetBonus_Tenacity_LightGrit' AND BaseDuration=3 AND UseLightweightReplication=1)
               OR (StatusID GLOB 'Status_SetBonus_ElementallyCharged_Charge_*' AND BaseDuration=20 AND StackMax=2)
               OR (StatusID GLOB 'Status_SetBonus_ElementallyCharged_DamageBuff_*' AND BaseDuration=10)
               OR (StatusID GLOB 'Status_SetBonus_ElementallyCharged_Damage_*' AND round(HealthModifierDamageBased,5)=-.10)
               OR (StatusID GLOB 'Status_SetBonus_ElementallyCharged_Damage_*_BB' AND round(HealthModifierDamageBased,5)=-.02)
               OR (StatusID='Status_SetBonus_Stifling_Silence' AND BaseDuration=1 AND Silenced=1)
        )sql",[](sqlite3_stmt* r){return sqlite3_column_int(r,0)==25;})) return false;
        if (!query(data,R"sql(
            SELECT count(*) FROM "sharedassets/springboardentitites/datatables/equipmentsetbonuses/javelindata_ability_equipmentsetbonusesinfix"
            WHERE OnHit=1 AND (
                (AbilityID='AbilityTable_SetBonus_Enrage_Perk_StackTracker' AND DistFromDefender=13 AND DistComparisonType='LessThan' AND round(ActivationCooldown,5)=.1)
             OR (AbilityID='AbilityTable_SetBonus_Enrage_Perk1_DmgBonus' AND PerStatusEffectStackOnSelfMax=10 AND round(BaseDamage,5)=.01)
             OR (AbilityID='AbilityTable_SetBonus_Enrage_Perk2_DmgBonus' AND PerStatusEffectStackOnSelfMax=15 AND round(BaseDamage,5)=.01)
             OR (AbilityID='AbilityTable_SetBonus_Enrage_Perk3_DmgBonus' AND PerStatusEffectStackOnSelfMax=25 AND round(BaseDamage,5)=.01)
             OR (AbilityID='AbilityTable_SetBonus_Enrage_Perk2_Heavy2Stack' AND AttackType='Heavy')
             OR (AbilityID='AbilityTable_SetBonus_Enrage_Perk3_DmgBelow70PctHP' AND MyHealthPercent=70 AND round(BaseDamage,5)=.08)
             OR (AbilityID='AbilityTable_SetBonus_Infix_Enrage_Ring' AND MyHealthPercent=70 AND round(DmgPctToHealth,5)=.2)
             OR (AbilityID='AbilityTable_SetBonus_Infix_Enrage_Gloves' AND OnHit=1 AND AttackType='Heavy'
                 AND StatusEffectStackSize=3 AND NumStatusEffectStacksToRemove=3 AND round(BaseDamage,5)=.2
                 AND round(ActivationCooldown,5)=.1)
             OR (AbilityID='AbilityTable_SetBonus_Infix_Enrage_Head' AND OnHit=1 AND AttackType='Light,Heavy'
                 AND StatusEffectStackSize=15 AND NumStatusEffectStacksToRemove=3 AND CDRImmediatelyOptions='ActiveWeapon'
                 AND round(CooldownTimer,5)=-.05 AND ActivationCooldown=1)
             OR (AbilityID='AbilityTable_SetBonus_Overcharged_Perk1_DmgBonus' AND round(BaseDamage,5)=.05)
             OR (AbilityID='AbilityTable_SetBonus_Overcharged_Perk1_AddCharge_CloseHit' AND DistFromDefender=5)
             OR (AbilityID='AbilityTable_SetBonus_SecondWind_Perk1_DmgBonus' AND DistFromDefender=5 AND round(BaseDamage,5)=.2)
             OR (AbilityID='AbilityTable_SetBonus_SecondWind_Perk2_LifeSteal' AND DistFromDefender=5 AND round(DmgPctToHealth,5)=.1)
             OR (AbilityID='AbilityTable_SetBonus_Tenacity_Perk2_LightGrit' AND AttackType='Light' AND ActivationCooldown=6)
             OR (AbilityID='AbilityTable_SetBonus_Tenacity_Perk2_GritLifeSteal' AND round(DmgPctToHealth,5)=.05 AND ActivationCooldown=.5)
             OR (AbilityID='AbilityTable_SetBonus_ElementallyCharged_Perk1_AddCharge' AND round(BaseDamage,5)=-.07)
             OR (AbilityID='AbilityTable_SetBonus_Stifling_Perk1_Silence' AND ActivationCooldown=5)
             OR (AbilityID='AbilityTable_SetBonus_Stifling_Perk2_Damage' AND round(BaseDamage,5)=.1 AND round(CooldownTimer,5)=-.05))
        )sql",[](sqlite3_stmt* r){return sqlite3_column_int(r,0)==18;})) return false;
        if (!query(data,R"sql(
            SELECT count(*) FROM "sharedassets/springboardentitites/datatables/equipmentsetbonuses/javelindata_statuseffects_equipmentsetbonusesinfix"
            WHERE (StatusID='Status_SetBonus_ProtectorsBlessing_BlessingStacks' AND BaseDuration=20 AND StackMax=5)
               OR (StatusID='Status_SetBonus_ProtectorsBlessing_SelfRend' AND round(ABSStandard,5)=-.07)
               OR (StatusID='Status_SetBonus_ProtectorsBlessing_Fortify' AND BaseDuration=5 AND ApplicationCooldown=10
                   AND round(PhysicalArmor,5)=.15 AND round(ElementalArmor,5)=.15)
               OR (StatusID='Status_SetBonus_ProtectorsBlessing_HoT' AND BaseDuration=5 AND TickRate=1
                   AND ApplicationCooldown=10 AND round(HealthModifierDamageBased,5)=.1)
        )sql",[](sqlite3_stmt* r){return sqlite3_column_int(r,0)==4;})) return false;
        if (!query(data,R"sql(
            SELECT count(*) FROM "sharedassets/springboardentitites/datatables/equipmentsetbonuses/javelindata_ability_equipmentsetbonusesinfix"
            WHERE (AbilityID='AbilityTable_SetBonus_ProtectorsBlessing_Perk1_AddStack' AND OnHealed=1
                   AND TargetHealthPercent=50 AND TargetComparisonType='GreaterThanOrEqual' AND ActivationCooldown=2)
               OR (AbilityID='AbilityTable_SetBonus_ProtectorsBlessing_Perk2_DmgBonus' AND round(BaseDamage,5)=.03)
               OR (AbilityID='AbilityTable_SetBonus_Focused_Perk1_Heal' AND OnHealed=1 AND round(HealScalingValueMultiplier,5)=.15
                   AND TargetStatusEffectCategory='SacredGround,Beacon' AND TargetStatusEffectComparison='NotEqual')
               OR (AbilityID='AbilityTable_SetBonus_Focused_Perk2_NoSwap' AND OnHealed=1 AND round(HealScalingValueMultiplier,5)=.15
                   AND SlayerScriptCondition='WeaponHeldTenSeconds' AND round(CooldownTimer,5)=-.05)
        )sql",[](sqlite3_stmt* r){return sqlite3_column_int(r,0)==4;})) return false;
        return query(stage,"SELECT definition,name FROM client_catalog",[&](sqlite3_stmt* r) {
            auto it=table.find(text(r,1));
            if (it!=table.end()) pieces_.emplace(sqlite3_column_int(r,0),it->second);
            return true;
        }) && !pieces_.empty();
    }
    static unsigned stacks(PlayerEffects const& fx,Tick now,Set set,Key id) {
        auto& all=fx.statuses.active();
        auto it=all.find({id,source(set)});
        return it!=all.end() && it->second.activeAt(now) ? it->second.stacks : 0;
    }
    static void stack(PlayerEffects& fx,Tick now,Set set,Key id,Tick seconds,unsigned cap,
                      unsigned count=1) {
        StatusEffects::Spec spec;
        spec.id=id;
        spec.duration=seconds*second;
        spec.maxStacks=cap;
        spec.shown=id!=wind;
        spec.light=id==lightGrit;
        if (id==rage) spec.categories={tradeKey("Tracking"),tradeKey("EnragedStacks"),tradeKey("DmgTaken")};
        if (id==lightGrit) spec.categories={tradeKey("Uninterruptible"),tradeKey("Grit")};
        if (id==silence) spec.categories={tradeKey("Debuff"),tradeKey("Silence")};
        if (id==empower) spec.categories={tradeKey("Buff"),tradeKey("Empower")};
        if (id==charge) {
            spec.categories={tradeKey("AfflictionResistance")};
            for (auto key:{"AFAPoison","AFADisease","AFABleed","AFAFrostbite","AFACurse","AFABlight",
                           "AFASpores","AFAErosion","AFAStunned"})
                spec.modifiers[tradeKey(key)]=.1;
        }
        for (unsigned i=0;i<count;++i)
            fx.statuses.apply(spec,source(set),now,StatusEffects::Mode::Stack);
    }

    static void reduce(Tick now,std::array<std::string,3> const& slots,std::map<std::string,Tick>& cooldown) {
        for (auto const& slot:slots) {
            auto it=cooldown.find(slot);
            if (!slot.empty() && it!=cooldown.end() && it->second>now)
                it->second-=static_cast<Tick>(std::llround(.05*(it->second-now)));
        }
    }
    friend void nativeSetChecks();
public:
    bool load(sqlite3* stage,std::filesystem::path const& file) {
        if (!stage) return false;
        auto path=file.u8string();
        sqlite3* db{};
        int rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&db,SQLITE_OPEN_READONLY,nullptr);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> close(db,sqlite3_close);
        NativeSets next;
        if (rc!=SQLITE_OK || sqlite3_exec(db,"PRAGMA trusted_schema=OFF",nullptr,nullptr,nullptr)!=SQLITE_OK ||
            !next.populate(stage,db)) return false;
        *this=std::move(next);
        return true;
    }
    std::size_t size() const {return pieces_.size();}
    bool active(Key perk) const {
        for (int i=0;i<Count;++i)
            for (int j=0;j<level_[i];++j)
                if (rules_[i].perk[j]==perk) return true;
        return false;
    }
    void sync(Character const& c,PlayerEffects& fx,Tick now,bool exhausted=false) {
        if (pieces_.empty()) return;
        std::array<int,Count> count{};
        // Nighthaven permits two five-piece sets. Both equipped weapons
        // count for membership even though only one can deal the hit.
        std::array<std::string_view,10> seen{};
        int n=0;
        leech_=refresh_=trenchant_=false;
        for (auto const& [slot,item]:c.inventory.worn) {
            if ((slot<0 || slot>7) && slot!=24 && slot!=25) continue;
            auto piece=pieces_.find(item.definition);
            if (piece==pieces_.end() || item.count!=1 || item.instance.empty() ||
                (!item.unsetCondition && !item.durability)) continue;
            if (std::ranges::find(seen,item.instance)!=seen.end()) continue;
            seen[n++]=item.instance;
            ++count[piece->second.set];
            leech_|=piece->second.leech;
            refresh_|=piece->second.refresh;
            trenchant_|=piece->second.trenchant;
        }
        for (int i=0;i<Count;++i) {
            int next=rules_[i].level(count[i]);
            if (level_[i]==next) continue;
            // A changed tier can alter an existing stack's cap or duration.
            // Never retain a higher-tier status below its required count.
            if (next<level_[i]) {
                fx.statuses.removeSource(source(static_cast<Set>(i)));
                if (i==Enrage) bleedAt_=0;
            }
            level_[i]=next;
        }
        if (level_[SecondWind]>=2 && exhausted_ && !exhausted) {
            auto hits=stacks(fx,now,SecondWind,wind);
            fx.statuses.remove(wind,source(SecondWind));
            if (hits) stack(fx,now,SecondWind,empower,5,5,hits);
        }
        exhausted_=exhausted;
    }
    // Enrage's bleed is conditional on current health at each pulse. It
    // never runs through the ordinary consumable healing payout.
    void advance(PlayerEffects const& fx,Tick now,double& health,int maximum) {
        if (!bleedAt_) return;
        if (!stacks(fx,now,Enrage,rage) || !level_[Enrage] || health<=0 || maximum<=0) {
            bleedAt_=0;
            return;
        }
        while (now>=bleedAt_ && health>.7*maximum) {
            if (level_[Enrage]<2) break;
            health-=.05*maximum;
            bleedAt_+=second/2;
        }
        if (now>=bleedAt_) bleedAt_=now+second/2;
    }
    double regen(PlayerEffects const& fx,Tick now) const {
        return level_[Overcharge]>=2 ? .05*stacks(fx,now,Overcharge,stamina) : 0.;
    }
    double taken(PlayerEffects const& fx,Tick now,std::string_view element={}) const {
        double resist=0;
        if (level_[Elemental]>=2 && !element.empty())
            for (auto const& m:magic)
                if (m.damage==element && stacks(fx,now,Elemental,m.chargeId)>=2) resist=.1;
        return -resist+.005*stacks(fx,now,Enrage,rage)+.04*stacks(fx,now,Overcharge,charge)
               +.07*stacks(fx,now,Protector,rend);
    }
    bool silenced(PlayerEffects const& fx,Tick now) const {
        return stacks(fx,now,Stifling,silence)>0;
    }
    // Only a landed attack spends stacks. Evaluate both requirements against
    // the pre-hit stack count, before generating new stacks for this contact.
    void spendEnrage(PlayerEffects& fx,Tick now,std::string_view kind,
            std::array<std::string,3> const& slots,std::map<std::string,Tick>& cooldown) {
        bool heavy=kind=="heavy" || kind=="charged";
        if (!heavy && kind!="light") return;
        auto n=stacks(fx,now,Enrage,rage);
        if (refresh_ && n>=15 && now>=refreshAt_ && fx.statuses.spend(rage,source(Enrage),now,3)) {
            reduce(now,slots,cooldown);
            refreshAt_=now+second;
        }
        if (trenchant_ && heavy && n>=3 && now>=trenchantAt_ && fx.statuses.spend(rage,source(Enrage),now,3))
            trenchantAt_=now+second/10;
    }
    void cooldowns(PlayerEffects& fx,Tick now,std::array<std::string,3> const& slots,
                   std::map<std::string,Tick>& cooldown) {
        if (!level_[Stifling]) return;
        if (level_[Stifling]>=2 && silenced(fx,now)) reduce(now,slots,cooldown);
        if (now<silenceAt_) return;
        // The NPC combat path has no castable enemy skills to suppress.
        bool equipped=false;
        for (auto const& slot:slots) if (!slot.empty()) {
            equipped=true;
            auto it=cooldown.find(slot);
            if (it==cooldown.end() || it->second<=now) return;
        }
        if (equipped) {
            stack(fx,now,Stifling,silence,1,1);
            silenceAt_=now+5*second;
        }
    }
    // Resolved ally heal only. Neither potions nor regeneration ticks are
    // ally heals. Return the additive multiplier for the originating heal.
    double allyHeal(PlayerEffects& self,PlayerEffects& target,Tick now,double targetHealth,
                    double weaponDamage,Tick heldTicks,std::array<std::string,3> const& slots,
                    std::map<std::string,Tick>& cooldown) {
        if (&self==&target || !(targetHealth>0 && targetHealth<=1) ||
            !(weaponDamage>0 && std::isfinite(weaponDamage))) return 0;
        double bonusHeal=0;
        if (level_[Focused]) {
            bool inside=std::ranges::any_of(target.statuses.active(),[&](auto const& entry) {
                auto const& e=entry.second;
                auto const& categories=e.spec.categories;
                return e.activeAt(now) && (categories.contains(tradeKey("SacredGround")) ||
                                          categories.contains(tradeKey("Beacon")));
            });
            if (!inside) bonusHeal+=.15;
            if (level_[Focused]>=2 && heldTicks>=10*second) {
                bonusHeal+=.15;
                reduce(now,slots,cooldown);
            }
        }
        if (!level_[Protector]) return bonusHeal;
        bool high=targetHealth>=.5;
        if (high && now>=blessingAt_) {
            stack(self,now,Protector,blessing,20,5);
            blessingAt_=now+2*second;
            if (stacks(self,now,Protector,blessing)==5) stack(self,now,Protector,rend,20,1);
        }
        if (stacks(self,now,Protector,blessing)<5 || (!high && level_[Protector]<2)) return bonusHeal;
        // Application cooldown belongs to the recipient and is independent
        // for Fortify and healing. Hidden timers outlast their 5s payouts.
        StatusEffects::Spec lock;
        lock.id=high ? tradeKey("ProtectorsBlessing_Fortify_CD") : tradeKey("ProtectorsBlessing_HoT_CD");
        lock.duration=10*second;
        constexpr auto received=tradeKey("ProtectorsBlessing_FromAlly");
        auto const& statuses=target.statuses.active();
        auto blocked=statuses.find({lock.id,received});
        if (blocked!=statuses.end() && blocked->second.activeAt(now)) return bonusHeal;
        StatusEffects::Spec effect;
        effect.duration=5*second;
        effect.shown=true;
        if (high) {
            effect.id=fortify;
            effect.categories={tradeKey("Buff"),PlayerEffects::armor};
            effect.modifiers={{PlayerEffects::armor,.15}};
        } else {
            effect.id=healing;
            effect.categories={tradeKey("Heal")};
            effect.period=second;
            effect.health=.1*weaponDamage;
        }
        if (target.statuses.apply(effect,received,now)) {
            target.statuses.apply(lock,received,now);
            if (!high) {
                self.statuses.remove(blessing,source(Protector));
                self.statuses.remove(rend,source(Protector));
            }
        }
        return bonusHeal;
    }
    void cast(PlayerEffects& fx,Tick now,std::string_view weapon) {
        if (!level_[Elemental] || weapon.empty()) return;
        if (auto m=family(weapon)) {
            if (now<storeAt_) return;
            stack(fx,now,Elemental,m->chargeId,20,level_[Elemental]>=2 ? 2 : 1);
            storeAt_=now+second/10;
            return;
        }
        if (now<spendAt_) return;
        for (auto const& m:magic) {
            auto n=stacks(fx,now,Elemental,m.chargeId);
            if (!n) continue;
            auto old=fx.statuses.active().at({m.chargeId,source(Elemental)});
            fx.statuses.remove(m.chargeId,source(Elemental));
            if (n>1) {
                old.spec.duration=old.end-now;
                fx.statuses.apply(old.spec,source(Elemental),now);
            }
            stack(fx,now,Elemental,m.buffId,10,1);
            buffWeapon_=weapon;
            spendAt_=now+3*second;
        }
    }
    std::vector<std::pair<std::string,double>> elements(PlayerEffects const& fx,Tick now,
                                                        std::string_view weapon) const {
        std::vector<std::pair<std::string,double>> result;
        if (level_[Elemental] && weapon==buffWeapon_)
            for (auto const& m:magic) if (stacks(fx,now,Elemental,m.buffId))
                result.emplace_back(m.damage,weapon.starts_with("blunderbusst") ? .02 : .10);
        return result;
    }
    double bonus(PlayerEffects const& fx,Tick now,double distance,double hp,
                 std::string_view kind,std::string_view weapon={}) const {
        auto n=stacks(fx,now,Enrage,rage);
        double extra=.01*n+.05*stacks(fx,now,Overcharge,charge)+.03*stacks(fx,now,SecondWind,empower);
        if (n && level_[Enrage]>=3 && hp<=.70) extra+=.08;
        if (trenchant_ && n>=3 && now>=trenchantAt_ && (kind=="heavy" || kind=="charged")) extra+=.20;
        if (level_[Protector]>=2) extra+=.03*stacks(fx,now,Protector,blessing);
        if (level_[SecondWind] && exhausted_ && distance<=5) extra+=.2;
        if (level_[Stifling]>=2 && kind!="ability" && silenced(fx,now)) extra+=.1;
        if (level_[Elemental] && kind=="ability" && family(weapon)) extra-=.07;
        return extra;
    }
    // Called after damage lands, once per positive resolved hit. Return the
    // lifesteal fraction to apply to actual damage, excluding overkill.
    double hit(PlayerEffects& fx,Tick now,bool incoming,double distance,bool killed,
               std::string_view kind,double hp=1.,std::string_view weapon={}) {
        if (incoming) {
            if (level_[Overcharge]) fx.statuses.removeSource(source(Overcharge));
            if (killed) {
                bleedAt_=0;
                exhausted_=false;
            }
            return 0;
        }
        double leech=0;
        auto n=stacks(fx,now,Enrage,rage);
        if (n && leech_ && hp<=.7 && now>=leechAt_) {
            leech+=.2;
            leechAt_=now+second/10;
        }
        if (level_[Enrage] && distance<13 && now>=rageAt_) {
            constexpr std::array<unsigned,4> cap{0,10,15,25};
            bool heavy=kind=="heavy" || kind=="charged";
            bool slow=weapon.starts_with("2haxet") || weapon.starts_with("2hhammert");
            auto count=1u+(level_[Enrage]>=2 && heavy)+(slow && (heavy || kind=="light"));
            stack(fx,now,Enrage,rage,level_[Enrage]>=3 ? 15 : 10,cap[level_[Enrage]],count);
            if (level_[Enrage]>=2 && (!n || !bleedAt_)) bleedAt_=now+second/2;
            rageAt_=now+second/10;
        }
        if (level_[Overcharge] && (distance<=5 || killed) && now>=chargeAt_) {
            stack(fx,now,Overcharge,charge,20,level_[Overcharge]>=2 ? 5 : 3);
            if (level_[Overcharge]>=2) stack(fx,now,Overcharge,stamina,20,5);
            chargeAt_=now+5*second;
        }
        if (level_[SecondWind]>=2 && exhausted_ && distance<=5) {
            stack(fx,now,SecondWind,wind,10,5);
            leech+=.1;
        }
        if (level_[Tenacity]>=2) {
            if (stacks(fx,now,Tenacity,lightGrit) && now>=gritHealAt_) {
                leech+=.05;
                gritHealAt_=now+second/2;
            }
            if (kind=="light" && now>=gritAt_) {
                stack(fx,now,Tenacity,lightGrit,3,1);
                gritAt_=now+6*second;
            }
        }
        return leech;
    }
};
} // namespace everward
#endif
