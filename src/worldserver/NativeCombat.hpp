#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "worldserver/Gateway.hpp"
#include "worldserver/WorldHost.hpp"
#include "worldserver/NativeSweep.hpp"
#include "worldserver/AttackTiming.hpp"
#include "worldserver/ClientInventory.hpp"
#include "worldserver/QuestCommands.hpp"
#include "database/Database.hpp"
#include "game/NativeActors.hpp"
#include "game/NativeEffects.hpp"
#include "game/PlayerTired.hpp"
#include "game/ShedStream.hpp"
#include "game/WorldEntry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <utility>

namespace everward {

// One connection. The client describes input, never the outcome of a strike.
// ClientCombat still owns effort, weapon eligibility, contact and damage.
class NativeCombat {
    using Bytes=std::vector<std::uint8_t>;
    using Id=CombatId;
    static constexpr Id hz=World::ticksPerSecond;
    struct Writer {
        Bytes bytes;
        void byte(std::uint64_t n) { bytes.push_back(static_cast<std::uint8_t>(n)); }
        void fixed(std::uint64_t n,unsigned width) {
            while (width) byte(n>>(8*--width));
        }
        void real(double n) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(n)),4); }
        void number(std::uint32_t n) {
            unsigned extra{};
            while (extra<4 && n>=(1u<<(7*(extra+1)))) ++extra;
            auto bits=7-extra;
            byte((0xffu<<(8-extra))|(n&((1u<<bits)-1)));
            for (n>>=bits;extra;--extra,n>>=8) byte(n);
        }
        void fragment(unsigned slot,unsigned type,unsigned mask) {
            number(slot); number(type); byte(1); byte(mask);
        }
    };

    static int hand(Presentation const& display) {
        return display.hand=="24" ? 24 : display.hand=="25" ? 25 : -1;
    }
    static Item const* weapon(Gateway const& engine,Presentation const& display) {
        auto const& worn=engine.state.profiles.at(engine.id).inventory.worn;
        auto it=worn.find(hand(display));
        return it==worn.end() ? nullptr : &it->second;
    }
    bool order(sqlite3* db,Gateway& engine,Presentation& display,std::string_view action,
                      std::string const& payload,int slot=-1) {
        authorize();
        auto ok=display.live.order(db,engine,display,action,payload=="null"?"null":"object",payload).has_value();
        engine.metrics.note(action,ok);
        if (ok && (action=="swing" || action=="ability")) display.craft.cancel();
        std::cerr<<"Native combat "<<action<<(ok?" accepted":" refused")<<" at tick "<<engine.world.tick();
        if (slot>=0) std::cerr<<" hand="<<hand(display)<<" hotbar="<<(slot+1);
        if (!ok) std::cerr<<" reason="<<display.live.refusal_;
        std::cerr<<'\n';
        return ok;
    }

    // State 8 sequence IDs already mapped by the local ability presentation
    // table. Unlisted sequences are left to the client's own prediction.
    static std::uint16_t animation(std::string const& name) {
        static constexpr std::pair<std::string_view,std::uint16_t> animations[]={
            {"ability_greataxe_reap",65},{"ability_greataxe_maelstorm",66},{"ability_greataxe_charge",60},
            {"ability_sword_rush",286},{"ability_sword_reversestab",362},{"ability_sword_finalstand",13},
            {"ability_warhammer_shockwave",70},{"ability_warhammer_clearout",1279},{"ability_warhammer_armorbreaker",68},
            {"ability_greataxe_executioner",63},{"ability_greatsword_combo",3960},
            {"ability_sword_whirlingblade",4958},{"ability_sword_leapingstrike",356},{"ability_sword_bash",145},
            {"ability_bow_evadeshot",42},{"ability_bow_rapidshot",41},{"ability_spear_cyclone",3848},
            {"ability_spear_sweep",2095},{"ability_spear_perforate",169},{"ability_spear_skewer",4776},
            {"ability_spear_vaultkick",831},{"ability_musket_stoppingpower",3550},{"ability_hatchet_berserk",7},
            {"ability_hatchet_ragingtorrent",3383},{"ability_hatchet_feralrush",4768},{"ability_hatchet_infectedthrow",929}
        };
        for (auto [key,sid]:animations) if (name==key) return sid;
        return 0;
    }
    // Keep the closest relevant rejection over the whole active window.
    // Looking only at the expiry tick loses both the target and the cause.
    struct Observation {
        enum Stage { unavailable, distant, vertical, reach, angle, cover, contact } stage{};
        Id target{},tick{};
        double metres{},dz{},off{},capsule{};
        bool flank{};
        void log() const {
            constexpr char const* names[]{"no-live-target","distance","height","weapon-reach",
                                          "angle","obstructed","contact"};
            std::cerr<<" reason="<<names[stage];
            if (target) std::cerr<<" target="<<target<<" sample="<<tick<<" xy="<<metres<<" dz="<<dz
                <<" off_deg="<<off*180/std::numbers::pi<<" radius="<<capsule<<" flank="<<flank;
        }
    };
    std::string targets(Gateway& engine,NativeActors const& actors,bool light,bool longArm,Observation& best) const {
        std::vector<std::pair<double,Id>> ranked;
        auto feet=engine.world.body(engine.id).feet;
        auto now=static_cast<Id>(engine.world.tick());
        auto reach=engine.combat.damage().reach();
        auto marked=engine.world.tick()<=markUntil_ ? actors.marked(mark_) : Id{};
        double firstScore=std::numeric_limits<double>::infinity();
        for (auto const& [id,mob]:engine.state.battle.enemies) {
            if (id<=spawnBase || !mob.health || !actors.delivered(id)) continue;
            auto const& pos=engine.world.entity(id);
            auto dx=pos.x-feet.x,dy=pos.y-feet.y;
            auto distance=std::hypot(dx,dy);
            if (distance>reach && (best.stage>Observation::distant ||
                (best.stage==Observation::distant && distance>=best.metres))) continue;
            auto off=std::abs(std::remainder(std::atan2(-dx,dy)-yaw_,2*std::numbers::pi));
            auto dz=pos.z-feet.z;
            Observation seen{Observation::distant,id,now,distance,dz,off};
            auto reject=[&](Observation::Stage why) {
                if (why>best.stage || (why==best.stage && distance<best.metres)) {
                    seen.stage=why;
                    best=seen;
                }
            };
            if (distance>reach) { reject(Observation::distant); continue; }
            if (std::hypot(distance,dz)>reach) { reject(Observation::vertical); continue; }
            if (engine.state.battle.population.active.contains(id))
                seen.capsule=engine.combat.encounters().source(id).radius;
            auto test=NativeSweep::contact(distance,off,NativeSweep::radius(mob.base),light,longArm,seen.capsule);
            if (test==NativeSweep::Contact::range) { reject(Observation::reach); continue; }
            if (test==NativeSweep::Contact::angle) { reject(Observation::angle); continue; }
            // Filter before truncation. A creature behind a wall cannot
            // crowd out reachable targets or consume the entire swing.
            if (!engine.combat.meleeContact(engine.id,id)) { reject(Observation::cover); continue; }
            auto score=marked==id ? -1. : distance+2*off;
            ranked.emplace_back(score,id);
            if (score<firstScore) {
                firstScore=score;
                seen.stage=Observation::contact;
                seen.flank=test==NativeSweep::Contact::flank;
                best=seen;
            }
        }
        std::ranges::sort(ranked);
        if (ranked.size()>5) ranked.resize(5);
        std::string list="[";
        for (auto const& item:ranked) {
            if (list.size()>1) list+=',';
            list+=std::to_string(item.second-spawnBase);
        }
        return list+"]";
    }
    void cast(sqlite3* db,Gateway& engine,Presentation& display,WorldEntry& entry,
              NativeActors const& actors,int index,std::uint16_t frame) {
        auto unavailable=[&](std::string_view reason) {
            engine.metrics.note("ability",false);
            std::cerr<<"Native combat ability refused at tick "<<engine.world.tick()
                     <<" hand="<<hand(display)<<" hotbar="<<(index+1)<<" reason="<<reason<<'\n';
        };
        auto item=weapon(engine,display);
        if (!item) return unavailable("Weapon unavailable");
        auto& mastery=engine.combat.mastery();
        auto pool=mastery.poolFor(*item);
        if (!pool) return unavailable("Weapon has no mastery rules");
        auto name=mastery.ability(engine.state.profiles.at(engine.id),pool,index);
        if (name.empty()) return unavailable("Empty ability slot");
        // The simulation schedules its own wind-up, moving volumes and
        // projectiles. Do not add a second client-side delay or origin.
        bool volume=engine.combat.nativeAim(engine.id,pool,name);
        Observation aim;
        std::string list=volume || name=="ability_sword_finalstand" ? "[]" : targets(engine,actors,true,false,aim);
        // Direct throws can also come from weapons with melee basic attacks.
        // Volumes and Executioner still use their existing horizontal sweep.
        auto pitch=!volume && name!="ability_greataxe_executioner" ? pitch_ : 0.;
        std::string value="{\"slot\":"+std::to_string(index)+",\"targets\":"+list+
            ",\"dir\":["+std::to_string(-std::sin(yaw_)*std::cos(pitch))+","+
            std::to_string(std::cos(yaw_)*std::cos(pitch))+","+std::to_string(-std::sin(pitch))+"]}";
        if (order(db,engine,display,"ability",value,index)) {
            std::cerr<<"Native combat cast "<<name<<" volume="<<volume<<" candidates="<<list<<'\n';
            entry.draw();
            if (auto sid=animation(name)) entry.abilityAnimation(frame,sid);
            press_.reset();
            swing_.reset();
            chain_={};
        }
    }
    struct Press {
        std::string instance;
        std::uint16_t seq{};
        Id tick{};
        unsigned step{};
        bool buffered{};
        AttackHold hold{};
    };
    // Light-contact and transition times from the installed melee clips,
    // as indexed by the original host's combat.chain. Exact weapon rows
    // avoid matching unrelated NPC weapons which share the same cooldown.
    struct Clip {
        double hit,buffer,next,end;
        int activeFrames;
    };
    static std::span<Clip const> clips(std::string_view row) {
        static constexpr Clip sword[]{{.333,.333,.533,.833,3},{.167,.167,.433,1.1,4},{.167,.233,.9,.933,7}};
        static constexpr Clip axe[]{{.3,.188,.567,1.167,3},{.367,.367,1.133,1.2,3}};
        static constexpr Clip greatsword[]{{.433,.433,.7,1.233,3},{.467,.433,.7,1.167,3},{.366,.366,.767,1.067,3}};
        if (row.empty() || row.back()<'1' || row.back()>'5') return {};
        row.remove_suffix(1);
        if (row=="swordt") return sword;
        if (row=="2haxet") return axe;
        if (row=="2hgreatswordt") return greatsword;
        return {};
    }
    struct Chain {
        Id buffer{},next{},end{};
        unsigned step{};
    } chain_;
    struct Swing {
        std::string instance,kind;
        Id due{},until{};
        bool longArm{};
        Observation best{};
        bool tested{};
        AttackWindow timeline{};
    };
    std::optional<Press> press_;
    std::optional<Swing> swing_;
    bool attacking_{},dodging_{},dodgePulse_{},queuedDodge_{};
    // A second press after 0.23 s is held until the half-second dodge
    // completes (combat._dodge). A state pulse confirms a dodge, it is
    // not a fresh press while the same dodge is still running.
    bool dodgeInput(sqlite3* db,Gateway& engine,Presentation& display,bool pressed,bool pulse) {
        if (!pressed && !pulse && !queuedDodge_) return false;
        auto& effort=display.live.effort_;
        effort.advance(engine.world.tick());
        if (effort.dodge>0) {
            constexpr int bufferStart=(23*World::ticksPerSecond+99)/100;
            if (pressed && effort.dodge<=World::ticksPerSecond/2-bufferStart && !queuedDodge_) {
                queuedDodge_=true;
                std::cerr<<"Native combat dodge buffered at tick "<<engine.world.tick()<<'\n';
            }
            return false;
        }
        if (!std::exchange(queuedDodge_,false) && !pressed && !pulse) return false;
        if (!order(db,engine,display,"dodge","null")) return false;
        press_.reset();
        swing_.reset();
        chain_={};
        dirty_=true;
        return true;
    }
    unsigned released_{};
    double yaw_{},pitch_{},guardYaw_{};
    // For the side a blow comes from. The camera stands in for an unknown facing.
    std::optional<double> facing_{};
    std::uint16_t doing_{}; // what the client named, while it acts
    bool moving_{},striking_{};
    std::uint64_t markUntil_{},guardTick_{};
    std::array<std::uint8_t,32> mark_{};
    int armedSlot_{-1};
    bool toolActive_{};
    std::string armedInstance_;

    // A swing mark belongs to one hand and one instance. A gathering tool
    // temporarily replaces the weapon without changing the selected slot.
    void syncWeapon(Gateway& engine,Presentation& display,WorldEntry& entry) {
        auto item=weapon(engine,display);
        int slot=item ? hand(display) : -1;
        bool changed=armedSlot_!=slot || (item && armedInstance_!=item->instance);
        if (!changed && toolActive_==entry.holdingTool()) return;
        toolActive_=entry.holdingTool();
        if (toolActive_) queuedDodge_=false;
        if (changed) {
            display.live.refreshAbilities(engine,display);
            if (display.live.activePool()) entry.abilityBarChanged();
            // An unchanged end tick still needs to be published when a
            // weapon returns to the visible bar. Never reset the timer.
            for (auto const& name:display.live.slots_)
                if (display.live.timers_.contains(name)) told_.erase(name);
            dirty_=true;
        }
        armedSlot_=slot;
        armedInstance_=item ? item->instance : std::string{};
        mark_={};
        markUntil_=0;
        press_.reset();
        swing_.reset();
        chain_={};
    }

    void attack(Gateway& engine,Presentation const& display,WorldEntry& entry,NativeInput const& frame) {
        bool down=frame.held(168) && frame.held(555);
        bool start=down && !attacking_;
        attacking_=down;
        auto item=weapon(engine,display);
        if (!item || (press_ && press_->instance!=item->instance)) {
            press_.reset();
            return;
        }
        auto const& rules=engine.combat.damage();
        auto now=static_cast<Id>(engine.world.tick());
        if (start && !press_ && !rules.ranged(*item)) {
            entry.draw();
            if (now>=chain_.end) chain_={};
            if (now<chain_.buffer) return;
            press_=Press{item->instance,frame.seq,std::max(now,chain_.next),chain_.step,now<chain_.next,{frame.seq}};
            return;
        }
        if (!press_ || now<press_->tick) return;
        // A buffered swing starts on the next clip, never during recovery.
        auto elapsed=double(now-press_->tick)/hz;
        if (!press_->buffered)
            elapsed=press_->hold.observe(frame.seq,frame.seconds,elapsed);
        bool held=frame.held(191) || frame.held(359);
        if (held && elapsed<.65) return;
        auto press=std::exchange(press_,std::nullopt);
        bool light=!held && elapsed<.23;
        auto hit=rules.contactTime(*item,false);
        auto charged=rules.contactTime(*item,true);
        bool longArm=(hit==.4 && rules.cooldown(*item)==26) || (hit==.53 && rules.cooldown(*item)==22);
        auto due=now;
        Id window=5;
        auto steps=clips(rules.weapon(*item));
        chain_={};
        if (light && !steps.empty()) {
            auto const& clip=steps[press->step%steps.size()];
            // A release classifies the press. It does not start a fresh
            // animation. Buffered presses already carry the next clip's
            // start tick. The native world tests contact directly, without
            // the old host's 70 ms lead for a separate simulation round trip.
            auto began=press->tick;
            auto at=[&](double seconds)->Id { return began+std::llround(seconds*hz); };
            due=at(clip.hit);
            window=clip.activeFrames-1; // The last contact tick is inclusive.
            chain_={at(clip.buffer),at(clip.next)+1,at(clip.end)+2,
                    static_cast<unsigned>((press->step+1)%steps.size())};
        } else if (light) due=std::max<Id>(now,press->tick+std::llround(hit*hz));
        else if (held) due=std::max<Id>(now,press->tick+std::llround(charged*hz));
        else due=std::max<Id>(now+8,press->tick+std::llround(hit*hz));
        auto const& vitals=engine.state.battle.players.at(engine.id);
        if (!swing_ && vitals.attackReady<=due+window) {
            swing_=Swing{item->instance,light?"light":held?"charged":"heavy",due,due+window,longArm};
            swing_->timeline={press->seq,frame.seq,static_cast<std::uint64_t>(press->tick),
                static_cast<std::uint64_t>(due),static_cast<std::uint64_t>(due+window),
                static_cast<std::uint64_t>(std::max(chain_.end,due+window))};
            dirty_=true;
        }
    }
    void resolve(sqlite3* db,Gateway& engine,Presentation& display,NativeActors const& actors) {
        if (!swing_) return;
        auto now=static_cast<Id>(engine.world.tick());
        auto item=weapon(engine,display);
        auto const& vitals=engine.state.battle.players.at(engine.id);
        if (!item || item->instance!=swing_->instance || vitals.health<=0 || now>swing_->until) {
            if (now>swing_->until) {
                std::cerr<<"Native combat swing missed tick="<<now<<" kind="<<swing_->kind
                         <<" due="<<swing_->due<<" ready="<<vitals.attackReady
                         <<" start="<<swing_->timeline.start<<" until="<<swing_->until;
                if (swing_->tested) swing_->best.log();
                else std::cerr<<(vitals.attackReady>swing_->until ? " reason=cooldown" : " reason=window-skipped");
                std::cerr<<'\n';
            }
            swing_.reset();
            return;
        }
        if (now<swing_->due || now<vitals.attackReady) return;
        swing_->tested=true;
        auto list=targets(engine,actors,swing_->kind=="light",swing_->longArm,swing_->best);
        if (list=="[]") {
            // Until structure state can be checkpointed, do not let a
            // persistent character save inside a temporarily removed solid.
            if (engine.disposable && !engine.periodic && !engine.publishProfile) {
                try {
                    if (engine.combat.strikeStructure(engine.id,hand(display),swing_->kind,yaw_,authorize)) {
                        swing_.reset();
                        engine.trades.cancel(engine.id);
                        display.craft.cancel();
                        engine.metrics.note("swing",true);
                    }
                } catch (std::invalid_argument const&) {
                    swing_.reset();
                    engine.metrics.note("swing",false);
                }
            }
            return;
        }
        auto value="{\"kind\":\""+swing_->kind+"\",\"targets\":"+list+"}";
        std::cerr<<"Native melee candidate tick="<<now<<" kind="<<swing_->kind
                 <<" start="<<swing_->timeline.start<<" due="<<swing_->due<<" until="<<swing_->until;
        swing_->best.log();
        std::cerr<<'\n';
        swing_.reset();
        order(db,engine,display,"swing",value);
    }

    using Notices=std::deque<ClientCombat::Feedback>;
    std::shared_ptr<Notices> notices_=std::make_shared<Notices>();
    Bytes events_;
    static unsigned element(std::string_view type) {
        static constexpr std::pair<std::string_view,unsigned> types[]={
            {"True",1},{"Falling",2},{"Slash",4},{"Thrust",5},{"Strike",6},{"PhysFire",7},
            {"Arcane",8},{"Fire",9},{"Lightning",10},{"Corruption",11},{"Siege",12},
            {"Ice",13},{"Nature",14},{"Acid",15},{"Brimstone",16}
        };
        for (auto [name,code]:types) if (type==name) return code;
        return 3;
    }
    unsigned reactions_{},duration_{};
    std::uint64_t settle_{};
    bool impactInFlight_{};
    void feedback(Gateway& engine,WorldEntry& entry,NativeActors& actors,ShedStream& stream) {
        // Saturation terminates this peer in the transport callback, never
        // the simulation's damage observer.
        if (notices_->size()>256) throw std::runtime_error("Native combat feedback backlog");
        if (reactions_ && !impactInFlight_ && engine.world.tick()>=settle_ && !stream.updates.contains(1,31)) {
            entry.settleImpact(stream);
            reactions_=0;
        }
        while (!notices_->empty() && events_.size()<1024) {
            // A damage event can consume a send opportunity before the pose
            // is serialized. Wait for the previous reaction to actually leave
            // the replaceable set, even across multiple sender callbacks.
            if (notices_->front().hit.incoming && !notices_->front().hit.periodic &&
                (impactInFlight_ || stream.updates.contains(1,31))) break;
            auto event=std::move(notices_->front());
            notices_->pop_front();
            auto const& hit=event.hit;
            bool blocked=event.blocked;
            auto other=actors.entity(hit.enemy);
            if (!other) {
                std::cerr<<"Native combat feedback unavailable tick="<<engine.world.tick()
                         <<" enemy="<<hit.enemy<<" incoming="<<hit.incoming<<" reason=actor-not-present\n";
                continue;
            }
            if (!blocked && hit.dealt<=0) continue;
            auto entity=entry.entity();
            Writer out;
            out.fixed(1,2);
            out.number(hit.incoming ? 3601 : 2071);
            if (hit.incoming) {
                auto const& position=event.attacker;
                auto const& impact=event.impact;
                if (!hit.periodic) {
                    reactions_=reactions_%255+1;
                    duration_=blocked ? 17 : 16;
                    entry.impact(stream,{other,event.level,static_cast<std::uint8_t>(reactions_),
                        impact.table,impact.row,event.attacker,event.victim,impact.distance,impact.stun,blocked,
                        facing_.value_or(yaw_),moving_,striking_});
                }
                if (blocked) {
                    std::cerr<<"Native combat guard hit at tick "<<engine.world.tick()
                             <<" source="<<hit.enemy<<" contact="<<event.tick<<" table="<<impact.table
                             <<" row="<<impact.row<<" displacement="<<std::hypot(impact.distance[0],
                                 impact.distance[1],impact.distance[2])<<" stun="<<impact.stun<<'\n';
                    continue;
                }
                out.fixed((entity^0x38aac36806e02da2ULL)+0xf2effb82abafe4c2ULL,8);
                out.fixed(entity,8);
                out.fixed(other,8); out.fixed(hit.periodic ? 0x0a00 : 0x0200,2);
                out.real(event.maximum>0 ? hit.full/event.maximum : 0.);
                out.real(position.x); out.real(position.y); out.real(position.z);
                auto type=element(hit.details.element);
                out.byte(1); out.byte(type); out.real(hit.full); out.real(hit.details.factor);
                std::cerr<<(hit.periodic ? "Native periodic source=" : "Native reaction source=")<<hit.enemy<<" type="<<type
                         <<" contact="<<event.tick<<" queued="<<engine.world.tick()<<" armor="<<hit.details.factor
                         <<" table="<<impact.table<<" row="<<impact.row
                         <<" displacement="<<std::hypot(impact.distance[0],impact.distance[1],impact.distance[2])
                         <<" stun="<<impact.stun<<'\n';
            } else {
                auto const& battle=engine.state.battle;
                if (hit.remaining>0 && battle.population.active.contains(hit.enemy) &&
                    battle.enemies.at(hit.enemy).health>0) {
                    actors.struck(hit.enemy,event.attacker,event.victim,event.victimYaw);
                    auto ticks=actors.staggerTicks(hit.enemy,hit.details.kind,hit.details.weapon);
                    if (ticks>0 && ticks<=150) engine.combat.encounters().stagger(hit.enemy,ticks);
                }
                auto ref=actors.reference(hit.enemy);
                out.fixed(entity+0xccc47f92daf6bfc1ULL,8);
                out.fixed(entity,8);
                out.bytes.insert(out.bytes.end(),ref.begin(),ref.end());
                out.fixed(other,8); out.fixed(tradeKey("body"),4);
                out.fixed(actors.hitShake(hit.details.weapon,hit.details.kind,hit.details.critical),4);
                out.fixed(0x2000|(hit.details.critical ? 0x4000 : 0)|(hit.remaining==0 ? 0x0800 : 0),2);
                out.byte(1); out.byte(element(hit.details.element));
                out.real(hit.full); out.real(hit.details.factor);
            }
            events_.push_back(static_cast<std::uint8_t>(out.bytes.size())); // both bodies under 128
            events_.insert(events_.end(),out.bytes.begin(),out.bytes.end());
            std::cerr<<"Native combat "<<(hit.incoming?"incoming":"hit")<<" damage="<<hit.dealt
                     <<" remaining="<<hit.remaining<<'\n';
        }
    }
    struct Timer { Id start,end; int slot; bool operator==(Timer const&) const=default; };
    std::map<std::string,Timer> told_;
    unsigned timerSeq_{3};
    std::map<std::uint32_t,NativeEffects::Cooldown> itemTimers_;
    std::map<int,NativeEffects::Icon> icons_;
    unsigned effectSeq_{3};
    PlayerTired tired_;
    std::optional<std::uint16_t> toldTired_;
    std::uint16_t record_{};   // the client's last input record and its length
    double recordSeconds_{};
    bool effectsGiven_{};      // the login record leaves the two maps out
    void tray(NativeConsumables const& rules,Presentation& display,Id tick,WorldEntry& entry,ShedStream& stream) {
        auto icons=effects.icons(rules,display.live.effects_,tick);
        auto const& effort=display.live.effort_;
        tired_.observe(effort.exhausted && effort.rolled,static_cast<std::uint64_t>(tick),record_,recordSeconds_);
        entry.pace(tired_.pace());
        auto until=tired_.until();
        bool turned=until!=toldTired_;
        toldTired_=until;
        // Maps never given, or still waiting to be sent, go out whole.
        if (turned && effectsGiven_ && icons==icons_ && !stream.updates.contains(1,44)) {
            Writer out;
            PlayerTired::change(out,until,++effectSeq_);
            stream.updates.set(1,44,std::move(out.bytes));
        } else if (icons!=icons_ || turned || !effectsGiven_) {
            effectsGiven_=true;
            using namespace std::chrono;
            auto ns=duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
            Writer out;
            out.number(44); out.number(4236); out.byte(2); out.byte(3);
            ++effectSeq_;
            for (bool light:{false,true}) {
                out.byte(0); out.byte(1); out.number(effectSeq_);
                out.number(static_cast<unsigned>(std::ranges::count_if(icons,[&](auto const& p){
                    return p.second.light==light;
                })+(light && until)));
                if (light && until) { out.fixed(PlayerTired::effect,2); out.fixed(*until,8); }
                for (auto const& [key,state]:icons) if (state.light==light) {
                    auto expiry=state.end-tick>PlayerEffects::endless/2 ? 0 : ns+(state.end-tick)*1'000'000'000LL/hz;
                    out.fixed(key,2); out.fixed(expiry-expiry%100,8);
                    if (!light) {
                        // The normal map carries binary16 potency followed by
                        // independent stack and application counters.
                        int exponent{};
                        auto fraction=std::frexp(double(std::clamp(state.stacks,1u,65504u)),&exponent);
                        out.fixed(static_cast<unsigned>((exponent+13)*1024+std::nearbyint(fraction*2048)),2);
                        out.byte(std::min(state.stacks,255u));
                        out.byte(std::min(std::max(state.stacks,state.applications),255u));
                    }
                }
            }
            icons_=std::move(icons);
            stream.updates.set(1,44,std::move(out.bytes));
            std::cerr<<"Native effect tray count="<<icons_.size()<<" tick="<<tick<<'\n';
        }
        auto fx=effects.takeFx();
        auto& abilities=display.live.statusFx_;
        fx.insert(fx.end(),abilities.begin(),abilities.end());
        abilities.clear();
        for (auto effect:fx) {
            Writer out;
            auto entity=entry.entity();
            out.fixed(1,2); out.number(608);
            out.fixed((entity^0x3caac36806e02db2ULL)+0x5630dc381f27432cULL,8);
            out.fixed(entity,8); out.fixed(effect,4); out.byte(1);
            events_.push_back(static_cast<std::uint8_t>(out.bytes.size()));
            events_.insert(events_.end(),out.bytes.begin(),out.bytes.end());
        }
    }
    void cooldowns(ClientCombat const& live,Vitals const& vitals,Id tick,ShedStream& stream,
                   NativeConsumables const& rules,Character const& character) {
        using namespace std::chrono;
        struct Change { std::uint32_t key; Id end,start; };
        std::array<std::vector<Change>,3> changes;
        auto now=duration_cast<microseconds>(system_clock::now().time_since_epoch()).count()-946684800000000LL;
        auto time=[&](Id t) {return now+std::llround((t-tick)*(1e6/hz));};
        for (auto const& [name,timer]:live.timers_) {
            auto it=vitals.cooldowns.find(name);
            if (it==vitals.cooldowns.end() || it->second<=tick || timer.index<0 || timer.index>=3) continue;
            Timer value{timer.start,it->second,timer.index};
            auto found=told_.find(name);
            if (found!=told_.end() && found->second==value) continue;
            told_[name]=value;
            changes[timer.index].push_back({tradeKey(name),time(value.end),time(value.start)});
        }
        std::erase_if(told_,[&](auto const& pair) {
            auto const& t=pair.second;
            if (t.end<=tick) return true;
            if (vitals.cooldowns.contains(pair.first)) return false;
            if (t.end-tick>=hz) changes[t.slot].push_back({tradeKey(pair.first),now,time(t.start)});
            return true;
        });
        unsigned mask=0;
        for (int i=0;i<3;++i) if (!changes[i].empty()) mask|=1u<<i;
        auto items=effects.cooldowns(rules,character,tick);
        if (items!=itemTimers_) mask|=8;
        if (!mask) return;
        Writer out;
        out.fragment(45,2932,mask);
        for (auto const& group:changes) if (!group.empty()) {
            out.number(static_cast<unsigned>(group.size()));
            for (std::size_t i=0;i<group.size();++i) {
                if (i%8==0) out.byte((1u<<std::min<std::size_t>(8,group.size()-i))-1);
                auto const& row=group[i];
                out.fixed(row.key,4); out.byte(1); out.number(++timerSeq_);
                out.fixed(row.end,8); out.fixed(row.start,8);
            }
        }
        // Same fragment as the weapon timers, so publish both in a single write.
        if (mask&8) {
            out.byte(0); out.byte(1); out.number(++timerSeq_);
            out.number(static_cast<unsigned>(items.size()));
            for (auto const& [key,timer]:items) {
                out.fixed(key,4); out.fixed(time(timer.end),8);
                out.fixed(timer.group,4); out.fixed(timer.source,4);
            }
            itemTimers_=std::move(items);
        }
        stream.updates.set(1,45,std::move(out.bytes));
    }
    std::uint64_t lastTick_=std::numeric_limits<std::uint64_t>::max(),staminaTick_{};
    std::array<double,4> stamina_{};
    double mana_{-1};
    bool blocking_{},dirty_{true};
    void showEffort(ClientCombat& live,std::uint64_t now,ShedStream& stream) {
        auto& s=live.effort_;
        s.advance(now);
        std::array<double,4> values{s.cur,s.maximum,double(s.winded)/hz,double(s.regen)/hz};
        if (values!=stamina_ || now>=staminaTick_+hz) {
            Writer out;
            out.fragment(42,4297,15);
            for (auto value:values) out.real(value);
            stream.updates.set(1,42,std::move(out.bytes));
            staminaTick_=now;
            stamina_=values;
        }
        if (blocking_!=s.blocking) {
            Writer out;
            out.fragment(14,1528,3); out.byte(s.blocking); out.fixed(s.blocking ? 52 : 55,4);
            stream.updates.set(1,14,std::move(out.bytes));
            blocking_=s.blocking;
        }
    }
    void guard(sqlite3* db,Gateway& engine,Presentation& display,WorldEntry& entry,NativeInput const& frame) {
        bool up=display.live.effort_.blocking;
        bool turn=false;
        if (up) {
            released_=frame.held(126)&&frame.held(135)&&frame.held(307)&&frame.held(466)&&frame.held(490)
                ? 0 : released_+1;
            if (released_>=5 || (frame.held(183)&&frame.held(202)&&frame.held(562))) {
                order(db,engine,display,"block",R"({"on":false,"yaw":null})");
                dirty_=true;
                return;
            }
            turn=engine.world.tick()>=guardTick_+9 &&
                std::abs(std::remainder(yaw_-guardYaw_,2*std::numbers::pi))>std::numbers::pi/6;
        }
        if ((!up && frame.pressed(286)) || turn) {
            guardTick_=engine.world.tick();
            guardYaw_=yaw_;
            released_=0;
            if (order(db,engine,display,"block","{\"on\":true,\"yaw\":"+std::to_string(yaw_)+"}")) entry.draw();
            dirty_=true;
        }
    }
