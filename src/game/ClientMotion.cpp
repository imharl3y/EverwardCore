#include "game/ClientMotion.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
using namespace std::chrono_literals;
constexpr double eye=1.6, shoulder=.5;
constexpr double nearest=2, furthest=12;   // camera zoom range in metres
constexpr double settled=1.5;              // both positions agree
constexpr double reached=.1;
constexpr double reach=16;
constexpr auto patience=3s;
constexpr auto crestWindow=1000ms/3; // same contact window as the session controller
constexpr auto staleReport=1s;
constexpr std::size_t turnFrames=5;
constexpr double pivotError=.055;

Vec3 minus(Vec3 a,Vec3 b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
double dot(Vec3 a,Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
double length(Vec3 v) { return std::hypot(v.x,v.y,v.z); }
double flat(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y); }
} // namespace

bool ClientArrival::acknowledge(Clock::time_point now) {
    if (stage_!=Stage::sent) return false;
    stage_=Stage::loading;
    delivered_=now;
    return true;
}

bool ClientArrival::confirm(std::span<ClientView const> views,Clock::time_point now) {
    // Preserve the local travel controller's 2-30 s load window. The
    // horizontal arrival radius is a readiness signal, never permission
    // to move the player or interact from a distance.
    if (stage_!=Stage::loading || views.empty() || now-delivered_<2s) return false;
    if (!(flat(ClientMotion::feet(views.back(),4.),target_)<=30.)) return false;
    stage_=Stage::idle;
    return true;
}

bool ClientArrival::expire(Clock::time_point now) {
    if (stage_!=Stage::loading || now-delivered_<30s) return false;
    stage_=Stage::idle;
    return true;
}

Vec3 ClientMotion::feet(ClientView const& v,double distance) {
    double ahead=distance*std::cos(v.pitch);
    return {v.camera.x-ahead*std::sin(v.yaw)-shoulder*std::cos(v.yaw),
            v.camera.y+ahead*std::cos(v.yaw)-shoulder*std::sin(v.yaw),
            v.camera.z-distance*std::sin(v.pitch)-eye};
}

void ClientMotion::turn(ClientView const& v) {
    ++frame_;
    if (v.walking) {
        samples_.clear();
        pending_.reset();
        return;
    }
    Sample next{feet(v,0),{-std::sin(v.yaw)*std::cos(v.pitch),std::cos(v.yaw)*std::cos(v.pitch),-std::sin(v.pitch)}};
    std::optional<Sample> first;
    if (!samples_.empty()) first=samples_.front();
    if (samples_.size()==turnFrames) samples_.pop_front();
    samples_.push_back(next);
    if (!first) return;
    auto arc=minus(next.direction,first->direction);
    auto weight=dot(arc,arc);
    if (weight<.09*.09) return; // nearly parallel views
    samples_.assign(1,next);
    auto offset=minus(first->origin,next.origin);
    auto estimate=dot(arc,offset)/weight;
    Vec3 error{offset.x-estimate*arc.x,offset.y-estimate*arc.y,offset.z-estimate*arc.z};
    if (estimate<nearest || estimate>furthest || length(error)>pivotError) {
        pending_.reset();
        return;
    }
    // One arc cannot tell a zoom from a sideways step. Require two that agree
    // and explain more than the tolerated pivot drift.
    if (!pending_ || frame_-pending_->frame>turnFrames || std::abs(pending_->distance-estimate)>.22 ||
        frame_-pending_->began>20) {
        pending_=Arc{frame_,estimate,weight,first->direction,frame_};
        return;
    }
    auto measured=(pending_->distance*pending_->weight+estimate*weight)/(pending_->weight+weight);
    auto change=std::abs(measured-*distance_);
    if (change>.15 && change*length(minus(next.direction,pending_->axis))>2*pivotError) {
        pending_.reset();
        distance_=measured;
    } else if (change<=.15) pending_=Arc{frame_,estimate,weight,first->direction,frame_};
    else pending_=Arc{frame_,measured,pending_->weight+weight,pending_->axis,pending_->began};
}

