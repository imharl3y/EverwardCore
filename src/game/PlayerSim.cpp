#include "game/PlayerSim.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
// Fitted to recordings of the original server, 1/20 and 1/30 s records only.
constexpr double startSeconds=.275;    // from rest to full speed, in a straight line
constexpr double steerSeconds=.3;      // a start still steers this way so long
constexpr double startState=1.35;      // then the start clip ends and the body follows the view at once
constexpr double turnRate=12.06;       // 1/s, share of the turn left is exp(-rate*t)
constexpr double blendDiagonal=.05,blendStraight=.1;
constexpr double longStop=PlayerSim::run/.3,shortStop=24,walkChange=24; // m/s2
constexpr double longStopState=1.35,shortStopState=.533;
constexpr double stopHolds=.1;         // new keys wait until a stop is this old
constexpr double fullRun=5.04/PlayerSim::run; // slower than this a run ends in the short stop
constexpr double stanceRun=.85;        // stance bit 3 clear
// Turning about from a run to one side into a run to the other. A clip of its
// own: the body runs on the old way, stops, and then runs the new way. Metres
// gone after each 1/30 s, the mean of four recorded turns, at full run speed.
constexpr std::array<double,10> aboutWay{0,.240,.457,.637,.757,.840,.903,.940,.962,.977};
constexpr double aboutSeconds=1/3.;    // then the keys held at that moment decide
constexpr double aboutFrame=1/30.;     // the first record plays no more than this, seen at 1/20
constexpr double aboutSpeed=1.5;       // INFERRED, m/s: 1.8 turned about, 1.0 did not
constexpr double halfTurn=2.75;        // body faces motion: wider turns all go left
// Guards, 14 recorded ones on the move.
constexpr double guardLeast=.35;       // a shorter press still guards this long, two cases
// Strikes. How long the button makes one heavy, and when a charged one starts
// by itself, a frame before the time in the file, five cases.
constexpr double strikeHeavy=1/3.,strikeCharged=2/3.-1/30.;
constexpr double strikeFrame=1/30.;
// A target. The body reaches it on a smooth step, 11 cases.
constexpr double pullLasts=.2;
constexpr double pullTurns=.4;         // share of the turn to it left that goes in 1/30 s
constexpr double pullSure=25*std::numbers::pi/180; // the recorded targets were up to 19 degrees off
constexpr double pullSpare=.7;         // m, ESTIMATE: this near the edge of the reach it is not clear who counts
constexpr double pullLevel=1;          // m, ESTIMATE: nobody recorded stood higher or lower
constexpr double pullLast=.6;          // s, no strike of the files looks for one later
constexpr double pullFollows=1;        // m, our own limit: further in one record is somebody else
constexpr double strikeTouches=1.05;   // m, from middle to middle: a clip stopped 1.0 m from two human targets
constexpr double chargeSlows=9,strikeSlows=15; // m/s2, what is left of a run
constexpr double strikeKeeps=std::numbers::pi/4; // of a run further off the way the body faces nothing is left
// Water. The depths are compared in the client, and the state sent in two
// recordings changes there. Less than this does not change a run.
constexpr double wadeFrom=.9;          // m over the feet
constexpr double wadeSlows=12;         // m/s2 on the way in, fitted to one entry, checked on another
constexpr double wadeStarts=20;        // m/s2 from rest, INFERRED: of the action list, none recorded
constexpr double wadeLeaves=.7333;     // s the slow run goes on ashore, then full speed at once. One case
// Swimming: the body goes the way it faces and turns slowly to the keys. Speed
// and turn fit the one recorded swim within 2 cm over 2 s. The rest is of the
// client's action list only. Without keys it stops at the same rate, INFERRED.
constexpr double swimStarts=3,swimStops=130,swimTurns=3.16;
constexpr double wadeSettles=.5;       // INFERRED, s: out after .4 the run started anew, after 7 it stayed slow
// Dodges, 182 recorded ones.
constexpr double dodgeLasts=.5;
constexpr double dodgeKeeps=.23,dodgeChains=.45; // a second press counts from here, and starts from here
constexpr double dodgeTurns=1/15.,dodgeHolds=1/6.; // turns fast, then not at all, then slowly
constexpr double dodgeTired=.1;        // from here the one that empties the stamina is slower
constexpr double dodgeHigh=.6;         // m over the ground, more slows a light one in the air, three cases
constexpr double dodgeInAir=.5/1.15;
constexpr double quarter=std::numbers::pi/2;
// Steps, vaults and climbs, 30 recorded ones. The clips are in PlayerClimb.hpp.
constexpr double climbUnder=.02;       // m, the feet end this much lower than the numbers say
constexpr double stepRises=.100000003; // s, a step only rises until its height fits, 12 of 13 cases. The client's
                                       // times are floats: three of 1/30 are over, two of 1/20 are not
constexpr double stepNear=.05;         // ours, m under the edge: the way up is over
constexpr double climbDrop=.65;        // m, HeightToGround of the action list
constexpr double climbReach=.35;       // ours, m of doubt about the place of the body
// Off the ground.
constexpr double gravity=9.81;
constexpr double fallState=.15;        // shorter drops never leave the run
constexpr double lowFall=.5;           // INFERRED, m: .25 m cost no speed, .98 m did
constexpr double shortFall=.5;         // INFERRED: between .45 s (short landing) and .65 s (long one)
constexpr double jumpWaits=.1333,jumpRises=.3167; // the feet leave the ground late
constexpr double jumpUp=5.5,jumpSlows=15; // height t s after leaving: 5.5 t - 7.5 t2
constexpr double standWaits=.28,standRises=.28,standUp=8.4,standSlows=30; // from rest, two jumps
constexpr double standFalls=17;        // m/s2 back to the height it left, the same two
constexpr double slowWait=2.95,slowFlight=3.6; // m/s, a jump from a slow run, four and six of them
constexpr double slowRun=4.1;          // 3.9 along the keys jumped slowly, 4.4 did not
constexpr double slowWalk=.9;          // INFERRED, share of a walk's speed: 1 did not, .4 back did
constexpr double heldRun=2,heldFor=.1; // INFERRED, m/s made good and seconds: held at an obstacle
constexpr double hand=.25;             // share of the speed that follows keys and view at once, few flights
constexpr double airLoses=.5;          // s, without keys the speed drains, 58 jumps of the client in two runs
constexpr double looseWaits=.05;       // s after the keys, the same jumps
constexpr double momentumTurns=1.1;    // 1/s, the rest turns after them
constexpr double jumpLeast=.5;         // a jump on higher ground does not land before this
constexpr double jumpNear=.25;         // m under the feet that count as ground then. Seen: .22 landed, .35 did not
constexpr double landingLasts=.1333;   // a landing keeps the motion of the flight
constexpr double landingStop=50;       // m/s2, keys let go at or soon after a jump's landing, two cases
constexpr double jumpAgain=.0667;      // no jump starts so soon after a landing, five of six cases
constexpr double recovers=.25,recovering=.84; // the run ahead after a landing is slower at first
constexpr double deepJump=3.5;         // INFERRED, m under the top: 2.4 kept the speed, 5.2 did not
constexpr double airControl=4;         // m/s2, from .4 to 1.1 rad/s of turning in falls
constexpr double landSlowing=52;       // m/s2 for the one record of a long landing
// Frame times. Recordings only hold 1/30 and 1/20, and 0 while loading.
constexpr double longestFrame=.1;      // a guard of ours, twice the longest one recorded
constexpr double slack=1e-3;
constexpr double aside=1e-6;           // makes a sweep down slide on at a contact, not end there
constexpr double stepHeight=.30;       // of PhysicalMap
constexpr double restSeconds=.5;       // ours: how often a body at rest looks at the map again
constexpr double middleSize=.005;      // ours: so near to an edge the middle still counts as on it
constexpr double edgeGap=.03;         // ours: still on the edge it slides over
constexpr double bears=.5;             // see carried(). A slope of 45 degrees, the steepest one to stand on

double wrap(double a) { return std::remainder(a,2*std::numbers::pi); }

// The body of the game's own player file: .41 m wide on each side, and 70
// degrees for what its round foot touches. Our solids are not to the
// centimetre those of the original, so where that does not fit, right at a
// wall, the body takes the width of our map's walkers until it does.
constexpr Stature wide{.41,.342,true},narrow{Stature{}.radius,wide.footing,true};

// Leaning on something too steep to stand on is no fall while the body does
// not drop. The original goes on running there. A wall carries nothing: push
// the body down and see how much of the way the surface takes. That share is
// the square of the upward part of its normal.
bool carried(PhysicalMap const& map,Kinematics const& body,double sinking,double dt) {
    if (!body.blocked || body.ceiling || sinking>=gravity*fallState) return false;
    constexpr double down=1;
    try {
        auto probe=map.advance({body.feet,{aside,0,-down},false,false,false,{},body.stature},PhysicalMap::Descent::freeFall,dt);
        return probe.grounded || body.feet.z-probe.feet.z<(1-bears)*(down+gravity*dt)*dt;
    } catch (SolidOverlap const&) { return false; }
}
} // namespace

