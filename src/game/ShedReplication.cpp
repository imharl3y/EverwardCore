#include "game/ShedReplication.hpp"
#include "game/Storage.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace everward {
namespace {
// Same group/field order as the host's opening.encode_update, with a
// vector Container (implicit full-state indices) and two actor-keyed maps.
constexpr unsigned container=1, bonus=4, transfer=8, emptied=16;
constexpr unsigned weights=4, counts=8;
using Stacks=std::map<int,Item>;

struct Payload {
    ShedReplication::Bytes bytes;
    void byte(std::uint64_t n) { bytes.push_back(static_cast<std::uint8_t>(n)); }
    void fixed(std::uint64_t n, unsigned width) {
        while (width) byte(n>>(8*--width));
    }
    // tools/nwrepl_enc.py Writer.vlq, restricted to unsigned 32-bit fields.
    void vlq(std::uint32_t n) {
        unsigned extra=0;
        while (n>=(1ULL<<(7*(extra+1)))) ++extra;
        auto bits=7-extra;
        byte((0xffu<<(8-extra)) | (n & ((1u<<bits)-1)));
        n>>=bits;
        for (unsigned i=0;i<extra;++i,n>>=8) byte(n);
    }
    void sequence(std::uint32_t n) { byte(1); vlq(n); }
    void full(std::uint32_t seq, std::size_t length) {
        vlq(0);
        sequence(seq);
        vlq(static_cast<std::uint32_t>(length));
    }
    explicit Payload(unsigned fragment, unsigned type, unsigned fields) {
        vlq(1); byte(1);
        vlq(fragment); vlq(type);
        byte(1); byte(fields);
    }
    // Keys are validated by Storage when loading the directory, item
    // instances by validUuid. Both use the text order of the 16 raw bytes.
    void identifier(std::string_view text) {
        int high=-1;
        for (char c:text) {
            if (c=='-') continue;
            int digit=c<='9' ? c-'0' : c-'a'+10;
            if (high<0) high=digit;
            else { byte(high*16+digit); high=-1; }
        }
    }
    // server/player_entity.py item() / empty_item() with CODE_VIEW and
    // slot -1, using the same saved fields as ClientInventory::summary.
    bool item(Item const* stack, EquipmentRules const* equipment,unsigned shown=47) {
        static constexpr unsigned noSlot=501;
        static const Item empty{};
        auto const& row=stack ? *stack : empty;
        if (stack && (!validUuid(row.instance) || row.definition<1 || row.definition>0xfffff ||
                      row.count<1 || row.count>10000 || row.durability<0 || row.durability>8000 ||
                      row.score<0 || row.flags<0 || row.flags>255 || row.x32<0 || row.x32>UINT32_MAX ||
                      std::ranges::any_of(row.perks,[](int n){return n<0;}))) return false;
        auto [maximum,current]=stack ? equipment->condition(row) : std::pair{0,0};
        auto packed=(((std::uint64_t(row.count)*64+shown)*502+noSlot)*1048576+row.definition)*8001+maximum;
        fixed(packed,8);
        vlq(current);
        vlq(0); // no inventory stamp on displayed storage rows
        vlq(row.score);
        for (int perk:stack ? equipment->visiblePerks(row) : row.perks) vlq(perk);
        fixed(0,4);
        if (stack) identifier(row.instance);
        else { fixed(0,8); fixed(0,8); }
        byte(row.flags);
        fixed(row.x32,4);
        fixed(0,4);
        return true;
    }
};

// The global list is dense, unlike the transferable local slot vector.
bool compact(Payload& out,Storage const& storage,Character const& subject,std::string const& key) {
    auto it=subject.storage.find(key);
    if (it==subject.storage.end()) { out.vlq(0); return true; }
    if (it->second.size()>Storage::limit) return false;
    out.vlq(static_cast<std::uint32_t>(it->second.size()));
    for (auto const& [slot,row]:it->second)
        if (!out.item(&row,&storage.equipment(),17)) return false;
    return true;
}

Stacks const& selected(Character const& subject, ShedTransport const& selection) {
    static const Stacks empty;
    auto town=subject.storage.find(selection.shown());
    return town==subject.storage.end() ? empty : town->second;
}
bool available(Storage const& storage, ShedTransport const& selection, Stacks const& stacks) {
    if (selection.physical().empty() || selection.shown().empty()) return false;
    auto const& directory=storage.destinations();
    if (!directory.empty() && (!directory.contains(selection.physical()) ||
                                !directory.contains(selection.shown()))) return false;
    return stacks.empty() || (stacks.begin()->first>=0 && stacks.rbegin()->first<Storage::limit);
}
} // namespace

ShedReplication::Bytes ShedReplication::listing(Storage const& storage,Character const& subject,
                                                 std::string const& key,std::uint32_t seq,bool first) {
    if (!storage.destinations().contains(key)) return {};
    Payload out(77,2938,1);
    if (first) {
        // An empty first request initializes the map without a phantom key.
        auto it=subject.storage.find(key);
        if (it==subject.storage.end() || it->second.empty()) {
            out.full(seq,0);
            return std::move(out.bytes);
        }
        out.full(seq,1);
    }
    else { out.byte(1); out.byte(1); }
    out.identifier(key);
    if (!first) out.sequence(seq);
    if (!compact(out,storage,subject,key)) return {};
    return std::move(out.bytes);
}