double ClientMotion::Clip::at(double phase) const {
    double index=phase*(distance.size()-1);
    auto lo=std::min(static_cast<std::size_t>(index),distance.size()-2);
    return std::lerp(distance[lo],distance[lo+1],index-lo);
}

void ClientMotion::addClip(Clip clip) {
    auto const& samples=clip.distance;
    if (!(clip.period>.1 && clip.period<10) || samples.size()<2 || samples.size()>4096 ||
        samples.front()!=0 || !(samples.back()>0 && samples.back()<=clip.period*12) ||
        std::ranges::any_of(samples,[](double v){return !std::isfinite(v);}) ||
        !std::is_sorted(samples.begin(),samples.end()) ||
        !(((clip.forward==1 || clip.forward==-1) && !clip.right) ||
          ((clip.right==1 || clip.right==-1) && !clip.forward)))
        throw std::invalid_argument("Invalid locomotion clip");
    clips_.push_back(std::move(clip));
}

void ClientMotion::selectFamily(std::string_view family) {
    if (family==family_) return;
    family_=family;
    lastFoot_.reset();
    phase_=speed_=0;
}

void ClientMotion::locomotion(Mode mode,double ridingSpeed) {
    if (mode!=mode_) {
        if (mode==Mode::swimming || mode_==Mode::swimming ||
            mode==Mode::riding || mode_==Mode::riding) {
            lastFoot_.reset();
            phase_=speed_=0;
        }
        mode_=mode;
    }
    ridingSpeed_=mode==Mode::riding && std::isfinite(ridingSpeed) ? std::clamp(ridingSpeed,0.,17.) : 0.;
}

// Choose the gait from observed forward cadence, never lateral camera motion.
std::optional<Vec3> ClientMotion::stride(Vec3 player) {
    if ((!forward_ && !right_) || mode_==Mode::climbing) return {};
    auto delta=minus(*target_,player);
    double along=dot(delta,heading_);
    constexpr double tick=1./World::ticksPerSecond;
    auto advance=[&](double step) {
        return Vec3{player.x+heading_.x*step,player.y+heading_.y*step,target_->z};
    };
    if (mode_==Mode::swimming || mode_==Mode::riding) {
        auto pace=mode_==Mode::swimming ? PhysicalMap::swimSpeed : ridingSpeed_;
        return advance(std::clamp(along,0.,pace*tick));
    }
    if (speed_<=0) return {};
    Clip const* best=nullptr;
    double error=0;
    for (auto const& c:clips_) {
        if (c.family!=family_) continue;
        if (c.forward!=forward_ || c.right!=(forward_?0:right_)) continue;
        double diff=std::abs(c.distance.back()/c.period-speed_);
        if (c.sprintOnly && speed_<c.distance.back()/c.period) {
            // A sample slightly below a sprint can still be closer to that
            // gait than to a run. A lower gait guides selection only; never
            // play an unarmed clip in place of an unknown armed animation.
            double lower=0;
            for (auto const& other:clips_) {
                double pace=other.distance.back()/other.period;
                if (other.family=="unarmed" && other.forward==c.forward && other.right==c.right &&
                    pace<c.distance.back()/c.period-.01) lower=std::max(lower,pace);
            }
            if (!lower || speed_-lower<=diff) continue;
        }
        if (!best || diff<error) {best=&c;error=diff;}
    }
    if (!best) return {};
    double end=phase_+1./(best->period*World::ticksPerSecond);
    double travel=std::floor(end)*best->distance.back()+best->at(end-std::floor(end))-best->at(phase_);
    phase_=end-std::floor(end);
    // Limit phase correction to the measured error. Never increase the
    // controller's per-tick speed ceiling or advance beyond the last view.
    return advance(std::min({std::max(0.,along),8.*tick,travel+std::max(0.,along-speed_*tick)*.25}));
}

