#pragma once
#include "game/Navigation.hpp"
#include "game/World.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace everward {
// Player runtime only. The simulated body takes the player's own path, step
// by step, on the ground and in the air. The path may not pass a solid, and
// the body must fit where it is put. When it cannot follow, the controller
// walks it as before, and it returns to the player as soon as a clear path
// ends on a real surface.
// The limits are the earlier, stricter rule: wait first, then move only as
// far and as high as the elapsed time allows. They only guard against a
// client that lies about its place.
class PlayerCatchUp {
public:
    static constexpr double together=.35; // body and player count as one place
    static constexpr double apart=.5;
    static constexpr double farthest=16,highest=3.18; // as in MovementRecovery
    static constexpr double surface=.35; // height the estimate may be off by
    static constexpr std::uint64_t wait=World::ticksPerSecond*2/5;
    static constexpr std::uint64_t stale=World::ticksPerSecond/3;

    static constexpr double cut=4; // a longer step is a camera cut, not a move
    static constexpr int hold=World::ticksPerSecond/2;
    static constexpr double leap=1;
    static constexpr double hover=1; // as far as a floating estimate is lowered

    [[nodiscard]] static bool limits() {
        auto value=std::getenv("EVERWARD_MOVEMENT_LIMITS");
        return value && std::string_view(value)=="1";
    }
    explicit PlayerCatchUp(bool limited=limits()) : limited_(limited) {}

    void reset() { agreed_.reset(); last_.reset(); }

    // Once per world step without the limits. The place for the body, or
    // nothing if it is there already or the controller has to walk it.
    std::optional<Vec3> follow(PhysicalMap const& map,Kinematics const& body,Vec3 player,
                               std::uint64_t reported,std::uint64_t tick) {
        if (!std::isfinite(player.x+player.y+player.z) || tick-reported>stale) { reset(); return {}; }
        double gap=distance(body.feet,player);
        if (!agreed_ || (!open_ && gap<=together)) {
            if (gap>together) return {};
            held_=0;
            agreed_=tick;
            path_=body.feet;
            open_=true;
            height_=player.z;
            seen_=reported;
            climb_=0;
            level_=tick;
        }
        if (reported!=seen_) {
            double speed=(player.z-height_)*World::ticksPerSecond/static_cast<double>(reported-seen_);
            climb_+=(speed-climb_)*.5;
            height_=player.z;
            seen_=reported;
        }
        if (std::abs(climb_)>.5) level_=tick;
        // Look again from the last clear place, or from where the controller
        // walked the body. A line past the solid joins both again.
        if (distance(path_,player)>.01 && (open_ || tick%3==0)) {
            auto way=[&](Vec3 from) { return distance(from,player)<=cut && map.clear(from,player); };
            open_=map.terrain().contains(player.x,player.y) && (way(path_) || (!open_ && way(body.feet)));
            if (open_) path_=player;
        }
        if (!open_) { last_.reset(); return {}; }
        auto p=place(map,player,tick-level_>=World::ticksPerSecond/2);
        if (p) { last_=p; held_=0; }
        // Climbing past an edge. Stay for a moment instead of falling off it.
        else if (last_ && held_<hold && distance(*last_,player)<=1.5) { ++held_; p=last_; }
        else last_.reset();
        if (!p || distance(*p,body.feet)<.01) return {};
        // Nobody covers this much in a step. After a camera cut or a long
        // gap the body joins the player on a surface, never in the air.
        if (distance(*p,body.feet)>leap && !landing(map,*p)) { last_.reset(); return {}; }
        return p;
    }
    [[nodiscard]] bool limited() const { return limited_; }

