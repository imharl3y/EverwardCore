#include "game/PlayerMirror.hpp"

#include <algorithm>
#include <cmath>

namespace everward {
namespace {
// Numbers of states as the game has them.
constexpr std::uint16_t strikes=10,ability=8,gathering=9,mounting=20,riding=21,onMount=23,leaving=15;
bool walking(std::uint16_t state) { return state==0 || state==26 || state==27 || state==31; }
// The horse, the only mount this server hands out.
constexpr std::uint32_t horseOnRun=926,horseOn=2374,horseStarts=957,horseRuns=946,horseGallops=954,horseOff=881;
constexpr std::uint32_t horseStands=953,horseOffStanding=2888; // from the names in the game files
}

ShownState const& PlayerMirror::observe(PlayerInputState const& in,PlayerLead const* lead,Now const& now) {
    bool wasLed=std::exchange(led_,lead && lead->leading() && !lead->riding());
    // The keys gave up: their simulation is the best start for the own one.
    if (wasLed && !led_ && lead) { own_=lead->sim(); known_=true; }
    bool press=in.attack && !std::exchange(attack_,in.attack);
    deep_=false;
    if (now.fate!=PlayerLook::Fate::alive) {
        acts_=known_=stowing_=mountKey_=gathers_=false;
        ride_=Ride::none;
        handFor_=0;
        weapon_=now.weapon;
        return show_.falls(in.record,in.seconds,now.fate==PlayerLook::Fate::dead);
    }
    if (show_.state().number==PlayerShow::fallen) {
        // Helped up. Back from the dead there is no such movement.
        if (show_.state().clip==PlayerShow::falling) return show_.rises(in.record,in.seconds);
        show_.handRests(in.record);
    }
    auto busy=[&] { auto n=show_.state().number; return in.riding || acts_ || !now.allowed || now.stowing || n==7 || n==11 || n==PlayerShow::swimming; };
    aims_=aim_.observe(now.weapon,in.seconds,in.aimView,in.attack,!busy());
    if (aim_.aimed()) show_.legs(aim_.legs(false),aim_.legs(true)); else show_.legs(0,0);
    if (in.riding) { acts_=known_=false; rides(in,now); }
    else {
        ride_=Ride::none;
        auto strike=PlayerShow::strikeClip(now.weapon);
        if (in.named && !walking(in.named->state)) {
            show_.named(in.record,in.seconds,in.named->state,in.named->sequence,true);
            acts_=true; struck_=0; gathers_=false;
        } else if (now.gather) {
            // The server starts and ends it, the client names nothing.
            if (std::exchange(gathers_,true)) show_.lasts(in.seconds);
            else show_.named(in.record,in.seconds,gathering,now.gather,true);
            acts_=false;
        } else if (std::exchange(gathers_,false)) { restart(in,now); walks(in,lead,now); }
        else if (in.named && acts_) { acts_=false; restart(in,now); walks(in,lead,now); }
        else if (now.ability) {
            show_.named(in.record,in.seconds,ability,now.ability,true);
            acts_=true; struck_=0;
        } else if (press && strike && !acts_ && !in.aimView && now.allowed && show_.grounded()) {
            // The client does not name the first strike, only those after it.
            show_.named(in.record,in.seconds,strikes,strike,true);
            acts_=true; struck_=0;
        } else if (acts_) {
            struck_+=in.seconds;
            if (in.acting || in.attack || (led_ && lead->striking()) || struck_<actsLate) show_.lasts(in.seconds);
            else { acts_=false; restart(in,now); walks(in,lead,now); }
        } else walks(in,lead,now);
    }
    if (busy()) aims_={};
    show_.poses(in.record,in.seconds,aims_.state && aim_.aimed() ? aim_.pose(in.moving()) : 0);
    hands(in,now);
    show_.wades(in.seconds,deep_ && !acts_ && !in.riding && show_.state().number!=PlayerShow::surfacing,in.moving());
    return show_.state();
}

void PlayerMirror::restart(PlayerInputState const& in,Now const& now) {
    own_.begin(now.body,{},in.yaw,true);
    known_=true;
}

void PlayerMirror::walks(PlayerInputState const& in,PlayerLead const* lead,Now const& now) {
    PlayerSimInput step;
    step.record=in.record; step.seconds=in.seconds; step.yaw=in.yaw;
    step.forward=in.forward; step.right=in.right;
    step.aim=in.aimView; step.stance=in.stance;
    PlayerSim const* sim=&own_;
    if (led_) sim=&lead->sim();
    else {
        if (!now.allowed || !now.map) {
            known_=false;
            show_.stands(in.record,in.seconds,now.weapon);
            return;
        }
        // The body floats where the camera leads it. Others see it swim.
        Stature wader; wader.wades=true;
        if (now.map->water(now.body,wader).swimming) {
            known_=false;
            show_.swims(in.record,in.seconds,in.moving());
            return;
        }
        auto off=[&] { auto p=own_.latest().place; return std::hypot(p.x-now.body.x,p.y-now.body.y,p.z-now.body.z); };
        if (!known_) restart(in,now);
        else if (!own_.climbing() && off()>apart) own_.moveTo(now.body);
        step.jump=in.jump;
        step.dodge=in.dodge; step.offer=now.dodge;
        step.hand=now.hand; step.hand.strike=PlayerHand::Strike::none;
        step.block=in.block && now.hand.guards;
        if (in.traversal && in.ledge && own_.reaches(*in.ledge)) step.ledge=in.ledge;
        if (!own_.takes(step)) restart(in,now);
        if (!own_.apply(step,now.map).mapped) {
            known_=false;
            show_.stands(in.record,in.seconds,now.weapon);
            return;
        }
    }
    deep_=sim->wading();
    if (sim->guarding()) show_.guards(in.record,in.seconds,now.weapon,in.moving());
    else show_.observe(*sim,step,now.weapon);
}

void PlayerMirror::rides(PlayerInputState const& in,Now const& now) {
    auto show=[&](std::uint16_t state,std::uint32_t clip,bool again=false) { show_.named(in.record,in.seconds,state,clip,again); };
    bool key=in.mount && !std::exchange(mountKey_,in.mount);
    if (ride_==Ride::none) {
        ride_=Ride::mounting;
        rideFor_=0; fast_=false;
        mounts_=in.moving() ? PlayerRide::clipLasts : PlayerRide::mounting;
        show(mounting,in.moving() ? horseOnRun : horseOn,true);
        return;
    }
    rideFor_+=in.seconds;
    if (ride_==Ride::mounting) {
        if (rideFor_<mounts_) return void(show_.lasts(in.seconds));
        ride_=Ride::rides;
    }
    bool stands=!in.moving() && now.speed<.3;
    if (ride_==Ride::leaves) return void(show_.lasts(in.seconds));
    if (key) {
        ride_=Ride::leaves;
        return show(leaving,stands ? horseOffStanding : horseOff,true);
    }
    if (stands) return show(onMount,horseStands);
    fast_=now.speed>=(fast_ ? slows : gallops);
    bool slow=in.moving() ? now.speed<3 : now.speed<4;
    show(riding,slow ? horseStarts : fast_ ? horseGallops : horseRuns);
}

// Drawing and putting away play in the upper body, over whatever the legs do.
void PlayerMirror::hands(PlayerInputState const& in,Now const& now) {
    bool stows=now.stowing && !std::exchange(stowing_,now.stowing);
    bool draws=now.weapon!=std::exchange(weapon_,now.weapon) && !now.weapon.empty();
    auto hand=stows ? PlayerShow::stowClip(now.weapon) : draws ? PlayerShow::drawClip(now.weapon) : PlayerShow::HandClip{};
    bool free=!in.riding && !acts_ && !show_.guarding();
    if (show_.state().number==PlayerShow::swimming) { handFor_=0; return; } // the hands swim
    if (aims_.state) { // an aim cuts drawing short, as recorded
        handFor_=0;
        show_.hand(in.record,in.seconds,aims_.state,aims_.clip);
        return;
    }
    if (auto n=show_.state().upper.number; n==36 || n==39) show_.handRests(in.record);
    if (hand.clip && free) {
        show_.hand(in.record,in.seconds,PlayerShow::handState,hand.clip);
        handFor_=hand.seconds;
    } else if (handFor_>0) {
        handFor_-=in.seconds;
        if (handFor_>1e-3 && free) show_.handLasts(in.seconds);
        else { handFor_=0; if (!show_.guarding()) show_.handRests(in.record); }
    }
}

} // namespace everward
