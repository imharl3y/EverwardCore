#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/CraftMessage.hpp"
#include "game/NativeTransport.hpp"
#include "game/Trades.hpp"
#include "game/WorldEntry.hpp"
#include "worldserver/ClientInventory.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/WorldHost.hpp"

#include <iostream>
#include <openssl/evp.h>

namespace everward {
// Session-local station subscriptions. Only the simulation owns recipe
// validation, timing, fees, inputs, skill awards and committed outputs.
class NativeCraft {
    using Ref=std::array<std::uint8_t,16>;
    using Span=std::span<std::uint8_t const>;
    using Bytes=WorldUpdates::Bytes;
    struct Visible {
        Station station;
        Ref ref;
        std::uint16_t interest;
        bool completionPending{};
        std::uint16_t building{};
        std::uint64_t camp{}; // drawn by CampViews, here only while in use
    };
    struct Pending {
        std::uint32_t recipe;
        int quantity;
        Inventory before;
    };
    std::map<std::string,Visible> shown_;
    std::optional<NativeInteraction> interaction_;
    std::string station_;
    std::optional<Pending> pending_;
    Bytes events_;
    struct Search {
        Ref id{};
        std::string town;
        std::uint32_t type{};
        Crafting::Stock displayed;
        bool waiting{true};
    };
    std::optional<Search> search_;
    bool dirtyStock_{};

    Bytes refreshStock(Gateway& e,std::uint64_t entity,bool afterCraft) {
        dirtyStock_=false;
        if (!search_) return {};
        auto& search=*search_;
        auto stock=e.trades.crafting().stock(e.state.profiles.at(e.id),search.town,search.type);
        if (search.waiting) {
            // A 7039 that arrives late must never get a pre-craft quantity.
            auto count=search.displayed.size();
            search.displayed=std::move(stock);
            if (count==search.displayed.size()) return {};
            return CraftMessage::search(entity,search.id,search.displayed,false);
        }
        std::size_t changed{};
        auto update=CraftMessage::refresh(entity,search.id,search.displayed,stock,search.waiting,changed);
        if (!changed && !search.waiting && !afterCraft) return {};
        std::cerr<<"Native crafting stock refresh changed="<<changed<<" relist="<<search.waiting
                 <<" entries="<<search.displayed.size()<<'\n';
        return update;
    }

    static Ref reference(std::string const& id) {
        auto text="station"+id;
        std::array<unsigned char,32> digest{};
        unsigned size{};
        if (EVP_Digest(text.data(),text.size(),digest.data(),&size,EVP_sha256(),nullptr)!=1 || size!=digest.size())
            throw std::runtime_error("Station identity unavailable");
        Ref ref;
        std::copy_n(digest.begin(),ref.size(),ref.begin());
        ref[0]&=0xf8;
        return ref;
    }
    static std::uint64_t big(Span bytes) {
        std::uint64_t result{};
        for (auto b:bytes) result=(result<<8)|b;
        return result;
    }
    void reset(std::uint64_t entity) {
        auto event=CraftMessage::progress(entity);
        events_.insert(events_.end(),event.begin(),event.end());
    }
public:
    bool ownsInteraction(WorldEntry const& entry) const {
        return pending_.has_value() || (interaction_ && entry.interacting(*interaction_));
    }
    void storageChanged() { dirtyStock_=true; }
    void scan(Gateway& e,WorldUpdates& updates,auto allocate,auto retire) {
        auto p=e.world.body(e.id).feet;
        std::set<std::string> active;
        for (auto const& [id,sub]:shown_) active.insert(sub.station.settlement);
        auto view=e.trades.crafting().stationView(p,active);
        std::set<std::string> keep;
        for (auto const& s:view) keep.insert(s.id);
        std::erase_if(shown_,[&](auto const& row) {
            auto const& s=row.second;
            if (keep.contains(row.first)) return false;
            if (s.camp && e.trades.crafting().camp(s.camp) && e.trades.crafting().inReach(p,row.first)) return false;
            if (row.first==station_) interaction_.reset();
            if (s.building) retire(s.building);
            if (s.interest) retire(s.interest);
            return true;
        });
        int added=0,registered=0,buildings=0;
        for (auto const& s:view) {
            if (auto it=shown_.find(s.id); it!=shown_.end()) {
                auto& sub=it->second;
                // scan() runs on the ordered send path. Once the placement
                // record has drained, the previous exclusive delivery is
                // acknowledged. Use the same interest for the structure and
                // its bounds. Retirement discards unfinished subscriptions.
                if (sub.completionPending && (!sub.building || !updates.contains(sub.building)) &&
                    CraftMessage::complete(updates,sub.interest,s)) {
                    sub.completionPending=false;
                    std::cerr<<"Native station completion queued interest="<<sub.interest
                             <<" type="<<s.type<<" tier="<<s.tier<<'\n';
                }
                continue;
            }
            if (s.clientPlaced) {
                // The client spawns this object with its own ID. Publishing
                // another server model at this coordinate would duplicate it.
                shown_.emplace(s.id,Visible{s,{},0});
                ++registered;
                continue;
            }
            auto interest=allocate();
            auto ref=reference(s.id);
            CraftMessage::place(updates,interest,s,ref);
            std::uint16_t building{};
            if (s.building) {
                building=allocate();
                CraftMessage::building(updates,building,s,reference("building/"+s.id));
                ++buildings;
            }
            std::cerr<<"Native station interest="<<interest<<" type="<<s.type<<" town="<<s.settlement.substr(0,16)
                     <<" building="<<building<<'\n';
            shown_.emplace(s.id,Visible{s,ref,interest,true,building});
            ++added;
        }
        if (added || registered) std::cerr<<"Native crafting stations added="<<added
            <<" static="<<registered<<" subscribed="<<shown_.size()<<" buildings="<<buildings<<'\n';
    }