void PlayerSim::begin(Vec3 place) { begin(place,{},facing_,true); }

void PlayerSim::begin(Vec3 place,Vec3 velocity,double yaw,bool grounded) {
    bool swims=swims_;
    *this={};
    swims_=swims;
    latest_.place=place;
    latest_.velocity=velocity;
    facing_=std::isfinite(yaw) ? wrap(yaw) : 0;
    double s=std::sin(facing_),c=std::cos(facing_);
    forward_=velocity.y*c-velocity.x*s;
    right_=velocity.x*c+velocity.y*s;
    latest_.grounded=grounded;
    if (!grounded) {
        // As if it fell from where this speed began.
        fallSpeed_=velocity.z;
        double fell=std::max(0.,-velocity.z/gravity);
        air_=std::max(fallState,fell);
        airFrom_=place.z+gravity*fell*fell/2;
    } else sinking_=std::max(0.,-velocity.z);
    if (std::hypot(forward_,right_)<=.25) { forward_=right_=0; return; }
    // Already under way: past the start, the keys decide the rest.
    mode_=Mode::run;
    age_=startState;
}

void PlayerSim::moveTo(Vec3 place) {
    latest_.place=place;
    rested_=-1;
    // An answer to the last record must not name the old place.
    if (count_) history_[(count_-1)%kept].place=place;
}

std::optional<Vec3> PlayerSim::at(std::uint16_t record) const {
    for (std::size_t i=0;i<std::min(count_,kept);++i)
        if (auto const& s=history_[(count_-1-i)%kept];s.record==record) return s.place;
    return {};
}

Vec3 PlayerSim::heading() const {
    double s=std::sin(facing_),c=std::cos(facing_);
    return {right_*c-forward_*s,forward_*c+right_*s,0};
}

// Always runs to its end. Other keys, or none, change nothing before that.
void PlayerSim::turnAbout(PlayerSimInput const& in,double dt) {
    auto way=[](double t) {
        double at=std::clamp(t/aboutFrame,0.,static_cast<double>(aboutWay.size()-1));
        auto i=std::min(static_cast<std::size_t>(at),aboutWay.size()-2);
        return std::lerp(aboutWay[i],aboutWay[i+1],at-static_cast<double>(i));
    };
    double played=age_>0 ? dt : std::min(dt,aboutFrame);
    turn(in.yaw,dt);
    forward_=0;
    right_=aboutRight_*(way(age_+played)-way(age_))/dt;
    age_+=played;
}

void PlayerSim::toward(double forward,double right,double most) {
    double a=forward-forward_,b=right-right_,gap=std::hypot(a,b);
    if (gap<=most || gap<1e-9) { forward_=forward; right_=right; return; }
    forward_+=a*most/gap;
    right_+=b*most/gap;
}

void PlayerSim::turn(double yaw,double seconds) {
    facing_=wrap(facing_+wrap(yaw-facing_)*(1-std::exp(-turnRate*seconds)));
}

PlayerSim::Want PlayerSim::want(PlayerSimInput const& in) const {
    int f=std::clamp(in.forward,-1,1),r=std::clamp(in.right,-1,1);
    if (!f && !r) return {};
    double n=std::hypot(f,r);
    Want w{f/n,r/n,0,true,true};
    if (in.pace>0 && std::isfinite(in.pace)) w.speed=in.pace;
    else if (guard_.on) w.speed=guarded;
    else if (in.aim && !in.hand.guards) w.speed=aimed; // a refused guard slows nothing
    else if (!(in.stance&1)) w.speed=mayNotRun;
    else if (f<0 && !in.faceMotion) w.speed=back;
    else {
        double haste=in.haste>0 && std::isfinite(in.haste) ? in.haste : 1;
        w.speed=run*haste*(in.stance&8 ? 1 : stanceRun);
        w.walk=false;
    }
    // INFERRED for walks that are faster elsewhere, backwards for one.
    if (wading_) w.speed=std::min(w.speed,wade);
    return w;
}

// Is the water deep enough to slow the body? Only a body on the ground wades.
void PlayerSim::sound(PhysicalMap const& map) {
    auto const& p=latest_.place;
    auto water=map.water(p,stature());
    if (swims_) {
        swimming_=water.swimming && !climb_.clip;
        if (swimming_) {
            // Also with the feet on the bed: the client asks for the depth only.
            latest_.grounded=false;
            jump_=landing_=-1;
            air_=sinking_=fallSpeed_=0;
            leaves_=0;
        } else if (swam_) leaves_=surfaces;
        swam_=swimming_;
    }
    wading_=latest_.grounded && water.wet && water.level-p.z>=wadeFrom;
}

void PlayerSim::paddle(PlayerSimInput const& in,double dt) {
    auto w=want(in);
    waded_=ashore_=-1;
    double speed=std::hypot(forward_,right_);
    right_=0;
    if (!w.any) {
        forward_=std::max(0.,speed-swimStops*dt);
        mode_=forward_>0 ? Mode::restart : Mode::idle;
        return;
    }
    facing_=wrap(facing_+wrap(in.yaw-std::atan2(w.right,w.forward)-facing_)*(1-std::exp(-swimTurns*dt)));
    forward_=speed>swim ? std::max(swim,speed-swimStops*dt) : std::min(swim,speed+swimStarts*dt);
    mode_=Mode::run;
    age_=startState;
}

// Out of the water the body goes where the keys point at once and turns back
// to the view as slowly as it swam. Then the run starts anew. One recorded.
void PlayerSim::surface(PlayerSimInput const& in,double dt) {
    auto w=want(in);
    facing_=wrap(facing_+wrap(in.yaw-facing_)*(1-std::exp(-swimTurns*dt)));
    double way=in.yaw-std::atan2(w.right,w.forward),speed=w.any ? surfaceSpeed : 0;
    setWay(-std::sin(way)*speed,std::cos(way)*speed);
    air_=0; // over a bump it is no fall
    leaves_=std::max(0.,leaves_-dt);
    mode_=w.any ? Mode::run : Mode::idle;
    age_=0;
    steered_=true;
    takenOver_=rolled_=false;
    keyForward_=w.forward; keyRight_=w.right;
}

// A run in water, and the first part of the one out of it. False: run on as
// on dry land.
bool PlayerSim::wades(PlayerSimInput const& in,Want const& w,double dt) {
    if (!wading_ && waded_>=0) {
        if (std::exchange(waded_,-1)<wadeSettles) {
            // Only just in: back to speed as from a start.
            mode_=Mode::run;
            age_=0;
            steered_=true;
            takenOver_=rolled_=false;
            return false;
        }
        ashore_=wadeLeaves;
    }
    if (!wading_ && ashore_<0) return false;
    if (!wading_ && ashore_<=slack) {
        ashore_=-1;
        mode_=Mode::run;
        age_=startState;
        steered_=takenOver_=rolled_=false;
        blend_={};
        keyForward_=w.forward; keyRight_=w.right;
        running(in,w,dt);
        return true;
    }
    if (wading_) { waded_=std::max(0.,waded_)+dt; ashore_=-1; }
    else ashore_=std::max(0.,ashore_-dt);
    bool starts=mode_!=Mode::run;
    if (starts) { mode_=Mode::run; age_=0; }
    takenOver_=rolled_=false;
    steered_=true;
    age_+=dt;
    if (in.faceMotion) turn(in.yaw-std::atan2(w.right,w.forward),dt);
    else if (age_<startState+slack) turn(in.yaw,dt);
    else facing_=wrap(in.yaw);
    double speed=std::min(w.speed,wade);
    bool faster=std::hypot(forward_,right_)>speed+slack;
    toward(in.faceMotion ? speed : speed*w.forward,in.faceMotion ? 0 : speed*w.right,
           (faster ? wadeSlows : wadeStarts)*dt);
    keyForward_=w.forward;
    keyRight_=w.right;
    return true;
}

