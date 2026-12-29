#include "game/Encounters.hpp"
#include "game/Combat.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>

namespace everward {
namespace {
using Id = CombatId;
using std::to_string;
constexpr double tau = 2 * std::numbers::pi;
double gap(Vec3 a, Vec3 b) { return std::hypot(b.x-a.x,b.y-a.y,b.z-a.z); }
double bearing(Vec3 a, Vec3 b) { return std::atan2(a.x-b.x,b.y-a.y); }
double leash(Spawn const& s) { return s.leash > 0 ? s.leash : 36; }
} // namespace

void Encounters::change(Id id, Brain& b, Intent mode) {
    if (b.mode == mode) return;
    b.mode = mode;
    b.due = 0;
    paths_.erase(id);
}

// Stable nearest-player tie break. Acquisition needs an explicit ambient
// profile. The home range bounds a pursuit once sight has been established.
CombatId Encounters::acquire(Vec3 p, Brain const& b, Spawn const& s) const {
    if (!s.hostile || !s.sight || !s.cone) return 0;
    Id result{};
    double best = std::numeric_limits<double>::infinity();
    for (Id actor : state_.participants) {
        if (!combat_.battle_.players.at(actor).health) continue;
        auto target = position(actor);
        auto d = gap(p,target);
        if (d >= best || std::abs(p.z-target.z) > 4 || gap(b.home,target) > leash(s)) continue;
        int level = combat_.levels_.level(combat_.characters_.at(actor));
        if (d > s.sight + population_.visionAdjustment(s.level-level)) continue;
        if ((target.x != p.x || target.y != p.y) &&
            std::abs(std::remainder(bearing(p,target)-b.yaw,tau)) > s.cone) continue;
        if (auto map = combat_.world_.map(); map && !map->clear(p,target)) continue;
        result = actor;
        best = d;
    }
    return result;
}

void Encounters::move(Id id, Brain& b, Vec3 goal, double speed, double stop) {
    auto p = position(id);
    auto now = combat_.after();
    auto& path = paths_[id];
    if (gap(path.goal,goal) > .75) {
        path.steps.clear();
        path.retry = 0;
    }
    if (path.steps.empty()) {
        if (path.retry > now || !searches_) return;
        --searches_;
        lastPlanner_ = id;
        path.goal = goal;
        // Keep searches local on long patrol legs. A new leg is planned
        // when the last checked waypoint has actually been reached.
        auto length = gap(p,goal);
        if (length > 16) {
            auto f = 16 / length;
            goal = {std::lerp(p.x,goal.x,f),std::lerp(p.y,goal.y,f),std::lerp(p.z,goal.z,f)};
            if (auto map = combat_.world_.map(); map && map->terrain().contains(goal.x,goal.y))
                goal.z = map->terrain().height(goal.x,goal.y);
            stop = .25;
        }
        auto steps = nav_.route(p,goal,stop);
        if (steps.empty()) {
            path.retry = combat_.after(World::ticksPerSecond);
            return;
        }
        path.steps.assign(steps.begin(),steps.end());
    }
    auto next = nav_.step(p,path.steps.front(),speed / World::ticksPerSecond);
    if (next == p) {
        path.steps.clear();
        path.retry = combat_.after(World::ticksPerSecond);
        return;
    }
    if (next.x != p.x || next.y != p.y) b.yaw = bearing(p,next);
    combat_.world_.move(id,next.x,next.y,next.z);
    if (gap(next,path.steps.front()) <= 1e-5) path.steps.pop_front();
}

void Encounters::update(Id id, Brain& b, Spawn const& s, Enemy& e) {
    auto now = combat_.after();
    if (e.respawn) {
        if (now < e.respawn) return;
        combat_.world_.move(id,b.home.x,b.home.y,b.home.z);
        e = Enemy{s.base,s.level,combat_.damage_.enemyHealth(s.base,s.level)};
        b = Brain{b.home,s.yaw};
        combat_.emit_("combat.enemy_respawn","id="+to_string(id));
        return;
    }
    auto p = position(id);
    auto map = combat_.world_.map();
    // Movement defaults are the local controller's walking and running
    // rates when no movement profile was exported for the variant.
    double run = s.run > 0 ? s.run : 3.5;
    double walk = s.walk > 0 ? s.walk : 1.5;
    if (e.target) {
        auto target = position(e.target);
        if (!combat_.battle_.players.at(e.target).health || gap(b.home,target) > leash(s) ||
            gap(p,b.home) > leash(s) || std::abs(target.z-p.z) > 4 ||
            (b.mode == Intent::alert && (gap(p,target) > s.sight || (map && !map->clear(p,target))))) {
            e.target = 0;
            change(id,b,Intent::returning);
        }
    }
    if (!e.target && b.mode != Intent::returning) {
        e.target = acquire(p,b,s);
        if (e.target) {
            e.slot = 24;
            if (s.alertTicks) {
                change(id,b,Intent::alert);
                b.due = combat_.after(s.alertTicks);
            }
            combat_.emit_("ai.acquire","id="+to_string(id)+" target="+to_string(e.target));
        }
    }
    if (e.target) {
        if (b.mode == Intent::alert && now < b.due) return;
        auto target = position(e.target);
        if (s.prey) {
            change(id,b,Intent::flee);
            double a = std::atan2(p.y-target.y,p.x-target.x);
            auto& path = paths_[id];
            Vec3 goal = path.steps.empty() ? Vec3{p.x+5*std::cos(a),p.y+5*std::sin(a),p.z} : path.goal;
            if (gap(goal,b.home) > leash(s)) {
                e.target = 0;
                change(id,b,Intent::returning);
            } else move(id,b,goal,run,.1);
            return;
        }
        auto reach = combat_.damage_.enemyReach();
        if (b.mode == Intent::attack && b.due) {
            if (b.due > now) return;
            b.due = 0;
            // Contact is a second eligibility check. Neither the start of
            // the windup nor its persistence across a restart guarantees a hit.
            if (combat_.reachable(id,e.target,reach)) combat_.retaliate(id,e);
            else combat_.emit_("ai.miss","id="+to_string(id)+" target="+to_string(e.target));
            return;
        }
        if (combat_.reachable(id,e.target,reach)) {
            change(id,b,Intent::attack);
            if (p.x != target.x || p.y != target.y) b.yaw = bearing(p,target);
            if (now >= e.attackReady) {
                int cooldown = combat_.damage_.enemyCooldown();
                b.due = combat_.after(s.windupTicks ? s.windupTicks : cooldown);
                e.attackReady = std::max(b.due,combat_.after(cooldown));
                combat_.emit_("ai.windup","id="+to_string(id)+" target="+to_string(e.target)+" due="+to_string(b.due));
            }
        } else {
            change(id,b,Intent::chase);
            // Aim one body radius inside the limit, while keeping the
            // exact same attack check at both commitment and contact.
            move(id,b,target,run,std::max(.0,reach-.35));
        }
        return;
    }
    if (b.mode == Intent::returning) {
        if (gap(p,b.home) > .05) {
            move(id,b,b.home,run,0);
            return;
        }
        b.yaw = s.yaw;
        change(id,b,Intent::idle);
    }
    if (s.behavior == "patrol" && !s.patrol.empty()) {
        change(id,b,Intent::patrol);
        auto count = static_cast<Id>(s.patrol.size());
        b.waypoint %= count;
        auto goal = s.patrol[static_cast<std::size_t>(b.waypoint)];
        if (auto stand = nav_.stand(goal)) goal = *stand;
        if (gap(p,goal) <= .25 || (paths_[id].retry && paths_[id].retry <= now)) {
            b.waypoint = (b.waypoint+1)%count;
            paths_.erase(id);
            return;
        }
        move(id,b,goal,walk,.1);
    } else if (s.behavior == "wander") {
        change(id,b,Intent::wander);
        // A deterministic local steering policy, independent of combat RNG.
        auto angle = tau*std::fmod(double(s.key%100000)*.61803398875 + double(b.waypoint%100000)*.38196601125,1.);
        auto r = s.ambientLeash > 0 ? std::min(s.ambientLeash,3.) : 3.;
        auto goal = Vec3{b.home.x+r*std::cos(angle),b.home.y+r*std::sin(angle),b.home.z};
        if (auto stand = nav_.stand(goal)) goal = *stand;
        if (gap(p,goal) <= .25 || (paths_[id].retry && paths_[id].retry <= now)) {
            b.waypoint = (b.waypoint%100000+1)%100000;
            paths_.erase(id);
            return;
        }
        move(id,b,goal,walk,.1);
    } else change(id,b,Intent::idle);
}
} // namespace everward
