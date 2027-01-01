#include "game/Encounters.hpp"
#include "game/Combat.hpp"
#include "game/CreatureMotion.hpp"
#include "game/CreatureSteering.hpp"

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
// Consume one tick of turning. The same forward half-plane used for
// locomotion also prevents starting a windup while still facing away.
double turnToward(Brain& b,Vec3 p,Vec3 goal,double rate) {
    if (p.x==goal.x && p.y==goal.y) return 0.;
    auto desired=bearing(p,goal);
    b.yaw=steering::turn(b.yaw,desired,rate);
    return std::abs(std::remainder(desired-b.yaw,tau));
}
} // namespace

void Encounters::change(Id id, Brain& b, Intent mode) {
    if (b.mode == mode) return;
    b.mode = mode;
    b.due = 0;
    b.began = 0;
    b.followup = 0;
    if (mode==Intent::returning || mode==Intent::dead) b.action=0;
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
        if (!steering::sees(s,false,p,b.yaw,target,population_.visionAdjustment(s.level-level))) continue;
        if (auto map = combat_.world_.map(); map && !map->clear(p,target)) continue;
        result = actor;
        best = d;
    }
    return result;
}

// Only a new first-hand contact can originate a share. Helpers do not
// relay the alert or replace a current pursuit. Distance/ID ordering is
// a deterministic tie-break when more neighbours qualify than the cap.
void Encounters::shareThreat(Id caller,Id actor) {
    auto const& s=sources_.at(caller);
    if (!s.hostile || s.group.distance<=0 || !s.group.shareCap) return;
    auto p=position(caller),target=position(actor);
    auto map=combat_.world_.map();
    int level=combat_.levels_.level(combat_.characters_.at(actor));
    std::vector<std::pair<double,Id>> neighbours;
    for (auto const& [id,b]:state_.active) {
        if (id==caller || (b.mode!=Intent::idle && b.mode!=Intent::wander && b.mode!=Intent::patrol) ||
            stunned_.contains(id)) continue;
        auto const& other=sources_.at(id);
        auto q=position(id);
        auto d=gap(p,q);
        if (!steering::canShare(s,other,d) || gap(b.home,target)>leash(other) ||
            !steering::sees(other,true,q,b.yaw,target,population_.visionAdjustment(other.level-level))) continue;
        auto const& e=combat_.battle_.enemies.at(id);
        if (!e.health || e.target || (map && (!map->clear(p,q) || !map->clear(q,target)))) continue;
        neighbours.emplace_back(d,id);
    }
    std::sort(neighbours.begin(),neighbours.end());
    if (neighbours.size()>static_cast<std::size_t>(s.group.shareCap)) neighbours.resize(s.group.shareCap);
    for (auto [distance,id]:neighbours) {
        auto& e=combat_.battle_.enemies.at(id);
        auto& b=state_.active.at(id);
        auto delay=sources_.at(id).alertTicks;
        e.target=actor;
        e.slot=24;
        change(id,b,delay ? Intent::alert : Intent::chase);
        if (delay) b.due=combat_.after(delay);
        ++assists_;
        combat_.emit_("ai.assist","id="+to_string(id)+" caller="+to_string(caller)+
                      " target="+to_string(actor)+" distance="+to_string(distance));
    }
}

