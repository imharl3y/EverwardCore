#include "game/PlayerActions.hpp"
#include "game/World.hpp"

#include <algorithm>

namespace everward {
namespace {
constexpr std::uint64_t hz=World::ticksPerSecond;
// Same limit after which ClientMotion treats camera reports as stale.
constexpr std::uint64_t silence=hz;

PlayerActionKind kindOf(std::uint16_t state) {
    switch (state) {
    case 7: return PlayerActionKind::dodge;
    case 8: return PlayerActionKind::ability;
    case 10: return PlayerActionKind::attack;
    default: return PlayerActionKind::none;
    }
}
} // namespace

std::string_view nameOf(PlayerActionKind k) {
    constexpr std::string_view names[]{"none","dodge","attack","ability","traverse","other"};
    return names[static_cast<unsigned>(k)];
}
std::string_view nameOf(PlayerActionPhase p) {
    constexpr std::string_view names[]{"none","active","startup","contact","recovery"};
    return names[static_cast<unsigned>(p)];
}
std::string_view nameOf(PlayerActionEnd e) {
    constexpr std::string_view names[]{"none","completed","replaced","lost","cancelled"};
    return names[static_cast<unsigned>(e)];
}

void PlayerActionRuntime::begin(PlayerActionKind kind,PlayerInputState const& in,std::uint64_t tick) {
    if (action_) end_=PlayerActionEnd::replaced;
    action_={kind,in.named ? in.named->state : std::uint16_t{},in.record,
             in.named ? in.named->sequence : 0u,tick,in.yaw,in.named.has_value()};
    timeline_.reset();
    ++count_;
}

void PlayerActionRuntime::cancel(PlayerActionEnd why) {
    if (action_) end_=why;
    action_={};
    timeline_.reset();
}

void PlayerActionRuntime::observe(PlayerInputState const& in,std::uint64_t tick) {
    heard_=tick;
    // The action flag stays clear during a dodge, so the key starts it.
    const bool dodge=in.dodge && !dodging_;
    dodging_=in.dodge;
    if (dodge) dodgeAt_=tick+1;
    if (in.ability) abilityAt_=tick+1;
    if (in.attack) attackAt_=tick+1;
    const bool began=in.acting && !acting_;
    acting_=in.acting;
    if (in.traversal && !in.acting) {
        if (action_.kind!=PlayerActionKind::traverse) begin(PlayerActionKind::traverse,in,tick);
        return;
    }
    if (in.named) {
        auto kind=kindOf(in.named->state);
        if (kind!=PlayerActionKind::none) return begin(kind,in,tick);
        // States such as 26, 27 and 31 are locomotion. The action is over
        // even though this last record still carries the action flag.
        if (in.named->state) return cancel(PlayerActionEnd::completed);
        if (in.named->sequence && !action_) return begin(PlayerActionKind::other,in,tick);
        return;
    }
    if (dodge && !in.acting) {
        if (action_.kind!=PlayerActionKind::dodge) begin(PlayerActionKind::dodge,in,tick);
        return;
    }
    if (!in.acting) {
        if (action_.kind!=PlayerActionKind::dodge) cancel(PlayerActionEnd::completed);
        return;
    }
    if (!began) return;
    // The first action after locomotion is not named. The most recent key
    // tells its kind. An attack can start on release, so keep it for a second.
    auto latest=std::max({dodgeAt_,abilityAt_,attackAt_});
    auto kind=!latest || tick+1-latest>hz ? PlayerActionKind::other :
              latest==dodgeAt_ ? PlayerActionKind::dodge :
              latest==abilityAt_ ? PlayerActionKind::ability : PlayerActionKind::attack;
    begin(kind,in,tick);
}

void PlayerActionRuntime::step(std::uint64_t tick) {
    if (action_.kind==PlayerActionKind::dodge && !acting_ && elapsed(tick)>=dodgeTicks)
        cancel(PlayerActionEnd::completed);
    if (action_ && tick>heard_ && tick-heard_>silence) {
        cancel(PlayerActionEnd::lost);
        acting_=false;
    }
}

bool PlayerActionRuntime::timeline(Timeline const& t) {
    if (!action_ || t.contact<action_.started || t.contactEnd<t.contact || t.end<t.contactEnd) return false;
    timeline_=t;
    return true;
}

PlayerActionPhase PlayerActionRuntime::phase(std::uint64_t tick) const {
    if (!action_) return PlayerActionPhase::none;
    if (!timeline_) return PlayerActionPhase::active;
    if (tick<timeline_->contact) return PlayerActionPhase::startup;
    return tick<=timeline_->contactEnd ? PlayerActionPhase::contact : PlayerActionPhase::recovery;
}
} // namespace everward