    // Once per world step. pace is the fastest the player can travel.
    std::optional<Vec3> step(PhysicalMap const& map,Kinematics const& body,Vec3 player,
                             std::uint64_t reported,std::uint64_t tick,double pace) {
        if (!std::isfinite(player.x+player.y+player.z) || tick-reported>stale) { reset(); return {}; }
        double gap=distance(body.feet,player);
        if (gap<=together && !body.ceiling) {
            agreed_=tick;
            anchor_=body.feet;
            moved_=contact_=tick;
            path_=body.feet;
            open_=true;
            touched_=false;
            return {};
        }
        if (!agreed_) return {};
        if (body.blocked) { contact_=tick; touched_=true; }
        if (distance(anchor_,body.feet)>.25) { anchor_=body.feet; moved_=tick; }
        // Follow the player's way piece by piece. One solid in it ends the
        // attempt until both are together again.
        if (open_ && distance(path_,player)>.2) {
            open_=map.terrain().contains(player.x,player.y) && map.clear(path_,player);
            path_=player;
        }
        // A short gap in the reports keeps the path but moves nothing.
        if (!open_ || gap<apart || tick-*agreed_<wait || tick-reported>3 || tick%3) return {};
        bool stuck=(touched_ && tick-contact_<=6) || tick-moved_>=wait;
        double budget=std::min(farthest,pace*static_cast<double>(tick-*agreed_)/World::ticksPerSecond);
        if (!stuck || gap>budget || player.z-body.feet.z>highest) return {};
        auto p=landing(map,player);
        if (!p || distance(body.feet,*p)<=together || distance(body.feet,*p)>budget) return {};
        reset();
        return p;
    }

    // A surface under the player that holds the body and lets it leave again.
    static std::optional<Vec3> landing(PhysicalMap const& map,Vec3 player) try {
        auto p=Navigation(&map).stand(player);
        if (!p || std::abs(p->z-player.z)>surface || map.water(*p).swimming) return {};
        auto rest=map.place(*p);
        if (!rest.grounded || rest.feet!=*p) return {};
        for (int i=0;i<8;++i) {
            auto next=rest;
            next.velocity={4*std::cos(i*.7853981634),4*std::sin(i*.7853981634),0};
            next=map.advance(next);
            if (!next.blocked && !next.ceiling && std::hypot(next.feet.x-p->x,next.feet.y-p->y)>.1) return p;
        }
        return {};
    } catch (std::invalid_argument const&) { return {}; }

private:
    // The surface the player is on, or the free place in the air.
    std::optional<Vec3> place(PhysicalMap const& map,Vec3 player,bool level) const try {
        if (map.water(player).swimming) return {};
        auto p=Navigation(&map).stand(player);
        double off=p ? std::abs(p->z-player.z) : 1e9;
        // While rising or falling only the last centimetres are a landing.
        if (off<=(std::abs(climb_)<1 ? surface : .12)) return fits(map,*p);
        // A player does not float. The estimate is too high.
        if (level) return off<=hover ? fits(map,*p) : std::nullopt;
        if (auto air=fits(map,player)) return air;
        // A climber touches the solid. Take the nearest place that is free
        // and in plain sight of the player's own.
        for (double out:{.2,.4,.6}) {
            Vec3 up{player.x,player.y,player.z+out};
            if (auto air=fits(map,up); air && map.clear(player,*air)) return air;
            for (int i=0;i<8;++i) {
                Vec3 side{player.x+out*std::cos(i*.7853981634),player.y+out*std::sin(i*.7853981634),player.z};
                if (auto air=fits(map,side); air && map.clear(player,*air)) return air;
            }
        }
        return {};
    } catch (std::invalid_argument const&) { return {}; }

    // A free place for the body, not moved by more than the ground's own step.
    static std::optional<Vec3> fits(PhysicalMap const& map,Vec3 p) try {
        auto at=map.place(p);
        if (distance(at.feet,p)>surface) return {};
        return at.feet;
    } catch (std::invalid_argument const&) { return {}; }

    bool limited_{};
    double height_{},climb_{};
    std::uint64_t seen_{},level_{};
    std::optional<Vec3> last_{};
    int held_{};
    static double distance(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
    std::optional<std::uint64_t> agreed_{};
    Vec3 path_{},anchor_{};
    std::uint64_t moved_{},contact_{};
    bool open_{},touched_{};
};
} // namespace everward
