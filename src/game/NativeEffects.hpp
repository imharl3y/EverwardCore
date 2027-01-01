#pragma once
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativeConsumables.hpp"
#include "game/PlayerEffects.hpp"
#include "game/Battle.hpp"
#include "game/WorldEntry.hpp"
#include <chrono>
#include <sstream>
#include <utility>

namespace everward {

// One authoritative clock, independent of packet frequency. A queued use
// belongs to the instance that was in the slot when the key went down.
class NativeEffects {
    using Tick=CombatId;
    using Rule=NativeConsumables::Rule;
    using Effect=NativeConsumables::Effect;
    using Key=NativeConsumables::Key;
    struct Pending {std::string instance; int definition,slot; Tick due;};
    struct Wait {Key source; Tick start,end,groupEnd{};};
    std::optional<Pending> pending_;
    Tick ready_{};
    std::optional<Tick> deaths_;
    std::uint64_t hit_{};
    std::map<Key,Wait> groups_;
    std::map<Key,int> origins_,waitItems_;
    bool restored_{};
    // A wall-clock expiry is a server policy. Never grant offline healing or
    // reload an ability, a set proc or a hostile effect as a consumable.
    static Tick wall() {
        using namespace std::chrono;
        return duration_cast<duration<Tick,std::ratio<1,World::ticksPerSecond>>>(
            system_clock::now().time_since_epoch()).count();
    }
    std::vector<Key> fx_;
    static Tick wait(Rule const& r,Wait const& previous) {
        if (previous.source==tradeKey(r.name)) return previous.end;
        return previous.start+std::llround(.8*r.wait);
    }
    static Key group(Rule const& r) {return r.group ? r.group : tradeKey(r.name);}
    void rememberWait(NativeConsumables const& rules,Rule const& rule,int def) {
        auto key=group(rule);
        auto it=groups_.find(key);
        if (it==groups_.end()) return;
        auto& g=it->second;
        g.groupEnd=g.end;
        // A different item in the same group can have a longer cooldown.
        // Compute this on use, never by scanning the catalog every tick.
        if (rule.group) for (auto const& [id,sibling]:rules.items)
            if (sibling.group==rule.group) g.groupEnd=std::max(g.groupEnd,wait(sibling,g));
        waitItems_[key]=def;
    }
    bool cooling(Rule const& rule,Tick now) const {
        auto it=groups_.find(group(rule));
        return it!=groups_.end() && now<wait(rule,it->second);
    }
    static void heal(auto const& e,Vitals& v,int maximum,unsigned count=1) {
        v.health=std::min(double(maximum),v.health+(e.health+e.percent*maximum)*count);
        v.mana=std::min(100.,v.mana+e.mana*count);
    }
    static StatusEffects::Spec status(Effect const& e) {
        StatusEffects::Spec spec;
        spec.id=tradeKey(e.name);
        spec.categories=e.categories;
        spec.duration=e.duration;
        spec.period=e.period;
        spec.health=e.health;
        spec.mana=e.mana;
        spec.percent=e.percent;
        spec.untilHit=e.untilHit;
        spec.hitsLeft=e.hits;
        spec.modifiers.insert(e.defense.begin(),e.defense.end());
        if (e.drain) spec.modifiers[NativeConsumables::lifesteal]=e.drain;
        if (e.carryBonus) spec.modifiers[NativeConsumables::carry]=e.carryBonus;
        if (e.physicalBonus) spec.modifiers[NativeConsumables::physical]=e.physicalBonus;
        if (e.elementalBonus) spec.modifiers[NativeConsumables::elemental]=e.elementalBonus;
        spec.shown=e.shown;
        spec.light=e.light;
        spec.onDeath=e.onDeath || (e.wards.empty() && e.coatings.empty() && !e.honingDamage && !e.regen);
        for (unsigned i=0;i<e.points.size();++i)
            if (e.points[i]) spec.modifiers[PlayerEffects::attributes[i]]=e.points[i];
        if (e.manaRate) spec.modifiers[PlayerEffects::manaRate]=e.manaRate;
        if (e.regen) spec.modifiers[NativeConsumables::staminaRate]=e.regen;
        if (e.stamina) spec.modifiers[NativeConsumables::staminaPulse]=e.stamina;
        spec.modifiers.insert(e.wards.begin(),e.wards.end());
        spec.modifiers.insert(e.coatings.begin(),e.coatings.end());
        if (e.honingDamage) spec.modifiers[NativeConsumables::honing]=e.honingDamage;
        return spec;
    }
    bool apply(PlayerEffects& player,Rule const& r,Tick now,Vitals& v,int maximum,int ownWait) {
        // Validate the entire meal before removing the previous meal or spending an item.
        auto next=player.statuses;
        if (!next.removeCategories(r.remove) && r.effects.empty()) return false;
        for (auto const& e:r.effects) if (e.duration &&
            !next.apply(status(e),PlayerEffects::consumable,now,StatusEffects::Mode::Replace)) return false;
        player.statuses=std::move(next);
        for (auto const& e:r.effects) {
            if (e.fx && fx_.size()<32) fx_.push_back(tradeKey(e.name));
            if (!e.duration) heal(e,v,maximum);
        }
        if (ownWait) groups_[group(r)]={tradeKey(r.name),now,now+ownWait};
        return true;
    }
public:
    struct Icon {
        Tick end;
        bool light;
        unsigned stacks{1},applications{1};
        bool operator==(Icon const&) const=default;
    };
    struct Cooldown {
        Tick end;
        Key group,source;
        bool operator==(Cooldown const&) const=default;
    };
    void restoreTimers(NativeConsumables const& rules,PlayerEffects& player,Character const& c,Tick now,Tick time) {
        if (restored_) return;
        restored_=true;
        auto doc=c.extensions.find("consumables");
        if (!c.persistConsumables || doc==c.extensions.end()) return;
        std::istringstream in(doc->second);
        in.imbue(std::locale::classic());
        int version{};
        Tick stamp{},lock{};
        constexpr Tick limit=86400*World::ticksPerSecond;
        if (!(in>>version>>stamp>>lock) || version!=1 || stamp<=0 || stamp>time ||
            time-stamp>limit || now<0 || now>std::numeric_limits<Tick>::max()-limit) return;
        Tick elapsed=time-stamp;
        if (lock>elapsed && lock<=2*World::ticksPerSecond) ready_=now+(lock-elapsed);
        int def{},hits{};
        Key key{};
        Tick left{},offset{};
        char tag{};
        for (unsigned i=0;i<256 && (in>>tag>>def>>key>>left>>offset>>hits);++i) {
            auto row=rules.items.find(def);
            if (row==rules.items.end() || left>limit || offset<0 || offset>limit) continue;
            auto const& r=row->second;
            if (tag=='W' && key==group(r) && left>=-limit && left<=limit-offset &&
                left+offset>0 && left+offset<=r.wait && offset+elapsed<=limit) {
                groups_[key]={tradeKey(r.name),now-(offset+elapsed),now+(left-elapsed)};
                rememberWait(rules,r,def);
            } else if (tag=='E' && left>elapsed) {
                auto e=std::ranges::find_if(r.effects,[&](auto const& a){return tradeKey(a.name)==key;});
                if (e==r.effects.end() || left>e->duration || hits<0 || hits>e->hits ||
                    (e->hits && !hits) || offset>e->period || (e->period && !offset)) continue;
                auto spec=status(*e);
                spec.hitsLeft=hits;
                Tick next=e->period ? (offset-1+e->period-elapsed%e->period)%e->period+1 : 0;
                if (player.statuses.resume(spec,PlayerEffects::consumable,now,left-elapsed,next)) origins_[key]=def;
            }
        }
    }
    void saveTimers(PlayerEffects const& player,Character& c,Tick now,Tick time) {
        if (!c.persistConsumables) return;
        std::ostringstream doc;
        doc.imbue(std::locale::classic());
        doc<<"1 "<<time<<' '<<std::max<Tick>(0,ready_-now);
        bool keep=ready_>now;
        for (auto const& [slot,a]:player.statuses.active()) {
            if (slot.second!=PlayerEffects::consumable || !a.activeAt(now) || !origins_.contains(slot.first)) continue;
            doc<<" E "<<origins_.at(slot.first)<<' '<<slot.first<<' '<<(a.end-now)<<' '
               <<(a.next ? a.next-now : 0)<<' '<<a.spec.hitsLeft;
            keep=true;
        }
        // Related items can have a longer shared wait than the original.
        for (auto const& [key,g]:groups_) if (waitItems_.contains(key) && now<g.groupEnd) {
            doc<<" W "<<waitItems_.at(key)<<' '<<key<<' '<<(g.end-now)<<' '<<(now-g.start)<<" 0";
            keep=true;
        }
        if (keep) c.extensions["consumables"]=doc.str();
        else c.extensions.erase("consumables");
    }
    static int quick(NativeInput const& frame) {
        static constexpr unsigned keys[][4]={{87,404,418,435},{100,117,399,427},
                                             {140,194,453,515},{145,201,460,513}};
        for (int i=0;i<4;++i)
            if (std::ranges::all_of(keys[i],[&](auto b){return frame.held(b);}) &&
                std::ranges::any_of(keys[i],[&](auto b){return frame.pressed(b);})) return i+14;
        return -1;
    }
    bool begin(NativeConsumables const& rules,Character const& c,Vitals const& v,Tick now,int slot) {
        if (!restored_ && c.persistConsumables && c.extensions.contains("consumables")) return false;
        if (slot<14 || slot>17 || pending_ || now<ready_ || v.health<=0) return false;
        if (!deaths_) deaths_=v.deaths;
        auto it=c.inventory.worn.find(slot);
        if (it==c.inventory.worn.end() || it->second.count<=0) return false;
        auto const& item=it->second;
        auto row=rules.items.find(item.definition);
        if (row==rules.items.end() || cooling(row->second,now)) return false;
        auto food=row->second.food;
        pending_=Pending{item.instance,item.definition,slot,now+NativeConsumables::ticks(food?1.01:.36)};
        ready_=now+NativeConsumables::ticks(food?2.:1.);
        return true;
    }
    struct Change {
        int slot{-1};
        bool stats{};
        int consumed{};
        double stamina{};
        double restoration{};
    };
    static bool inflict(NativeConsumables::Harm const& rule,PlayerEffects& player,Tick now,
                        CombatId source,double power,double armor) {
        if (source<=spawnBase || !(power>=0 && armor>0 && armor<=1)) return false;
        StatusEffects::Spec spec;
        spec.id=tradeKey(rule.name);
        spec.categories=rule.categories;
        spec.shown=rule.shown;
        spec.light=rule.light;
        spec.duration=rule.duration;
        spec.period=rule.period;
        spec.contactPulse=true;
        spec.sourcePower=power;
        spec.armorShare=armor;
        return player.statuses.apply(spec,static_cast<std::uint64_t>(source),now);
    }
    template<class Pulse=std::nullptr_t>
    Change step(NativeConsumables const& rules,PlayerEffects& player,Character& c,Vitals& v,Tick now,
                std::uint64_t hit,int maximum,auto authorize,Pulse payDamage=nullptr) {
        Change change;
        if (!restored_) restoreTimers(rules,player,c,now,wall());
        bool hitChanged=hit!=hit_;
        auto previous=player.statuses.active().size();
        bool died=v.health<=0 || (deaths_ && *deaths_!=v.deaths);
        deaths_=v.deaths;
        if (died) {
            pending_.reset();
            groups_.clear();
            waitItems_.clear();
            fx_.clear();
            ready_=0;
        }
        player.statuses.advance(now,hit!=hit_,died,[&](auto const& spec,unsigned stacks,auto source,auto) {
            if (v.health<=0) return;
            if (spec.contactPulse) {
                if constexpr (!std::is_same_v<Pulse,std::nullptr_t>) {
                    if (!rules.harms) return;
                    auto it=rules.harms->find(spec.id);
                    if (it==rules.harms->end()) return;
                    auto const& r=it->second;
                    double raw=r.flat+maximum*r.percent+spec.sourcePower*r.damageBased;
                    payDamage(static_cast<CombatId>(source),raw*spec.armorShare,r.element,spec.armorShare,r.name);
                }
                return;
            }
            if (spec.id==PlayerEffects::restoration) {
                auto amount=spec.modifiers.find(PlayerEffects::restorationHeal);
                if (amount!=spec.modifiers.end()) {
                    change.restoration=amount->second;
                    if (fx_.size()<32) fx_.push_back(PlayerEffects::restorationHeal);
                }
            }
            heal(spec,v,maximum,stacks);
            if (source==PlayerEffects::consumable) {
                auto pulse=spec.modifiers.find(NativeConsumables::staminaPulse);
                if (pulse!=spec.modifiers.end()) change.stamina+=pulse->second*stacks;
            }
        });
        hit_=hit;
        if (v.health<=0) pending_.reset();
        if (pending_ && now>=pending_->due) {
            auto p=std::move(*pending_);
            pending_.reset();
            auto& worn=c.inventory.worn;
            auto it=worn.find(p.slot);
            auto rule=rules.items.find(p.definition);
            if (it!=worn.end() && it->second.instance==p.instance && it->second.definition==p.definition &&
                it->second.count>0 && rule!=rules.items.end() && !cooling(rule->second,now)) {
                authorize();
                if (apply(player,rule->second,now,v,maximum,rules.ownWait(rule->second,c))) {
                    for (auto const& e:rule->second.effects) if (e.duration)
                        origins_[tradeKey(e.name)]=p.definition;
                    if (c.persistConsumables && rule->second.wait) rememberWait(rules,rule->second,p.definition);
                    if (!--it->second.count) worn.erase(it);
                    change.slot=p.slot;
                    change.consumed=p.definition;
                }
            }
        }
        change.stats=player.project(c,now);
        if (c.persistConsumables && (died || hitChanged || change.consumed || change.stats ||
            previous!=player.statuses.active().size() || (now%30==0 && c.extensions.contains("consumables"))))
            saveTimers(player,c,now,wall());
        return change;
    }
    std::map<int,Icon> icons(NativeConsumables const& rules,PlayerEffects const& player,Tick now) const {
        std::map<int,Icon> result;
        for (auto const& [id,a]:player.statuses.active()) {
            if (!a.spec.shown || !a.activeAt(now)) continue;
            auto wire=rules.trayKeys.find(id.first);
            if (wire==rules.trayKeys.end()) continue;
            auto& icon=result[wire->second];
            if (a.end>icon.end) icon={a.end,a.spec.light,a.stacks,a.applications};
        }
        return result;
    }
    std::map<Key,Cooldown> cooldowns(NativeConsumables const& rules,Character const& c,Tick now) const {
        std::map<Key,Cooldown> result;
        for (auto const& [key,g]:groups_)
            if (g.end>now) result[g.source]={g.end,key,g.source};
        for (auto const& [slot,item]:c.inventory.worn) {
            if (slot<14 || slot>17) continue;
            auto it=rules.items.find(item.definition);
            if (it==rules.items.end()) continue;
            auto const& rule=it->second;
            if (!cooling(rule,now)) continue;
            auto const& g=groups_.at(group(rule));
            result[tradeKey(rule.name)]={wait(rule,g),rule.group,g.source};
        }
        return result;
    }
    auto takeFx() {return std::exchange(fx_,{});}
};
} // namespace everward
#endif
