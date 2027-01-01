#pragma once

#include "game/Movement.hpp"
#include "game/PlayerSim.hpp"
#include "game/RoadMap.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace everward {

// The speeds of the player's own row of the game's MountsMovement table.
struct RideRow {
    double offRoad{},onRoad{},dash{1};
    // What the worn charms add to the dash, as factors of their own.
    double offRoadCharm{1},onRoadCharm{1};
    [[nodiscard]] explicit operator bool() const { return offRoad>0 && onRoad>=offRoad && dash>=1 && offRoadCharm>=1 && onRoadCharm>=1; }
};

struct RideInput {
    std::uint16_t record{};
    double seconds{},yaw{};
    int forward{},right{};
    bool dash{}; // the keys are down and the mount has stamina
};

// Moves a mounted player from the keys, the view and the frame time of each
// record, as the original server did. A mount has no sideways or backward gait:
// the keys name a way to go, the body turns to it and always runs ahead.
// The numbers of the game's table are the same in every row unless they are
// in RideRow. The rest is measured (Measured below). A plain value, like
// PlayerSim: no allocation, no files. Water, settlements and long falls are
// not in here, and there is no jump: the one press recorded did nothing.
class PlayerRide {
public:
    using Result=PlayerSim::Result;
    // The game's table.
    static constexpr double accelOff=13.5,accelOn=15,brake=9,dashAccel=1.15; // m/s2
    static constexpr double steep=.17632698,uphill=.95,downhill=1.05;        // tan 10 degrees
    static constexpr double turnSlow=.11,turnMid=.10,turnFast=.09;           // share of the gap each 1/30 s
    static constexpr double midSpeed=5,fastSpeed=15;
    // Measured.
    static constexpr double roadHolds=1.4,roadFades=.85; // s off a road until its speed goes, and how long that takes
    static constexpr double dashAfter=.07;  // s from the keys to the speed
    static constexpr double slopeOver=.3;   // m of way at least to know a slope
    // Seconds at rest getting on and off, in which the keys do nothing.
    static constexpr double mounting=.833,dismounting=.667;
    // On the run with the forward key: one record still, then ahead at the
    // speed of the clip, whatever the keys do. These are of the mount two
    // recordings share, INFERRED to be the horse. Others went 5.6 to 9.4 getting
    // on and 6.0 to 8.7 getting off, up to 1.5 m more or less in all.
    static constexpr double clipLasts=.533,clipOn=6.35,clipOff=6.45;
    static constexpr double longestFrame=.1;

    void begin(Vec3 place,double speed,double facing) {
        *this={};
        latest_.place=place;
        speed_=std::isfinite(speed) ? std::max(0.,speed) : 0;
        facing_=std::isfinite(facing) ? wrap(facing) : 0;
        latest_.velocity=velocity();
    }
    // Another place for the same ride. What it knows of roads and dash stays.
    void moveTo(Vec3 place) { latest_.place=place; air_=fall_=0; }
    void resume(Vec3 place,double speed,double facing) { moveTo(place); speed_=speed; facing_=wrap(facing); latest_.velocity=velocity(); }
    void hold(double seconds) { hold_=seconds; }
    void clip(double speed) { clip_=clipLasts; clipSpeed_=speed; waits_=true; }
    [[nodiscard]] bool held() const { return hold_>1e-3 || clip_>1e-3; } // the keys do nothing

    [[nodiscard]] Result const& latest() const { return latest_; }
    [[nodiscard]] double facing() const { return facing_; }
    [[nodiscard]] double speed() const { return speed_; }
    [[nodiscard]] double airborne() const { return air_; }
    // How much of a wrong facing a record with keys leaves.
    [[nodiscard]] static double keeps(double speed,double seconds) { return std::pow(1-rate(speed),seconds*30); }
    [[nodiscard]] static Stature stature() { return {.41,.342}; } // INFERRED, the player's own

