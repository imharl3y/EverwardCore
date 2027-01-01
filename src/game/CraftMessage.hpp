#pragma once
#include "game/Crafting.hpp"
#include "game/ShedStream.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace everward {
// Station records use the fragment indices of the installed station, not
// the player's fragment layout. Progress is an ordered event on channel 0.
class CraftMessage {
    using Bytes=WorldUpdates::Bytes;
    Bytes data;
    void fixed(std::uint64_t value,unsigned width=1) {
        while (width) data.push_back(static_cast<std::uint8_t>(value>>(8*--width)));
    }
    void number(std::size_t n) {
        unsigned extra=0;
        while (extra<8 && n>=(1ULL<<(7*(extra+1)))) ++extra;
        unsigned bits=extra<7 ? 7-extra : 0;
        fixed((0xffu<<(8-extra))|(n&((1u<<bits)-1)));
        for (n>>=bits;extra;--extra,n>>=8) fixed(n);
    }
    void fragment(unsigned slot,unsigned type,unsigned mask) {
        number(slot); number(type); fixed(1); fixed(mask);
    }
    void event(std::uint64_t entity,std::string_view name,int quantity) {
        CraftMessage body;
        body.fixed(1,2); body.number(2993);
        body.fixed(component(entity),8); body.fixed(entity,8);
        body.number(name.size());
        body.data.insert(body.data.end(),name.begin(),name.end());
        body.fixed(quantity,4); body.fixed(quantity,4);
        number(body.data.size());
        data.insert(data.end(),body.data.begin(),body.data.end());
    }
    void searchEvent(std::uint64_t entity,unsigned type,std::span<std::uint8_t const,16> id,
                     Crafting::Stock const& stock) {
        CraftMessage body;
        body.fixed(1,2); body.number(type);
        body.fixed(storage(entity),8); body.fixed(entity,8);
        body.data.insert(body.data.end(),id.begin(),id.end());
        if (type==7046) {
            body.number(stock.size());
            for (auto const& [crc,count]:stock) {
                body.fixed(1); body.number(7049); body.fixed(crc,4); body.fixed(count,4);
            }
        } else {
            if (type==7048) { body.number(0); body.fixed(stock.size(),4); }
            body.fixed(1);
        }
        number(body.data.size());
        data.insert(data.end(),body.data.begin(),body.data.end());
    }
public:
    static constexpr std::uint64_t storage(std::uint64_t entity) {
        return (entity^0x5aee2731f4323d04ULL)+0xfcf8f5029cc7d818ULL;
    }
    static Bytes search(std::uint64_t entity,std::span<std::uint8_t const,16> id,
                        Crafting::Stock const& stock,bool results) {
        CraftMessage out;
        if (results) out.searchEvent(entity,7046,id,stock);
        else {
            out.searchEvent(entity,7048,id,stock);
            out.searchEvent(entity,7047,id,stock);
        }
        return std::move(out.data);
    }
    // 7048 references indexes in the last 7046 list. Slot order in the
    // underlying town can change when stacks are consumed or compacted.
    // Zero a depleted result in place so later entries retain their indexes.
    static Bytes refresh(std::uint64_t entity,std::span<std::uint8_t const,16> id,
                         Crafting::Stock& displayed,Crafting::Stock const& current,
                         bool& relist,std::size_t& changed) {
        std::map<std::uint32_t,std::uint32_t> counts(current.begin(),current.end());
        CraftMessage rows;
        changed=0;
        for (std::size_t index=0;index<displayed.size();++index) {
            auto& [crc,quantity]=displayed[index];
            auto found=counts.extract(crc);
            auto next=found.empty() ? 0u : found.mapped();
            if (quantity==next) continue;
            rows.fixed(index,4); rows.fixed(1); rows.number(7049);
            rows.fixed(crc,4); rows.fixed(next,4);
            quantity=next;
            ++changed;
        }
        // Newly deposited ingredients have no valid index. Advertise a new
        // full list and wait for the client's 7039 before returning it.
        relist=!counts.empty();
        if (relist) {
            displayed=current;
            return search(entity,id,displayed,false);
        }
        CraftMessage body;
        body.fixed(1,2); body.number(7048);
        body.fixed(storage(entity),8); body.fixed(entity,8);
        body.data.insert(body.data.end(),id.begin(),id.end());
        body.number(changed);
        body.data.insert(body.data.end(),rows.data.begin(),rows.data.end());
        body.fixed(displayed.size(),4); body.fixed(0);
        CraftMessage out;
        out.number(body.data.size());
        out.data.insert(out.data.end(),body.data.begin(),body.data.end());
        return std::move(out.data);
    }
    static constexpr std::uint64_t component(std::uint64_t entity) {
        return (entity^0x3380f4d30323708cULL)+0x066458ab26042e66ULL;
    }
    static Bytes progress(std::uint64_t entity,std::string_view name={},int quantity=0) {
        CraftMessage out;
        if (!name.empty()) out.event(entity,name,quantity);
        out.event(entity,{},0);
        return std::move(out.data);
    }
private:
    using Ref=std::array<std::uint8_t,16>;
    static void spawn(WorldUpdates& updates,std::uint16_t interest,
                      std::uint16_t identity,std::uint16_t position,auto const& s,
                      double yaw,Ref const& ref) {
        CraftMessage out;
        auto push=[&](std::uint16_t index) {
            updates.set(interest,index,std::exchange(out.data,{}));
        };
        out.fragment(identity,10,3);
        out.data.insert(out.data.end(),s.asset.begin(),s.asset.end());
        out.fixed(s.subId,4);
        out.data.insert(out.data.end(),ref.begin(),ref.end());
        push(identity);
        auto unit=[](double f) {
            return static_cast<std::uint16_t>(std::nearbyint(std::clamp(f,0.,1.)*65535));
        };
        out.fragment(position,13,7); // position, rotation, scale
        out.fixed(std::bit_cast<std::uint32_t>(static_cast<float>(s.position.x)),4);
        out.fixed(std::bit_cast<std::uint32_t>(static_cast<float>(s.position.y)),4);
        out.fixed(unit((s.position.z+100)/2100),2);
        out.fixed(std::cos(yaw/2)<0 ? 67 : 3);
        out.fixed(unit((std::sin(yaw/2)+1)/2),2);
        out.fixed(0); // unit scale (type 13 scale mode 0)
        push(position);
    }
public:
    static void place(WorldUpdates& updates,std::uint16_t interest,Station const& s,Ref const& ref) {
        auto const [identity,structure,position,placement]=s.fragments;
        spawn(updates,interest,identity,position,s,s.yaw,ref);
        CraftMessage out;
        out.fragment(placement,2187,1);
        out.fixed(0);
        updates.set(interest,placement,std::move(out.data));
    }