// Changes the velocity in the body's own directions for one record.
void PlayerSim::steer(PlayerSimInput const& in,double dt) {
    auto w=want(in);
    if (mode_==Mode::about) {
        if (age_<aboutSeconds-slack) { turnAbout(in,dt); return; }
        forward_=right_=0;
        mode_=w.any && !w.walk ? Mode::run : Mode::idle;
        age_=startState;
        steered_=true; // the new way comes in as fast as after a start
    }
    if (mode_==Mode::stop && age_>=(slowing_<20 ? longStopState : shortStopState)-slack) {
        mode_=Mode::idle;
        forward_=right_=0;
    }
    if (!w.any || mode_==Mode::stop) {
        waded_=ashore_=-1;
        if (mode_==Mode::idle) return;
        if (mode_==Mode::walk && (guard_.on || in.aim)) { // stands at once, 27 of 28 cases
            mode_=Mode::idle;
            forward_=right_=0;
            backing_=fromBack_=rolled_=false;
            return;
        }
        if (mode_!=Mode::stop) {
            bool wasRun=mode_==Mode::run;
            double haste=in.haste>0 && std::isfinite(in.haste) ? in.haste : 1;
            slowing_=recover_>=0 ? landingStop : wasRun && std::hypot(forward_,right_)>=fullRun*run*haste ? longStop : shortStop;
            if (!in.faceMotion && mode_!=Mode::restart) {
                // The body turns once more. After the start clip the motion
                // follows the view at once and only the body lags behind.
                turn(in.yaw,dt);
                if (wasRun && (age_>=startState || rolled_)) {
                    double lag=wrap(in.yaw-facing_),c=std::cos(lag),s=std::sin(lag);
                    double f=forward_*c+right_*s;
                    right_=right_*c-forward_*s;
                    forward_=f;
                }
            }
            mode_=Mode::stop;
            age_=0;
            dashed_=rolled_;
            rolled_=false;
            if (in.faceMotion) {
                // In this setting the record of the release still runs.
                age_=dt;
                toward(run*haste,0,run*haste/startSeconds*dt);
                return;
            }
        }
        if (w.any && age_>=stopHolds-1e-4) {
            // New keys: this record still slows down, the next one starts.
            mode_=Mode::restart;
            if (w.walk && w.forward<0) {
                mode_=Mode::walk;
                backing_=true; fromBack_=false;
                toward(0,0,slowing_*dt);
                age_=dt;
                return;
            }
        }
        toward(0,0,slowing_*dt);
        age_+=dt;
        return;
    }
    if (!w.walk && mode_==Mode::walk && rolled_) {
        // A walk straight out of a dodge: the run starts from rest, three cases.
        forward_=right_=0;
        backing_=fromBack_=false;
    }
    if (!w.walk && mode_==Mode::walk) {
        if (backing_) {
            // Out of a backward walk one more record walks, then the run
            // starts from rest.
            fromBack_=age_>=stopHolds-1e-4;
            backing_=false;
            w.walk=true;
            w.speed=back;
        } else if (fromBack_) {
            forward_=right_=0;
            fromBack_=false;
        }
    }
    if (!w.walk) {
        if (!wades(in,w,dt)) running(in,w,dt);
        return;
    }
    waded_=ashore_=-1;
    if (mode_!=Mode::walk) { mode_=Mode::walk; age_=0; rolled_=false; }
    age_+=dt;
    if (w.forward<-.01) { backing_=true; fromBack_=false; }
    auto way=heading();
    turn(in.yaw,dt);
    double f=w.speed*w.forward,r=w.speed*w.right;
    if (rolled_) {
        // Out of a dodge the motion does not turn with the body, and goes
        // where the keys point in the view.
        setWay(way.x,way.y);
        double lag=in.faceMotion ? 0 : wrap(in.yaw-facing_),c=std::cos(lag),s=std::sin(lag);
        double ahead=f*c+r*s;
        r=r*c-f*s;
        f=ahead;
        toward(f,r,walkChange*dt);
        rolled_=forward_!=f || right_!=r || std::abs(lag)>=.02;
        return;
    }
    toward(f,r,walkChange*dt);
}

void PlayerSim::running(PlayerSimInput const& in,Want const& w,double dt) {
    double speed=w.speed*(recover_>=0 && w.forward>0 ? recovering : 1);
    double f=in.faceMotion ? speed : speed*w.forward,r=in.faceMotion ? 0 : speed*w.right;
    if (!in.faceMotion && w.forward==0 && right_*w.right<-aboutSpeed && std::abs(forward_)<std::abs(right_)/2) {
        mode_=Mode::about;
        age_=0;
        aboutRight_=std::copysign(w.speed/run,right_);
        steered_=takenOver_=rolled_=false;
        turnAbout(in,dt);
        return;
    }
    if (mode_!=Mode::run) {
        mode_=Mode::run;
        age_=0;
        steered_=true;
        takenOver_=rolled_=false;
    }
    age_+=dt;
    if (in.faceMotion) {
        double gap=wrap(in.yaw-std::atan2(w.right,w.forward)-facing_);
        if (gap<-halfTurn) gap+=2*std::numbers::pi;
        facing_=wrap(facing_+gap*(1-std::exp(-turnRate*dt)));
    } else if (age_<startState+slack && !rolled_) turn(in.yaw,dt);
    else facing_=wrap(in.yaw);
    if (age_<=steerSeconds+slack) {
        double haste=in.haste>0 && std::isfinite(in.haste) ? in.haste : 1;
        toward(f,r,run*haste/startSeconds*(rolled_ && !(in.stance&8) ? stanceRun : 1)*dt);
        steered_=true;
    } else {
        if (takenOver_) {
            // Whatever speed came along changes at the rate of a start.
            double gap=std::hypot(f-forward_,r-right_);
            blend_={f-forward_,r-right_,std::max(gap*startSeconds/run,slack),0};
        } else if (steered_ || w.forward!=keyForward_ || w.right!=keyRight_) {
            // From one diagonal to another takes as long as back to one key.
            bool diagonal=steered_ || (w.forward!=0 && w.right!=0 && (keyForward_==0 || keyRight_==0));
            blend_={f-forward_,r-right_,diagonal ? blendDiagonal : blendStraight,0};
        }
        steered_=takenOver_=false;
        blend_.part=std::min(1.,blend_.part+dt/blend_.seconds);
        forward_=f-blend_.forward*(1-blend_.part);
        right_=r-blend_.right*(1-blend_.part);
    }
    keyForward_=w.forward;
    keyRight_=w.right;
}

// Measured at landings after falls. The record that touches down is already
// slower. A short fall costs more speed than a long one, and differently at
// 1/20 and at 1/30. After a jump nothing is lost unless it ends far below.
void PlayerSim::land(PlayerSimInput const& in,double height,double dt) {
    if (dodge_.on) { air_=fallSpeed_=0; return; } // a dodge plays on
    double fell=air_+dt;
    bool jumped=jump_>=0;
    double age=(standing_ ? standWaits : jumpWaits)+air_; // of the jump, before this record
    air_=fallSpeed_=0;
    jump_=-1;
    if (jumped) {
        double top=airFrom_+jumpUp*jumpUp/(2*jumpSlows);
        double early=std::max(0.,jumpLeast-age);
        landing_=std::max(0.,early+landingLasts-dt);
        wait_=landing_+jumpAgain;
        settled_=false;
        if (top-height<deepJump) {
            if (early<=slack) settle(in);
            return;
        }
        landing_=-1;
        toward(0,0,run*2);
        mode_=Mode::restart;
        return;
    }
    if (fell-dt<=fallState+slack || airFrom_-height<lowFall) return;
    auto w=want(in);
    fromBack_=backing_=false;
    wait_=std::max(0.,landingLasts-dt); // one case
    if (!w.any || fell>=shortFall) {
        toward(0,0,landSlowing*dt);
        mode_=Mode::restart;
        if (!w.any) nextKeep_=0;
    } else if (!w.walk && dt<.04) {
        forward_*=.71; right_*=.71;
        nextKeep_=.69;
    } else {
        // As if the run or walk began here.
        forward_=right_=0;
        mode_=Mode::restart;
        steer(in,dt);
    }
}

