#pragma once
#include "game/Battle.hpp"
#include <algorithm>
#include <chrono>

namespace everward {
// An earlier checkpoint request still goes through the normal lease,
// safe-position, outstanding-combat and single-writer gates.
class WorldSaveSchedule {
public:
    using Clock=std::chrono::steady_clock;
    struct Changes {
        std::uint64_t trades{}, transfers{}, quests{};
        CombatId kills{}, nextBag{};
        std::size_t drops{};
        bool operator==(Changes const&) const = default;
    };
    void start(Clock::time_point now,Changes value) {
        using namespace std::chrono;
        observed_=value;
        earliest_=now+seconds(3);
        due_=now+seconds(15);
    }
    bool due(Clock::time_point now,Changes value) {
        using namespace std::chrono;
        if (value!=observed_) {
            observed_=value;
            // Coalesce a burst without sliding the deadline indefinitely.
            due_=std::min(due_,std::max(earliest_,now+milliseconds(500)));
        }
        return now>=due_;
    }
    void retry(Clock::time_point now) {
        earliest_=due_=now+std::chrono::seconds(1);
    }
private:
    Changes observed_{};
    Clock::time_point earliest_{}, due_{};
};
} // namespace everward