ShedReplication::Bytes ShedReplication::summary(Storage const& storage, Character const& subject,
                                                ShedTransport::StockRules const& rules, std::uint32_t seq,
                                                std::set<std::string> const& changed) {
    if (!ShedTransport::readiness(storage,subject).enabled()) return {};
    auto const& directory=storage.destinations();
    // Counts describe stock, not the directory of selectable towns. Do not
    // preload every stored item before the client requests its nearby list.
    std::vector<std::string const*> keys;
    if (changed.empty()) {
        for (auto const& [key,stacks]:subject.storage)
            if (!stacks.empty()) keys.push_back(&key);
    } else {
        for (auto const& key:changed) {
            if (!directory.contains(key)) return {};
            keys.push_back(&key);
        }
    }
    bool clear=keys.empty();
    Payload out(77,2938,weights|counts|(clear ? 1u : 0u));
    if (clear) {
        // Clear all displayed locations when switching to an empty profile.
        out.full(seq,directory.size());
        for (auto const& [key,destination]:directory) {
            keys.push_back(&key);
            out.identifier(key);
            out.vlq(0);
        }
    }
    for (bool weigh:{true,false}) {
        if (changed.empty()) out.full(seq,keys.size());
        else out.vlq(static_cast<std::uint32_t>(keys.size()));
        for (std::size_t i=0;i<keys.size();++i) {
            auto const& key=*keys[i];
            if (!changed.empty() && i%8==0)
                out.byte((1u<<std::min<std::size_t>(8,keys.size()-i))-1);
            out.identifier(key);
            if (!changed.empty()) out.sequence(seq);
            std::uint64_t value=0;
            if (auto town=subject.storage.find(key); town!=subject.storage.end()) {
                if (town->second.size()>Storage::limit) return {};
                if (weigh) {
                    for (auto const& [slot,item]:town->second) {
                        auto rule=rules.find(item.definition);
                        if (rule==rules.end() || rule->second.first<0 || item.count<1) return {};
                        value+=std::uint64_t(rule->second.first)*item.count;
                        if (value>UINT32_MAX) return {};
                    }
                } else value=town->second.size();
            }
            out.fixed(value,4);
        }
    }
    return std::move(out.bytes);
}

std::size_t ShedReplication::slots(Character const& subject, ShedTransport const& selection) {
    auto const& stacks=selected(subject,selection);
    return selection.canTransfer() && !stacks.empty() ? std::size_t(stacks.rbegin()->first)+1 : stacks.size();
}

ShedReplication::Bytes ShedReplication::layout(Storage const& storage, Character const& subject,
                                               ShedTransport const& selection, ShedTransport::Bonuses const& bonuses,
                                               std::uint32_t seq, std::size_t previousSlots) {
    auto const& stacks=selected(subject,selection);
    if (!available(storage,selection,stacks) || previousSlots>Storage::limit) return {};
    auto it=bonuses.find(selection.shown());
    auto extra=it==bonuses.end() ? 0 : it->second;
    if (extra<0 || extra>UINT32_MAX) return {};
    auto clear=stacks.empty() && previousSlots;
    Payload out(76,1755,container|bonus|transfer|emptied);
    auto size=clear ? previousSlots : slots(subject,selection);
    out.full(seq,size);
    auto row=stacks.begin();
    for (std::size_t index=0;index<size;++index) {
        // Local gaps remain addressable by slot. Remote rows use the same
        // compact, read-only order as the C++ session view.
        Item const* stack=nullptr;
        if (row!=stacks.end() && (!selection.canTransfer() || std::size_t(row->first)==index)) {
            stack=&row->second;
            ++row;
        }
        if (!out.item(stack,&storage.equipment())) return {};
    }
    out.fixed(extra,4);
    out.byte(selection.canTransfer());
    // Opening a populated shed must clear the previous close's empty flag.
    out.byte(clear);
    return std::move(out.bytes);
}

ShedReplication::Bytes ShedReplication::refresh(Storage const& storage, Character const& subject,
                                                ShedTransport const& selection, std::uint32_t seq) {
    auto const& stacks=selected(subject,selection);
    if (!available(storage,selection,stacks)) return {};
    Payload out(76,1755,container);
    auto n=std::max<std::size_t>(1,stacks.size());
    out.vlq(static_cast<std::uint32_t>(n));
    auto row=stacks.begin();
    for (std::size_t i=0;i<n;++i) {
        if (i%8==0) out.byte((1u<<std::min<std::size_t>(8,n-i))-1);
        out.vlq(!stacks.empty() && selection.canTransfer() ? row->first : static_cast<std::uint32_t>(i));
        out.sequence(seq);
        if (!out.item(stacks.empty() ? nullptr : &row->second,&storage.equipment())) return {};
        if (!stacks.empty()) ++row;
    }
    return std::move(out.bytes);
}

ShedReplication::Bytes ShedReplication::close(std::uint32_t seq, std::size_t previousSlots) {
    if (previousSlots>Storage::limit) return {};
    Payload out(76,1755,container|transfer|(previousSlots ? emptied : 0));
    out.full(seq,previousSlots);
    for (std::size_t i=0;i<previousSlots;++i) out.item(nullptr,nullptr);
    out.byte(0);
    if (previousSlots) out.byte(1);
    return std::move(out.bytes);
}

ShedReplication::Bytes ShedReplication::close() {
    Payload out(76,1755,transfer);
    out.byte(0);
    return std::move(out.bytes);
}
} // namespace everward