// One stride along the ground. The speed is measured along the surface, so
// the flat part gets shorter on a slope.
void PlayerSim::ground(PhysicalMap const& map,double dt) {
    auto from=latest_.place;
    auto way=heading();
    auto shape=stature();
    auto stride=[&](double part) {
        Kinematics body{from,{way.x*part,way.y*part,0},true};
        body.stature=shape;
        auto next=map.advance(body,PhysicalMap::Descent::followTreads,dt);
        if (!next.blocked) return next;
        // A fast stride can meet two treads of a stair. Take it in parts.
        Vec3 goal{from.x+way.x*part*dt,from.y+way.y*part*dt,from.z},p=from;
        double whole=std::hypot(way.x,way.y)*part*dt,left=whole;
        bool climbed=false;
        for (int i=0;i<4 && left>.02;++i) {
            std::optional<Vec3> up;
            double length=left;
            for (;!up && length>.02;length/=2) {
                goal.z=p.z;
                if ((up=map.stepUp(p,goal,length,shape))) break;
            }
            if (up) { climbed=true; p=*up; left-=length; continue; }
            if (!climbed) break;
            // On the tread: walk what is left of the stride.
            Kinematics rest{p,{way.x*part*left/whole,way.y*part*left/whole,0},true};
            rest.stature=shape;
            rest=map.advance(rest,PhysicalMap::Descent::followTreads,dt);
            if (!rest.grounded) break;
            p=rest.feet;
            left=0;
        }
        return climbed ? map.place(p,shape) : next;
    };
    auto next=stride(1);
    double flat=std::hypot(next.feet.x-from.x,next.feet.y-from.y),rise=next.feet.z-from.z;
    if (next.grounded && !next.blocked && flat>1e-6 && std::abs(rise)>.02*flat)
        next=stride(flat/std::hypot(flat,rise));
    latest_.place=next.feet;
    latest_.blocked=next.blocked;
    double sinking=(from.z-next.feet.z)/dt;
    latest_.grounded=next.grounded || carried(map,next,sinking,dt);
    // Over the edge of a slope the body keeps the rate it came down with.
    if (!latest_.grounded) { air_=dt; airFrom_=from.z; fallSpeed_=std::min(next.velocity.z,-sinking_); }
    else air_=fallSpeed_=0;
    sinking_=latest_.grounded ? std::max(0.,sinking) : 0;
    slip(map,dt);
}

// Only an edge holds the round foot and nothing is near under the middle of the
// body: it slides off, as fast as it would fall. The client does this in the
// real game, and no recorded body ever stood like that. Near is a step's
// height, seen at stairs. A steep face is no edge: there bodies stood.
void PlayerSim::slip(PhysicalMap const& map,double dt) {
    auto from=latest_.place;
    double speed=std::exchange(slide_,0);
    if (!latest_.grounded) { fallSpeed_=std::min(fallSpeed_,-speed); return; }
    if (from.z-map.ground(from.x,from.y,stature())<=stepHeight) return;
    try {
        constexpr double deep=1;
        Kinematics middle{from,{0,0,gravity*dt-deep/dt},false};
        middle.stature={middleSize,wide.footing};
        auto under=map.advance(middle,PhysicalMap::Descent::freeFall,dt);
        double open=under.grounded ? from.z-under.feet.z : deep;
        if (open<=stepHeight) return;
        Kinematics body{from,{aside,0,-speed},false};
        body.stature=stature();
        auto next=map.advance(body,PhysicalMap::Descent::freeFall,dt);
        double side=std::hypot(next.feet.x-from.x,next.feet.y-from.y),down=from.z-next.feet.z;
        // Held from more than one side. The first move grows with the square
        // of the record's length, so the least one that counts does too.
        if (next.blocked || next.ceiling || side+down<.0001*std::min(1.,900*dt*dt)) return;
        double face=body.stature.radius*(std::hypot(side,down)/std::max(side,1e-9)-1);
        if (next.grounded && under.grounded && std::abs(open-face)<.05) return;
        // A step along a round edge ends a little off it.
        bool holds=next.grounded;
        if (!holds) {
            Kinematics near{next.feet,{0,0,gravity*dt-edgeGap/dt},false};
            near.stature=body.stature;
            near=map.advance(near,PhysicalMap::Descent::freeFall,dt);
            if ((holds=near.grounded)) next=near;
        }
        latest_.place=next.feet;
        if (holds) { slide_=speed+gravity*dt; return; }
        latest_.grounded=false;
        air_=dt;
        airFrom_=from.z;
        fallSpeed_=-speed-gravity*dt;
        sinking_=0;
    } catch (std::invalid_argument const&) {} // too close to something to tell
}

// Keys turn and speed up a flying body a little. Without keys it flies on.
void PlayerSim::drift(PlayerSimInput const& in,double dt,double most) {
    auto w=want(in);
    auto way=heading();
    turn(in.yaw,dt);
    if (mode_==Mode::about) mode_=Mode::restart;
    double s=std::sin(facing_),c=std::cos(facing_);
    if (w.any) {
        double ys=std::sin(in.yaw),yc=std::cos(in.yaw);
        double x=w.speed*(w.right*yc-w.forward*ys)-way.x,y=w.speed*(w.forward*yc+w.right*ys)-way.y;
        double gap=std::hypot(x,y),part=gap>most*dt ? most*dt/gap : 1;
        way.x+=x*part;
        way.y+=y*part;
        // The speed gained here has to end in a stop after the landing.
        if (mode_==Mode::idle) mode_=Mode::restart;
    }
    forward_=way.y*c-way.x*s;
    right_=way.x*c+way.y*s;
}

// Looks at the dodge key before anything moves: starts one, keeps a press for
// later or ends the one under way.
void PlayerSim::dodges(PlayerSimInput const& in,bool pressed,double dt) {
    auto& d=dodge_;
    bool over=d.on && d.time>=dodgeLasts-slack;
    if (d.on && pressed && d.time>=dodgeKeeps-slack) d.asked=true;
    if (d.on ? d.asked && d.time>=dodgeChains-slack : pressed) {
        d.asked=false;
        // Not in a jump, a fall or a landing, and nothing waits for their end.
        if (in.offer.ready && in.stance&8 && jump_<0 && landing_<=slack && !swimming_ && !wading_ && leaves_<=slack &&
            (latest_.grounded || air_<fallState)) {
            bool chained=d.on;
            int f=std::clamp(in.forward,-1,1),r=std::clamp(in.right,-1,1);
            d={};
            d.on=true;
            ++acts_;
            d.chained=chained;
            d.offer=in.offer;
            d.side=f>0 || (in.faceMotion && (f || r)) ? 0 : f || !r ? 1 : r<0 ? 2 : 3;
            d.startForward=f; d.startRight=r;
            landing_=recover_=nextKeep_=-1;
            asked_=backing_=fromBack_=rolled_=false;
            wait_=0;
            return;
        }
    }
    if (over) rollOut(in,dt);
}

// One record of a dodge. The clip gives the way, the keys only turn it.
void PlayerSim::roll(PlayerSimInput const& in,PhysicalMap const* map,double dt) {
    auto& d=dodge_;
    bool first=d.time<=0;
    double played=first ? std::min(dt,aboutFrame) : dt,before=d.clip;
    if (in.forward || in.right) { d.forward=std::clamp(in.forward,-1,1); d.right=std::clamp(in.right,-1,1); }
    auto along=[&](int f,int r) { return in.yaw-std::atan2(r,f); };
    auto backwards=[&](int r) { return in.yaw+r*quarter/2; };
    double target=facing_,rate=0;
    if (before<dodgeTurns-slack) {
        rate=.8;
        if (first && d.chained) rate=0; // the first record still goes the old way
        else if (d.side==0) target=along(d.startForward,d.startRight);
        else if (d.side>1) target=in.yaw;
        else if (d.startForward || d.startRight) target=backwards(d.startRight);
    } else if (before+played>dodgeHolds+slack && (d.forward || d.right)) {
        // Only keys that still point roughly the way the clip goes.
        double off=std::abs(wrap(along(d.forward,d.right)-facing_));
        constexpr double degree=std::numbers::pi/180;
        if (d.side==0 && off<91*degree) { target=along(d.forward,d.right); rate=.1; }
        else if (d.side==1 && off>89*degree) { target=backwards(d.right); rate=.1; }
        else if (d.side>1 && off<91*degree) { target=in.yaw; rate=.6; } // few cases
    }
    facing_=wrap(facing_+wrap(target-facing_)*(1-std::pow(1-rate,30*dt)));
    double way=dodgeWay(d.offer.kind,d.side,before+played)-dodgeWay(d.offer.kind,d.side,before);
    if (d.offer.empties && before+played>=dodgeTired-slack) way*=stanceRun;
    if (in.haste>0 && in.haste<1) way*=in.haste; // INFERRED: file only, slows count, haste does not
    bool light=d.offer.kind==PlayerDodge::Kind::light || d.offer.kind==PlayerDodge::Kind::lightGreatsword;
    if (light && !latest_.grounded && map && high(*map,dt,dodgeHigh)) way*=dodgeInAir;
    double speed=way/dt;
    forward_=d.side==0 ? speed : d.side==1 ? -speed : 0;
    right_=d.side==2 ? -speed : d.side==3 ? speed : 0;
    d.clip+=played;
    d.time+=dt;
}

// The dodge is over in this record and the keys decide what follows.
void PlayerSim::rollOut(PlayerSimInput const& in,double dt) {
    dodge_={};
    wait_=std::max(wait_,dt); // a jump pressed in it follows one record later
    if (!latest_.grounded && air_>=fallState) { mode_=Mode::restart; return; } // falls on
    auto w=want(in);
    age_=0;
    takenOver_=false;
    rolled_=steered_=w.any;
    if (!w.any) { mode_=Mode::idle; forward_=right_=0; return; }
    mode_=w.walk ? Mode::walk : Mode::run;
    // Into a run the body looks along the view at once and its speed goes with it.
    if (!w.walk && !in.faceMotion) facing_=wrap(in.yaw);
}

