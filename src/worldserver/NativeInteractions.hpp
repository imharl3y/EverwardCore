#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/HelpUp.hpp"
#include "game/NativePerks.hpp"
#include "game/NativeActors.hpp"
#include "game/NativeTransport.hpp"
#include "game/ShedStream.hpp"
#include "game/Trades.hpp"
#include "game/WorldEntry.hpp"
#include "worldserver/ClientInventory.hpp"
#include "worldserver/HarvestVisibility.hpp"
#include "worldserver/QuestCommands.hpp"
#include "worldserver/NativeCraft.hpp"
#include "worldserver/NativeSpeaker.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/TerritoryManager.hpp"
#include "worldserver/WorldHost.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <openssl/rand.h>

namespace everward {
// An interaction belongs to one authenticated player connection. The live
// simulation, not the client-provided name or duration, decides the outcome.
class NativeInteractions {
    using Bytes=WorldUpdates::Bytes;
    using Span=std::span<std::uint8_t const>;
    using Id=CombatId;
    static constexpr Id wild=Id{1}<<40,placed=wild+(Id{1}<<39),carcass=Id{1}<<41;
    static constexpr std::uint64_t interactor=0x6c5718dbfe6df612ULL,none=0xffffffff;
    static constexpr unsigned gather=14,shed=26;
    static constexpr unsigned checkIn=70,checkedIn=18;
    NativeCraft crafting_;
    struct Wire {
        Bytes data;
        void fixed(std::uint64_t value,unsigned width=1) {
            while (width) data.push_back(static_cast<std::uint8_t>(value>>(8*--width)));
        }
        void real(double value) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(value)),4); }
        void raw(Span bytes) { data.insert(data.end(),bytes.begin(),bytes.end()); }
        void zeros(unsigned n) { data.insert(data.end(),n,0); }
        void number(std::size_t n) {
            unsigned extra=0;
            while (n>=(1ULL<<(7*(extra+1)))) ++extra;
            auto bits=7-extra;
            fixed((0xffu<<(8-extra))|(n&((1u<<bits)-1)));
            for (n>>=bits;extra;--extra,n>>=8) fixed(n);
        }
        void fragment(unsigned slot,unsigned type,unsigned group,unsigned mask) {
            number(slot); number(type); fixed(group); fixed(mask);
        }
    };
    struct Job {
        NativeInteraction request;
        Id node{};
        int tool{};
        GatherPlan plan;
        Inventory before;
        Vec3 position;
        unsigned stage{};
        bool cancelled{};
    };
    struct Node {
        std::uint16_t interest{};
        Vec3 position;
        bool ready{};
    };
    std::optional<Job> job_;
    std::optional<Id> refusalEnd_;
    std::optional<NativeInteraction> open_;
    std::map<std::string,std::uint16_t> towns_;
    bool reportedLocalTown_{};
    std::set<int> listed_;
    std::map<Id,Node> nodes_;
    HarvestVisibility harvested_;
    std::set<std::uint16_t> used_;
    std::string physical_;
    enum class ShedStage { closed, committed, validated, layoutAcknowledged };
    // The last held input can disappear before the accept request arrives.
    // Keep only a cancellation token. It never authorizes a quest action.
    std::optional<ClientQuests::Commit> pendingNpc_;
    // Checking in: the talk, the bar, the full bar. The Gateway keeps the inn.
    struct Inn { NativeInteraction talk; bool begun{}; };
    std::optional<Inn> inn_;
    HelpUp help_;
    NativeInteraction helps_;
    std::optional<Id> helpEnds_;
    ShedStage shedStage_{ShedStage::closed};
    Id scanAt_{};
    WorldUpdates changes_;
    Wire replies_;
    std::uint32_t sync_{},progress_{};

    static std::string hex(Span bytes) {
        constexpr char alphabet[]="0123456789abcdef";
        std::string text;
        for (auto b:bytes) { text+=alphabet[b>>4]; text+=alphabet[b&15]; }
        return text;
    }
    static std::uint64_t big(Span bytes) {
        std::uint64_t n{};
        for (auto b:bytes) n=(n<<8)|b;
        return n;
    }
    static std::uint64_t gde(NativeInteraction const& a) { return big(Span(a.key).subspan(16,8)); }
    std::uint16_t allocate(ShedStream const& stream) {
        for (unsigned n=32768;n<=65535;++n) {
            auto id=static_cast<std::uint16_t>(n);
            if (!stream.retiring(id) && used_.insert(id).second) return id;
        }
        throw std::runtime_error("No available interaction interests");
    }
    void retire(ShedStream& stream,std::uint16_t id) {
        changes_.erase(id);
        stream.remove(id);
        used_.erase(id);
    }
    void send(std::uint64_t entity,unsigned kind,Span args={}) {
        Wire body;
        body.fixed(1,2); body.number(kind);
        body.fixed(entity+interactor,8); body.fixed(entity,8); body.raw(args);
        replies_.number(body.data.size()); replies_.raw(body.data);
    }
    void validate(std::uint64_t entity,NativeInteraction const& request,bool ok,
                  std::string const& label={},std::uint32_t tag=0) {
        Wire args;
        args.raw(request.key); args.fixed(request.kind); args.fixed(ok ? 1 : 2);
        args.number(label.size());
        args.data.insert(args.data.end(),label.begin(),label.end());
        args.fixed(tag,4);
        auto start=args.data.size();
        args.zeros(16);
        if (!ok) send(entity,3743,args.data);
        if (RAND_bytes(args.data.data()+start,16)!=1) throw std::runtime_error("Interaction ID unavailable");
        send(entity,3743,args.data);
    }
    void committed(std::uint64_t target) {
        Wire part;
        part.fragment(26,3752,1,1); part.fixed(target,8);
        changes_.set(1,26,std::move(part.data));
    }
    static bool settlement(std::string_view name) {
        constexpr std::string_view suffix="_settlement_01";
        return name.size()>=suffix.size() && std::ranges::equal(name.substr(name.size()-suffix.size()),suffix,
            [](char a,char b){return (a>='A' && a<='Z' ? a+32 : a)==b;});
    }
    std::optional<std::uint16_t> town(ShedStream& stream,std::string const& key) {
        if (auto it=towns_.find(key);it!=towns_.end()) return it->second;
        auto id=TerritoryManager::publishTown(changes_,key,[&]{return allocate(stream);});
        if (id) {
            towns_.emplace(key,*id);
            std::cerr<<"Native shed root interest="<<*id<<" ref="<<key.substr(0,16)<<'\n';
        } else if (!reportedLocalTown_) {
            reportedLocalTown_=true;
            std::cerr<<"Native shed root withheld ref="<<key.substr(0,16)<<'\n';
        }
        return id;
    }
    void close() {
        if (auto it=towns_.find(physical_);it!=towns_.end())
            TerritoryManager::bound(changes_,it->second,7,false);
        committed(none);
        open_.reset();
        shedStage_=ShedStage::closed;
        physical_.clear();
    }
    static Id resource(Gateway& e,ClientWorld const& client,NativeActors const& actors,NativeInteraction const& a) {
        auto ref=Span(a.key).first(16);
        if (auto actor=actors.marked(a.key);actor>=spawnBase) return carcass+actor-spawnBase;
        auto p=e.world.body(e.id).feet;
        auto value=gde(a);
        bool matching=std::byteswap(big(ref.first(8)))==value;
        bool distribution=value>=8192 && value<(1ULL<<32) && (value&7)==1;
        if (distribution && big(ref.last(8))) return matching ? wild+static_cast<Id>(value) : 0;
        auto capital=hex(ref.first(8));
        std::pair<double,Id> nearest{6.01,0};
        std::pair<double,Id> depleted{6.01,0};
        for (auto const& node:e.trades.gathering().nearby(p,6.0)) {
            // Match a known placed reference before considering a
            // distribution identifier or the legacy proximity fallback.
            if (node.id>=placed && node.id<carcass && client.placement(node.id)==capital)
                return !big(ref.last(8)) && matching && tradeKey(node.name)==a.crc ? node.id : 0;
            if (tradeKey(node.name)!=a.crc) continue;
            if (node.id<wild) {
                auto& match=e.state.battle.work.depleted.contains(node.id) ? depleted : nearest;
                match=std::min(match,std::pair{std::hypot(p.x-node.position.x,p.y-node.position.y),node.id});
            }
        }
        if (distribution) return matching ? wild+static_cast<Id>(value) : 0;
        // A depleted match is passed only to the authoritative rules
        // for refusal. Never grant an item directly from this lookup.
        return nearest.second ? nearest.second : depleted.second;
    }
    void state(Node& node,bool ready) {
        auto id=node.interest;
        node.ready=ready;
        Wire enabled,phase;
        enabled.fragment(4,2930,1,1); enabled.fixed(ready);
        phase.fragment(3,12,1,1); phase.fixed(ready ? 4 : 8);
        changes_.set(id,4,std::move(enabled.data));
        changes_.set(id,3,std::move(phase.data));
    }
    void scanTowns(Storage const& storage,Vec3 p,ShedStream& stream) {
        std::set<std::string> keep;
        for (auto const& place:storage.nearby(p,120)) {
            if (!towns_.contains(place.key) && std::hypot(p.x-place.position.x,p.y-place.position.y)>100) continue;
            if (!settlement(place.name) && !towns_.contains(place.key)) continue;
            keep.insert(place.key);
            town(stream,place.key);
        }
        std::erase_if(towns_,[&](auto const& row){
            if (keep.contains(row.first) || row.first==physical_) return false;
            retire(stream,row.second);
            return true;
        });
    }
    void deplete(ShedStream& stream,Id id,Vec3 position,Span ref) {
        auto [it,inserted]=nodes_.try_emplace(id);
        auto& node=it->second;
        if (inserted) {
            node.interest=allocate(stream);
            node.position=position;
            Wire identity;
            identity.fragment(0,10,1,2);
            identity.raw(ref);
            changes_.set(node.interest,0,std::move(identity.data));
        }
        if (inserted || node.ready) state(node,false);
    }
    void scan(Gateway& e,ShedStream& stream,ClientWorld const& client) {
        auto p=e.world.body(e.id).feet;
        scanTowns(e.trades.storage(),p,stream);
        crafting_.scan(e,changes_,[&]{return allocate(stream);},[&](auto id){retire(stream,id);});
        harvested_.scan(e.state.battle.work,p,
            [&](Id id){return client.placement(id);},
            [&](Id id)->std::optional<Vec3>{
                try { return e.trades.gathering().get(id).position; }
                catch (std::logic_error const&) { return {}; }
            },
            [&](Id id,HarvestVisibility::Site const& site){deplete(stream,id,site.position,site.ref);});
        for (auto& [id,node]:nodes_)
            if (!node.ready && !e.state.battle.work.depleted.contains(id)) state(node,true);
        std::erase_if(nodes_,[&](auto const& row){
            auto const& node=row.second;
            if (std::hypot(p.x-node.position.x,p.y-node.position.y)<=120) return false;
            retire(stream,node.interest);
            return true;
        });
    }
    // The fallen player an interaction names, 0 for nobody within reach.
    static Id fallen(Gateway const& e,NativeInteraction const& a) {
        for (auto const& [id,other]:e.clock->shown)
            if (id!=e.id && std::ranges::equal(other.look.body,Span(a.key).first<16>()) && helpable(e,id)) return id;
        return 0;
    }
    static bool helpable(Gateway const& e,Id id) {
        auto it=e.clock->shown.find(id);
        auto player=e.state.battle.players.find(id);
        if (it==e.clock->shown.end() || player==e.state.battle.players.end() || player->second.health>0 ||
            !player->second.respawn || it->second.look.fate!=PlayerLook::Fate::down ||
            e.state.battle.players.at(e.id).health<=0) return false;
        auto const &a=e.world.body(e.id).feet,&b=e.world.body(id).feet;
        return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z)<=HelpUp::reach;
    }
    void endHelp(std::uint64_t entity) {
        helpEnds_.reset();
        committed(none);
        send(entity,3746);
    }
    // How long the key must be held for this player, and Grit meanwhile.
    void beginHelp(Gateway& e,Presentation& d,Id id) {
        double needs=HelpUp::holds;
        if (d.live.knowsPerks()) {
            auto own=NativePerks::quickRevive(e.state.profiles.at(e.id));
            // INFERRED: two wearers save one after the other, not in a sum.
            needs*=(1-own)*(1-NativePerks::quickRevive(e.state.profiles.at(id)));
            if (own>0) d.live.steady(static_cast<Id>(e.world.tick()),true);
        }
        help_.begin(id,e.world.tick(),needs);
    }
    void help(Gateway& e,Presentation& d,std::uint64_t entity) {
        auto time=static_cast<Id>(e.world.tick());
        if (helpEnds_ && time>=*helpEnds_ && !changes_.contains(1)) endHelp(entity);
        auto id=help_.target();
        auto held=help_.held(e.world.tick());
        auto how=help_.step(id && helpable(e,id),e.world.tick());
        if (how==HelpUp::Step::done) {
            e.combat.helpUp(id,HelpUp::share);
            e.clock->helped[id]=e.id;
            // The client ends its bar on this, so not before.
            committed(gde(helps_));
            helpEnds_=time+(World::ticksPerSecond*15+99)/100; // 150 ms, as after a refusal
        } else if (how==HelpUp::Step::dropped) endHelp(entity);
        else return;
        d.live.steady(time,false);
        std::cerr<<"Native help up "<<(how==HelpUp::Step::done ? "done" : "dropped")<<" player="<<id
                 <<" held="<<held<<" tick="<<time<<'\n';
    }
    void beginGather(NativeInteraction const& a) {
        committed(gde(a));
        Wire part;
        part.fragment(36,81,2,0xc0);
        part.fixed(1); part.fixed(3); part.fixed(none,8); part.fixed(++sync_,4);
        changes_.set(1,36,std::move(part.data));
    }
    void endGather(std::uint64_t target) {
        Wire part;
        part.fragment(36,81,2,0xdf);
        part.fixed(3); part.zeros(9); part.fixed(progress_+=2,4); part.fixed(0);
        part.fixed(3); part.fixed(target,8); part.fixed(++sync_,4);
        changes_.set(1,36,std::move(part.data));
    }
    void progress(sqlite3* db,Gateway& e,Presentation& d,ClientInventory& inventory,WorldEntry& entry,ShedStream& stream) {
        auto& job=*job_;
        if (job.stage==0) {
            beginGather(job.request);
            ++job.stage;
        } else if (job.stage==1) {
            Wire part;
            part.fragment(36,81,2,0x1f);
            part.fixed(1); part.real(job.plan.seconds); part.real(job.plan.efficiency);
            part.fixed(1); part.fixed(progress_+=2,4);
            changes_.set(1,36,std::move(part.data));
            ++job.stage;
        } else {
            if (e.state.battle.work.jobs.contains(e.id)) return;
            auto result=e.trades.lastGather(e.id);
            bool done=result!=nullptr;
            endGather(done ? gde(job.request) : none);
            if (done || !job.cancelled) send(entry.entity(),3746);
            if (done) {
                refresh(db,e,d,inventory,entry,job.before);
                if (job.tool) entry.wornChanged(job.tool);
                if (job.node<carcass) {
                    auto ref=Span(job.request.key).first<16>();
                    harvested_.remember(job.node,result->regrowTick,job.position,ref);
                    deplete(stream,job.node,job.position,ref);
                }
            }
            if (done)
                std::cerr<<"Native gathering complete node="<<job.node<<" rewards="<<result->items.size()
                         <<" xp="<<result->xp<<" ready_tick="<<result->regrowTick<<'\n';
            else std::cerr<<"Native gathering cancelled node="<<job.node
                          <<" source="<<(job.cancelled ? "client" : "simulation")<<'\n';
            entry.holdTool(-1);
            job_.reset();
        }
    }

