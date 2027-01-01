#pragma once

#include "game/ClientMotion.hpp"
#include "game/PlayerActions.hpp"
#include "game/PlayerRide.hpp"
#include "game/PlayerSim.hpp"
#include "game/ReplyProbe.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <optional>
#include <string_view>
#include <utility>

namespace everward {

// Decides when the keys of the client lead its body (EVERWARD_MOVEMENT=keys).
// They take over from a player who stands still or walks, and lead while the
// player walks, jumps, falls, dodges, vaults, climbs, guards, aims, strikes
// with nobody near or at one target as large as a human, and rides. Other actions are not
// simulated yet, and of a ride not all is known (observeRide): there the camera
// leads, and the keys come back after it.
class PlayerLead {
public:
    struct Now {
        Vec3 body{};       // the server's own, on checked ground
        Vec3 seen{};       // where the camera puts the player
        Vec3 pace{};       // how fast it says the player goes
        bool grounded{};
        bool swimming{};   // too deep to wade, see afloat()
        bool allowed{};    // alive, in control, no correction or work under way
        PhysicalMap const* map{};
        PlayerDodge dodge{}; // the one a press would start now
        PlayerHand hand{}; // what block and attack do
        bool crowded{};    // more people near than a strike can look at
        RideRow ride{};      // empty: the server has no mount under this player
        RoadMap const* roads{};
        bool mayDash{};      // the mount has stamina
        std::array<PlayerNear,8> around{}; // who stands around a player who strikes
        std::size_t arounds{};
    };
    // Our own limits, not values of the original server.
    static constexpr double rest=.5;       // seconds without keys before taking over
    static constexpr double agree=.35,agreeUp=.4;
    // A longer rest takes over at any distance: the client then comes to the
    // body of the server, as after a correction.
    static constexpr double longRest=2.;
    // A walk takes over as well. The body is a record behind the camera then.
    // The body the camera moves often hovers over rocks, so the ground of the
    // client counts here and at rest. The simulation puts the body down.
    static constexpr double walking=.3,agreeWalking=.7,agreeWalkingUp=.6;
    static constexpr double apart=1.5,apartFor=.5; // the client does not follow
    // Seconds of a fall the client does not have, a hole in our map. On a steep
    // face both slide and the client calls it ground, so they must be apart too.
    static constexpr double falling=.35,fallen=.7;
    static constexpr int lost=3;           // records missing in a row
    static constexpr double wayKnown=.05;  // rad, how wrong the facing of a mount may be
    static constexpr double rideFalls=.25; // s in the air, longer falls of a mount are not measured
    static constexpr double rideStands=.2; // m/s
    // The original looks up to 6 m far for the target of a strike.
    static constexpr double strikeRoom=7;
    static constexpr double actsOn=.3;     // the client ends its clip a little later than we do

    [[nodiscard]] static bool enabled() {
        auto value=std::getenv("EVERWARD_MOVEMENT");
        return value && std::string_view(value)=="keys";
    }

    // Swimming led by the keys fits the one recorded swim. Standing still,
    // swimming back and walking in were never recorded, so it has to be asked for.
    [[nodiscard]] static bool swims() {
        auto value=std::getenv("EVERWARD_SWIMMING");
        return value && std::string_view(value)=="keys";
    }
    PlayerLead() { sim_.swims(swims()); }
    [[nodiscard]] bool swimming() const { return leading_ && !rides_ && sim_.swimming(); }

