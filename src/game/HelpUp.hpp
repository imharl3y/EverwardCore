#pragma once

#include "game/Battle.hpp"
#include "game/World.hpp"

#include <cstdint>
#include <optional>

namespace everward {

// One player helps another up by holding the interact key. Nobody was ever
// recorded doing it. The times and the share are those of the game's files,
// but not at which end of the hold the client names the fallen player. So the
// key itself is measured, from when it went down.
class HelpUp {
public:
    using Tick=std::uint64_t;
    static constexpr unsigned kind=30;    // RevivePlayerOption
    static constexpr double holds=3;      // s, the same option
    static constexpr double share=.5;     // of the full health, HelpUpHealthPct
    // Ours, not of the original server.
    static constexpr double reach=4;      // m between the two
    static constexpr double early=.25;    // s the client's clock may be ahead of this one
    static constexpr double remembers=.5; // s after letting go that a hold still counts
    static constexpr double silent=.5;    // s without input that count as letting go
    enum class Step : std::uint8_t { idle,holding,done,dropped };

    // Every input frame of the helper, with the tick it came in.
    void key(bool down,Tick now) {
        if (down) { if (!since_ || seconds(last_,now)>silent) since_=now; last_=now; }
        else if (since_) { length_=seconds(*since_,now); ended_=now; since_.reset(); }
    }
    [[nodiscard]] double held(Tick now) const {
        return since_ ? seconds(*since_,now) : ended_ && seconds(*ended_,now)<=remembers ? length_ : 0;
    }
    // Gear of either player can shorten the hold.
    void begin(CombatId target,Tick now,double seconds=holds) {
        target_=target; needs_=seconds;
        full_=held(now)>=needs_-early;
    }
    void drop() { target_=0; }
    [[nodiscard]] CombatId target() const { return target_; }
    // Able: both are still there, near, and one up and one down.
    Step step(bool able,Tick now) {
        if (!target_) return Step::idle;
        auto end=[&](Step how) { target_=0; return how; };
        if (!able) return end(Step::dropped);
        if (full_ || held(now)>=needs_) return end(Step::done);
        return since_ && seconds(last_,now)<=silent ? Step::holding : end(Step::dropped);
    }
private:
    static double seconds(Tick from,Tick to) { return to>from ? static_cast<double>(to-from)/World::ticksPerSecond : 0; }
    CombatId target_{};
    double needs_{holds};
    bool full_{}; // the client named the target when its bar was full
    std::optional<Tick> since_{},ended_{};
    Tick last_{};
    double length_{};
};

} // namespace everward