    Station const* open(Gateway& e,NativeInteraction const& action,bool available) {
        interaction_.reset();
        auto const& book=e.trades.crafting();
        auto ref=Span(action.key).first(16);
        if (available && !pending_) {
            auto pos=e.world.body(e.id).feet;
            auto actor=big(Span(action.key).subspan(16,8));
            auto local=book.placedStation(pos,action.label);
            // Anybody may craft at a camp, as the texts of the game have it.
            if (auto camp=campOf(e.clock->camps,action))
                if (auto site=book.camp(camp->id()); site && book.inReach(pos,site->id))
                    shown_.insert_or_assign(site->id,Visible{*site,camp->ref,0,false,0,camp->id()});
            for (auto const& [id,shown]:shown_) {
                if (shown.station.clientPlaced) {
                    if (!local || local->id!=id || !actor || actor==~std::uint64_t{}) continue;
                } else if (!std::ranges::equal(ref,shown.ref) || std::byteswap(big(ref.first(8)))!=actor ||
                           !book.inReach(pos,id)) continue;
                station_=id;
                interaction_=action;
                // Reopening can reuse the original search without sending
                // another 7044. Never reuse quantities from another town.
                if (search_ && search_->type==tradeKey(shown.station.type)) {
                    search_->town=shown.station.settlement;
                    storageChanged();
                }
                std::cerr<<"Native crafting station accepted type="<<shown.station.type
                         <<" tier="<<shown.station.tier<<" static="<<shown.station.clientPlaced<<'\n';
                e.metrics.note("station",true);
                return &shown.station;
            }
        }
        e.metrics.note("station",false);
        std::cerr<<"Native crafting station refused busy="<<(!available || bool(pending_))
                 <<" subscribed="<<shown_.size()<<" prompt_crc="<<tradeKey(action.label)<<'\n';
        return nullptr;
    }

    bool close(Presentation& d,Span key) {
        if (!interaction_ || !std::ranges::equal(interaction_->key,key)) return false;
        interaction_.reset();
        d.craft.cancel();
        return true;
    }