void Encounters::move(Id id, Brain& b, Vec3 goal, double speed, double stop) {
    auto p = position(id);
    auto now = combat_.after();
    auto& path = paths_[id];
    auto const& motion=sources_.at(id).motion;
    bool pursuit=b.mode==Intent::chase;
    auto trackWhileWaiting=[&] {
        if (pursuit) turnToward(b,p,goal,motion.runTurn);
    };
    auto drift=gap(path.goal,goal);
    auto map=combat_.world_.map();
    auto revision=map && map->scene() ? map->scene()->revision() : 0;
    bool changed=path.geometry!=revision && (path.retry || !path.steps.empty() || path.search);
    bool stale=drift>.75 || changed;
    if (stale) { path.retry=0; path.search.reset(); }
    // No navigation budget this tick. A target can have crossed behind
    // its pursuer (e.g. after a position correction). Don't keep running
    // toward the previous side, or along invalidated geometry.
    if (pursuit && stale && !searches_ &&
        (changed || drift>Navigation::range ||
         (path.trackedGoal.x-p.x)*(goal.x-p.x)+(path.trackedGoal.y-p.y)*(goal.y-p.y)<=0))
        path.steps.clear();
    // Do not throw away a validated detour when the planner has already
    // used this tick's budget. A fresh plan replaces it atomically.
    if ((path.steps.empty() || stale) && path.retry<=now && searches_) {
        --searches_;
        lastPlanner_ = id;
        if (changed) ++replanned_;
        path.geometry=revision;
        if (path.search) goal=path.goal;
        path.goal = goal;
        path.trackedGoal=goal;
        path.retry=0;
        // Keep searches local on long patrol legs. A new leg is planned
        // when the last checked waypoint has actually been reached.
        auto length = gap(p,goal);
        path.finalLeg=length<=16;
        // A flee point is a direction at the creature's current height,
        // not an authored destination. Resolve real support on slopes.
        auto endpoint=path.search ? std::optional{path.endpoint} :
            (path.finalLeg && b.mode!=Intent::flee ? std::optional{goal} : nav_.leg(p,goal,16));
        if (!path.search) ++planned_;
        if (endpoint) path.endpoint=*endpoint;
        auto steps = endpoint ? nav_.resume(path.search,p,*endpoint,path.finalLeg ? stop : .25) : std::vector<Vec3>{};
        if (path.search) {
            ++yielded_;
            path.steps.clear();
            trackWhileWaiting();
            return;
        }
        if (steps.empty()) {
            ++failed_;
            path.steps.clear();
            path.retry = combat_.after(World::ticksPerSecond);
            trackWhileWaiting();
            return;
        }
        path.steps.assign(steps.begin(),steps.end());
    } else if (path.steps.empty()) {
        trackWhileWaiting();
        return;
    } else if (pursuit && path.finalLeg && path.steps.size()==1 && path.trackedGoal!=goal) {
        // Correct the final approach for a moving opponent. Do not steer
        // across a detour, past melee range or after a target teleports.
        double length=gap(p,goal);
        if (length>stop && drift<=.75 && (!map || map->clear(p,goal))) {
            auto f=1-stop/length;
            Vec3 end{std::lerp(p.x,goal.x,f),std::lerp(p.y,goal.y,f),std::lerp(p.z,goal.z,f)};
            if (auto point=nav_.retarget(path.steps.front(),end,goal)) {
                path.steps.front()=*point;
                path.trackedGoal=goal;
            }
        }
    }
    bool ambient=b.mode==Intent::patrol || b.mode==Intent::wander;
    double rate=ambient ? motion.ambientTurn : motion.runTurn;
    auto angle=turnToward(b,p,path.steps.front(),rate);
    // Face a reversal before leaving the corner. Never accumulate distance
    // while turning or stalled, which would produce a burst on the next tick.
    if (angle>=tau/4) return;
    // Project the run budget onto the path while turning. Previously the
    // first tick just past a reversal could run full speed nearly sideways.
    if (pursuit) speed*=std::cos(angle);
    double travelled{};
    auto next = nav_.follow(p,path.steps,speed / World::ticksPerSecond,&travelled);
    if (next == p) {
        ++blocked_;
        path.steps.clear();
        // Replan on the next eligible tick. Only a failed search incurs
        // the longer backoff, not a single obstructed stride.
        path.retry = 0;
        return;
    }
    combat_.world_.move(id,next.x,next.y,next.z);
    // A discrete step-up moves the body vertically in a single tick.
    // Its rise doesn't contribute to the creature's locomotion speed.
    path.actualSpeed=travelled*World::ticksPerSecond;
    path.movedAt=now;
}

