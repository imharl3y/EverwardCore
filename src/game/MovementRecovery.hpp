#pragma once
#include "game/Navigation.hpp"
#include "game/World.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <optional>

namespace everward {
// Only resolved ground points are used for relocation. The input estimate
// selects the layer to probe, and never becomes a checkpoint on its own.
class MovementRecovery {
    std::deque<Vec3> trail_,corrections_;
    static double distance(Vec3 a,Vec3 b) {
        return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);
    }
    bool recent(Vec3 p) const {
        return std::ranges::any_of(corrections_,[&](Vec3 q){return distance(p,q)<.5;});
    }
    static bool stable(Kinematics const& b) {
        return b.grounded && !b.blocked && !b.ceiling && !b.followHeight;
    }
public:
    void remember(Kinematics const& body) {
        if (!stable(body) || (!trail_.empty() && distance(body.feet,trail_.back())<.3)) return;
        trail_.push_back(body.feet);
        if (trail_.size()>48) trail_.pop_front();
    }
    // Newest place where the body stood free and supported.
    std::optional<Vec3> safest() const {
        if (trail_.empty()) return {};
        return trail_.back();
    }
    void sent(Vec3 p) {
        corrections_.push_back(p);
        if (corrections_.size()>4) corrections_.pop_front();
    }
    static std::optional<Vec3> ground(PhysicalMap const& map,Vec3 estimate,double tolerance=.5) try {
        if (!std::isfinite(estimate.z) || !map.terrain().contains(estimate.x,estimate.y)) return {};
        // Don't let stand() search up through an occupied point.
        (void)map.place(estimate);
        auto p=Navigation(&map).stand(estimate);
        if (!p || distance(*p,estimate)>tolerance || map.water(*p).swimming) return {};
        auto body=map.place(*p);
        if (!stable(body) || body.feet!=*p) return {};
        // A legal resting contact can still be pinned in a narrow corner.
        // Require an escape stride and revalidate even old breadcrumbs.
        for (Vec3 dir:{Vec3{1,0,0},Vec3{-1,0,0},Vec3{0,1,0},Vec3{0,-1,0}}) {
            auto next=body;
            next.velocity={dir.x*4,dir.y*4,0};
            next=map.advance(next);
            if (stable(next) && distance(next.feet,*p)>.10) return p;
        }
        return {};
    } catch (std::invalid_argument const&) { return {}; }

    std::optional<Vec3> resolve(PhysicalMap const& map,Vec3 from,Vec3 estimate,
                                double seconds,double pace) const {
        // Bound displacement by actual time apart as well as local tracking
        // range. A long pause must never authorize a cross-map jump.
        if (!(seconds>0 && pace>0)) return {};
        double budget=std::min(16.,seconds*pace);
        if (!(distance(from,estimate)<=budget) || estimate.z-from.z>3.18) return {};
        auto p=ground(map,estimate);
        if (!p || distance(from,*p)>budget || p->z-from.z>3.18 || distance(*p,from)<.1)
            return {};
        return p;
    }
    // A moving estimate must also agree with a visible destination on
    // this layer. clear() checks one metre above the supplied positions.
    // Check eye height over low platform sides, never above a full wall.
    static bool visibleWalk(PhysicalMap const& map,Vec3 from,Vec3 to) {
        if (std::abs(to.z-from.z)>.5) return false;
        if (map.clear(from,to)) return true;
        from.z+=.6;
        to.z+=.6;
        return map.clear(from,to);
    }
    std::optional<Vec3> fallback(PhysicalMap const& map,Kinematics const& body) const {
        auto usable=[&](Vec3 p)->std::optional<Vec3>{
            if (recent(p) || (!stable(body) && distance(p,body.feet)<.35)) return {};
            return ground(map,p,.05);
        };
        if (stable(body)) if (auto p=usable(body.feet)) return p;
        for (auto i=trail_.rbegin();i!=trail_.rend();++i)
            if (auto p=usable(*i)) return p;
        // A new session can start with a single breadcrumb. Find a nearby
        // alternative only by a swept, supported step from that known spot.
        if (stable(body)) for (Vec3 dir:{Vec3{1,0,0},Vec3{-1,0,0},Vec3{0,1,0},Vec3{0,-1,0}}) try {
            auto probe=body;
            for (int i=0;i<4;++i) {
                probe.velocity={dir.x*6,dir.y*6,0};
                probe=map.advance(probe);
                if (!stable(probe)) break;
                if (auto p=usable(probe.feet)) return p;
            }
        } catch (SolidOverlap const&) {}
        return {};
    }
};
} // namespace everward