// Nothing to stand on just below the feet.
bool PlayerSim::high(PhysicalMap const& map,double dt,double drop) const {
    try {
        Kinematics body{latest_.place,{aside,0,gravity*dt-drop/dt},false};
        body.stature=stature();
        auto probe=map.advance(body,PhysicalMap::Descent::freeFall,dt);
        return !probe.grounded && latest_.place.z-probe.feet.z>drop*bears;
    } catch (std::invalid_argument const&) { return false; }
}

void PlayerSim::setWay(double x,double y) {
    double s=std::sin(facing_),c=std::cos(facing_);
    forward_=y*c-x*s;
    right_=x*c+y*s;
}

// The jump key. A run too slow, or one that does not go where the keys point,
// becomes a jump of its own speed that way. Any other keeps its motion.
void PlayerSim::launch(PlayerSimInput const& in) {
    jump_=leapt_=0;
    sinks_=brushed_=false;
    ++acts_;
    landing_=recover_=nextKeep_=-1;
    free_=slow_=asked_=backing_=fromBack_=false;
    auto w=want(in);
    if (rolled_ || (dashed_ && mode_==Mode::stop)) {
        // What is left of a dodge does not carry the jump, one case.
        double haste=in.haste>0 && std::isfinite(in.haste) ? in.haste : 1;
        double most=run*haste*(in.stance&8 ? 1 : stanceRun),now=std::hypot(forward_,right_);
        if (now>most) { forward_*=most/now; right_*=most/now; }
        rolled_=false;
    }
    auto way=heading();
    double speed=std::hypot(way.x,way.y);
    standing_=!w.any && speed<=.25;
    handSize_=0;
    hand_={};
    keyed_=w.any;
    loose_=0;
    mode_=standing_ ? Mode::idle : Mode::restart; // for a flight that ends without a landing
    if (standing_) { forward_=right_=0; return; }
    if (!w.any) return;
    wanted_=in.yaw-std::atan2(w.right,w.forward);
    double x=-std::sin(wanted_),y=std::cos(wanted_),part=w.walk ? std::min(1.,w.speed/slowFlight) : w.speed/run;
    slow_=way.x*x+way.y*y<(w.walk ? slowWalk*w.speed : slowRun*part) || held_>=heldFor-slack;
    if (slow_) setWay(x*slowWait*part,y*slowWait*part);
}

// A jump until the end of its landing. Nothing steers before the feet leave.
// Then a share of the speed follows the keys at once and the rest slowly.
// Without keys the flight only gets slower, and a key pressed later gives
// nothing back: that is how the client itself flies.
void PlayerSim::fly(PlayerSimInput const& in,double dt) {
    auto w=want(in);
    auto way=heading();
    turn(in.yaw,dt);
    double heads=in.yaw-std::atan2(w.right,w.forward);
    if (standing_) { // INFERRED: no recording has a key pressed during such a jump
        if (w.any) drift(in,dt,airControl);
        return;
    }
    if (!free_ && (jump_<0 || jump_+dt>(standing_ ? standWaits : jumpWaits)+slack)) {
        free_=true;
        double speed=std::hypot(way.x,way.y);
        if (slow_ && speed>1e-6) {
            double part=slowFlight/slowWait;
            way.x*=part; way.y*=part; speed*=part;
        }
        handSize_=hand*speed;
        if (keyed_) hand_={-std::sin(wanted_)*handSize_,std::cos(wanted_)*handSize_};
        momentum_={way.x-hand_.x,way.y-hand_.y};
    }
    double x=-std::sin(heads),y=std::cos(heads);
    if (!w.any) {
        double loses=std::min(dt,loose_+dt-looseWaits);
        loose_+=dt;
        keyed_=false;
        if (free_ && loses>0) {
            double part=std::exp(-loses/airLoses);
            way.x*=part; way.y*=part;
        }
    } else if (!keyed_) {
        // Pressed again: it brakes or turns the flight, and gives no speed.
        loose_=0;
        if (free_) {
            double part=1-std::exp(-momentumTurns*dt),most=handSize_/hand,before=std::hypot(way.x,way.y);
            way.x+=(x*most-way.x)*part;
            way.y+=(y*most-way.y)*part;
            double now=std::hypot(way.x,way.y);
            if (now>before) { way.x*=before/now; way.y*=before/now; }
        }
    } else if (free_) {
        double size=std::hypot(momentum_.x,momentum_.y);
        double part=1-std::exp(-momentumTurns*dt);
        momentum_.x+=(x*size-momentum_.x)*part;
        momentum_.y+=(y*size-momentum_.y)*part;
        hand_={x*handSize_,y*handSize_};
        way.x=momentum_.x+hand_.x;
        way.y=momentum_.y+hand_.y;
        // Keys that change and come back must not add up to more.
        double now=std::hypot(way.x,way.y),most=handSize_/hand;
        if (now>most) { way.x*=most/now; way.y*=most/now; }
    }
    if (w.any) wanted_=heads;
    setWay(way.x,way.y);
}

// The keys decide once, as the feet touch: with one down the landing keeps the
// flight's motion to its end, without one the body stops there.
void PlayerSim::settle(PlayerSimInput const& in) {
    settled_=true;
    if (want(in).any) return;
    landing_=-1;
    recover_=nextKeep_=-1;
    forward_=right_=0;
    mode_=Mode::idle;
}

// The landing is over and the keys decide again.
void PlayerSim::touchDown(PlayerSimInput const& in) {
    landing_=-1;
    auto w=want(in);
    double speed=std::hypot(forward_,right_);
    if (!w.any) recover_=0; // the short stop
    if (speed<=.25 && !w.any) { mode_=Mode::idle; forward_=right_=0; return; }
    if (speed<fullRun*(w.any && !w.walk ? w.speed : run)) { mode_=Mode::restart; return; }
    mode_=Mode::run;
    age_=startState;
    steered_=true;
    takenOver_=false;
    recover_=0;
}

void PlayerSim::step(PlayerSimInput const& in,PhysicalMap const* map,double dt) {
    auto from=latest_.place;
    auto way=heading();
    // Nothing moves a body at rest but a change of the map, a door perhaps.
    bool resting=latest_.grounded && jump_<0 && way.x==0 && way.y==0;
    if (resting && rested_>=0 && rested_<restSeconds) { rested_+=dt; return; }
    rested_=-1;
    latest_.blocked=false;
    // Below our ground, and in no cave we know, the map lifts a body to the
    // surface: 43 m in one case, and 30 ms of work for each record. No
    // stride, step or jump rises like that, so there is no map here.
    double most=stepHeight+std::max(jumpUp,std::hypot(way.x,way.y))*dt;
    latest_.mapped=map && map->terrain().contains(from.x,from.y) &&
        (map->terrain().height(from.x,from.y)-from.z<=most || map->underground(from));
    if (latest_.mapped) {
        move(in,*map,dt);
        latest_.mapped=latest_.place.z-from.z<=most;
    }
    if (!latest_.mapped) {
        latest_.place={from.x+way.x*dt,from.y+way.y*dt,from.z};
        latest_.grounded=true;
        latest_.blocked=false;
        air_=fallSpeed_=sinking_=0;
        jump_=landing_=-1;
        swimming_=swam_=false;
        leaves_=0;
    }
    if (latest_.mapped) sound(*map);
    else wading_=false;
    if (resting && latest_.grounded && latest_.place==from) rested_=0;
}