    // Otherwise the camera leads in deep water. Up to that depth the player
    // walks on the bed.
    [[nodiscard]] static bool afloat(PhysicalMap const& map,Vec3 feet) {
        if (swims()) return false;
        Stature wader; wader.wades=true;
        return map.water(feet,wader).swimming;
    }
    [[nodiscard]] bool leading() const { return leading_; }
    [[nodiscard]] bool riding() const { return leading_ && rides_; }
    [[nodiscard]] double rideSpeed() const { return ride_.speed(); }
    [[nodiscard]] bool dodging() const { return leading_ && !rides_ && sim_.dodging(); }
    [[nodiscard]] bool climbing() const { return leading_ && !rides_ && sim_.climbing(); }
    [[nodiscard]] bool guarding() const { return leading_ && !rides_ && sim_.guarding(); }
    [[nodiscard]] bool striking() const { return leading_ && !rides_ && sim_.striking(); }
    [[nodiscard]] double facing() const { return rides_ ? ride_.facing() : sim_.facing(); }
    // The way the body faces, whoever leads. After a move that turned it in a
    // way only the simulation knows, the simulation tells.
    [[nodiscard]] double turnedTo() const {
        if (rides_ && (leading_ || mounted_)) return ride_.facing();
        return leading_ && footWrong_>.3 ? sim_.facing() : footWay_;
    }
    // On foot, and right after the lead was lost.
    [[nodiscard]] PlayerSim const& sim() const { return sim_; }
    [[nodiscard]] Vec3 feet() const { return latest().place; }
    [[nodiscard]] Stature stature() const { return rides_ ? PlayerRide::stature() : sim_.stature(); }
    [[nodiscard]] PlayerSim::Result const& latest() const { return rides_ ? ride_.latest() : sim_.latest(); }
    [[nodiscard]] std::optional<PlaceReply> reply() const {
        if (!leading_) return {};
        return PlaceReply{latest().record,latest().place};
    }
    // The keys left a body in the air that nobody moves now: how fast it goes
    // up. A rise is not kept: its curve is not gravity and would overshoot.
    [[nodiscard]] std::optional<double> dropped() { return std::exchange(dropped_,std::nullopt); }
    // Why the last lead ended. Empty while the keys lead.
    [[nodiscard]] char const* ended() const { return ended_; }

    void stop(char const* why) {
        still_=walked_=0; settled_.reset(); struck_=actsOn+1;
        if (!leading_) return;
        leading_=false;
        if (!latest().grounded) dropped_=std::min(0.,latest().velocity.z);
        ended_=why;
    }