// Keep a final approach from aiming through a creature already fighting
// this player. This is local capsule avoidance, independent of sharing
// threat. Never grant sight, a longer reach or an extra movement step.
std::optional<Vec3> Encounters::approach(Id id,Id victim,Vec3 p,Vec3 target,double stop,double reach) {
    auto radius=sources_.at(id).radius;
    if (radius<=0 || stop<=0 || gap(p,target)>reach+stop) return {};
    auto length=std::hypot(p.x-target.x,p.y-target.y);
    if (!length) return {};
    auto dx=(p.x-target.x)/length,dy=(p.y-target.y)/length;
    Vec3 direct{target.x+dx*stop,target.y+dy*stop,target.z};
    auto occupied=[&](Vec3 point) {
        double clearance{};
        for (auto const& [other,b]:state_.active) {
            if (other==id || b.mode!=Intent::attack || combat_.battle_.enemies.at(other).target!=victim) continue;
            auto r=sources_.at(other).radius;
            if (r>0 && gap(point,position(other))<r+radius)
                clearance=std::max(clearance,r+radius);
        }
        return clearance;
    };
    auto path=paths_.find(id);
    if (path!=paths_.end()) {
        auto const& route=path->second;
        if (route.retry>combat_.after()) return {};
        // Keep the same side while traversing the checked path.
        if (route.spacing && gap(route.goal,target)<=reach &&
            !occupied(route.goal) && (route.search || !route.steps.empty())) return route.goal;
    }
    auto width=occupied(direct);
    if (!width) return {};
    auto map=combat_.world_.map();
    // Construct a right triangle with a full diameter of lateral room.
    // If neither side works, retain the normal checked navigation goal.
    if (width>=stop) return {};
    auto forward=std::sqrt(stop*stop-width*width);
    for (double side:{width,-width}) {
        Vec3 marker{target.x+dx*forward-dy*side,target.y+dy*forward+dx*side,target.z};
        auto point=nav_.stand(marker);
        if (!point || occupied(*point) || gap(*point,target)>reach ||
            gap(*point,state_.active.at(id).home)>leash(sources_.at(id)) ||
            (map && !map->clear(*point,target))) continue;
        ++separated_;
        return point;
    }
    return {};
}