    Result const& apply(RideInput const& in,RideRow const& row,RoadMap::Ground ground,PhysicalMap const* map) {
        auto ahead=static_cast<std::uint16_t>(in.record-latest_.record);
        if (started_ && (!ahead || ahead>=0x8000)) { latest_.applied=false; return latest_; }
        latest_.skipped=started_ ? ahead-1 : 0;
        started_=true;
        latest_.record=in.record; latest_.applied=true; latest_.mapped=map!=nullptr; latest_.blocked=false;
        double dt=std::isfinite(in.seconds) ? std::clamp(in.seconds,0.,longestFrame) : 0;
        if (dt<=0) return latest_;
        offRoad_=ground==RoadMap::Ground::road ? 0 : offRoad_+dt;
        dashed_=in.dash ? dashed_+dt : 0;
        if (hold_>1e-3) { hold_-=dt; speed_=0; latest_.velocity={}; return latest_; }
        if (clip_>1e-3) {
            clip_-=dt;
            if (std::exchange(waits_,false)) return latest_;
            speed_=std::max(clipSpeed_,speed_-brake*dt);
        } else if (air_<=0) steer(in,row,dt);
        if (map) {
            try { move(*map,dt); }
            catch (std::exception const&) { latest_.mapped=false; }
        } else {
            auto v=velocity();
            latest_.place.x+=v.x*dt; latest_.place.y+=v.y*dt;
        }
        return latest_;
    }

private:
    [[nodiscard]] static double wrap(double a) { return std::remainder(a,2*std::numbers::pi); }
    [[nodiscard]] static double rate(double speed) {
        return speed<midSpeed ? std::lerp(turnSlow,turnMid,std::max(0.,speed)/midSpeed)
                              : std::lerp(turnMid,turnFast,std::min(1.,(speed-midSpeed)/(fastSpeed-midSpeed)));
    }
    // Share of the full speed a mount aims at while it still has to turn so far.
    // Fitted to two recordings, checked on others. Above 1.6 it all but stands.
    [[nodiscard]] static double part(double gap) {
        constexpr std::array<std::array<double,2>,7> curve{{{.8,1},{.95,.65},{1.12,.4},{1.25,.37},{1.5,.345},{1.6,.05},{3.2,.05}}};
        if (gap<=curve[0][0]) return 1;
        for (std::size_t i=1;i<curve.size();++i)
            if (gap<=curve[i][0]) return std::lerp(curve[i-1][1],curve[i][1],(gap-curve[i-1][0])/(curve[i][0]-curve[i-1][0]));
        return curve.back()[1];
    }
    [[nodiscard]] Vec3 velocity() const { return {-std::sin(facing_)*speed_,std::cos(facing_)*speed_,0}; }

    void steer(RideInput const& in,RideRow const& row,double dt) {
        double on=std::clamp(1-(offRoad_-roadHolds)/roadFades,0.,1.);
        bool dash=dashed_>dashAfter;
        double aims=0;
        if (in.forward || in.right) {
            double gap=wrap(in.yaw-std::atan2(in.right,in.forward)-facing_);
            aims=(dash ? row.dash*std::lerp(row.offRoad*row.offRoadCharm,row.onRoad*row.onRoadCharm,on)
                       : std::lerp(row.offRoad,row.onRoad,on))*part(std::abs(gap));
            if (flat_>=slopeOver) aims*=rise_>steep*flat_ ? uphill : rise_<-steep*flat_ ? downhill : 1;
            facing_=wrap(facing_+gap*(1-keeps(speed_,dt)));
        }
        double gains=std::lerp(accelOff,accelOn,on)*(dash ? dashAccel : 1);
        speed_=speed_<aims ? std::min(aims,speed_+gains*dt) : std::max(aims,speed_-brake*dt);
    }

    // The speed is the one along the slope. In short strides, a record at full
    // speed is more than half a metre and would run into what it can step over.
    void move(PhysicalMap const& map,double dt) {
        auto from=latest_.place;
        auto way=velocity();
        int strides=std::max(1,static_cast<int>(std::ceil(speed_*dt/.25)));
        double part=dt/strides;
        Kinematics body{from,{way.x,way.y,fall_},air_<=0};
        body.stature=stature();
        for (int i=0;i<strides;++i) {
            auto at=body.feet;
            auto stride=[&](double share) {
                Kinematics next{at,{way.x*share,way.y*share,fall_},body.grounded};
                next.stature=stature();
                return map.advance(next,next.grounded ? PhysicalMap::Descent::followTreads : PhysicalMap::Descent::freeFall,part);
            };
            auto next=stride(1);
            if (next.blocked && body.grounded && speed_*part>.02) {
                Vec3 goal{at.x+way.x*part,at.y+way.y*part,at.z};
                if (auto up=map.stepUp(at,goal,speed_*part,stature())) next=map.place(*up,stature());
            }
            double flat=std::hypot(next.feet.x-at.x,next.feet.y-at.y),rise=next.feet.z-at.z;
            if (body.grounded && next.grounded && !next.blocked && flat>1e-6 && std::abs(rise)>.02*flat)
                next=stride(flat/std::hypot(flat,rise));
            latest_.blocked=latest_.blocked || next.blocked;
            fall_=next.grounded ? 0 : next.velocity.z;
            body=next;
        }
        latest_.place=body.feet;
        latest_.grounded=body.grounded;
        air_=body.grounded ? 0 : air_+dt;
        double flat=std::hypot(body.feet.x-from.x,body.feet.y-from.y),rise=body.feet.z-from.z;
        // A wall takes the speed. INFERRED: one recorded gate stopped a mount at once.
        if (latest_.blocked) speed_=std::min(speed_,std::hypot(flat,rise)/dt);
        // The slope of the last three records.
        last_[next_]={flat,rise};
        next_=(next_+1)%last_.size();
        flat_=rise_=0;
        for (auto const& l:last_) { flat_+=l[0]; rise_+=l[1]; }
        latest_.velocity={(body.feet.x-from.x)/dt,(body.feet.y-from.y)/dt,body.grounded ? rise/dt : fall_};
    }

    Result latest_{};
    double speed_{},facing_{};
    double offRoad_{roadHolds+roadFades}; // s since the last road
    double dashed_{},hold_{},clip_{},clipSpeed_{};
    bool waits_{};
    double air_{},fall_{};                // s off the ground, m/s up
    std::array<std::array<double,2>,3> last_{};
    std::size_t next_{};
    double flat_{},rise_{};
    bool started_{};
};

} // namespace everward