    bool request(sqlite3*,Gateway& e,Presentation& d,WorldEntry const& entry,Span data) {
        if (data.size()<44 || (data[26]&0xc0)!=0x80) return false;
        auto kind=(data[26]&63)|(data[27]<<6);
        auto entity=entry.entity();
        if (kind==7044 || kind==7039) {
            if (big(data.subspan(28,8))!=CraftMessage::storage(entity) || big(data.subspan(36,8))!=entity)
                return false;
            auto args=data.subspan(44);
            if (kind==7039) {
                if (!args.empty()) return false;
                if (search_ && search_->waiting) {
                    auto list=CraftMessage::search(entity,search_->id,search_->displayed,true);
                    events_.insert(events_.end(),list.begin(),list.end());
                    search_->waiting=false;
                    std::cerr<<"Native crafting stock list sent entries="<<search_->displayed.size()<<'\n';
                }
                return true;
            }
            if (args.size()!=31 || args[16]>1 || args[29]>1 || args[30]>1) return false;
            if (events_.size()>=4096) return true;
            auto const& book=e.trades.crafting();
            auto const& shed=d.clientWorld.shedSelection();
            std::string town;
            if (interaction_ && entry.interacting(*interaction_) && book.inReach(e.world.body(e.id).feet,station_))
                town=shown_.at(station_).station.settlement;
            else if (!shed.physical().empty()) town=shed.shown();
            auto type=static_cast<std::uint32_t>(big(args.subspan(25,4)));
            auto stock=book.stock(e.state.profiles.at(e.id),town,type);
            auto ready=CraftMessage::search(entity,args.first<16>(),stock,false);
            events_.insert(events_.end(),ready.begin(),ready.end());
            std::cerr<<"Native crafting stock entries="<<stock.size()<<" station="<<bool(interaction_)<<'\n';
            auto& search=search_.emplace();
            std::copy_n(args.begin(),16,search.id.begin());
            search.town=std::move(town);
            search.type=type;
            search.displayed=std::move(stock);
            dirtyStock_=false;
            return true;
        }
        if (kind!=2997 && kind!=2999) return false;
        if (big(data.subspan(28,8))!=CraftMessage::component(entity) || big(data.subspan(36,8))!=entity)
            return false;
        if (events_.size()>=4096) return true;
        if (kind==2999) {
            if (data.size()!=44) return false;
            // A late cancel may arrive after the simulation committed, but
            // before the ordered completion and bag delta were delivered.
            if (pending_ && d.craft.completed()) return true;
            if (pending_) {
                d.craft.cancel();
                pending_.reset();
            }
            reset(entity);
            return true;
        }
        auto const& book=e.trades.crafting();
        try {
            if (pending_ || !interaction_ || !entry.interacting(*interaction_))
                throw std::invalid_argument("No active crafting station");
            auto order=book.decodeOrder(data.subspan(44));
            Pending job{order.recipe,order.quantity,e.state.profiles.at(e.id).inventory};
            d.craft.begin(e,d,station_,std::move(order));
            pending_=std::move(job);
            e.metrics.note("craft",true);
            std::cerr<<"Native craft accepted recipe="<<pending_->recipe<<" quantity="<<pending_->quantity<<'\n';
            return true;
        } catch (std::invalid_argument const&) {
        } catch (std::out_of_range const&) {
        }
        e.metrics.note("craft",false);
        reset(entity);
        std::cerr<<"Native craft refused\n";
        return true;
    }

    NativeTransport::Packet next(sqlite3* db,Gateway& e,Presentation& d,ClientInventory& inventory,
                                 WorldEntry& entry,ShedStream& stream) {
        if (interaction_ && !entry.interacting(*interaction_)) interaction_.reset();
        if (interaction_) stream.requestListing(e.trades.storage(),shown_.at(station_).station.settlement);
        if (!events_.empty()) return {0,std::exchange(events_,{}),true};
        if (!pending_ || d.craft.busy()) {
            if (dirtyStock_) {
                auto update=refreshStock(e,entry.entity(),false);
                if (!update.empty()) return {0,std::move(update),true};
            }
            return {};
        }
        auto job=std::move(*pending_);
        pending_.reset();
        if (!d.craft.completed()) {
            std::cerr<<"Native craft cancelled\n";
            return {0,CraftMessage::progress(entry.entity()),true};
        }
        auto const& recipe=e.trades.crafting().recipe(job.recipe);
        auto const& character=e.state.profiles.at(e.id);
        auto const& result=d.craft.result();
        entry.crafted(job.before,character.inventory);
        entry.progressUpdate(stream,character,std::array{result.first ? recipe.achievement : -1});
        inventory.refresh(db,e,d);
        std::cerr<<"Native craft completed recipe="<<job.recipe<<" quantity="<<job.quantity
                 <<" produced="<<result.count<<" fee="<<result.fee<<" xp="<<result.xp
                 <<" first="<<result.first<<'\n';
        // Keep the storage delta before both progress events in a single
        // ordered send, before the produced/consumed bag update on ch1.
        auto events=refreshStock(e,entry.entity(),true);
        auto progress=CraftMessage::progress(entry.entity(),recipe.name,job.quantity);
        events.insert(events.end(),progress.begin(),progress.end());
        return {0,std::move(events),true};
    }
};
} // namespace everward
#endif
