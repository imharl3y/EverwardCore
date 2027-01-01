#pragma once
#include "game/Population.hpp"
#include "game/World.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace everward::steering {
constexpr double circle=2*std::numbers::pi;

// Angles are measured to each side, not full apertures. A combat
// profile is only for a known threat, never ambient acquisition.
inline bool sees(Spawn const& s,bool known,Vec3 p,double yaw,Vec3 target,double adjustment) {
    bool combat=known && s.combatSight>0 && s.combatCone>0;
    double reach=combat ? s.combatSight : s.sight;
    double cone=combat ? s.combatCone : s.cone;
    auto dx=p.x-target.x,dy=target.y-p.y,dz=target.z-p.z;
    return reach>0 && cone>0 && std::abs(dz)<=4 && std::hypot(dx,dy,dz)<=reach+adjustment &&
           ((!dx && !dy) || std::abs(std::remainder(std::atan2(dx,dy)-yaw,circle))<=cone);
}

// No faction links are exported. Restrict sharing to matching hostile
// templates with explicit settings and their own combat vision.
inline bool canShare(Spawn const& caller,Spawn const& other,double distance) {
    return caller.hostile && other.hostile && caller.base==other.base &&
           caller.group.distance>0 && caller.group.shareCap>0 && distance<=caller.group.distance &&
           other.group.distance>0 && other.group.shareCap>0 && other.combatSight>0 && other.combatCone>0;
}

// The exported walk field is CombatWalkMaxSpeed. Do not substitute it
// for AmbientNavMaxSpeed. Missing settings use the host walking pace.
inline double ambient(Spawn const& s) {
    if (s.behavior=="wander" && s.motion.wanderSpeed>0 && s.motion.ambientSpeed>0)
        return std::min(s.motion.wanderSpeed,s.motion.ambientSpeed);
    return s.motion.ambientSpeed>0 ? s.motion.ambientSpeed : 1.5;
}

inline double run(Spawn const& s,double navSpeed=0.) {
    // A task-specific speed must still obey the variant's run limit.
    if (navSpeed>0) return s.run>0 ? std::min(navSpeed,s.run) : navSpeed;
    return s.run>0 ? s.run : 3.5;
}

inline double turn(double from,double to,double degreesPerSecond) {
    if (degreesPerSecond<=0) return to;
    double step=degreesPerSecond*(circle/360)/World::ticksPerSecond;
    auto delta=std::remainder(to-from,circle);
    return std::remainder(from+std::clamp(delta,-step,step),circle);
}

// Bound the existing escape leg by the remaining distance along its ray
// inside the authored combat leash. Do not turn back a whole leg early.
inline Vec3 escape(Vec3 p,Vec3 target,Vec3 home,double leash,double leg) {
    double dx=p.x-target.x,dy=p.y-target.y;
    double length=std::hypot(dx,dy);
    if (length==0 || leash<=0 || leg<=0) return p;
    dx/=length;
    dy/=length;
    double x=p.x-home.x,y=p.y-home.y,z=p.z-home.z;
    double residual=leash*leash-(x*x+y*y+z*z);
    if (residual<0) return p;
    double projection=x*dx+y*dy;
    double d=std::min(leg,std::sqrt(projection*projection+residual)-projection);
    return {p.x+dx*d,p.y+dy*d,p.z};
}

// A deterministic choice within the variant's wander band. Keep this
// independent of combat RNG and anchored to the creature's home leash.
inline Vec3 wander(Spawn const& s,Vec3 home,std::int64_t waypoint) {
    double seed=double(s.key%100000)*.61803398875;
    double phase=double(waypoint%100000);
    double angle=circle*std::fmod(seed+phase*.38196601125,1.);
    auto const& m=s.motion;
    double r=m.wanderMax>0 ? std::lerp(m.wanderMin,m.wanderMax,std::fmod(seed+phase*.41421356237,1.)) : 3.;
    if (s.ambientLeash>0) r=std::min(s.ambientLeash,r);
    return {home.x+r*std::cos(angle),home.y+r*std::sin(angle),home.z};
}
} // namespace everward::steering
