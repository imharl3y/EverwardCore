#include "game/ShedStream.hpp"
#include "game/Storage.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace everward {
namespace {
// The first byte holds a length prefix and the low bits of the value.
void number(ShedStream::Bytes& out,std::uint32_t n) {
    if (n<128) { out.push_back(static_cast<std::uint8_t>(n)); return; }
    unsigned count=n<0x4000 ? 1 : n<0x200000 ? 2 : n<0x10000000 ? 3 : 4;
    unsigned bits=7-count;
    out.push_back(static_cast<std::uint8_t>((0xffu<<(bits+1))|(n&((1u<<bits)-1))));
    n>>=bits;
    while (count--) {
        out.push_back(static_cast<std::uint8_t>(n));
        n>>=8;
    }
}
} // namespace

void WorldUpdates::set(std::uint16_t interest,std::uint16_t slot,Bytes fragment) {
    if (!interest || fragment.empty()) throw std::invalid_argument("Invalid world fragment");
    auto& record=records_[interest];
    auto& parts=record.fragments;
    auto it=std::ranges::find_if(parts,[slot](auto const& entry){return entry.first==slot;});
    auto previous=it==parts.end() ? 0 : it->second.size();
    auto size=record.size-previous+fragment.size();
    if (size>256*1024-44 || (it==parts.end() && parts.size()>=255)) {
        if (parts.empty()) records_.erase(interest);
        throw std::invalid_argument("World record too large");
    }
    // Keep first insertion order, e.g. ownership before the paperdoll.
    if (it==parts.end()) parts.emplace_back(slot,std::move(fragment));
    else it->second=std::move(fragment);
    record.size=size;
}

bool WorldUpdates::contains(std::uint16_t interest,std::uint16_t slot) const {
    auto record=records_.find(interest);
    if (record==records_.end()) return false;
    return std::ranges::any_of(record->second.fragments,[slot](auto const& part){return part.first==slot;});
}

WorldUpdates::Bytes WorldUpdates::take(std::size_t budget) {
    Bytes payload;
    budget=std::min<std::size_t>(budget,256*1024-40);
    while (!records_.empty()) {
        auto it=records_.begin();
        auto const& record=it->second;
        // Never split one entity's record, even if it alone exceeds the
        // target size. Carrier fragments the resulting reliable bundle.
        if (!payload.empty() && payload.size()+record.size+4>budget) break;
        number(payload,it->first);
        payload.push_back(static_cast<std::uint8_t>(record.fragments.size()));
        for (auto const& part:record.fragments)
            payload.insert(payload.end(),part.second.begin(),part.second.end());
        records_.erase(it);
    }
    return payload;
}

ShedStream::ShedStream(std::uint8_t context,bool directory) : context_(context),directory_(directory) {
    if (!context) throw std::invalid_argument("Missing state context");
}

void ShedStream::remove(std::uint16_t interest) {
    if (interest<=2) throw std::invalid_argument("Cannot retire the local player or world services");
    updates.erase(interest);
    if (retiring_.insert(interest).second) pending_.push_back(interest);
}

ShedStream::Bytes ShedStream::removals() {
    // The transport cannot pull again until it has the entire exclusive ACK.
    for (auto id:inFlight_) retiring_.erase(id);
    inFlight_.clear();
    inFlight_.swap(pending_);
    if (inFlight_.empty()) return {};
    return envelope({},nextSequence(),context_,inFlight_);
}

ShedStream::Bytes ShedStream::envelope(Bytes const& payload,std::uint32_t sequence,std::uint8_t context,
                                       std::span<std::uint16_t const> removed) {
    if ((payload.empty() && removed.empty()) || !context || !sequence || removed.size()>65534 ||
        payload.size()>256*1024-40-2*removed.size())
        throw std::invalid_argument("Invalid world state update");
    Bytes header{0,1,8,1};
    number(header,sequence);
    header.insert(header.end(),{context,4,1,1});
    number(header,static_cast<std::uint32_t>(removed.size()));
    number(header,static_cast<std::uint32_t>(removed.size()));
    for (auto id:removed) {
        header.push_back(static_cast<std::uint8_t>(id>>8));
        header.push_back(static_cast<std::uint8_t>(id));
    }
    number(header,static_cast<std::uint32_t>(payload.size()));
    Bytes bytes;
    bytes.reserve(5+header.size()+payload.size());
    number(bytes,static_cast<std::uint32_t>(header.size()+payload.size()));
    bytes.insert(bytes.end(),header.begin(),header.end());
    bytes.insert(bytes.end(),payload.begin(),payload.end());
    return bytes;
}

std::uint32_t ShedStream::nextSequence() {
    if (replication_==std::numeric_limits<std::uint32_t>::max())
        throw std::overflow_error("State replication sequence exhausted");
    return ++replication_;
}