void PlayerSim::move(PlayerSimInput const& in,PhysicalMap const& map,double dt) {
    auto from=latest_.place;
    auto way=heading();
    if (narrow_) try {
        narrow_=map.place(from,wide).feet.z>from.z+.01;
    } catch (std::invalid_argument const&) {}
    for (int attempt=0;attempt<3;++attempt) try {
        double waits=standing_ ? standWaits : jumpWaits,rises=standing_ ? standRises : jumpRises;
        if (jump_>=0 && jump_<waits+rises) {
            double before=std::max(0.,jump_-waits);
            jump_+=dt;
            double after=std::clamp(jump_-waits,0.,rises);
            if (after<=slack) { ground(map,dt); return; }
            double up=standing_ ? standUp : jumpUp,slows=standing_ ? standSlows : jumpSlows;
            auto height=[&](double t) { return t*(up-slows/2*t); };
            double top=from.z+height(after)-height(before);
            // advance() takes gravity off first, one part of the step at a
            // time, so give it the height. It climbs at 5 m/s at most, so a
            // second one takes the rest straight up.
            Kinematics body{from,{way.x,way.y,0},false};
            body.stature=stature();
            body.followHeight=top;
            auto next=map.advance(body,PhysicalMap::Descent::freeFall,dt);
            bool blocked=next.blocked;
            if (double rest=top-next.feet.z;rest>1e-6 && rest<jumpUp*dt && !next.ceiling && !blocked) {
                body={next.feet,{},false};
                body.stature=stature();
                body.followHeight=top;
                next=map.advance(body,PhysicalMap::Descent::freeFall,dt);
            }
            latest_.place=next.feet;
            latest_.blocked=blocked;
            latest_.grounded=false;
            if (air_<=0) airFrom_=from.z;
            air_+=dt;
            fallSpeed_=0;
            if (next.ceiling) jump_=waits+rises;
            return;
        }
        if (latest_.grounded) { ground(map,dt); return; }
        if (jump_>=0 && standing_ && from.z>airFrom_) fallSpeed_-=(standFalls-gravity)*dt;
        Kinematics body{from,{way.x,way.y,fallSpeed_},false};
        body.stature=stature();
        auto next=map.advance(body,PhysicalMap::Descent::freeFall,dt);
        slide_=0;
        // Just off the ground the feet still find a step ahead. The original
        // runs on there.
        if (next.blocked && !next.grounded && !next.ceiling && jump_<0 && air_<fallState+slack) {
            Vec3 goal{from.x+way.x*dt,from.y+way.y*dt,from.z};
            for (double part:{1.,.5}) if (map.stepUp(from,goal,std::hypot(way.x,way.y)*dt*part,body.stature)) { ground(map,dt); return; }
        }
        // Pressed into a corner the map can refuse most of the step. What no
        // surface carries still falls.
        double due=gravity*dt-fallSpeed_;
        if (next.blocked && !next.grounded && !next.ceiling && from.z-next.feet.z<due*dt/2 &&
            !carried(map,next,0,dt)) {
            body.velocity.x=aside;
            body.velocity.y=0;
            next=map.advance(body,PhysicalMap::Descent::freeFall,dt);
            next.velocity.z=-due;
        }
        // On a slope a body can touch down and be pushed on without a report
        // of ground: it sinks far less than it should.
        auto footing=[&] {
            if (next.grounded) return true;
            if (map.water(next.feet,body.stature).swimming) return false; // it brakes a dive
            // The round foot can touch an edge and be past it at the end of
            // the step. What takes speed off the fall and carries is a landing.
            if (!next.blocked && !next.ceiling && next.velocity.z>fallSpeed_-gravity*dt+.01) return true;
            double sinking=(from.z-next.feet.z)/dt;
            return (fallSpeed_<=0 && carried(map,next,sinking,dt)) ||
                   (fallSpeed_<-1 && !next.ceiling && sinking<-.5*fallSpeed_);
        };
        double fell=fallSpeed_; // a landing takes it away
        bool touched=footing();
        if (touched) {
            auto flew=way;
            land(in,next.feet.z,dt);
            way=heading();
            body.velocity.x=way.x;
            body.velocity.y=way.y;
            auto shorter=map.advance(body,PhysicalMap::Descent::freeFall,dt);
            auto holds=[&] { return shorter.grounded || carried(map,shorter,0,dt); };
            // Stopped short of what it landed on: go on to the first place that
            // holds the body, at most the one that touched.
            if (way.x==0 && way.y==0) for (int part=1;part<8 && !holds();++part) {
                body.velocity.x=flew.x*part/8;
                body.velocity.y=flew.y*part/8;
                shorter=map.advance(body,PhysicalMap::Descent::freeFall,dt);
            }
            if (way.x!=0 || way.y!=0 || holds()) next=shorter;
        }
        latest_.place=next.feet;
        latest_.blocked=next.blocked;
        latest_.grounded=touched || footing();
        // The client stands still from here, six vaults in three sessions. With
        // a key at the vault's end it stops as out of a run, one recorded.
        if (latest_.grounded && vaulted_ && !dodge_.on && !want(in).any) { mode_=Mode::idle; forward_=right_=0; }
        swimming_=!latest_.grounded && map.water(next.feet,body.stature).swimming;
        slide_=latest_.grounded ? std::max(0.,-fell) : 0; // on an edge it goes on down
        fallSpeed_=latest_.grounded ? 0 : next.velocity.z;
        if (latest_.grounded || swimming_) { air_=0; jump_=-1; if (swimming_) landing_=-1; }
        else air_+=dt;
        return;
    } catch (SolidOverlap const&) {
        // First without the extra width, then out of the solid.
        latest_.blocked=true;
        if (!std::exchange(narrow_,true)) continue;
        if (attempt==2 || !free(map)) return;
        from=latest_.place;
    } catch (std::invalid_argument const&) {
        // A place or speed the map cannot work with. Stay put.
        latest_.blocked=true;
        return;
    }
}

// A climb passes over edges the way the map's walkers do.
Stature PlayerSim::stature() const {
    auto shape=climbing() ? Stature{} : narrow_ ? narrow : wide;
    shape.swims=swims_;
    return shape;
}

// Finds room for a body that stands slightly inside a solid, upwards first.
// The reach is ours: a step's height, and less than half a body sideways.
bool PlayerSim::free(PhysicalMap const& map) {
    auto fits=[&](double x,double y,double z) {
        try {
            Vec3 p{latest_.place.x+x,latest_.place.y+y,latest_.place.z+z};
            auto room=map.place(p,narrow).feet;
            if (room.z>p.z+.01) return false; // lifted to the surface
            latest_.place=room;
            return true;
        } catch (std::invalid_argument const&) { return false; }
    };
    for (double up=.02;up<=.30;up+=.04) if (fits(0,0,up)) return true;
    for (double side=.03;side<=.16;side+=.04) for (int i=0;i<8;++i)
        if (double a=i*std::numbers::pi/4;fits(side*std::cos(a),side*std::sin(a),.02)) return true;
    return false;
}

// The ranges of the action list, with some doubt about our own place.
bool PlayerSim::reaches(PlayerLedge const& ledge) const {
    auto const& p=latest_.place;
    double away=std::hypot(ledge.point.x-p.x,ledge.point.y-p.y),up=ledge.point.z-p.z;
    if (!std::isfinite(away) || !std::isfinite(up) || !std::isfinite(ledge.turn)) return false;
    auto within=[&](double range,double least,double most) {
        return away<=range+climbReach && up>=least-climbReach && up<=most+climbReach;
    };
    if (ledge.kind==PlayerLedge::step) return within(.75,.15,1.25);
    if (ledge.kind==PlayerLedge::vault) return within(2,.2,1.5);
    return ledge.kind==PlayerLedge::climb && within(1.5,1,3);
}

bool PlayerSim::footed() const {
    return !dodge_.on && !climb_.clip && !swimming_ && jump_<0 && landing_<=slack && (latest_.grounded || air_<fallState);
}

// A guard stops the body at once. Then it walks from rest, and runs on from
// there when the guard is down again.
void PlayerSim::guard(PlayerSimInput const& in,bool fresh,double dt) {
    bool held=in.hand.guards && (in.block || in.aim);
    if (!held) guard_.refused=false;
    if (guard_.on) {
        guard_.time+=dt;
        // The record of the release still walks.
        if (held || !guard_.released || guard_.time-dt<guardLeast-slack) { guard_.released=!held; return; }
        guard_={};
        backing_=fromBack_=false; // INFERRED: no clip of its own to come out of
        return;
    }
    if (!held || guard_.refused || striking() || !footed()) return;
    if (!(in.stance&8)) { guard_.refused=true; return; } // no stamina, one case
    guard_.on=true;
    if (fresh && !in.block) { guard_.time=guardLeast; return; } // up before the keys led
    forward_=right_=0;
    mode_=Mode::idle;
    landing_=recover_=nextKeep_=-1;
    backing_=fromBack_=rolled_=dashed_=false;
}

PlayerSim::Drawn PlayerSim::drawn(PlayerSimInput const& in,PlayerStrike::Move move,double facing,double spare) const {
    Drawn result;
    auto const* pull=strikePull(move);
    // Without a known pull a target in the widest reach of the files is not clear.
    double radius=pull ? pull->radius : 4.5,angle=(pull ? pull->angle : 60)*std::numbers::pi/180;
    for (std::size_t i=0;i<in.arounds;++i) {
        auto const& who=in.around[i];
        double x=who.x-latest_.place.x,y=who.y-latest_.place.y,far=std::hypot(x,y);
        double off=std::abs(wrap(std::atan2(-x,y)-facing));
        if (far>radius+spare || off>angle+spare/4) continue;
        bool sure=pull && who.target && std::abs(who.z-latest_.place.z)<=pullLevel && (spare>0 || off<=pullSure);
        if (!sure || result.to) return {nullptr,false};
        result.to=&who;
    }
    return result;
}