public:
    Id debugMark(NativeActors const& actors,std::uint64_t tick) const {
        return tick<=markUntil_ ? actors.marked(mark_) : Id{};
    }
    // Read only, for what the other players see.
    [[nodiscard]] static bool blocks(Presentation const& display) { return display.live.effort_.blocking; }
    // For the movement, read only: the dodge a press would start now.
    [[nodiscard]] static PlayerDodge dodgeOffer(Gateway const& engine,Presentation const& display,std::string_view weapon) {
        using Kind=PlayerDodge::Kind;
        auto const& effort=display.live.effort_;
        double burden=effort.burden(engine.state.profiles.at(engine.id));
        bool heavy=burden>=effort.slow,normal=burden>=effort.normal;
        return {!effort.spent() && burden<100,effort.cur<(heavy ? effort.heavy : normal ? effort.medium : effort.light),
                heavy ? Kind::heavy : normal ? (weapon=="greataxe" ? Kind::normalGreataxe : Kind::normal)
                      : weapon=="greatsword" ? Kind::lightGreatsword : Kind::light};
    }
    void turned(std::optional<double> facing) { facing_=facing; }
    int debugSwing() const { return !swing_ ? 0 : swing_->kind!="light" ? 1 : swing_->longArm ? 3 : 2; }
    void publishWindow(PlayerActionRuntime& action) const {
        if (swing_) swing_->timeline.publish(action);
    }
    std::function<void()> authorize;
    NativeEffects effects;
    // Queue the shared timer fragment only when the player record is about
    // to drain. Earlier event sends could otherwise replace pending deltas.
    void publishTimers(Gateway& engine,Presentation& display,ShedStream& stream,NativeConsumables const& rules) {
        cooldowns(display.live,engine.state.battle.players.at(engine.id),static_cast<Id>(engine.world.tick()),
                  stream,rules,engine.state.profiles.at(engine.id));
    }
    void advanceEffects(NativeConsumables const& rules,sqlite3* db,Gateway& engine,Presentation& display,
                        WorldEntry& entry,ClientInventory& inventory) {
        auto& c=engine.state.profiles.at(engine.id);
        auto& v=engine.state.battle.players.at(engine.id);
        int before=engine.combat.maximum(engine.id);
        auto tick=static_cast<Id>(engine.world.tick());
        display.live.effects_.checkGear(c,hand(display),tick);
        // Nobody with full health and mana was shown as resting in the recording.
        display.live.effects_.rest(v.health>0 && (v.health<before || v.mana<100) &&
                                   restsAt(engine.clock->camps,engine.world.body(engine.id).feet),tick);
        if (display.live.gearEffects_) {
            auto& live=display.live;
            live.sets_.sync(c,live.effects_,tick,live.effort_.exhausted);
            if (v.health>0) live.sets_.advance(live.effects_,tick,v.health,before);
        }
        display.live.harms_=rules.harms;
        auto change=effects.step(rules,display.live.effects_,c,v,tick,display.live.damageSerial_,before,authorize,
            [&](Id source,double amount,std::string const& element,double factor,std::string const& effect) {
                engine.combat.periodicDamage(engine.id,source,amount,element,factor,effect);
            });
        if (change.restoration>0 && v.health>0) {
            auto const& combat=engine.combat;
            auto base=combat.damage().baseHealth(combat.level(engine.id),combat.levels().effective(c)[0]);
            auto previous=v.health;
            v.health=std::min(double(before),previous+change.restoration*base);
            std::cerr<<"Native Restoration healed="<<v.health-previous<<" tick="<<tick<<'\n';
        }
        auto& live=display.live;
        live.families_=rules.families;
        entry.temporaryCarry(static_cast<std::uint32_t>(live.effects_.statuses.total(NativeConsumables::carry,tick)));
        auto& effort=live.effort_;
        // Settle elapsed regeneration at the previous rate, then install
        // the new rate from the unmodified base. Serum pulses are independent.
        effort.advance(engine.world.tick());
        if (!live.baseStaminaRate_) live.baseStaminaRate_=effort.rate;
        auto bonus=live.effects_.statuses.total(NativeConsumables::staminaRate,tick)
                  +live.sets_.regen(live.effects_,tick);
        effort.rate=*live.baseStaminaRate_*(1.+bonus);
        if (change.stamina>0) {
            effort.cur=std::min(effort.maximum,effort.cur+change.stamina);
            if (effort.cur>=effort.maximum) effort.exhausted=false;
        }
        if (change.slot<0 && !change.stats) return;
        if (change.stats) {
            auto hp=v.health;
            engine.combat.resize(engine.id,before);
            v.health=std::min(hp,double(engine.combat.maximum(engine.id)));
        }
        if (change.slot>=0) entry.wornChanged(change.slot,!c.inventory.worn.contains(change.slot));
        if (change.consumed && engine.quests && !c.quests.active.empty()) {
            auto old=c.inventory;
            engine.quests->journal().event(c,QuestEvent::ItemUsed,change.consumed);
            for (auto const& [slot,item]:old.bag)
                if (!c.inventory.bag.contains(slot)) entry.bagChanged(slot);
            for (auto const& [slot,item]:c.inventory.bag)
                if (!old.bag.contains(slot) || old.bag.at(slot)!=item) entry.bagChanged(slot);
        }
        inventory.refresh(db,engine,display);
        std::cerr<<"Native effects slot="<<change.slot<<" max-health="<<engine.combat.maximum(engine.id)
                 <<" stats-changed="<<change.stats<<" tick="<<engine.world.tick()<<'\n';
    }
    void input(sqlite3* db,Gateway& engine,Presentation& display,WorldEntry& entry,
               NativeInput const& frame,NativeActors const& actors) {
        if (!entry.controlAcknowledged() || !std::isfinite(frame.yaw) || !std::isfinite(frame.pitch) ||
            engine.state.battle.players.at(engine.id).health<=0) return;
        yaw_=frame.yaw;
        pitch_=frame.pitch;
        // The client does not name its first strike, only the ones after it.
        bool acts=frame.flags&1;
        doing_=!acts ? 0 : frame.state ? frame.state : doing_;
        striking_=acts && (doing_==0 || doing_==8 || doing_==10);
        moving_=frame.player().moving();
        record_=frame.seq;
        recordSeconds_=frame.seconds;
        syncWeapon(engine,display,entry);
        if (!toolActive_ && frame.marked && armedSlot_>=0) {
            mark_=frame.target;
            markUntil_=engine.world.tick()+3;
        }
        bool dodge=frame.held(24)&&frame.held(322)&&frame.held(541)&&frame.held(547);
        bool pressed=dodge && !dodging_ && !(frame.flags&1);
        bool pulse=frame.state==7 && !dodgePulse_;
        dodging_=dodge;
        dodgePulse_=frame.state==7;
        if (toolActive_) {
            attacking_=frame.held(168) && frame.held(555);
            if (display.live.effort_.blocking) {
                order(db,engine,display,"block",R"({"on":false,"yaw":null})");
                dirty_=true;
            }
            return;
        }
        if (dodgeInput(db,engine,display,pressed,pulse)) return;
        guard(db,engine,display,entry,frame);
        try {
            attack(engine,display,entry,frame);
            constexpr unsigned keys[]{402,115,139};
            for (int i=0;i<3;++i) if (frame.pressed(keys[i])) {
                dirty_=true;
                cast(db,engine,display,entry,actors,i,frame.seq);
            }
        } catch (std::invalid_argument const&) {
            // A tool or a weapon not in this world's rules cannot attack.
            press_.reset();
            std::cerr<<"Native combat input unavailable for this loadout\n";
        }
    }
    // No outbound packet is required to land a queued contact. New input
    // arriving on a previously simulated tick may also be due immediately.
    // Both resolve and dodgeInput consume their order before applying it.
    void step(sqlite3* db,Gateway& engine,Presentation& display,WorldEntry& entry,NativeActors const& actors) {
        if (!entry.controlAcknowledged()) return;
        syncWeapon(engine,display,entry);
        if (display.live.nativeNotices_.lock()!=notices_) display.live.nativeNotices_=notices_;
        if (entry.holdingTool() || engine.state.battle.players.at(engine.id).health<=0) {
            queuedDodge_=false;
            press_.reset();
            swing_.reset();
            chain_={};
            return;
        }
        if (queuedDodge_) dodgeInput(db,engine,display,false,false);
        resolve(db,engine,display,actors);
    }
    void tick(sqlite3* db,Gateway& engine,Presentation& display,WorldEntry& entry,
              ShedStream& stream,NativeActors& actors,NativeConsumables const& rules) {
        if (!entry.controlAcknowledged()) return;
        auto now=engine.world.tick();
        if (now==lastTick_ && !dirty_ && notices_->empty()) return;
        lastTick_=now;
        step(db,engine,display,entry,actors);
        dirty_=false;
        feedback(engine,entry,actors,stream);
        showEffort(display.live,now,stream);
        auto const& vitals=engine.state.battle.players.at(engine.id);
        tray(rules,display,static_cast<Id>(now),entry,stream);
        if (vitals.mana!=mana_) {
            mana_=vitals.mana;
            entry.mana(mana_);
            Writer out;
            out.fragment(47,1652,1);
            out.real(mana_);
            stream.updates.set(1,47,std::move(out.bytes));
        }
    }
    void impactSubmitted() { impactInFlight_=true; }
    void acknowledgeImpact(std::uint64_t tick) {
        if (!impactInFlight_) return;
        impactInFlight_=false;
        // Start the display interval when the exclusive state has reached
        // the peer, even if a preceding damage event occupied the sender.
        settle_=tick+duration_;
        std::cerr<<"Native impact "<<(reactions_ ? "reaction" : "reset")<<" acknowledged tick="<<tick<<'\n';
    }
    void relocated() {
        swing_.reset();
        press_.reset();
        chain_={};
        mark_={};
        markUntil_=0;
        attacking_=queuedDodge_=false;
        notices_->clear();
        events_.clear();
    }
    [[nodiscard]] Bytes events() { return std::exchange(events_,{}); }
};
} // namespace everward
#endif