void ClientMotion::landed() {
    sliding_.reset();
    release_.reset(); stopAt_.reset(); wedgedAt_.reset();
    // Discard goals below the lip without suppressing the next input as
    // a teleport would. Keep the user's measured camera distance.
    target_.reset(); sent_.reset(); high_.reset(); approachingCrest_.reset();
    apart_.reset(); beyondReach_.reset(); lastFoot_.reset();
    samples_.clear(); pending_.reset();
    phase_=speed_=0;
}

void ClientMotion::relocated(Clock::time_point) {
    // Never fit the camera pivot or a vault arc across two different locations.
    auto zoom=distance_;
    auto clips=std::move(clips_);
    *this=ClientMotion{};
    clips_=std::move(clips);
    distance_=zoom;
}

void ClientMotion::report(std::span<ClientView const> views,Vec3 player,Clock::time_point now) {
    if (views.empty() || awaiting_) return;
    if (target_ && now-reportAt_>staleReport) {
        release_.reset(); stopAt_.reset(); walking_=false;
        // No evidence of continuous motion across a break in camera reports.
        approachingCrest_.reset();
        high_.reset();
        apart_.reset();
        beyondReach_.reset();
        pending_.reset();
        samples_.clear();
    }
    reportAt_=now;
    auto const& newest=views.back();
    lookOnly_=newest.lookOnly;
    placed_=newest.feet.has_value();
    if (!distance_) {
        // The first view after spawning is around a known position.
        double ahead=(player.y-newest.camera.y)*std::cos(newest.yaw)-(player.x-newest.camera.x)*std::sin(newest.yaw);
        double found=ahead/std::max(std::cos(newest.pitch),.2);
        distance_=found>=nearest && found<=furthest ? found : cameraDistance();
    }
    for (auto const& view:views) {
        if (!view.feet) turn(view);
        bool released=walking_ && !view.walking;
        if (view.walking) { release_.reset(); stopAt_.reset(); }
        if (released) {
            release_=Release{now,lastYaw_,lastPitch_};
            stopAt_=now;
            nextStopProbe_=now+1500ms;
        }
        lastYaw_=view.yaw;
        lastPitch_=view.pitch;
        walking_=view.walking;
        auto estimate=view.feet.value_or(feet(view,*distance_));
        estimate_=estimate;
        // The last input can precede the end of the stopping animation.
        // Compare against the release orientation so a slow orbit also
        // cancels tracking. Never accrue distance from a camera cut.
        if (release_ && (!view.lookOnly || !target_ || now-release_->at>=2s ||
            (!view.feet && (std::abs(std::remainder(view.yaw-release_->yaw,2*std::acos(-1.)))>.045 ||
                            std::abs(view.pitch-release_->pitch)>.045)) ||
            length(minus(estimate,*target_))>.75)) release_.reset();
        if (view.lookOnly && flat(player,estimate)<=reach && std::abs(player.z-estimate.z)<=reach) {
            if (release_ && now-release_->at<=1500ms) target_=estimate;
            // A resting place from the runtime no longer changes, so a gap the
            // map does not allow would push at a wall or end in a snap-back.
            else if (view.feet || !target_ || flat(*target_,estimate)>reached || std::abs(target_->z-estimate.z)>.30) {
                target_=player;
                high_.reset();
                approachingCrest_.reset();
            }
        } else target_=estimate;
        // Several samples can arrive before one simulation step. A vault
        // crest is evidence for the sweep even if the last view is lower.
        if (!high_ || target_->z>high_->z) high_=target_;
    }
    auto elapsed=std::chrono::duration<double>(now-measuredAt_).count();
    if (!lastFoot_ || elapsed<0 || elapsed>.35 || forward_!=newest.forward || right_!=newest.right ||
        !walking_) {
        phase_=speed_=0;
        lastFoot_=target_;
        measuredAt_=now;
    } else if (elapsed>=.075) {
        auto rate=dot(minus(*target_,*lastFoot_),heading_)/elapsed;
        if (rate>0 && rate<=8.5) speed_=speed_>0 ? std::lerp(speed_,rate,.5) : rate;
        lastFoot_=target_;
        measuredAt_=now;
    }
    forward_=newest.forward;
    right_=newest.right;
    auto norm=std::hypot(forward_,right_);
    double s=std::sin(newest.yaw),c=std::cos(newest.yaw);
    if (norm>0) heading_={(right_*c-forward_*s)/norm,(forward_*c+right_*s)/norm,0};
}

