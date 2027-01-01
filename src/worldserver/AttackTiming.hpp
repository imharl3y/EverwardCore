#pragma once

#include "game/PlayerActions.hpp"
#include <algorithm>
#include <cstdint>

namespace everward {
// Only classifies the press. The server tick still gates the actual
// contact, cooldown and damage. Frame durations may vary within a batch.
struct AttackHold {
    std::uint16_t last{};
    double seconds{};

    double observe(std::uint16_t record,double duration,double serverElapsed) {
        auto count=static_cast<std::uint16_t>(record-last);
        if (count && count<0x8000) {
            last=record;
            // Never credit a skipped record with an assumed duration.
            // When timing is absent retain the earlier host's 20 Hz fallback.
            if (count==1) seconds+=duration>0 && duration<=.25 ? duration : .05;
        }
        return std::max(serverElapsed,seconds);
    }
};

// The movement runtime owns action identity. Publish the server's window
// to that action only, even when input batches include several starts.
struct AttackWindow {
    std::uint16_t first{},release{};
    std::uint64_t start{},contact{},last{},end{};
    bool publish(PlayerActionRuntime& runtime) const {
        auto const& action=runtime.current();
        if (action.kind!=PlayerActionKind::attack || action.started>contact ||
            static_cast<std::uint16_t>(action.record-first)>static_cast<std::uint16_t>(release-first))
            return false;
        return runtime.timeline({contact,last,end});
    }
};
} // namespace everward
