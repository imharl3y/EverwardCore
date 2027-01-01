#pragma once

#include "game/ShedStream.hpp"
#include "game/Storage.hpp"
#include "game/WorldEntry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace everward {
// One claim snapshot per world entry. The client joins the fields of
// fragment 3086 by vector index, never by storage actor or map cell ID.
class TerritoryManager {
    struct Writer {
        WorldUpdates::Bytes bytes;

        void fixed(std::uint64_t value,unsigned width=1) {
            while (width) bytes.push_back(static_cast<std::uint8_t>(value>>(8*--width)));
        }
        void real(double value) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(value)),4); }
        void zeros(std::size_t n) { bytes.insert(bytes.end(),n,0); }
        void number(std::size_t value) {
            // Type numbers and vector counts fit in 16 bits.
            unsigned extra=value<128 ? 0 : value<16384 ? 1 : 2;
            auto bits=7-extra;
            fixed((0xffu<<(8-extra))|(value&((1u<<bits)-1)));
            for (value>>=bits;extra;--extra,value>>=8) fixed(value);
        }
        void vector(std::size_t count) {
            fixed(0); // full vector, no deltas
            fixed(1); number(1); // initial sequence
            number(count);
        }
        void governance() {
            real(.2); real(.5); real(.5); real(1.);
            fixed(1); fixed(0); // valid, no failed upkeep
        }
        void unowned() {
            // Neutral ownership agrees with the town actors: no company,
            // crest identity, displayed name, faction or acquisition date.
            zeros(16); number(0);
            for (unsigned layer=0;layer<2;++layer) {
                fixed(0,2);
                for (unsigned channel=0;channel<4;++channel) real(1.);
            }
            number(0); fixed(0); fixed(0,8);
        }
        void progression() {
            // Type 3086 has two counted lists per claim and a total level.
            // All installed settlement and fort categories start at zero.
            // No projects have been purchased and no upgrades are granted.
            static constexpr std::array categories{
                0,1,2,3,4,5,6,7,8,9,11,12,13,14,15,16,17,20,21
            };
            number(categories.size());
            for (auto category:categories) { fixed(category,4); fixed(0); }
            number(0); fixed(0);
        }
    };

public:
    // The local shed binds to a placed town root. This is independent of
    // the claim directory, personal item lists and transfer authorization.
    static void bound(WorldUpdates& updates,std::uint16_t id,std::uint16_t slot,bool active) {
        Writer part;
        part.number(slot); part.number(2930); part.fixed(1); part.fixed(2); part.fixed(active,4);
        updates.set(id,slot,std::move(part.bytes));
    }
    static std::optional<std::uint16_t> publishTown(WorldUpdates& updates,std::string_view key,auto allocate) {
        // Edengrove's placed hierarchy is already being resolved locally.
        // Rebinding this particular root (GDE 4316329353548974827) produced
        // repeated child-depth warnings on the first destination update.
        // Isolate it on entry, streaming and explicit shed opens alike.
        constexpr std::string_view edengrove="ebcae09badaee63b0000000000000000";
        constexpr std::string_view digits="0123456789abcdef";
        if (key==edengrove || key.size()!=32 || key.find_first_not_of(digits)!=key.npos) return {};
        auto id=allocate();
        Writer ref;
        ref.number(0); ref.number(10); ref.fixed(1); ref.fixed(2);
        for (std::size_t i=0;i<32;i+=2) ref.fixed(16*digits.find(key[i])+digits.find(key[i+1]));
        updates.set(id,0,std::move(ref.bytes));
        for (auto slot:std::array<std::uint16_t,2>{1,4}) {
            Writer owner;
            owner.number(slot); owner.number(3217); owner.fixed(1); owner.fixed(0xfb);
            owner.zeros(19); owner.fixed(2); owner.fixed(slot==1 ? 1 : 3);
            owner.zeros(9); owner.fixed(15); owner.zeros(4);
            updates.set(id,slot,std::move(owner.bytes));
        }
        for (auto slot:std::array<std::uint16_t,3>{5,6,7}) bound(updates,id,slot,false);
        return id;
    }

    static bool hasWorldEntity(Storage const& storage) {
        // Only the full Vitae Eterna catalog has this service origin and asset.
        auto const& claims=storage.claims();
        return claims.size()==13 && std::ranges::all_of(claims,[](auto const& c){return c.fort.has_value();});
    }
    static std::size_t publish(Storage const& storage,WorldUpdates& updates,std::string const& worldUuid) {
        auto const& claims=storage.claims();
        auto n=claims.size();
        if (!n) return 0;
        // Partial maps must omit the whole position column. Filling a
        // missing fort with a town centre would misplace its claim.
        bool positions=std::ranges::all_of(claims,[](auto const& c){return c.fort.has_value();});
        Writer w;
        w.number(2); w.number(3086); w.fixed(1);
        // The high bit continues after each seven-field group. Values
        // follow their own mask immediately. Only lockAnchor is a scalar.
        w.fixed(0xff); // fields 0..6
        w.vector(n);
        for (std::size_t i=0;i<n;++i) w.fixed(0xffff,2); // no control point lock
        w.fixed(0,8); // no active lock clock
        w.vector(n);
        for (auto const& claim:claims) w.fixed(claim.territory,2);
        w.vector(n); w.zeros(n);   // no faction in conflict
        w.vector(n); w.zeros(n*8); // lottery end
        w.vector(n); w.zeros(n*8); // conflict start
        w.vector(n); w.zeros(n*4); // darkness threshold

        w.fixed(0xff); // fields 7..13
        w.vector(n); w.zeros(n*8); // darkness cycle end
        // This byte array is a packed control-point table, independent
        // of claim count. There are no faction-held points in this world.
        constexpr std::size_t controlBytes=29;
        w.vector(controlBytes); w.zeros(controlBytes);
        for (unsigned faction=0;faction<3;++faction) {
            w.vector(n); w.zeros(n); // percentage per claim
        }
        w.vector(n);
        for (std::size_t i=0;i<n;++i) w.governance();
        w.vector(n); w.zeros(n*8); // no scheduled influence race

        w.fixed(positions ? 0x0f : 0x0e); // fields 14..17
        if (positions) {
            w.vector(n);
            for (auto const& c:claims) {
                auto const& p=*c.fort;
                w.real(p.x); w.real(p.y); w.real(p.z);
            }
        }
        w.vector(n);
        for (std::size_t i=0;i<n;++i) w.progression();
        w.vector(n);
        for (std::size_t i=0;i<n;++i) w.unowned();
        w.vector(n); w.zeros(n); // no war declaration threshold met
        // Keep transform, identity and initial state in one indivisible record.
        if (hasWorldEntity(storage)) WorldEntry::bindTerritoryManager(updates,worldUuid);
        updates.set(2,2,std::move(w.bytes));
        return n;
    }
};
} // namespace everward