public:
    void storageChanged() { crafting_.storageChanged(); }
    // Called once after entry is acknowledged. The client requests listings
    // during loading, before the first movement input. Publish the nearby
    // shed references with the claims on the same exclusive delivery run.
    // Keep their interests for the normal scan. Nothing here opens a shed.
    NativeTransport::Packet initialTowns(Storage const& storage,Vec3 feet,ShedStream& stream,
                                         std::string const& worldUuid) {
        auto count=TerritoryManager::publish(storage,changes_,worldUuid);
        scanTowns(storage,feet,stream);
        if (changes_.empty()) return {};
        std::cerr<<"Native territory directory claims="<<count<<" interest=2 nearby-sheds="<<towns_.size()
                 <<" world-entity="<<TerritoryManager::hasWorldEntity(storage)
                 <<'\n';
        return {1,stream.publish(changes_),true};
    }

    static void refresh(sqlite3* db,Gateway& e,Presentation& d,ClientInventory& inventory,WorldEntry& entry,
                        Inventory const& before) {
        auto const& after=e.state.profiles.at(e.id).inventory;
        for (auto const& [slot,item]:before.bag)
            if (!after.bag.contains(slot)) entry.bagChanged(slot);
        for (auto const& [slot,item]:after.bag)
            if (!before.bag.contains(slot) || before.bag.at(slot)!=item) entry.bagChanged(slot);
        inventory.refresh(db,e,d);
    }

    // Closing local dialogue must also clear the replicated interaction.
    // Release before processing a replacement, never over a newer station or shed.
    void held(Presentation& d,std::optional<ClientQuests::Commit> const& key) {
        if (key && pendingNpc_!=key) pendingNpc_.reset();
        if (d.journal.held(key)) committed(none);
    }
    void releaseNpc(Presentation& d,std::uint64_t entity) {
        pendingNpc_.reset();
        d.journal.held({});
        committed(none);
        send(entity,3746);
        std::cerr<<"Native NPC interaction release queued\n";
    }
    void endConversation(Presentation& d,std::uint64_t entity) {
        if (pendingNpc_) releaseNpc(d,entity);
    }
    void commit(sqlite3* db,Gateway& e,Presentation& d,WorldEntry& entry,ShedStream& stream,
                NativeActors const& actors,NativeInteraction const& a) {
        if (replies_.data.size()>4096) return;
        held(d,a.key);
        pendingNpc_.reset();
        auto& client=d.clientWorld;
        auto entity=entry.entity();
        if (a.kind==20) {
            auto station=crafting_.open(e,a,!open_ && !job_ && !d.craft.busy());
            validate(entity,a,station!=nullptr,station ? station->label : std::string{},
                     station && !station->tag.empty() ? tradeKey(station->tag) : 0);
            if (station) {
                committed(gde(a));
                if (e.quests && !station->tag.empty())
                    e.quests->journal().event(e.state.profiles.at(e.id),QuestEvent::Interaction,tradeKey(station->tag));
            }
        } else if (a.kind==63) {
            bool free=!job_ && !open_ && !d.craft.busy();
            bool keeper=free && innkeeper(a,e.world.body(e.id).feet);
            bool ok=free && (d.journal.npc(db,e,a) || keeper);
            inn_.reset();
            if (ok && keeper) inn_=Inn{a};
            if (!ok) std::cerr<<"Native NPC interaction refused active-job="<<bool(job_)
                              <<" shed="<<bool(open_)<<" craft="<<d.craft.busy()<<'\n';
            validate(entity,a,ok,a.label);
            if (ok) {
                pendingNpc_=a.key;
                committed(gde(a));
            } else if (releaseRefusedNpc(a,entry.heldInteraction(),job_.has_value(),open_.has_value(),
                                         d.craft.busy() || crafting_.ownsInteraction(entry))) {
                // A failed match never creates pendingNpc_. Release even
                // when the conversation could not be started at all.
                releaseNpc(d,entity);
            } else {
                std::cerr<<"Native NPC release skipped for another interaction\n";
            }
            e.metrics.note("dialogue",ok);
        } else if (a.kind==checkIn) {
            // The client asks once more after a check-in. The original said
            // nothing to that, and neither do we.
            if (!inn_ || inn_->talk.key!=a.key) return;
            inn_->begun=true;
            validate(entity,a,true,a.label);
            committed(gde(a));
        } else if (a.kind==HelpUp::kind) {
            auto id=!job_ && !open_ && !d.craft.busy() && !helpEnds_ ? fallen(e,a) : 0;
            std::cerr<<"Native help up "<<(id ? "begun" : "refused")<<" player="<<id<<" held="<<help_.held(e.world.tick())
                     <<" numbers="<<a.numbers[0]<<','<<a.numbers[1]<<" tick="<<e.world.tick()<<'\n';
            validate(entity,a,id!=0,a.label);
            if (id) { beginHelp(e,d,id); helps_=a; }
            else if (!job_ && !open_ && !d.craft.busy() && !helpEnds_) endHelp(entity);
        } else if (a.kind==shed) {
            auto key=hex(Span(a.key).first(16));
            bool ok=!job_ && !d.craft.busy() && client.act(e,"storage-open","object",0,db,
                         "{\"settlement\":\""+key+"\"}").has_value();
            e.metrics.note("storage-open",ok);
            auto const& places=e.trades.storage().destinations();
            auto place=places.find(key);
            std::cerr<<"Native storage open "<<(ok ? "accepted" : "refused")
                     <<" territory="<<(place==places.end() ? 0 : place->second.territory)
                     <<" slots="<<(ok ? ShedReplication::slots(e.state.profiles.at(e.id),client.shedSelection()) : 0)
                     <<'\n';
            if (!ok) { validate(entity,a,false); return; }
            if (open_) close();
            physical_=key;
            open_=a;
            shedStage_=ShedStage::committed;
            stream.invalidate();
            if (auto id=town(stream,key)) TerritoryManager::bound(changes_,*id,7,true);
            committed(gde(a));
        } else if (a.kind==gather) {
            bool ok=false;
            Id id{};
            std::string_view why="No matching resource";
            if (job_ || open_ || d.craft.busy()) why="Another interaction is active";
            else {
                try {
                    id=resource(e,client,actors,a);
                    if (id>0) {
                        auto const& c=e.state.profiles.at(e.id);
                        auto const& rules=e.trades.gathering();
                        // Ask the authoritative path first. It records
                        // only approved gameplay reasons for refusals.
                        ok=client.act(e,"gather","integer",id,db).has_value();
                        if (ok) {
                            auto site=rules.get(id);
                            job_=Job{a,id,site.slot,rules.plan(c,id),c.inventory,site.position};
                            if (site.slot) entry.holdTool(site.slot);
                        } else if (!client.refusal().empty()) why=client.refusal();
                    }
                } catch (std::logic_error const&) {
                    if (ok) {
                        e.trades.cancel(e.id);
                        job_.reset();
                        ok=false;
                    }
                    why="Resource unavailable";
                }
            }
            e.metrics.note("gather",ok);
            validate(entity,a,ok);
            if (ok) {
                refusalEnd_.reset();
                std::cerr<<"Native gathering accepted node="<<id<<" ticks="<<job_->plan.ticks<<'\n';
            } else {
                std::cerr<<"Native gathering refused node="<<id<<" reason="<<why<<'\n';
                // The original handler also brackets a rejected commit
                // with begin/end so the pending tool animation clears.
                // Never overwrite an active interaction or grant work.
                if (!job_ && !open_ && !d.craft.busy()) {
                    beginGather(a);
                    constexpr auto delay=(World::ticksPerSecond*15+99)/100; // 150 ms rounded up
                    refusalEnd_=static_cast<Id>(e.world.tick())+delay;
                }
            }
        }
    }

    void key(bool down,std::uint64_t tick) { help_.key(down,tick); }

    // The bar is full at an innkeeper this player is talking to.
    [[nodiscard]] bool checksIn(NativeInteraction const& a) const {
        return a.kind==checkedIn && inn_ && inn_->begun && inn_->talk.key==a.key;
    }
    void checkedInAt(std::uint64_t entity,NativeInteraction const& a,bool ok) {
        inn_.reset();
        validate(entity,a,ok,a.label);
    }

    // The caller has checked the full envelope, player identity and lease.
    bool request(sqlite3* db,Gateway& e,Presentation& d,WorldEntry const& entry,ShedStream& stream,Span bytes) {
        if (bytes.size()<44 || (bytes[26]&0xc0)!=0x80) return false;
        unsigned type=(bytes[26]&63)|(bytes[27]<<6);
        auto target=big(bytes.subspan(28,8)),entity=entry.entity();
        auto args=bytes.subspan(44);
        auto& client=d.clientWorld;
        if (crafting_.request(db,e,d,entry,bytes)) return true;
        bool rejected=false;
        if (d.journal.receive(db,e,type,args,entity,target,rejected)) {
            if (rejected) endConversation(d,entity);
            return true;
        }
        if (type==3970) {
            // RequestSetIsLookingThroughLoadout belongs to this connection's
            // PlayerComponent. It changes only a UI flag, never shed access.
            if (target!=entity+0xdf0ce8c98d27619dULL || args.size()!=1 || args[0]>1) return false;
            Wire part;
            part.fragment(9,3935,4,0x10); // group 2, lookingThroughLoadout only
            part.fixed(args[0]);
            // Browsing also arrives while loading. Unlike world actions,
            // this player-only update need not wait for movement release.
            stream.updates.set(1,9,std::move(part.data));
            std::cerr<<"Native loadout view queued="<<unsigned(args[0])<<" tick="<<e.world.tick()<<'\n';
            return true;
        }
        if (type==2617 && args.size()==4) {
            auto screen=big(args);
            if (screen && target==entity+0x588a5c029aec02acULL && e.quests &&
                e.state.battle.players.at(e.id).health>0 &&
                e.quests->journal().event(e.state.profiles.at(e.id),QuestEvent::ScreenOpened,
                                          static_cast<std::uint32_t>(screen)))
                std::cerr<<"Native objective screen advanced="<<screen<<" tick="<<e.world.tick()<<'\n';
            if (screen==tradeKey("container") || screen==tradeKey("inventory"))
                std::cerr<<"Native screen "<<(screen==tradeKey("container") ? "container" : "inventory")
                         <<" shed="<<bool(open_)<<" tick="<<e.world.tick()<<'\n';
            return true;
        }
        if (type==2473 && target==entity+interactor && args.size()==32) {
            if (pendingNpc_ && std::ranges::equal(*pendingNpc_,args)) {
                pendingNpc_.reset();
                d.journal.cancel(args);
                committed(none);
                return true;
            }
            if (help_.target() && std::ranges::equal(helps_.key,args)) {
                std::cerr<<"Native help up cancelled player="<<help_.target()<<" held="<<help_.held(e.world.tick())<<'\n';
                help_.drop();
                d.live.steady(static_cast<Id>(e.world.tick()),false);
                committed(none);
                return true;
            }
            if (crafting_.close(d,args)) { committed(none); return true; }
            if (open_ && std::ranges::equal(open_->key,args)) {
                client.act(e,"storage-close","null",0,db);
                close();
                std::cerr<<"Native storage closed\n";
            } else if (job_ && std::ranges::equal(job_->request.key,args)) {
                client.act(e,"cancel-gather","null",0,db);
                job_->cancelled=true;
            }
            return true;
        }
        if (type==387 && target==((entity^0x5aee2731f4323d04ULL)+0xfcf8f5029cc7d818ULL) && args.size()==16) {
            auto key=hex(args);
            auto const& storage=e.trades.storage();
            stream.requestListing(storage,key);
            auto place=storage.destinations().find(key);
            if (place!=storage.destinations().end() && listed_.insert(place->second.territory).second)
                std::cerr<<"Native storage listing requested territory="<<place->second.territory<<'\n';
            return true;
        }
        return false;
    }

    NativeTransport::Packet next(sqlite3* db,Gateway& e,Presentation& d,ClientInventory& inventory,
                                 WorldEntry& entry,ShedStream& stream) {
        auto& client=d.clientWorld;
        auto const& selection=client.shedSelection();
        auto time=static_cast<Id>(e.world.tick());
        if (time>=scanAt_) {
            scanAt_=time+15;
            scan(e,stream,client);
        }
        if (!changes_.contains(1)) {
            // Kills and location transitions can grant items between client
            // requests. Publish only unreported slot changes on journal edits.
            auto const& c=e.state.profiles.at(e.id);
            if (e.quests && d.journal.changedTasks(c.quests)) {
                auto before=inventory.previousInventory();
                if (before && before->bag!=c.inventory.bag) refresh(db,e,d,inventory,entry,*before);
            }
            d.journal.publish(e,changes_,entry,stream);
        }
        if (open_ && selection.physical()!=physical_) {
            close();
            send(entry.entity(),3746);
        }
        help(e,d,entry.entity());
        if (auto packet=crafting_.next(db,e,d,inventory,entry,stream); !packet.bytes.empty()) return packet;
        auto event=[&]() { return NativeTransport::Packet{0,std::exchange(replies_.data,{}),true}; };
        if (!replies_.data.empty()) return event();
        if (job_) progress(db,e,d,inventory,entry,stream);
        else if (refusalEnd_ && time>=*refusalEnd_ && !changes_.contains(1)) {
            endGather(none);
            refusalEnd_.reset();
        }
        if (!changes_.empty()) return {1,stream.publish(changes_),true};
        if (open_ && shedStage_==ShedStage::committed) {
            // The authoritative commit and active bound have arrived. Confirm
            // the interaction on the ordered event channel before publishing
            // any contents so the original UI can register its slot listener.
            auto const& name=e.trades.storage().name(physical_);
            validate(entry.entity(),*open_,true,ShedTransport::prompt(name,open_->label),
                     settlement(name) ? tradeKey("settlementstorage") : 0);
            shedStage_=ShedStage::validated;
            std::cerr<<"Native storage validation sent before layout\n";
            return event();
        }
        if (open_ && shedStage_==ShedStage::validated && stream.layoutSent(physical_)) {
            shedStage_=ShedStage::layoutAcknowledged;
            std::cerr<<"Native storage layout acknowledged\n";
        }
        return {};
    }
};
} // namespace everward
#endif