    // The building is a distinct entity, with transform on component 1.
    // Only the parent advertises a crafting interaction or build state.
    static void building(WorldUpdates& updates,std::uint16_t interest,Station const& s,Ref const& ref) {
        if (s.clientPlaced || !s.building || !interest || updates.contains(interest))
            throw std::invalid_argument("Invalid station building placement");
        spawn(updates,interest,0,1,*s.building,s.yaw,ref);
    }

    // The sender drains an entire record in an exclusive update. Never
    // coalesce completion into a placement that is still waiting for room.
    static bool complete(WorldUpdates& updates,std::uint16_t interest,Station const& s) {
        if (s.clientPlaced || !interest || updates.contains(interest)) return false;
        CraftMessage out;
        auto structure=s.fragments[1];
        out.fragment(structure,1594,7);
        out.fixed(5); out.fixed(0); // complete, no foundation events
        out.fixed(0); out.fixed(1); out.fixed(2); out.fixed(0); // full empty resource map, sequence 2
        updates.set(interest,structure,std::exchange(out.data,{}));
        for(auto slot:s.bounds) {
            out.fragment(slot,2930,2);
            out.fixed(0,4);
            updates.set(interest,slot,std::exchange(out.data,{}));
        }
        return true;
    }
};
} // namespace everward