ShedStream::Bytes ShedStream::initialDirectory(Storage const& storage,Character const& character,
                                                ShedTransport::StockRules const& rules) {
    if (!directory_ || !initial_) return {};
    // Attach fragment 77 without an additional interest ID and fragment count.
    auto record=ShedReplication::summary(storage,character,rules,countSeq_+1);
    if (record.size()<=2 || record[0]!=1 || record[1]!=1)
        throw std::runtime_error("Cannot initialize storage directory");
    ++countSeq_;
    seeded(storage,character);
    return Bytes(record.begin()+2,record.end());
}

void ShedStream::seeded(Storage const& storage,Character const& character) {
    if (std::ranges::all_of(character.storage,[](auto const& town){return town.second.empty();})) {
        hasLists_=true;
        listingSeq_=countSeq_;
        emptyLists_=storage.destinations().size();
    }
    sent_=character.storage;
    initial_=false;
    layoutDue_=true;
}

void ShedStream::requestListing(Storage const& storage,std::string const& key) {
    // Repeated proximity events for an already subscribed town need no
    // reply. The reliable stream also refreshes it after stock changes.
    if (directory_ && storage.destinations().contains(key) && requested_.insert(key).second)
        due_.insert(key);
}

ShedStream::Bytes ShedStream::next(Storage const& storage,Character const& character,
        ShedTransport const& selection,ShedTransport::StockRules const& rules,
        ShedTransport::Bonuses const& bonuses) {
    if (replication_>=std::numeric_limits<std::uint32_t>::max()-4)
        throw std::overflow_error("Storage session sequence exhausted");
    auto wrap=[&](Bytes const& payload) {
        if (payload.empty()) throw std::runtime_error("Cannot encode storage state");
        return envelope(payload,nextSequence(),context_);
    };
    // A close supersedes even a pending refresh. Never republish a stale
    // town when the character walks away during a fragmented update.
    if (!physical_.empty() && physical_!=selection.physical()) {
        auto bundle=wrap(ShedReplication::close(++slotSeq_,slots_));
        if (directory_ && !shown_.empty()) countDue_.insert(shown_);
        physical_.clear();
        shown_.clear();
        slots_=0;
        refreshDue_=layoutDue_=false;
        return bundle;
    }
    if (initial_ || sent_!=character.storage) {
        if (!initial_ && directory_) {
            auto dirty=[&](std::string const& key) {
                countDue_.insert(key);
                if (emptyLists_ || requested_.contains(key)) due_.insert(key);
            };
            for (auto const& [key,old]:sent_) {
                auto now=character.storage.find(key);
                if (now==character.storage.end() || now->second!=old) dirty(key);
            }
            for (auto const& [key,items]:character.storage)
                if (!sent_.contains(key)) dirty(key);
        }
        sent_=character.storage;
        layoutDue_=true;
    }
    bool first=std::exchange(initial_,false);
    if (directory_ && (first || !countDue_.empty())) {
        auto payload=ShedReplication::summary(storage,character,rules,++countSeq_,countDue_);
        countDue_.clear();
        if (!payload.empty()) {
            if (first) seeded(storage,character);
            return wrap(payload);
        }
        // An unknown item weight must never disconnect the local shed.
        directory_=false;
        due_.clear();
    }
    if (!due_.empty() && (selection.physical().empty() || (!layoutDue_ && !refreshDue_))) {
        auto key=due_.extract(due_.begin()).value();
        if (listingSeq_==UINT32_MAX) throw std::overflow_error("Storage listing sequence exhausted");
        auto payload=ShedReplication::listing(storage,character,key,listingSeq_+1,!hasLists_);
        if (!payload.empty()) {
            auto town=character.storage.find(key);
            if (town!=character.storage.end() && !town->second.empty()) hasLists_=true;
            ++listingSeq_;
            return wrap(payload);
        }
    }
    if (selection.physical().empty()) return {};
    if (layoutDue_ || selection.shown()!=shown_) {
        auto bundle=wrap(ShedReplication::layout(storage,character,selection,bonuses,++slotSeq_,slots_));
        if (directory_ && !shown_.empty() && shown_!=selection.shown()) countDue_.insert(shown_);
        auto size=ShedReplication::slots(character,selection);
        if (size) slots_=size;
        physical_=selection.physical();
        shown_=selection.shown();
        layoutDue_=false;
        refreshDue_=true;
        return bundle;
    }
    if (refreshDue_) {
        auto bundle=wrap(ShedReplication::refresh(storage,character,selection,++slotSeq_));
        refreshDue_=false;
        return bundle;
    }
    return {};
}
} // namespace everward
