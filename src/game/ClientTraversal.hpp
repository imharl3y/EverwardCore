#pragma once
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/World.hpp"
#include "game/WorldEntry.hpp"
#include <algorithm>
#include <cmath>
#include <optional>

namespace everward {
// Track a single native action. A report names the ledge only at the
// start, while the client continues climbing after the keys go neutral.
class ClientTraversal {
    struct Action {
        Vec3 start;
        double reference;
        std::uint64_t since;
        std::optional<NativeInput::Ledge> edge;
        bool wall{},lifted{};
    };
    std::optional<Action> active_;
    std::optional<double> lastHeight_;
    Vec3 estimate_{};
    std::uint64_t reported_{};
    static double flat(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y); }
public:
    enum class Result { idle, tracking, landed };
    [[nodiscard]] ClientMotion::Mode mode(Kinematics const& body,bool swimming,bool riding) const {
        using Mode=ClientMotion::Mode;
        if (swimming) return Mode::swimming;
        if (active_ && (active_->edge || (active_->wall && estimate_.z>active_->reference+.30)))
            return Mode::climbing;
        if (riding) return Mode::riding;
        if (!body.grounded) {
            if (active_ && active_->lifted && estimate_.z>body.feet.z) return Mode::jumping;
            return body.velocity.z>0 ? Mode::jumping : Mode::falling;
        }
        return Mode::ground;
    }
    bool observe(NativeInput const& frame,Vec3 estimate,Kinematics const& body,std::uint64_t tick,bool riding=false) {
        if (tick-reported_>3) {
            active_.reset();
            lastHeight_.reset();
        }
        const auto before=lastHeight_;
        lastHeight_=estimate.z;
        reported_=tick;
        estimate_=estimate;
        auto edge=frame.ledge;
        if (edge && (edge->kind==1 || flat(edge->point,body.feet)>1.8 ||
                     edge->point.z<=body.feet.z+.30 || edge->point.z>body.feet.z+3.18))
            edge.reset(); // Vault crossings stay with the existing vault solver.
        if (frame.traversal && (!edge || riding)) { active_.reset(); return false; }
        if (active_ && edge && !active_->edge && tick-active_->since<=World::ticksPerSecond) {
            active_->edge=edge;
            return true;
        }
        if (active_ || !body.grounded || (!frame.startsJump() && !edge)) return false;
        active_=Action{body.feet,before.value_or(estimate.z),tick,edge,body.blocked};
        return true;
    }

    Result step(World& world,std::int64_t id,double ridingSpeed=0) {
        if (!active_) return Result::idle;
        auto const tick=world.tick();
        auto const& body=world.body(id);
        auto& a=*active_;
        auto const p=body.feet;
        auto const age=tick-a.since;
        constexpr auto hz=World::ticksPerSecond;
        auto cancel=[&]{active_.reset();return Result::idle;};
        if (!world.map() || tick-reported_>3 || age>hz+hz/2 || body.ceiling ||
            world.map()->water(p).swimming || flat(p,a.start)>12) return cancel();
        a.wall|=body.blocked;
        if (a.lifted && body.grounded && p.z>a.start.z+.30) return cancel();
        auto const rise=estimate_.z-a.reference;
        // A ledge is a hint. Require the same wall, clearance, horizontal
        // sweep, walkable support and elapsed movement budget as a mantle.
        // At the lip, the final foot position can be behind the named edge.
        if (ridingSpeed<=0 && body.grounded && (a.edge || (a.wall && rise>.30))) {
            auto const budget=8.*age/hz-flat(p,a.start);
            auto tryTop=[&](Vec3 target) {
                if (budget<=0 || flat(p,target)>1.8 || target.z<=p.z+.30) return false;
                auto q=world.map()->obstacleTop(p,target,target,budget);
                if (!q) return false;
                world.move(id,q->x,q->y,q->z);
                return true;
            };
            bool near=!a.edge || (flat(estimate_,a.edge->point)<.8 &&
                                 std::abs(estimate_.z-a.edge->point.z)<.35);
            if ((a.edge && tryTop(a.edge->point)) || (near && tryTop(estimate_))) {
                active_.reset();
                return Result::landed;
            }
        }
        // A climb is not a free jump. Don't lift the actor up the side
        // of a wall or keep it hovering after reports stop.
        if (a.edge || (a.wall && rise>1.45)) return Result::idle;
        constexpr double maxRise=PhysicalMap::jumpSpeed*PhysicalMap::jumpSpeed/(2*9.81);
        if (age>hz || rise>maxRise+.18 || rise<-.30 || flat(p,estimate_)>1.8 ||
            (a.lifted && body.grounded && !a.wall)) return cancel();
        if (rise<.07) {
            if (a.lifted && !a.wall) return cancel();
            return Result::idle;
        }
        auto z=a.start.z+std::min(rise,maxRise);
        if (z<=p.z && body.grounded) return Result::idle;
        world.followHeight(id,z);
        a.lifted=true;
        return Result::tracking;
    }
};
} // namespace everward
#endif
