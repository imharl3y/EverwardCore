#pragma once
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Character.hpp"
#include "game/World.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace everward {

// Only accept a consumable when *all* its effects have understood gameplay
// fields. The full status dictionary (including unsupported effects) determines
// the client's numeric keys. It must never be numbered from the filtered set.
struct NativeConsumables {
    using Key=std::uint32_t;
    using Names=std::set<Key>;
    struct FamilyKeys {
        Names wards,coatings;
        bool operator==(FamilyKeys const&) const=default;
    };
    using Families=std::map<Key,FamilyKeys>;
    std::shared_ptr<Families const> families;
    static constexpr Key staminaRate=tradeKey("StaminaRate");
    static constexpr Key staminaPulse=tradeKey("Stamina");
    static constexpr Key honing=tradeKey("HoningStoneDamage");
    static constexpr Key carry=tradeKey("Encumbrance");
    static constexpr Key lifesteal=tradeKey("DmgPctToHealthHealMod"),wardPower=tradeKey("WardBoostPotency");
    static Key protection(std::string_view type) {return tradeKey("ABS"+std::string(type));}
    static Key blocking(std::string_view type) {return tradeKey("BLA"+std::string(type));}
    static constexpr Key physical=tradeKey("PhysicalArmor"),elemental=tradeKey("ElementalArmor");
    // Keep ward modifiers distinct from ordinary effect categories.
    static Key ward(std::string_view category) { return tradeKey("ABSVitalsCategory:"+std::string(category)); }
    static Key coating(std::string_view category) { return tradeKey("DMGVitalsCategory:"+std::string(category)); }
    static int absorb(int damage,Families const& index,std::string_view base,auto const& statuses,std::int64_t now) {
        auto found=index.find(tradeKey(base));
        if (damage<=0 || found==index.end()) return damage;
        double reduction=0;
        for (auto key:found->second.wards) reduction+=statuses.total(key,now);
        reduction*=1.+statuses.total(wardPower,now);
        return std::max(1,static_cast<int>(std::round(damage*(1.-reduction))));
    }
    static double outgoing(Families const& index,std::string_view base,auto const& statuses,std::int64_t now) {
        auto result=statuses.total(honing,now);
        auto found=index.find(tradeKey(base));
        if (found!=index.end())
            for (auto key:found->second.coatings) result+=statuses.total(key,now);
        return result;
    }
    struct Effect {
        std::string name;
        Names categories;
        int key{},duration{},period{};
        double health{},percent{},mana{},manaRate{};
        std::array<int,5> points{};
        bool shown{},light{},untilHit{},onDeath{},fx{};
        double stamina{},regen{};
        std::map<Key,double> wards,coatings;
        double honingDamage{};
        int carryBonus{},hits{};
        double physicalBonus{},elementalBonus{};
        std::map<Key,double> defense;
        double drain{};
    };
    struct Rule {
        std::string name;
        Key group{};
        int wait{};
        bool food{};
        Names remove;
        std::vector<Effect> effects;
    };
    std::map<int,Rule> items;
    struct Reduction {double timer,first,knee,after;};
    std::map<int,Reduction> reductions;
    int ownWait(Rule const& rule,Character const& character) const {
        double factor=1;
        for (auto const& [slot,item]:character.inventory.worn) if (slot>=0 && slot<8) {
            for (int perk:item.perks) {
                auto it=reductions.find(perk);
                if (it==reductions.end()) continue;
                auto const& r=it->second;
                auto early=std::max(0.,std::min(double(item.score),r.knee)-100);
                auto late=std::floor(std::max(0.,item.score-r.knee)/5.)*5;
                factor+=r.timer*(1.+early*r.first+late*r.after);
            }
        }
        return static_cast<int>(std::floor(rule.wait*std::max(.5,factor)));
    }
    std::map<Key,int> trayKeys;
    struct Harm {
        std::string name,element;
        Names categories;
        int duration{},period{};
        double percent{},damageBased{},flat{};
        bool shown{},light{},fx{};
    };
    using HarmRules=std::map<Key,Harm>;
    std::shared_ptr<HarmRules const> harms;
    std::map<Key,std::string> statusNames;
    // Effects the players around are told of: all 21 recorded ones are shown
    // on nameplates or have a visual script, and none that is neither.
    std::set<Key> seenByOthers;
    static int ticks(double seconds) {
        return static_cast<int>(std::llround(seconds*World::ticksPerSecond));
    }
private:
    struct Row {
        sqlite3_stmt* stmt;
        int col(char const* name) const {
            for (int i=0;i<sqlite3_column_count(stmt);++i)
                if (std::string_view(sqlite3_column_name(stmt,i))==name) return i;
            return -1;
        }
        std::string text(int i) const {
            auto value=i<0 ? nullptr : sqlite3_column_text(stmt,i);
            return value ? reinterpret_cast<char const*>(value) : "";
        }
        std::string get(char const* field) const {return text(col(field));}
        double num(char const* field) const {
            int i=col(field);
            return i<0 ? 0 : sqlite3_column_double(stmt,i);
        }
        bool set(int i) const {
            if (i<0 || sqlite3_column_type(stmt,i)==SQLITE_NULL) return false;
            if (sqlite3_column_type(stmt,i)!=SQLITE_TEXT) return sqlite3_column_double(stmt,i)!=0;
            auto value=text(i);
            return !value.empty() && value!="0";
        }
    };
    static void query(sqlite3* db,std::string const& sql,auto visit) {
        sqlite3_stmt* ptr{};
        if (sqlite3_prepare_v2(db,sql.c_str(),-1,&ptr,nullptr)!=SQLITE_OK)
            throw std::runtime_error("Missing native effect data");
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(ptr,sqlite3_finalize);
        int rc;
        while ((rc=sqlite3_step(ptr))==SQLITE_ROW) visit(Row{ptr});
        if (rc!=SQLITE_DONE) throw std::runtime_error("Incomplete native effect data");
    }
    static Names names(std::string_view value) {
        Names result;
        while (!value.empty()) {
            auto end=value.find_first_of("+,");
            auto word=value.substr(0,end);
            while (!word.empty() && word.front()==' ') word.remove_prefix(1);
            while (!word.empty() && word.back()==' ') word.remove_suffix(1);
            if (!word.empty()) result.insert(tradeKey(word));
            if (end==value.npos) break;
            value.remove_prefix(end+1);
        }
        return result;
    }
    // Build an index of the actual creature categories. A name resembling
    // a family is insufficient, and some creatures have several families.
    static std::shared_ptr<Families const> loadFamilies(sqlite3* data) {
        auto index=std::make_shared<Families>();
        Names conflicts;
        query(data,"SELECT name FROM sqlite_master WHERE type='table' AND name GLOB "
              "'sharedassets/springboardentitites/datatables/*javelindata_basevitals_*' ORDER BY name",[&](Row t){
            auto name=t.text(0);
            if (name.find('"')!=name.npos) throw std::runtime_error("Invalid vitals table");
            query(data,"SELECT VitalsID,VitalsCategories FROM \""+name+"\"",[&](Row r){
                auto id=tradeKey(r.text(0));
                if (!id || conflicts.contains(id)) return;
                auto categories=names(r.text(1));
                FamilyKeys keys;
                for (auto family:{"Beast","MegaTurkey","Lost","Wraith","AngryEarth","Human","Ancient","Corrupted"})
                    if (categories.contains(tradeKey(family))) {
                        keys.wards.insert(ward(family));
                        keys.coatings.insert(coating(family));
                    }
                auto [it,fresh]=index->try_emplace(id,keys);
                if (!fresh && it->second!=keys) {
                    conflicts.insert(id);
                    index->erase(it);
                }
            });
        });
        std::erase_if(*index,[](auto const& kv){return kv.second.wards.empty();});
        return index;
    }
    static bool readFractions(std::map<Key,double>& result,std::string_view text,bool damage) {
        while (!text.empty()) {
            auto sep=text.find('+');
            auto term=text.substr(0,sep);
            auto equals=term.find('=');
            if (equals==term.npos || !equals) return false;
            auto value=term.substr(equals+1);
            double fraction{};
            auto end=value.data()+value.size();
            auto parsed=std::from_chars(value.data(),end,fraction,std::chars_format::fixed);
            auto name=term.substr(0,equals);
            if (parsed.ptr!=end || parsed.ec!=std::errc{} || !(fraction>0) ||
                (damage ? fraction>3 : fraction>=1) ||
                !result.emplace(damage?coating(name):ward(name),fraction).second) return false;
            if (sep==text.npos) return true;
            text.remove_prefix(sep+1);
        }
        return false;
    }
    static std::optional<Effect> read(Row r) {
        static const std::set<std::string_view> supported={
            "StatusID","DisplayName","Description","EffectCategories","PlaceholderIcon","ShowInUITray",
            "ShowInNameplates","ShowTextInDamageNumbers","ShowUiDamageNumbersOnHeal","UseLightweightReplication",
            "UIPriority","UiNameplatePriority","FxScriptOn","FxScriptOff","DisableTelemetry","Notes",
            "BaseDuration","DurationMax","TickRate","Health","HealthModifierPercent","Mana","ManaRate",
            "RemoveOnDeath","StackMax","StopOnHitCount","HitCondition","RemoveUnappliedStacks",
            "ApplicationCooldown","RefreshDuration","MODConstitution","MODFocus","MODStrength",
            "MODDexterity","MODIntelligence","StaminaRate","Stamina","ABSVitalsCategory","DMGVitalsCategory"};
        static constexpr char const* damageFields[]={"DMGStandard","DMGSiege","DMGStrike","DMGSlash",
            "DMGThrust","DMGArcane","DMGFire","DMGIce","DMGNature","DMGLightning","DMGCorruption","DMGAcid"};
        Effect e;
        e.name=r.get("StatusID");
        bool stone=e.name.starts_with("HoningStone");
        bool balm=e.name.starts_with("OakfleshBalm") || e.name.starts_with("GemstoneDust");
        bool shield=e.name=="PotionShieldT5";
        bool tracker=e.name=="PotionShield_HitTrackingOrbs2" || e.name=="PotionShield_HitTrackingOrbs3";
        bool boost=e.name.starts_with("PotionBoost") && e.name.contains("AbsT");
        bool stalwart=e.name.ends_with("PotionStalwart");
        bool encumbrance=e.name.ends_with("PotionEncumbrance");
        for (int i=0;i<sqlite3_column_count(r.stmt);++i)
            if (r.set(i)) {
                std::string_view field=sqlite3_column_name(r.stmt,i);
                if ((balm || shield || tracker) &&
                    (field=="PhysicalArmor" || field=="ElementalArmor" || field=="RequireReaction")) continue;
                if (shield && field=="OnEndStatusEffect" && r.text(i)=="PotionShield_HitTrackingOrbs_Removal") continue;
                if (field=="DmgPctToHealthHealMod" && e.name=="PotionLifestealT5") {
                    e.drain=r.num("DmgPctToHealthHealMod");
                    if (!(e.drain>0 && e.drain<=1)) return {};
                    continue;
                }
                if (boost && (field=="EffectPotencyMods" || field=="DiminishReturns")) continue;
                if ((boost && field.starts_with("ABS")) || ((boost || stalwart) && field.starts_with("BLA"))) {
                    constexpr std::array<std::string_view,11> types{"Standard","Siege","Strike","Slash","Thrust",
                        "Fire","Ice","Nature","Arcane","Lightning","Corruption"};
                    if (std::ranges::find(types,field.substr(3))==types.end()) return {};
                    auto value=sqlite3_column_double(r.stmt,i);
                    if (!(value>0 && value<=.30)) return {};
                    e.defense.emplace(tradeKey(field),value);
                    continue;
                }
                if (encumbrance && field=="Encumbrance") continue;
                if (!supported.contains(field) && !(stone && (field=="PotencyMax" ||
                    std::ranges::find(damageFields,field)!=std::end(damageFields)))) return {};
            }
        e.categories=names(r.get("EffectCategories"));
        if (boost) {
            if (e.defense.size()!=2 || r.get("EffectPotencyMods")!="WardBoost=-0.5" || r.num("DiminishReturns")!=1)
                return {};
            e.defense.emplace(wardPower,-.5);
        }
        if (encumbrance) {
            auto limit=r.num("Encumbrance");
            if (!(limit>0 && limit<=5000 && limit==std::floor(limit))) return {};
            e.carryBonus=static_cast<int>(limit);
        }
        if (balm || shield || tracker) {
            auto hits=r.num("StopOnHitCount");
            if (r.get("HitCondition")!="OnHitTaken" || r.num("RequireReaction")!=1 ||
                (balm && !e.categories.contains(tradeKey("DefBoost"))) ||
                !(hits>=1 && hits<=100 && hits==std::floor(hits))) return {};
            e.hits=static_cast<int>(hits);
            e.physicalBonus=r.num("PhysicalArmor");
            e.elementalBonus=r.num("ElementalArmor");
            if (shield && (hits!=3 || e.physicalBonus!=.5 || e.elementalBonus!=.5)) return {};
            if (tracker && (hits>=3 || e.physicalBonus || e.elementalBonus)) return {};
            if (e.physicalBonus<0 || e.elementalBonus<0 || (balm && (e.physicalBonus>0)==(e.elementalBonus>0)) ||
                e.physicalBonus+e.elementalBonus>1) return {};
        }
        // The Aeternian family has no categories on its status. Its item
        // removes CoatingBoost and the authored coating is exclusive.
        if (e.name.starts_with("WeaponCoatingEffect_Aeternian_") && e.categories.empty())
            e.categories.insert(tradeKey("CoatingBoost"));
        if (stone) {
            // The global damage hook is exact only when every channel agrees.
            e.honingDamage=r.num("DMGStandard");
            if (!(e.honingDamage>0 && e.honingDamage<=1) || r.num("PotencyMax")!=1 ||
                !std::ranges::all_of(damageFields,[&](auto f){return r.num(f)==e.honingDamage;})) return {};
        }
        e.health=r.num("Health"); e.percent=r.num("HealthModifierPercent");
        e.mana=r.num("Mana"); e.manaRate=r.num("ManaRate");
        e.stamina=r.num("Stamina"); e.regen=r.num("StaminaRate");
        if (!(e.stamina>=0 && e.stamina<=100 && e.regen>=0 && e.regen<=1)) return {};
        if (r.set(r.col("ABSVitalsCategory")) &&
            !readFractions(e.wards,r.get("ABSVitalsCategory"),false)) return {};
        if (r.set(r.col("DMGVitalsCategory")) &&
            (!e.categories.contains(tradeKey("CoatingBoost")) ||
             !readFractions(e.coatings,r.get("DMGVitalsCategory"),true))) return {};
        auto duration=r.num("BaseDuration"),period=r.num("TickRate");
        if (duration>86400 || period>86400 || period<0 || e.health<0 || e.percent<0 || e.mana<0 ||
            e.manaRate<0 || (r.num("StackMax")!=0 && r.num("StackMax")!=1)) return {};
        e.duration=ticks(std::max(0.,duration)); e.period=ticks(period);
        e.onDeath=r.num("RemoveOnDeath")!=0;
        e.light=r.num("UseLightweightReplication")!=0;
        e.shown=r.num("ShowInUITray")!=0;
        e.fx=!r.get("FxScriptOn").empty();
        e.untilHit=!e.hits && r.num("StopOnHitCount")!=0 && !r.get("HitCondition").empty();
        if (e.untilHit && (r.num("StopOnHitCount")!=1 || r.get("HitCondition")!="OnHitTaken")) return {};
        int index=0;
        for (auto field:{"MODConstitution","MODFocus","MODStrength","MODDexterity","MODIntelligence"}) {
            double n=r.num(field);
            if (n<0 || n>500 || std::floor(n)!=n) return {};
            e.points[index++]=static_cast<int>(n);
        }
        return e;
    }
    bool populate(sqlite3* stage,sqlite3* data) {
        families=loadFamilies(data);
        Names available;
        for (auto const& [id,keys]:*families) {
            available.insert(keys.wards.begin(),keys.wards.end());
            available.insert(keys.coatings.begin(),keys.coatings.end());
        }
        std::map<Key,std::vector<int>> definitions;
        query(stage,"SELECT definition,name FROM client_catalog",[&](Row r){
            definitions[tradeKey(r.text(1))].push_back(sqlite3_column_int(r.stmt,0));
        });
        struct Source {Rule rule; Names add; int duration; std::map<Key,double> direct;};
        std::vector<Source> rows;
        Names wanted;
        query(data,"SELECT * FROM \"sharedassets/springboardentitites/datatables/javelindata_itemdefinitions_consumables\"",
            [&](Row r) {
                auto name=r.get("ConsumableID"),tag=r.get("MannequinTag");
                if (!definitions.contains(tradeKey(name)) ||
                    (tag!="Eat" && tag!="Potion" && tag!="Drink" && tag!="Bandage" && tag!="WeaponOil" &&
                     !(tag=="Boost" && (name.starts_with("OakfleshBalm") || name.starts_with("GemstoneDust"))))) return;
                for (auto field:{"MinDurationModifier","MaxDurationModifier","MinPotencyModifier","MaxPotencyModifier",
                     "PotencyScaleFactor","RemoveStatusEffects","UseCount","WeaponUseCount",
                     "DisableUseInCombat","AfflictionDamage","BaseDamageModifier","BaseDamageType","DamageType","Damage",
                     "OnUseAffliction","StatMultipliers","RequiredItemClass","EquipAbility",
                     "RequiredInactiveLootLimitId","IsMountConsumable"})
                    if (r.set(r.col(field))) return;
                auto add=names(r.get("AddStatusEffects"));
                auto remove=names(r.get("RemoveStatusEffectCategories"));
                std::map<Key,double> direct;
                // Faction coatings carry the damage fields on the item, with
                // a display status. Verify both agree and apply exactly once.
                if (r.set(r.col("DisplayStatusEffect")) || r.set(r.col("DMGVitalsCategory"))) {
                    if (!name.starts_with("FactionCoating") || tag!="WeaponOil" || !add.empty() || !remove.empty() ||
                        !readFractions(direct,r.get("DMGVitalsCategory"),true)) return;
                    add=names(r.get("DisplayStatusEffect"));
                    if (add.size()!=1) return;
                    remove.insert(tradeKey("CoatingBoost"));
                }
                auto duration=r.num("DurationOverrides"),cd=r.num("CooldownDuration"),mod=r.num("StatusEffectMod");
                // A bandage and the single-category cure potions only remove
                // matching effects. Never turn an unknown item into a dispel.
                if (add.empty() && (remove.size()!=1 || !(name=="BandageT2" || name.starts_with("PotionCure"))))
                    return;
                if ((mod!=0 && mod!=1) || cd<0 || cd>86400 || duration>86400 ||
                    (r.set(r.col("DurationOverrides")) && (duration<=0 ||
                        (add.size()!=1 && name!="Artisan_FoodCONT5" && name!="PotionShieldT5")))) return;
                wanted.insert(add.begin(),add.end());
                rows.push_back({{name,tradeKey(r.get("CooldownId")),ticks(cd),tag=="Eat",
                                remove,{}},add,ticks(duration),direct});
            });
        std::map<Key,std::optional<Effect>> statuses;
        auto harmful=std::make_shared<HarmRules>();
        query(data,"SELECT name FROM sqlite_master WHERE type='table' AND name GLOB "
             "'sharedassets/springboardentitites/datatables/*javelindata_statuseffects_*' ORDER BY name",[&](Row table){
            auto name=table.text(0);
            if (name.find('"')!=name.npos) throw std::runtime_error("Invalid effect table");
            query(data,"SELECT * FROM \""+name+"\" ORDER BY rowid",[&](Row r){
                auto id=r.get("StatusID");
                if (id.empty()) return;
                auto key=tradeKey(id);
                statusNames.try_emplace(key,id);
                auto plate=r.get("ShowInNameplates");
                if (plate=="TRUE" || r.num("ShowInNameplates")!=0 || !r.get("FxScriptOn").empty()) seenByOthers.insert(key);
                auto [it,fresh]=statuses.try_emplace(key);
                if (fresh && wanted.contains(key)) it->second=read(r);
                if (!fresh || !name.ends_with("javelindata_statuseffects_ai") ||
                    !id.starts_with("AI_") || !r.num("IsNegative") || !r.num("RemoveOnDeath") ||
                    r.num("StackMax")!=1) return;
                auto duration=r.num("BaseDuration"),period=r.num("TickRate");
                auto percent=-r.num("HealthModifierPercent"),based=-r.num("HealthModifierDamageBased");
                auto flat=-r.num("Health");
                auto categories=names(r.get("EffectCategories"));
                // Only independently timed, single-stack damage rows. Never
                // interpret a trigger, a positive heal or a proc as a DoT.
                if (!categories.contains(tradeKey("Dot")) || !(period>0 && duration>=period && duration<=86400)
                    || ticks(period)<1 || !(percent>=0 && percent<=1 && based>=0 && based<=100 &&
                    flat>=0 && flat<=1e7 && percent+based+flat>0) || r.get("DamageType").empty()
                    || r.num("HealthModifierBasePercent") || r.num("ApplicationCooldown") ||
                    !r.get("HitCondition").empty() || r.num("StopOnHitCount")) return;
                harmful->emplace(key,Harm{id,r.get("DamageType"),std::move(categories),ticks(duration),ticks(period),
                    percent,based,flat,r.num("ShowInUITray")!=0,r.num("UseLightweightReplication")!=0,
                    !r.get("FxScriptOn").empty()});
            });
        });
        harms=std::move(harmful);
        // The duplicate Sanctuary entry occupies the extra index after 1316.
        int i=0;
        for (auto& [hash,e]:statuses) {
            auto key=i+(i>1316);
            if (e) e->key=key;
            // Equipment and ability effects also address this dictionary.
            // Only the validated rules below authorize consumable use.
            trayKeys.emplace(hash,key);
            if ((hash==tradeKey("FoodRecoveryT2") && key!=1745) ||
                (hash==tradeKey("GrandPotionRegen") && key!=3594)) return false;
            ++i;
        }
        if (i!=4516 || !trayKeys.contains(tradeKey("Status_Ability_Sword_FinalStand"))) return false;
        for (auto& [rule,add,duration,direct]:rows) {
            bool attributes=false;
            for (auto hash:add) {
                auto it=statuses.find(hash);
                if (it==statuses.end() || !it->second) break;
                Effect e=*it->second;
                if (!direct.empty() && (e.coatings!=direct || e.duration!=duration)) break;
                if (duration) e.duration=duration;
                bool each=e.health || e.mana || e.percent || e.stamina;
                bool timed=e.manaRate || e.regen || !e.wards.empty() || !e.coatings.empty() || e.honingDamage ||
                           e.carryBonus || e.hits || !e.defense.empty() || e.drain;
                auto unknown=[&](auto const& pair){return !available.contains(pair.first);};
                if (std::ranges::any_of(e.wards,unknown) || std::ranges::any_of(e.coatings,unknown) ||
                    (e.stamina && (!e.duration || !e.period))) break;
                if (e.points!=std::array<int,5>{}) {
                    if (attributes || !rule.food || !e.duration || each || e.period || timed ||
                        !e.categories.contains(tradeKey("Food")) || !e.categories.contains(tradeKey("Attributes")) ||
                        !rule.remove.contains(tradeKey("Attributes"))) break;
                    attributes=true;
                } else if (!each && !timed) break;
                if ((!e.duration && (e.period || timed || e.untilHit)) || (e.duration && each && !e.period)) break;
                rule.effects.push_back(std::move(e));
            }
            if (rule.effects.size()!=add.size()) continue;
            for (int def:definitions.at(tradeKey(rule.name))) items.emplace(def,rule);
        }
        // Perk indices of the installed 1,821-row equipment catalog. Only
        // accept the two on-use reductions with a single authored scaling knee.
        auto reduction=[&](int index,std::string_view id,std::string_view ability,
                           std::string const& sheet,std::string const& table) {
            std::string root="sharedassets/springboardentitites/datatables/";
            query(data,"SELECT p.PerkID,p.ScalingPerGearScore,a.* FROM \""+root+sheet+
                  "\" p JOIN \""+root+"weaponabilities/"+table+
                  "\" a ON a.AbilityID=p.EquipAbility WHERE a.OnUsedConsumable=1 AND a.CooldownTimer<0",
                  [&](Row r){
                if (r.text(0)!=id || r.get("AbilityID")!=ability) return;
                for (int j=2;j<sqlite3_column_count(r.stmt);++j) {
                    std::string_view column=sqlite3_column_name(r.stmt,j);
                    if (r.set(j) && column!="AbilityID" && column!="OnUsedConsumable" && column!="CooldownTimer") return;
                }
                if (r.text(1)=="0.00167,550:0.00") reductions[index]={r.num("CooldownTimer"),.00167,550,0};
                if (r.text(1)=="0,725:0.00365") reductions[index]={r.num("CooldownTimer"),0,725,.00365};
            });
        };
        reduction(1690,"PerkID_Earring_PotionCDR","Global_Earring_PotionCDR",
                  "javelindata_perks","javelindata_ability_perks");
        reduction(944,"PerkID_Fixed_Earring_PotionCDR","Ability_Perk_Earring_PotionCDR",
                  "javelindata_perks_2025","javelindata_ability_perks2025");
        return !items.empty();
    }
public:
    bool load(sqlite3* stage,std::filesystem::path const& path) {
        sqlite3* raw{};
        auto file=path.u8string();
        int rc=sqlite3_open_v2(reinterpret_cast<char const*>(file.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        if (rc!=SQLITE_OK) return false;
        NativeConsumables next;
        try { if (!next.populate(stage,raw)) return false; }
        catch (std::runtime_error const&) { return false; }
        *this=std::move(next);
        return true;
    }
};
} // namespace everward
#endif
