#pragma once
#include "game/World.hpp"
#include <algorithm>
#include <cmath>

namespace everward {
// Per connection. The rank row comes from the installed MountsMovement table.
// Nothing about a whistle, ride or dash is saved to the character.
class Riding {
public:
    struct Rules {
        double speed{},dash{},capacity{},regen{},drain{}; // speed: on a road
        double offRoad{}; // 0: not known, then the camera leads a ride
        bool valid() const {
            return speed>0 && dash>=1 && speed*dash<=17 && capacity>0 &&
                std::isfinite(capacity) && regen>0 && std::isfinite(regen) &&
                drain>0 && std::isfinite(drain);
        }
    };
    enum class Phase { foot, whistle, ready, mounted };
    enum class Notice { none, pending, cancel, dismount };
    using Tick=std::uint64_t;
    static constexpr Tick hz=World::ticksPerSecond;
    static constexpr unsigned state=1, cooldown=2, permission=16, current=64,
                              maximum=128, delay=256, rates=512|1024, regenMultiplier=4096, mountId=8192;
    void configure(Rules row) {
        *this=Riding{};
        if (row.valid()) { rules_=row; stamina_=row.capacity; }
    }
    Phase phase() const { return phase_; }
    bool mounted() const { return phase_==Phase::mounted; }
    double speed() const { return mounted() ? rules_.speed*(dashing_ ? rules_.dash : 1.) : 0.; }
    double stamina() const { return stamina_; }
    // The dash keys would do something now.
    bool mayDash() const { return mounted() && !spent_ && stamina_>0; }
    // Worn charms, as factors on the speed of the dash.
    struct Charms { double offRoad{1},onRoad{1}; };
    Charms charms{};
    double refillScale() const { return refillScale_; }
    void refillScale(double value, bool publish=true) {
        if (value==refillScale_ || !std::isfinite(value) || value<=0) return;
        refillScale_=value;
        if (publish) dirty_|=regenMultiplier;
    }
    double delaySeconds() const { return double(delay_)/hz; }
    Rules const& rules() const { return rules_; }
    unsigned dirty() const { return dirty_; }
    void published() { dirty_=0; }
    void selectionChanged(bool revoked) {
        dirty_|=mountId;
        if (!revoked) return;
        // Invalidate an outstanding whistle as well as an active ride.
        // Leave stamina and the key edge intact across a re-grant.
        phase_=Phase::foot;
        until_=0;
        dash_=dashing_=seen_=false;
        missing_=0;
        dirty_|=state|permission|cooldown;
    }
    Tick remaining(Tick tick) const { return until_>tick ? until_-tick : 0; }
    Notice input(Tick tick,bool key,bool dash,bool seated,bool eligible,bool partialSeat=false) {
        bool press=key && !key_;
        key_=key;
        dash_=dash;
        lastInput_=tick;
        if (mounted()) {
            if (seated) { seen_=true; missing_=0; }
            if (press || (seen_ && !seated && !partialSeat && ++missing_>=6)) {
                end(tick);
                return Notice::dismount;
            }
        } else if (press && phase_==Phase::whistle) {
            end(tick);
            return Notice::cancel;
        } else if (press && eligible && phase_==Phase::foot && tick>=until_ && rules_.valid()) {
            phase_=Phase::whistle;
            until_=tick+3*hz;
            return Notice::pending;
        }
        return Notice::none;
    }
    bool complete(Tick tick,bool eligible) {
        if (!eligible || phase_!=Phase::ready || tick>=until_) return false;
        phase_=Phase::mounted;
        seen_=false;
        missing_=0;
        dirty_|=state|rates|maximum|current;
        return true;
    }
    void step(Tick tick,bool alive) {
        if ((!alive && phase_!=Phase::foot) || (phase_==Phase::ready && tick>=until_))
            end(tick);
        if (phase_==Phase::whistle && tick>=until_) {
            phase_=Phase::ready;
            until_=tick+5*hz;
            dirty_|=mountId|permission;
        }
        bool held=mounted() && dash_ && tick-lastInput_<=hz;
        if (!held) spent_=false;
        bool was=dashing_;
        dashing_=held && !spent_ && stamina_>0;
        if (dashing_) {
            stamina_-=rules_.drain/hz;
            dirty_|=current;
            if (stamina_<1e-6) {
                stamina_=0; spent_=true; dashing_=false;
                delay_=hz;
                dirty_|=delay;
            }
        } else if (was) {
            delay_=hz;
            dirty_|=delay;
        } else {
            if (delay_) { --delay_; dirty_|=delay; }
            if (!delay_ && stamina_<rules_.capacity) {
                stamina_=std::min(rules_.capacity,stamina_+rules_.regen*refillScale_/hz);
                dirty_|=current;
            }
        }
    }
private:
    void end(Tick tick) {
        dirty_|=cooldown;
        if (phase_!=Phase::whistle) dirty_|=permission|state;
        phase_=Phase::foot;
        until_=tick+hz;
        dash_=false;
    }
    Rules rules_{};
    Phase phase_{};
    Tick until_{},lastInput_{},delay_{};
    double stamina_{};
    double refillScale_{1.};
    unsigned dirty_{},missing_{};
    bool key_{},dash_{},spent_{},dashing_{},seen_{};
};
} // namespace everward