std::optional<ClientMotion::Correction> ClientMotion::walkingRecovery(Vec3 player,Clock::time_point now,bool obstructed) {
    // Sliding along a wall advances the body, continually resetting the
    // stationary timeout. Track divergence independently of that timeout.
    // A brief contact, a camera cut or a stationary view is not a walk.
    if (!walking_ || lookOnly_ || mode_!=Mode::ground || !target_ || !apart_ ||
        awaiting_ || dead_ || now-reportAt_>100ms || !speed_) {
        sliding_.reset();
        return {};
    }
    double gap=length(minus(*target_,player));
    if (gap<=settled || gap>reach || dot(heading_,minus(*target_,player))<=0) {
        sliding_.reset();
        return {};
    }
    if (sliding_ && (now-sliding_->last>100ms || now<sliding_->last ||
                     length(minus(*target_,sliding_->goal))>settled)) sliding_.reset();
    if (!obstructed) return {};
    if (!sliding_) {
        sliding_=Sliding{now,now,now+crestWindow,gap,*target_};
        return {};
    }
    auto& s=*sliding_;
    s.last=now;
    s.goal=*target_;
    if (now<s.next || gap<s.initialGap+settled ||
        gap>8.*std::chrono::duration<double>(now-*apart_).count()) return {};
    s.next=now+150ms;
    return Correction{*target_,gap,
        std::chrono::duration_cast<std::chrono::milliseconds>(now-*apart_).count(),"sliding"};
}

std::optional<ClientMotion::Correction> ClientMotion::stoppedRecovery(Vec3 player,Clock::time_point now) {
    // Try a server-only repair once the slide has ended, without waiting
    // for the client correction timeout. A turn or camera cut cancels it.
    if (!release_ || !stopAt_ || !target_ || awaiting_ || dead_ || now<nextStopProbe_ ||
        now-*stopAt_>=2s || now-reportAt_>100ms || length(minus(estimate_,*target_))>.10) return {};
    nextStopProbe_=now+150ms;
    double gap=length(minus(estimate_,player));
    if (gap<.5 || gap>reach) return {};
    return Correction{estimate_,gap,
        std::chrono::duration_cast<std::chrono::milliseconds>(now-apart_.value_or(*stopAt_)).count(),"stop"};
}

void ClientMotion::recoveredStop() {
    // Measure the real residual at two seconds, even after a repair.
    auto stop=stopAt_;
    landed();
    stopAt_=stop;
}