// Waits beside a fallen player, then strikes once. False when that is over.
bool Encounters::finish(Id id,Brain& b,Spawn const& s,Enemy& e,Finishing& f) {
    auto now=combat_.after();
    auto victim=e.target;
    if (!victim || combat_.battle_.players.at(victim).health) return false;
    if (!lying_.contains(victim)) return now<f.until; // dead, by this blow or otherwise
    auto p=position(id),target=position(victim);
    if (gap(b.home,target)>leash(s) || gap(p,b.home)>leash(s) || std::abs(target.z-p.z)>4) return false;
    // Ranges below the ordinary reach would be inside the two bodies.
    auto reach=combat_.damage_.enemyReach(),range=std::max(s.finisher.range,reach);
    if (b.due) {
        turnToward(b,p,target,s.motion.runTurn);
        if (b.due>now) return true;
        b.due=0;
        if (!combat_.reachable(id,victim,range) || (!combat_.sees(victim,id))) {
            combat_.emit_("ai.miss","id="+to_string(id)+" target="+to_string(victim));
            return true;
        }
        lying_.erase(victim);
        finished_.insert(victim);
        f.until=e.attackReady;
        combat_.emit_("combat.finished_off","id="+to_string(victim)+" source="+to_string(id));
        return true;
    }
    // Somebody who still stands comes first.
    if (acquire(p,b,s)) return false;
    if (!combat_.reachable(id,victim,range)) {
        change(id,b,Intent::chase);
        move(id,b,target,steering::run(s),range-.35);
        return true;
    }
    if (turnToward(b,p,target,s.motion.runTurn)>=tau/4 || now<f.due || now<e.attackReady) return true;
    change(id,b,Intent::attack);
    auto blow=s.finisher.blow ? s.finisher.blow : s.windupTicks ? s.windupTicks : combat_.damage_.enemyCooldown();
    b.action=b.followup=0;
    b.finisher={s.finisher.fragment,s.finisher.action};
    b.began=now;
    b.due=combat_.after(blow);
    e.attackReady=b.due+static_cast<Id>(World::ticksPerSecond)/2; // the end of the swing, as for an attack without a known length
    combat_.emit_("ai.finisher","id="+to_string(id)+" target="+to_string(victim)+" due="+to_string(b.due));
    return true;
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
    if (auto f=finishing_.find(id); f!=finishing_.end()) {
        if (finish(id,b,s,e,f->second)) return;
        finishing_.erase(f);
        b.finisher={};
        b.due=0;
        if (e.target && !combat_.battle_.players.at(e.target).health) {
            // On to somebody still standing nearby, or home.
            e.target=acquire(position(id),b,s);
            change(id,b,e.target ? Intent::chase : Intent::returning);
            if (e.target) combat_.emit_("ai.acquire","id="+to_string(id)+" target="+to_string(e.target));
        }
    }
    auto p = position(id);
    auto map = combat_.world_.map();
    // Movement defaults are the local controller's walking and running
    // rates when no movement profile was exported for the variant.
    double run = steering::run(s);
    double walk = steering::ambient(s);
    if (e.target) {
        auto target = position(e.target);
        if (!combat_.battle_.players.at(e.target).health || gap(b.home,target) > leash(s) ||
            gap(p,b.home) > leash(s) || std::abs(target.z-p.z) > 4 ||
            (b.mode == Intent::alert && (!steering::sees(s,true,p,b.yaw,target,population_.visionAdjustment(
                s.level-combat_.levels_.level(combat_.characters_.at(e.target)))) || (map && !map->clear(p,target))))) {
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
            shareThreat(id,e.target);
        }
    }
    if (e.target) {
        auto target = position(e.target);
        if (b.mode == Intent::alert && now < b.due) {
            turnToward(b,p,target,s.motion.runTurn);
            return;
        }
        if (s.prey) {
            change(id,b,Intent::flee);
            auto& path = paths_[id];
            // A player who overtakes fleeing prey can cross its old path.
            // Re-evaluate that direction without granting an extra stride.
            if ((path.goal.x-p.x)*(p.x-target.x)+(path.goal.y-p.y)*(p.y-target.y)<=0)
                path.steps.clear();
            auto goal=path.steps.empty()?steering::escape(p,target,b.home,leash(s),5.):path.goal;
            if (path.steps.empty() && gap(p,goal)<=.1) {
                e.target = 0;
                change(id,b,Intent::returning);
            } else move(id,b,goal,steering::run(s,s.motion.fleeSpeed),.1);
            return;
        }
        auto reach = combat_.damage_.enemyReach();
        if (b.mode == Intent::attack && b.due) {
            turnToward(b,p,target,s.motion.runTurn);
            if (b.due > now) return;
            b.due = 0;
            // Contact is a second eligibility check. Neither the start of
            // the windup nor its persistence across a restart guarantees a hit.
            if (combat_.reachable(id,e.target,reach)) combat_.retaliate(id,e);
            else combat_.emit_("ai.miss","id="+to_string(id)+" target="+to_string(e.target));
            // Each distinct damage key gets its own contact test. A miss
            // can be followed by a hit if the victim steps back in. Death,
            // stagger and loss of the target cancel the remainder.
            if (auto attack=creatureAttack(s.base,b.action);
                attack && e.target && b.mode==Intent::attack && !stunned_.contains(id) && !finishing_.contains(id) &&
                b.followup<attack->followups.size()) {
                auto delay=attack->followups[b.followup];
                if (delay && b.began+delay>now) {
                    b.due=b.began+delay;
                    ++b.followup;
                }
            }
            return;
        }
        constexpr double approachMargin=.35; // Existing navigation standoff inside melee range.
        auto stop=std::max(.0,reach-approachMargin);
        bool ready=combat_.reachable(id,e.target,reach);
        // A one-stride chase during recovery cancels the visible strike.
        // Reuse the approach margin as a dead band only while cooling down.
        // Loss of sight or a retreat beyond the band still resumes pursuit.
        if (!ready && b.mode==Intent::attack && now<e.attackReady &&
            combat_.reachable(id,e.target,reach+approachMargin)) {
            turnToward(b,p,target,s.motion.runTurn);
            return;
        }
        if (auto path=paths_.find(id);ready && path!=paths_.end() && !path->second.steps.empty()) {
            auto const& route=path->second;
            // Finish the reserved sidestep if still valid.
            if (route.spacing && gap(route.goal,target)<=reach) {
                move(id,b,route.goal,run,0);
                return;
            }
            // When closing during cooldown, finish the checked final leg
            // toward the standoff instead of repeatedly stopping at max reach.
            // Never postpone a ready attack for a direct approach.
            if (b.mode==Intent::chase && now<e.attackReady && !route.spacing &&
                route.finalLeg && route.steps.size()==1 && route.trackedGoal==target &&
                gap(p,target)>stop && gap(route.steps.front(),target)<=stop+1e-7) {
                move(id,b,target,run,stop);
                return;
            }
        }
        if (ready) {
            change(id,b,Intent::attack);
            if (turnToward(b,p,target,s.motion.runTurn)>=tau/4) return;
            if (now >= e.attackReady) {
                int cooldown = combat_.damage_.enemyCooldown();
                int windup=s.windupTicks ? s.windupTicks : cooldown;
                b.action=s.moves.count ?
                    nextCreatureMove(s,b.action,combat_.damage_.enemyStrikes(s.base,s.key)) : 0;
                b.followup=0;
                b.began=now;
                if (auto attack=creatureAttack(s.base,b.action)) {
                    windup=attack->windup;
                    cooldown=std::max(cooldown,std::max(attack->duration,attack->cooldown));
                    for (int delay:attack->followups) cooldown=std::max(cooldown,delay);
                }
                b.due=combat_.after(windup);
                e.attackReady = std::max(b.due,combat_.after(cooldown));
                combat_.emit_("ai.windup","id="+to_string(id)+" target="+to_string(e.target)+" due="+to_string(b.due)+
                              " move="+to_string(b.action)+" ready="+to_string(e.attackReady));
            }
        } else {
            change(id,b,Intent::chase);
            auto around=approach(id,e.target,p,target,stop,reach);
            if (auto path=paths_.find(id);path!=paths_.end() && path->second.spacing!=around.has_value())
                paths_.erase(path);
            move(id,b,around.value_or(target),run,around ? 0 : stop);
            paths_.at(id).spacing=around.has_value();
        }
        return;
    }
    if (b.mode == Intent::returning) {
        if (gap(p,b.home) > .05) {
            move(id,b,b.home,steering::run(s,s.motion.leashSpeed),0);
            return;
        }
        b.yaw = s.yaw;
        change(id,b,Intent::idle);
    }
    bool patrol=s.behavior=="patrol" && !s.patrol.empty();
    if (!patrol && s.behavior!="wander") {
        change(id,b,Intent::idle);
        return;
    }
    change(id,b,patrol ? Intent::patrol : Intent::wander);
    auto count=patrol ? static_cast<Id>(s.patrol.size()) : Id{100000};
    b.waypoint%=count;
    // Resolve support once per leg. A new waypoint may consume this tick
    // immediately, but coincident or bad markers cannot cause a busy loop.
    for (int attempt=0;attempt<2;++attempt) {
        auto& plan=paths_[id];
        if (!plan.ambientGoal) {
            auto marker=patrol ? s.patrol[static_cast<std::size_t>(b.waypoint)]
                               : steering::wander(s,b.home,b.waypoint);
            plan.ambientGoal=nav_.stand(marker);
        }
        if (plan.ambientGoal && gap(p,*plan.ambientGoal)>.25 && (!plan.retry || plan.retry>now)) {
            move(id,b,*plan.ambientGoal,walk,.1);
            return;
        }
        b.waypoint=(b.waypoint+1)%count;
        paths_.erase(id);
    }
}
} // namespace everward