    // One input record, oldest first. True when the keys lead after it.
    bool observe(PlayerInputState const& in,Now const& now) {
        bool mountKey=in.mount && !mountKey_;
        mountKey_=in.mount;
        if (!in.riding && !riding()) mounted_=gettingOff_=false;
        if (auto why=obstacle(in,now)) { stop(why); mounted_=false; return false; }
        if (!in.riding) follow(in);
        if (in.riding || riding()) {
            if (observeRide(in,now,mountKey)) return true;
            // Not on it yet, or off it: this record is still one on foot.
            if (!leading_ || rides_) return false;
        }
        if (!leading_) {
            // Where a jump, dodge or climb began that the keys did not lead is not known.
            if (in.jump || in.dodge || in.traversal || in.block || in.attack) { still_=walked_=0; settled_.reset(); return false; }
            // The first record of the simulation follows the one that ended the rest.
            bool rested=resting(in,now),walks=underWay(in,now);
            if (!rested && !walks) return false;
            rides_=false;
            if (rested) sim_.begin(now.body);
            else {
                Vec3 pace{now.pace.x,now.pace.y,0};
                if (double way=std::hypot(pace.x,pace.y);way>PlayerSim::run) { pace.x*=PlayerSim::run/way; pace.y*=PlayerSim::run/way; }
                sim_.begin(now.body,pace,in.yaw,true);
            }
            still_=walked_=0;
            leading_=true; ended_=""; dropped_.reset();
            air_=apart_=0;
        }
        PlayerSimInput step;
        step.record=in.record; step.seconds=in.seconds; step.yaw=in.yaw;
        step.forward=in.forward; step.right=in.right; step.jump=in.jump;
        // The key of the dash, still down after the ride, is no dodge.
        dashKey_=dashKey_ && in.dodge;
        step.dodge=in.dodge && !dashKey_; step.offer=now.dodge;
        step.aim=in.aimView; step.stance=in.stance;
        step.hand=now.hand; step.block=in.block;
        step.around=now.around; step.arounds=std::min(now.arounds,step.around.size());
        if (now.crowded) step.hand.strike=PlayerHand::Strike::none;
        step.attack=in.attack && !shoots(in,now);
        if (in.traversal) {
            if (!in.ledge || !sim_.reaches(*in.ledge)) { stop("climb"); return false; }
            step.ledge=in.ledge;
        }
        if (!sim_.takes(step) || (sim_.striking() && now.crowded)) { stop("action"); return false; }
        auto const& r=sim_.apply(step,now.map);
        struck_=sim_.striking() ? 0 : struck_+in.seconds;
        if (!r.mapped) { stop("no known ground"); return false; }
        if (r.skipped>lost) { stop("records lost"); return false; }
        if (!r.grounded && afloat(*now.map,r.place)) { stop("water"); return false; }
        return near(in,now,r);
    }

private:
    // Is the client where the keys put it?
    bool near(PlayerInputState const& in,Now const& now,PlayerSim::Result const& r) {
        // The camera's distance is a guess and often wrong. Only a player who
        // is off its line of sight as well is really somewhere else.
        double off=std::min(distance(now.seen,r.place),offView(in,r.place));
        air_=!r.grounded && r.velocity.z<0 && in.onGround && off>fallen ? air_+in.seconds : 0;
        if (air_>falling) { stop("client on the ground"); return false; }
        bool together=off<=apart;
        apart_=in.zoom || together ? 0 : apart_+in.seconds;
        if (apart_>apartFor) { stop("client elsewhere"); return false; }
        return true;
    }
    // The way the body faces on foot, whoever leads: it turns to the view while it runs.
    void follow(PlayerInputState const& in) {
        constexpr double turns=12.06; // of PlayerSim
        if ((in.dodge && !dashKey_) || in.traversal || in.acting || in.attack || in.ability || in.block || in.jump) footWrong_=std::numbers::pi;
        else if (in.moving()) {
            double keeps=std::exp(-turns*in.seconds);
            footWay_=in.yaw-std::remainder(in.yaw-footWay_,2*std::numbers::pi)*keeps;
            footWrong_*=keeps;
        }
    }
    // A record on a mount. The keys lead on from a player who led on foot, and
    // take over like there. False with the keys still leading: on foot.
    bool observeRide(PlayerInputState const& in,Now const& now,bool mountKey) {
        if ((!now.ride || !now.roads) && !gettingOff_) { stop("riding"); mounted_=false; return false; }
        if (in.riding && !mounted_) {
            // The flag comes one record before the rider gets on.
            mounted_=gettingOn_=true; gettingOff_=rides_=false;
            return false;
        }
        if (std::exchange(gettingOn_,false)) {
            bool stood=std::hypot(sim_.latest().velocity.x,sim_.latest().velocity.y)<.05;
            bool ahead=in.forward>0 && !in.right;
            if (leading_ && (!sim_.latest().grounded || (in.moving() ? !ahead : !stood))) stop("mounting");
            ride_.begin(leading_ ? sim_.latest().place : now.body,0,footWay_);
            wrong_=footWrong_;
            wrongSpeed_=17; // of Riding, no mount is faster
            if (leading_ && in.moving()) ride_.clip(PlayerRide::clipOn);
            else ride_.hold(PlayerRide::mounting);
            rides_=true;
            if (leading_ && wrong_>wayKnown && in.moving()) { stop("way not known"); return false; }
        }
        if (gettingOff_ && !ride_.held()) {
            if (in.riding) { gettingOff_=false; stop("dismount"); return false; }
            if (!leading_) return false;
            auto place=ride_.latest().place;
            double way=ride_.facing(),goes=ride_.speed()>rideStands ? PlayerSim::run : 0;
            rides_=false; dashKey_=in.dodge;
            sim_.begin(place,{-std::sin(way)*goes,std::cos(way)*goes,0},way,true);
            footWay_=way; footWrong_=wrong_;
            return false;
        }
        if (!gettingOff_ && (mountKey || !in.riding)) {
            gettingOff_=true;
            bool stands=ride_.speed()<=rideStands && !in.moving();
            // Seen with the forward key only, and not from a mount just starting.
            bool runs=mountKey && in.forward>0 && ride_.speed()>PlayerRide::midSpeed;
            if (leading_ && ((!stands && !runs) || ride_.held())) { stop("dismount"); return false; }
            if (leading_ && runs) ride_.clip(PlayerRide::clipOff);
            // Without the key the flag goes off in the third record of it.
            else ride_.hold(PlayerRide::dismounting-(in.riding ? 0 : 2*in.seconds));
        }
        auto place=leading_ ? ride_.latest().place : now.body;
        auto ground=now.roads ? now.roads->at(place) : RoadMap::Ground::unknown;
        if (leading_ && !gettingOff_) {
            if (ground==RoadMap::Ground::unknown) { stop("settlement"); return false; }
            if (now.map->water(place).wet) { stop("water"); return false; }
            if (in.moving() && !ride_.held() && wrong_>wayKnown) { stop("way not known"); return false; }
        }
        bool turns=in.moving() && !ride_.held();
        double before=ride_.speed();
        if (!leading_) ride_.moveTo(place);
        // Before this record: what the keys would take over from.
        bool known=!leading_ && !gettingOff_ && !ride_.held() && wrong_<=wayKnown && wrongSpeed_<=rideStands &&
                   ground!=RoadMap::Ground::unknown && !now.map->water(place).wet;
        bool rested=!leading_ && resting(in,now),walks=!leading_ && underWay(in,now);
        bool takes=known && (walks || (rested && before<=rideStands));
        auto const& r=ride_.apply({in.record,in.seconds,in.yaw,in.forward,in.right,in.dash && now.mayDash},
                                  now.ride,ground,leading_ || takes ? now.map : nullptr);
        if (turns) wrong_*=PlayerRide::keeps(before,in.seconds);
        if (!ride_.held()) wrongSpeed_=std::max(0.,wrongSpeed_-PlayerRide::brake*in.seconds);
        if (!leading_) {
            // Only followed, for its facing and speed.
            if (!takes || !r.mapped) { ride_.moveTo(now.body); return false; }
            still_=walked_=0;
            leading_=true; ended_=""; dropped_.reset();
            air_=apart_=0;
            return true;
        }
        if (!r.mapped) { stop("no known ground"); return false; }
        if (r.skipped>lost) { stop("records lost"); return false; }
        if (ride_.airborne()>rideFalls) { stop("riding fall"); return false; }
        return near(in,now,r);
    }
    [[nodiscard]] static double distance(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
    // How far a place is from where the player can be at any camera distance.
    [[nodiscard]] static double offView(PlayerInputState const& in,Vec3 p) {
        ClientView view; view.camera=in.camera; view.yaw=in.yaw; view.pitch=in.pitch;
        auto a=ClientMotion::feet(view,.8),b=ClientMotion::feet(view,10.);
        Vec3 way{b.x-a.x,b.y-a.y,b.z-a.z};
        double along=((p.x-a.x)*way.x+(p.y-a.y)*way.y+(p.z-a.z)*way.z)/(way.x*way.x+way.y*way.y+way.z*way.z);
        along=std::clamp(along,0.,1.);
        return distance(p,{a.x+along*way.x,a.y+along*way.y,a.z+along*way.z});
    }
    // Shots change nothing about the walk of a player who aims, ten cases.
    [[nodiscard]] static bool shoots(PlayerInputState const& in,Now const& now) { return now.hand.aims && in.aimView; }
    [[nodiscard]] char const* obstacle(PlayerInputState const& in,Now const& now) const {
        if (!now.allowed || !now.map) return "not in control";
        if (now.swimming) return "water";
        bool strikes=leading_ && (sim_.striking() || (now.hand.strike!=PlayerHand::Strike::none && !now.crowded));
        if (in.ability || (in.attack && !strikes && !shoots(in,now)) || (in.block && !now.hand.guards && !now.hand.aims) ||
            (in.acting && !(leading_ && (sim_.striking() || struck_<=actsOn)))) return "action";
        if (in.stick) return "controller";
        return nullptr;
    }
    bool resting(PlayerInputState const& in,Now const& now) {
        bool close=std::hypot(now.seen.x-now.body.x,now.seen.y-now.body.y)<=agree &&
                   std::abs(now.seen.z-now.body.z)<=agreeUp;
        // A place that still glides belongs to a player still slowing down.
        bool steady=settled_ && std::hypot(now.seen.x-settled_->x,now.seen.y-settled_->y)<.02 &&
                    std::abs(now.seen.z-settled_->z)<.02;
        settled_=now.seen;
        still_=!in.moving() && !in.zoom && (now.grounded || (close && in.onGround)) && steady ? still_+in.seconds : 0;
        return still_>=(close ? rest : longRest);
    }
    bool underWay(PlayerInputState const& in,Now const& now) {
        bool close=std::hypot(now.seen.x-now.body.x,now.seen.y-now.body.y)<=agreeWalking &&
                   std::abs(now.seen.z-now.body.z)<=agreeWalkingUp;
        walked_=in.moving() && !in.zoom && in.onGround && close ? walked_+in.seconds : 0;
        return walked_>=walking;
    }

    PlayerSim sim_{};
    PlayerRide ride_{};
    bool rides_{};        // ride_ has the body, not sim_
    bool mounted_{};      // the client rides, whoever leads
    bool gettingOn_{},gettingOff_{},mountKey_{},dashKey_{};
    // How far off the facing and speed of ride_ may be, and the facing on foot.
    double wrong_{std::numbers::pi},wrongSpeed_{};
    double footWay_{},footWrong_{std::numbers::pi};
    bool leading_{};
    char const* ended_="";
    double still_{},walked_{},air_{},apart_{};
    double struck_{actsOn+1}; // seconds since a strike the keys led
    std::optional<Vec3> settled_{};
    std::optional<double> dropped_{};
};
} // namespace everward