ClientMotion::Order ClientMotion::follow(Vec3 player,bool alive,Clock::time_point now,bool blocked,bool gathering,
                                         bool driveInput,bool wedged,PhysicalMap const* ground) {
    if (awaiting_) return {};
    if (stopAt_ && now-*stopAt_>=2s) {
        auto delta=minus(estimate_,player);
        if (now-reportAt_<=staleReport)
            sample_=StopSample{std::chrono::duration_cast<std::chrono::milliseconds>(now-*stopAt_).count(),
                               std::hypot(delta.x,delta.y),delta.z,length(delta)};
        stopAt_.reset();
    }
    auto high=std::exchange(high_,std::nullopt);
    auto correct=[&](char const* reason,double gap) {
        Correction detail{target_.value_or(player),gap,
            std::chrono::duration_cast<std::chrono::milliseconds>(now-apart_.value_or(now)).count(),reason};
        auto sample=sample_;
        relocated(now);
        sample_=sample;
        awaiting_=true;
        correction_=detail;
        return Order{Order::correct,player};
    };
    if (!alive) {
        dead_=true;
        target_.reset();
    } else if (dead_) {
        dead_=false;
        return correct("respawn",0); // stands up at the respawn point
    }
    if (!alive || !wedged) wedgedAt_.reset();
    else if (!wedgedAt_ || length(minus(player,wedgeOrigin_))>.15) {
        wedgedAt_=now;
        wedgeOrigin_=player;
    } else if (now-*wedgedAt_>=1s) {
        target_=now-reportAt_<=staleReport?estimate_:player;
        apart_=wedgedAt_;
        return correct("airborne",std::max(.001,length(minus(*target_,player))));
    }
    if (!target_ || now-reportAt_>staleReport) {
        // Stop the controller on stale input. A camera that stopped updating
        // must not keep supplying goals and eventually cause a snap-back.
        bool stop=target_ && sent_;
        walking_=false;
        release_.reset(); stopAt_.reset();
        target_.reset();
        sent_.reset();
        approachingCrest_.reset();
        samples_.clear();
        pending_.reset();
        apart_.reset();
        beyondReach_.reset();
        return stop ? Order{Order::stop,player} : Order{};
    }
    // Track vertical disagreement separately from horizontal steering.
    // A short-lived jump must not look like a change of floor.
    auto gap=flat(player,*target_);
    auto height=std::abs(player.z-target_->z);
    double separation=std::hypot(gap,height);
    if (gap<=settled && height<=.75) apart_.reset();
    else if (!apart_) {
        apart_=movedAt_=now;
        movedFrom_=player;
    } else if (length(minus(movedFrom_,player))>.25) { // a steady gap behind a runner is fine
        movedAt_=now;
        movedFrom_=player;
    }
    // Time outside tracking range independently. A single camera spike
    // while the body is catching up to a runner isn't a sustained mismatch.
    bool outside=gap>reach || height>reach;
    if (!outside) beyondReach_.reset();
    else if (!beyondReach_) beyondReach_=now;
    if (beyondReach_ && now-*beyondReach_>patience) return correct("range",separation);
    // A ground obstruction may predate a climb. The stall deadline can
    // then expire with the estimated feet just inside the lip. Give the
    // crest one bounded window for a clear landing report. Do not restart
    // the deadline, project through the lip, or relax the map checks.
    const bool finishingClimb=blocked && !outside && target_->z>player.z+.30 &&
                              now-movedAt_<=patience+crestWindow;
    if (apart_ && now-movedAt_>patience && !finishingClimb) {
        // After a stop a low camera pivot can put the inferred feet just
        // under the terrain. Require the same verified surface at both XYs
        // and a neutral input. Never discard a lower ledge or cave report.
        if (ground && !blocked && !wedged && lookOnly_ && !walking_ &&
            (mode_==Mode::ground || mode_==Mode::riding) &&
            gap<=reached && target_->z<player.z && height<eye) {
            auto const& terrain=ground->terrain();
            if (terrain.contains(player.x,player.y) && terrain.contains(target_->x,target_->y) &&
                std::abs(terrain.height(player.x,player.y)-player.z)<.01 &&
                std::abs(terrain.height(target_->x,target_->y)-player.z)<=reached &&
                !ground->underground(*target_)) {
                apart_.reset();
                target_=player;
                approachingCrest_.reset();
                return std::exchange(sent_,std::nullopt) ? Order{Order::stop,player} : Order{};
            }
        }
        return correct(blocked?"blocked":height>gap?"height":"stalled",separation);
    }
    if (outside) {
        approachingCrest_.reset();
        // Stay inside the session's horizontal and vertical command bounds.
        // Only walk towards a fresh moving target. Never chase a map jump.
        if (walking_ && !gathering && gap>reach && gap<=2*reach && height<=reach && high) {
            double scale=reach/gap;
            sent_=Vec3{std::lerp(player.x,target_->x,scale),std::lerp(player.y,target_->y,scale),
                       std::lerp(player.z,target_->z,scale)};
            return {Order::track,*sent_};
        }
        if (sent_ && (gap>2*reach || height>reach || !walking_)) {
            sent_.reset();
            return {Order::stop,player};
        }
        return {};
    }
    if (gap<=reached || gap>reach || (gathering && !walking_)) approachingCrest_.reset();
    // Tracking cancels an active harvest. Suppress camera drift within
    // the host's settled distance, but still honor an actual walk away.
    if (gathering && !walking_ && gap<=settled) return {};
    if (gap<=reached) {
        // Backing off a blocked goal to the player's own position must
        // cancel the old controller request, even without a new stride.
        // Remember a goal reached before the rest, so the rest can end it.
        if (placed_ && !lookOnly_ && sent_ && flat(*sent_,player)<=reached) return {};
        auto previous=std::exchange(sent_,std::nullopt);
        // A resting runtime ends the goal too, or its last centimetres would
        // keep the body pressed against a wall.
        if (previous && (flat(*previous,player)>reached || (placed_ && lookOnly_))) return {Order::stop,player};
        return {};
    }
    // Contact is known only after the stride. A jump may already have
    // descended when that first blocked result arrives. A partial stride
    // and one or more frames without a report can precede a stable contact.
    auto ahead=[&](Vec3 q) {
        auto dx=q.x-player.x,dy=q.y-player.y;
        auto tx=target_->x-player.x,ty=target_->y-player.y;
        double projection=dx*tx+dy*ty;
        return q.z>player.z+.30 && flat(q,player)>reached && flat(q,player)<=1.8 &&
               projection>0 && projection<=(gap+.05)*gap && std::abs(dx*ty-dy*tx)<=.70*gap;
    };
    if (approachingCrest_ && (now<crestAt_ || now-crestAt_>crestWindow || !ahead(*approachingCrest_)))
        approachingCrest_.reset();
    if (high && now-reportAt_<=crestWindow && ahead(*high) &&
        (!approachingCrest_ || high->z>approachingCrest_->z)) {
        approachingCrest_=high;
        crestAt_=reportAt_;
    }
    if (blocked && approachingCrest_ && approachingCrest_->z>target_->z+.05) {
        // Issue only one track per step. The landing remains the target
        // for the next step. Session verifies the rise and actual terrain.
        sent_=std::exchange(approachingCrest_,std::nullopt);
        return {Order::track,*sent_};
    }
    if (driveInput && !placed_ && !blocked && !gathering && walking_ && now-reportAt_<=100ms &&
        mode_!=Mode::climbing && (forward_ || right_)) {
        if (auto step=stride(player)) {
            if (flat(*step,player)<1e-6) {
                sent_.reset();
                return {Order::stop,player};
            }
            sent_=step;
            return {Order::track,*step,mode_==Mode::ground};
        }
        // Without an exact clip, take a bounded stride on the key axis.
        double along=dot(minus(*target_,player),heading_);
        if (along<=0) { sent_.reset(); return {Order::stop,player}; }
        auto step=std::min(along,8./World::ticksPerSecond);
        sent_=Vec3{player.x+step*heading_.x,player.y+step*heading_.y,target_->z};
        return {Order::track,*sent_};
    }
    // A stationary landing just over a narrow rail is often within
    // 'settled'. Continue to reconcile fresh views while blocked so that
    // the elapsed stride budget can reach it, even at unchanged XY.
    // A distant goal stays active in Session until reached. Do not pass
    // it off as fresh input between reports to build a traversal budget.
    if (!high && sent_ && *sent_==*target_) return {};
    // A standing jump can gain height between blocked strides. On the
    // way down the ledge guard holds the body still, without setting
    // blocked, until a lower target arrives. Both need height-only input.
    bool changingLayer=sent_ && high && std::abs(sent_->z-target_->z)>.05 &&
                       std::max(std::abs(sent_->z-player.z),std::abs(target_->z-player.z))>.30;
    if (sent_ && flat(*sent_,*target_)<=.05 && gap<=settled &&
        !changingLayer && !(blocked && (high || std::abs(sent_->z-target_->z)>.05))) return {};
    sent_=target_;
    return {Order::track,*target_};
}
} // namespace everward