// Does a step end at somebody in front?
bool PlayerSim::touches(PlayerSimInput const& in,double x,double y) const {
    for (std::size_t i=0;i<in.arounds;++i) {
        double dx=in.around[i].x-latest_.place.x,dy=in.around[i].y-latest_.place.y;
        if (dx*x+dy*y>0 && std::hypot(dx-x,dy-y)<strikeTouches) return true;
    }
    return false;
}

bool PlayerSim::takes(PlayerSimInput const& in) const {
    bool pressed=in.attack && !attackHeld_;
    if (!striking()) return !pressed || (in.hand.strike!=PlayerHand::Strike::none && !guard_.on && !in.aim && !in.block &&
                                         !in.jump && !in.dodge && !in.ledge && footed() &&
                                         drawn(in,firstStrike(in.hand.strike),in.yaw,pullSpare).known);
    if (in.block || in.jump || in.ledge || !latest_.grounded || (pressed && in.hand.strike!=strike_.kind)) return false;
    auto const& s=playerStrike(strike_.move);
    if (!strike_.released) {
        if (!in.attack) return strike_.time<=strikeHeavy+slack || s.heavy!=PlayerStrike::Move::none;
        if (strike_.time>=strikeCharged-slack) return s.charged!=PlayerStrike::Move::none;
        return strike_.time+in.seconds<=strikeHeavy+slack || s.heavy!=PlayerStrike::Move::none;
    }
    auto const* pull=strikePull(strike_.move);
    if (!strike_.looked && (pull ? strike_.time>=pull->from-slack && strike_.time<pull->until-slack : strike_.time<pullLast) &&
        !drawn(in,strike_.move,facing_,pull ? 0 : pullSpare).known) return false;
    return !in.dodge || dodgeHeld_ || strike_.time<s.dodgeUntil-slack || strike_.time>=s.dodgeFrom-slack;
}

void PlayerSim::startStrike(PlayerSimInput const& in) {
    auto way=heading();
    bool keeps=forward_>0 && std::abs(std::atan2(right_,forward_))<=strikeKeeps;
    strike_={in.hand.strike,firstStrike(in.hand.strike)};
    if (keeps) { strike_.x=way.x; strike_.y=way.y; }
    mode_=Mode::idle;
    landing_=recover_=nextKeep_=-1;
    asked_=backing_=fromBack_=rolled_=dashed_=false;
}

// One record of a strike. The clip moves the body along the way it faces.
void PlayerSim::strike(PlayerSimInput const& in,double dt) {
    if (!strike_.released && (!in.attack || strike_.time>=strikeCharged-slack)) {
        auto const& light=playerStrike(strike_.move);
        if (in.attack) strike_.move=light.charged;
        else if (strike_.time>strikeHeavy+slack) strike_.move=light.heavy;
        strike_.released=true; strike_.time=0;
    }
    auto const& s=playerStrike(strike_.move);
    double before=strike_.time,ahead=0;
    strike_.time+=dt;
    if (strike_.released && before<s.turned-slack && strike_.time>=s.turned-slack) facing_=wrap(in.yaw);
    else if (before<(strike_.released ? s.turned : strikeHeavy)-slack)
        facing_=wrap(facing_+wrap(in.yaw-facing_)*(1-std::pow(1-s.charge,30*dt)));
    auto const* pull=strike_.released ? strikePull(strike_.move) : nullptr;
    if (pull && before>=pull->from-slack && before<pull->until-slack && pulls(in,*pull,before,dt)) return;
    if (strike_.released) ahead=(strikeWay(s,strike_.time)-strikeWay(s,before))/dt;
    double left=std::hypot(strike_.x,strike_.y),now=std::max(0.,left-(strike_.released ? strikeSlows : chargeSlows)*dt);
    if (left>0) { strike_.x*=now/left; strike_.y*=now/left; }
    double x=strike_.x-std::sin(facing_)*ahead,y=strike_.y+std::cos(facing_)*ahead;
    if (touches(in,x*dt,y*dt)) x=y=strike_.x=strike_.y=0;
    setWay(x,y);
}

// One record of a strike with a target: not the clip moves the body then. False without a target.
bool PlayerSim::pulls(PlayerSimInput const& in,PlayerPull const& pull,double before,double dt) {
    auto const& here=latest_.place;
    if (!strike_.looked) {
        strike_.looked=true; // who comes into reach later is not followed, one case
        auto const* to=drawn(in,strike_.move,facing_,0).to;
        if (!to) return false;
        strike_.pulled=true; strike_.pulledAt=before;
        strike_.atX=to->x; strike_.atY=to->y;
    } else if (!strike_.pulled) return false;
    else {
        // It may have moved since the last record.
        double least=pullFollows,x=strike_.atX,y=strike_.atY;
        for (std::size_t i=0;i<in.arounds;++i) {
            auto const& who=in.around[i];
            if (double off=std::hypot(who.x-strike_.atX,who.y-strike_.atY);who.target && off<least) { least=off; x=who.x; y=who.y; }
        }
        strike_.atX=x; strike_.atY=y;
    }
    double x=strike_.atX-here.x,y=strike_.atY-here.y,far=std::hypot(x,y);
    strike_.x=strike_.y=0;
    if (far<1e-6) { setWay(0,0); return true; }
    facing_=wrap(facing_+wrap(std::atan2(-x,y)-facing_)*(1-std::pow(1-pullTurns,30*dt)));
    auto smooth=[&](double at) { double u=std::clamp((at-strike_.pulledAt)/pullLasts,0.,1.); return u*u*(3-2*u); };
    double done=smooth(before),goes=done<1 ? (smooth(before+dt)-done)/(1-done)*std::max(0.,far-pull.stops)/dt : 0;
    setWay(x/far*goes,y/far*goes);
    return true;
}

PlayerSim::Motion PlayerSim::motion() const {
    if (climb_.clip) return Motion::climb;
    if (dodge_.on) return Motion::dodge;
    // A jump that met the ground early still counts as one until its end.
    if (jump_>=0 || landing_>=landingLasts-slack) return Motion::jump;
    if (landing_>=0) return Motion::landing;
    if (!latest_.grounded && !swimming_ && air_>fallState+slack) return Motion::fall;
    switch (mode_) {
    case Mode::idle: return Motion::idle;
    case Mode::walk: return Motion::walk;
    case Mode::stop: return slowing_<20 ? Motion::longStop : Motion::shortStop;
    default: return Motion::run;
    }
}

void PlayerSim::startClimb(PlayerLedge const& ledge,double dt) {
    auto const& p=latest_.place;
    double up=ledge.point.z-p.z;
    auto const* clip=climbFor(ledge,up);
    if (!clip) return;
    // The body faces the obstacle at once and keeps to that.
    facing_=wrap(facing_+ledge.turn);
    climb_={};
    ++acts_;
    climb_.clip=clip;
    climb_.step=ledge.kind==PlayerLedge::step;
    climb_.x=-std::sin(facing_); climb_.y=std::cos(facing_);
    climb_.edge=ledge.point.z;
    if (!climb_.step) {
        climb_.pullX=ledge.point.x-p.x-clip->before*climb_.x;
        climb_.pullY=ledge.point.y-p.y-clip->before*climb_.y;
    }
    if (clip->across>0) {
        climb_.stretch=ledge.length/clip->across;
        climb_.scale=std::max(0.,up+ledge.rise-climbUnder)/clip->base;
    } else climb_.pullUp=up-climbUnder-clip->base;
    // In whole records, as seen at 1/30 and 1/20 s.
    climb_.pull=dt*std::max(1.,std::floor(clip->pull/dt+.35));
    dodge_={};
    jump_=landing_=recover_=nextKeep_=-1;
    asked_=backing_=fromBack_=rolled_=dashed_=steered_=takenOver_=swimming_=swam_=false;
    leaves_=0;
    wait_=0;
    air_=fallSpeed_=sinking_=0;
    rested_=-1;
    vaulted_=false;
}

