#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace everward {

// A dodge that takes the last stamina leaves the player tired until the
// stamina is full again. The original server tells the client twice: the run
// speed drops, and an effect is on the player. Without them the client thinks
// it has recovered after about 2.4 s and starts dodges the server refuses.
// From 57 recorded cases, all the same. Combat decides who is tired.
class PlayerTired {
public:
    static constexpr unsigned effect=1042;             // ExhaustedState_DodgeDeplete
    static constexpr unsigned usual=10000,slower=8500; // run speed, in ten thousandths
    static constexpr double lasts=10;                  // s, BaseDuration. It always ends sooner

    // Once per world tick. The stamina itself is told in the tick it runs out
    // or is full, the speed one tick later and the effect two ticks later.
    void observe(bool tired,std::uint64_t tick,std::uint16_t record,double seconds) {
        if (tired!=tired_) { tired_=tired; since_=tick; }
        if (tick>since_ && slow_!=tired_) {
            slow_=tired_;
            // The end is a number of the client's own records: 300 ahead at 30
            // records a second, 200 at 20.
            double length=seconds>0 && std::isfinite(seconds) ? std::clamp(seconds,1/120.,.1) : 1/30.;
            if (slow_) until_=static_cast<std::uint16_t>(record+std::lround(lasts/length));
        }
        if (tick>since_+1) shown_=slow_;
    }
    [[nodiscard]] unsigned pace() const { return slow_ ? slower : usual; }
    // The record the effect would end at, nothing while it is not on.
    [[nodiscard]] std::optional<std::uint16_t> until() const {
        return shown_ ? std::optional(until_) : std::nullopt;
    }
    // One change of the light effects in fragment 44/4236: put on or taken off.
    static void change(auto& out,std::optional<std::uint16_t> until,std::uint32_t sequence) {
        out.number(44); out.number(4236); out.byte(2); out.byte(2);
        out.number(1); out.byte(until ? 1 : 0);
        out.fixed(effect,2); out.byte(1); out.number(sequence);
        if (until) out.fixed(*until,8);
    }

private:
    bool tired_{},slow_{},shown_{};
    std::uint64_t since_{};
    std::uint16_t until_{};
};

} // namespace everward
