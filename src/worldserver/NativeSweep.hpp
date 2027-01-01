#pragma once

#include "game/Battle.hpp"
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace everward {
// Shared native melee geometry. An ability with a wind-up uses the same
// sweep at its damage frame, not a wider arc or a later automatic retry.
struct NativeSweep {
    static double radius(std::string const& base) {
        auto lower=base;
        for (char& c:lower) if (c>='A' && c<='Z') c+=32;
        if (lower.contains("tendril")) return 1.4;
        if (lower.contains("swordsman")) return 1.25;
        if (lower.contains("villager")) return .95;
        return 1.;
    }
    // Keep the existing centre reach separate from the collision radius.
    // The latter is the selected spawn's horizontal capsule, not extra
    // weapon length. A hit can graze a flank without crossing the centre.
    enum class Contact { range, angle, centre, flank };
    static Contact contact(double distance,double off,double body,bool light,bool longArm,double capsule) {
        constexpr double degree=std::numbers::pi/180;
        if (!(distance>=0 && off>=0 && off<=std::numbers::pi && body>0)) return Contact::range;
        if (distance<.85 || (distance<=body+.2 && off<=110*degree)) return Contact::centre;
        auto limit=light ? body+1.3 : 3.;
        auto half=(light ? 60 : 25)*degree;
        if (distance>limit) {
            if (!light || !longArm || distance>body+1.5) return Contact::range;
            half=15*degree;
        }
        if (off<=half) return Contact::centre;
        if (off>90*degree) return Contact::angle;
        // The perpendicular projection is on the finite sector edge since
        // the target is forward and within the radial cap above. Without a
        // measured capsule keep the previous centre and long-arm tests.
        auto side=distance*std::sin(off-half);
        if (light && longArm && distance<=limit && side<=body-.35) return Contact::centre;
        return std::isfinite(capsule) && capsule>0 && side<=capsule ? Contact::flank : Contact::angle;
    }
    static bool reached(double distance,double off,double body,bool light,bool longArm,double capsule=0) {
        auto hit=contact(distance,off,body,light,longArm,capsule);
        return hit==Contact::centre || hit==Contact::flank;
    }

    // Select at most one direct target. Keypress priority cannot override
    // visibility, current range, angle, life or world collision.
    CombatId selected{};
    unsigned visible{},inReach{},inArc{},clear{};
    template<class Position,class Delivered,class Accessible,class Capsule>
    static NativeSweep executioner(std::map<CombatId,Enemy> const& enemies,Vec3 feet,Vec3 aim,
                                   double reach,CombatId preferred,Position position,
                                   Delivered const& delivered,Accessible accessible,Capsule capsule) {
        NativeSweep result;
        std::pair<double,CombatId> best{std::numeric_limits<double>::infinity(),0};
        for (auto const& [id,enemy]:enemies) {
            if (id<=spawnBase || enemy.health<=0 || !delivered(id)) continue;
            ++result.visible;
            auto q=position(id);
            double x=q.x-feet.x,y=q.y-feet.y,z=q.z-feet.z;
            auto distance=std::hypot(x,y);
            if (std::hypot(distance,z)>reach) continue;
            ++result.inReach;
            double off=std::abs(std::atan2(x*aim.y-y*aim.x,x*aim.x+y*aim.y));
            if (!reached(distance,off,radius(enemy.base),true,false,capsule(id))) continue;
            ++result.inArc;
            if (!accessible(id)) continue;
            ++result.clear;
            std::pair<double,CombatId> score{id==preferred ? -1. : distance+2*off,id};
            if (score<best) best=score;
        }
        result.selected=best.second;
        return result;
    }
};
} // namespace everward