// One record of it. What it moves over does not hold the body: the game turns
// the collision off for vaults and climbs. INFERRED for the way up a step.
void PlayerSim::climb(PhysicalMap const* map,double dt) {
    auto& c=climb_;
    auto from=latest_.place;
    double was=c.time,now=c.time+dt;
    auto way=[&](double t) {
        auto k=c.clip->at(t);
        if (c.clip->across>0) {
            auto a=c.clip->at(std::min(t,c.clip->from)),b=c.clip->at(std::min(t,c.clip->to));
            k.ahead=a.ahead+(b.ahead-a.ahead)*c.stretch+k.ahead-b.ahead;
            k.up=b.up*c.scale+k.up-b.up;
        }
        return k;
    };
    auto a=way(was),b=way(now);
    double pulled=std::min(1.,now/c.pull)-std::min(1.,was/c.pull);
    double ahead=b.ahead-a.ahead;
    if (c.step && was<=stepRises) ahead=0;
    Vec3 to{from.x+ahead*c.x+pulled*c.pullX,from.y+ahead*c.y+pulled*c.pullY,from.z+b.up-a.up+pulled*c.pullUp};
    c.time=now;
    forward_=ahead/dt;
    right_=0;
    latest_.blocked=false;
    latest_.grounded=false;
    latest_.mapped=!map || map->terrain().contains(to.x,to.y);
    if (c.step && map && latest_.mapped && was>=c.pull-slack && from.z>=c.edge-climbUnder-stepNear) {
        // Up there it goes over the ground, if our map has some near enough.
        for (int attempt=0;attempt<2;++attempt) try {
            latest_.grounded=true;
            ground(*map,dt);
            if (latest_.grounded && std::abs(latest_.place.z-to.z)<=stepHeight) return;
            break;
        } catch (SolidOverlap const&) {
            if (attempt || !free(*map)) break;
        } catch (std::invalid_argument const&) { break; }
        latest_.grounded=latest_.blocked=false;
        air_=fallSpeed_=sinking_=0;
    }
    latest_.place=to;
}

// The keys take over: with the speed of a step or vault, from rest after a climb.
void PlayerSim::climbOut(PlayerSimInput const& in,double dt) {
    bool step=climb_.step,vault=climb_.clip->across>0;
    double sinks=std::min(0.,latest_.velocity.z);
    climb_={};
    auto w=want(in);
    age_=0;
    // The body looks along the view at once.
    if (w.any && !w.walk && !in.faceMotion) facing_=wrap(in.yaw);
    if (vault || (step && w.any)) {
        mode_=Mode::run;
        age_=startState;
        takenOver_=w.any;
        keyForward_=w.forward; keyRight_=w.right;
    } else { mode_=Mode::idle; forward_=right_=0; }
    if (latest_.grounded || step) { latest_.grounded=true; return; }
    air_=dt;
    airFrom_=latest_.place.z;
    fallSpeed_=vault ? sinks : 0;
    vaulted_=vault && !w.any;
}

PlayerSim::Result PlayerSim::apply(PlayerSimInput const& in,PhysicalMap const* map) {
    int ahead=static_cast<std::int16_t>(static_cast<std::uint16_t>(in.record-latest_.record));
    if ((started_ && ahead<=0) || !std::isfinite(in.yaw)) {
        auto same=latest_;
        same.applied=false;
        return same;
    }
    latest_.skipped=started_ ? ahead-1 : 0;
    latest_.record=in.record;
    latest_.applied=true;
    started_=true;
    if (!(in.seconds>0)) {
        // No time passed. The original sends this while loading or standing.
        history_[count_++%kept]={in.record,latest_.place};
        return latest_;
    }
    double dt=std::min(in.seconds,longestFrame);
    bool fresh=fresh_;
    if (!map) { jump_=landing_=-1; asked_=false; air_=fallSpeed_=0; latest_.grounded=true; swimming_=wading_=false; }
    if (fresh_) {
        fresh_=false;
        if (map && map->terrain().contains(latest_.place.x,latest_.place.y)) {
            sound(*map);
            // Found in the water already, for how long is unknown: take it as settled.
            if (wading_ && mode_!=Mode::idle) waded_=wadeSettles;
        }
        if (mode_==Mode::idle) facing_=wrap(in.yaw);
        else {
            // Which keys led here is unknown, so take the present ones.
            auto w=want(in);
            if (w.any) { keyForward_=w.forward; keyRight_=w.right; }
            if (w.walk) mode_=Mode::walk;
            takenOver_=true;
        }
    }
    bool press=in.dodge && !dodgeHeld_;
    dodgeHeld_=in.dodge;
    bool pressed=in.jump && !jumpHeld_;
    jumpHeld_=in.jump;
    bool hits=in.attack && !attackHeld_;
    attackHeld_=in.attack;
    if (striking() && strike_.released) {
        auto const& s=playerStrike(strike_.move);
        bool moves=(in.forward || in.right) && strike_.time>=s.keys-slack,leaves=(press && in.offer.ready) || !latest_.grounded;
        // The game sees both times a frame late. An earlier press does nothing, seven cases.
        strike_.queued|=hits && strike_.time>=s.buffers+strikeFrame-slack;
        if (!leaves && strike_.queued && strike_.time>=s.next+strikeFrame-slack) strike_={strike_.kind,s.follows}; // from rest
        else if (leaves || moves || strike_.time>=s.lasts-slack) {
            // The run after it starts from rest.
            strike_={};
            forward_=right_=0;
            mode_=Mode::idle;
        }
    } else if (striking() && press && in.offer.ready) strike_={};
    if (in.ledge && reaches(*in.ledge)) startClimb(*in.ledge,dt);
    else if (climb_.clip && climb_.time>=climb_.clip->ends-slack) climbOut(in,dt);
    else if (climb_.clip && climb_.time>=climb_.clip->falls-slack && climb_.clip->across>0 && map && high(*map,dt,climbDrop)) {
        climbOut(in,dt);
        air_=fallState;
    }
    if (climb_.clip) {
        auto from=latest_.place;
        climb(map,dt);
        latest_.velocity={(latest_.place.x-from.x)/dt,(latest_.place.y-from.y)/dt,(latest_.place.z-from.z)/dt};
        held_=0;
        history_[count_++%kept]={in.record,latest_.place};
        return latest_;
    }
    if (dodge_.on || press) dodges(in,press,dt);
    guard(in,fresh,dt);
    if (hits && !striking() && !guard_.on && in.hand.strike!=PlayerHand::Strike::none && footed()) startStrike(in);
    if (striking()) pressed=asked_=false;
    // Until the game notices a fall the body counts as running.
    // One in the air is lost, one in a landing waits for its end.
    // In water a press is lost: two dodges and a jump did nothing there.
    bool may=map && jump_<0 && !wading_ && leaves_<=slack && (latest_.grounded || (air_<fallState && !swimming_));
    asked_=may && (asked_ || pressed);
    if (asked_ && wait_<=slack && !dodge_.on) launch(in);
    wait_=std::max(0.,wait_-dt);
    if (jump_>=0 && !standing_) {
        bool over=leapt_>=jumpLeast-slack && leapt_-in_<jumpLeast-slack;
        if (over && brushed_ && !high(*map,dt,jumpNear)) {
            // The jump scraped over an edge and its clip ends just above the
            // top: the client lands then, and sinks the rest of the way in it.
            jump_=-1;
            landing_=landingLasts;
            wait_=landing_+jumpAgain;
            settled_=false;
            sinks_=true;
            air_=0;
            airFrom_=latest_.place.z;
        }
        leapt_+=dt;
        in_=dt;
    }
    bool leaping=jump_>=0;
    if (!leaping && landing_>=0) {
        // A jump that met the ground early flies on to its end first.
        // Off an edge by then, there is nothing to stop on.
        if (!settled_ && (latest_.grounded || sinks_) && landing_<=landingLasts+slack) settle(in);
        leaping=landing_>slack;
        if (leaping) landing_=std::max(0.,landing_-dt);
        else if (landing_>=0) touchDown(in);
    }
    if (recover_>=0 && (recover_+=dt)>recovers+slack) { recover_=-1; steered_=true; }
    auto from=latest_.place;
    // The game notices a fall late, so a small ledge does not count as one.
    if (dodge_.on) roll(in,map,dt);
    else if (striking()) strike(in,dt);
    else if (guard_.on && guard_.time<=0 && footed()) turn(in.yaw,dt); // the record of the press stands
    else if (nextKeep_>=0) {
        forward_*=nextKeep_; right_*=nextKeep_;
        mode_=nextKeep_>0 ? Mode::restart : Mode::idle;
        nextKeep_=-1;
    } else if (leaping) fly(in,dt);
    else if (swimming()) paddle(in,dt);
    else if (leaves_>slack) surface(in,dt);
    else if (latest_.grounded || swimming_ || air_<fallState) steer(in,dt);
    else drift(in,dt,airControl);
    step(in,map,dt);
    if (jump_>=0 && latest_.blocked) brushed_=true;
    vaulted_=vaulted_ && !latest_.grounded && !swimming_;
    latest_.velocity={(latest_.place.x-from.x)/dt,(latest_.place.y-from.y)/dt,(latest_.place.z-from.z)/dt};
    held_=std::hypot(latest_.velocity.x,latest_.velocity.y)<heldRun && std::hypot(forward_,right_)>heldRun ? held_+dt : 0;
    history_[count_++%kept]={in.record,latest_.place};
    return latest_;
}

} // namespace everward
