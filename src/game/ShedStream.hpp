#pragma once

#include "game/Character.hpp"
#include "game/ShedReplication.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace everward {
// Pending type-8 values. Callers merge individual changed fields (including
// inventory slot deltas) before replacing a fragment. Events and removals
// stay on the ordered send path and never enter this replaceable set.
class WorldUpdates {
public:
    using Bytes=ShedReplication::Bytes;
    void set(std::uint16_t interest,std::uint16_t slot,Bytes fragment);
    [[nodiscard]] bool contains(std::uint16_t interest) const { return records_.contains(interest); }
    [[nodiscard]] bool contains(std::uint16_t interest,std::uint16_t slot) const;
    void erase(std::uint16_t interest) { records_.erase(interest); }
    [[nodiscard]] bool empty() const { return records_.empty(); }
    [[nodiscard]] Bytes take(std::size_t budget=32*1024);
private:
    struct Record {
        std::vector<std::pair<std::uint16_t,Bytes>> fragments;
        std::size_t size{};
    };
    std::map<std::uint16_t,Record> records_;
};

// Per authenticated connection. Layouts and refreshes share one ordered
// reliable channel. The sender pulls only as the window permits.
class ShedStream {
public:
    using Bytes=ShedReplication::Bytes;
    explicit ShedStream(std::uint8_t context,bool directory=true);
    static Bytes envelope(Bytes const& payload,std::uint32_t sequence,std::uint8_t context,
                          std::span<std::uint16_t const> removed={});
    void remove(std::uint16_t interest);
    bool retiring(std::uint16_t interest) const { return retiring_.contains(interest); }
    // Called only at send boundaries. A removal is an exclusive Carrier run.
    Bytes removals();
    bool layoutSent(std::string const& physical) const {
        return !physical.empty() && physical_==physical && shown_==physical && !layoutDue_ && refreshDue_;
    }
    Bytes publish(WorldUpdates& values) { return envelope(values.take(),nextSequence(),context_); }
    Bytes publish() { return publish(updates); }
    Bytes next(Storage const&,Character const&,ShedTransport const&,
               ShedTransport::StockRules const&,ShedTransport::Bonuses const&);
    std::uint32_t nextSequence();
    WorldUpdates updates;
    void invalidate() { layoutDue_=true; }
    void requestListing(Storage const& storage,std::string const& key);
    Bytes initialDirectory(Storage const&,Character const&,ShedTransport::StockRules const&);
    std::size_t listingCount() const { return emptyLists_ ? emptyLists_ : requested_.size(); }
private:
    void seeded(Storage const&,Character const&);
    std::set<std::uint16_t> retiring_;
    std::vector<std::uint16_t> pending_,inFlight_;
    std::uint8_t context_;
    std::uint32_t replication_{1}, countSeq_{2}, slotSeq_{3};
    std::string physical_,shown_;
    decltype(Character::storage) sent_;
    std::size_t slots_{};
    bool directory_;
    std::set<std::string> requested_,due_,countDue_;
    std::size_t emptyLists_{};
    std::uint32_t listingSeq_{3};
    bool initial_{true},layoutDue_{},refreshDue_{},hasLists_{};
};
} // namespace everward
