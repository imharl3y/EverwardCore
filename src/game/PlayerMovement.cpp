#include "game/PlayerMovement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <string_view>
#include <utility>

namespace everward {
namespace {
constexpr double shoulder=.5,eye=1.65,mountedEye=2.4;
constexpr double nearest=.8,furthest=10.; // distances a camera can have
constexpr double widest=4.6; // on foot without zoom
constexpr double defaultFrame=1./30;
// The camera trails a running character by about this long.
constexpr double cameraLag=.06;
constexpr double follow=.5; // share of the camera evidence taken per record
// Installed walk, run and sprint clips, in metres per second.
constexpr std::array<double,3> gaits{1.65,4.,5.5};
// Installed sprint clip 5.5 m/s, with a small allowance for the road bonus.
constexpr double footSpeed=5.8;
// A dodge covers 4.4 m in half a second and peaks at 9 m/s.
constexpr double actionSpeed=9.5;
constexpr double jumpTime=1.2;

Vec3 pivot(PlayerInputState const& in) {
    return {in.camera.x-shoulder*std::cos(in.yaw),in.camera.y-shoulder*std::sin(in.yaw),in.camera.z};
}
Vec3 ray(PlayerInputState const& in) {
    auto flat=std::cos(in.pitch);
    return {-std::sin(in.yaw)*flat,std::cos(in.yaw)*flat,-std::sin(in.pitch)};
}
} // namespace

bool PlayerMovement::enabled() {
    auto value=std::getenv("EVERWARD_PLAYER_RUNTIME");
    return value && std::string_view(value)=="1";
}

char const* PlayerMovement::viewName() const {
    constexpr std::array names{"sheathed","normal","aiming"};
    return names[static_cast<std::size_t>(view_)];
}

void PlayerMovement::begin(Vec3 feet) {
    // The camera rig survives a correction. The place and height do not.
    auto weapon=weapon_;
    auto known=known_;
    auto drawn=drawn_;
    auto rig=rig_;
    auto turned=turned_;
    auto zoom=zoom_;
    auto wheel=wheel_;
    auto wheeled=wheeled_;
    auto clicks=clicks_;
    auto guarded=guarded_;
    auto menu=menu_;
    auto view=view_;
    if (provisional_) known[static_cast<std::size_t>(View::normal)].reset();
    *this={};
    weapon_=distance_=weapon;
    known_=known;
    drawn_=drawn;
    turned_=turned;
    rig_=rig;
    zoom_=zoom;
    wheel_=wheel;
    wheeled_=wheeled;
    clicks_=clicks;
    guarded_=guarded;
    if (menu) { menu_=true; view_=view; }
    feet_=evidence_=feet;
    started_=exact_=true;
}

void PlayerMovement::weapon(double distance,bool drawn,bool guardOnly) {
    if (distance==weapon_ && drawn==drawn_) { guarded_.reset(); return; }
    if (drawn && !drawn_ && guardOnly) guarded_=distance;
    if (guarded_ && drawn && *guarded_==distance) return;
    guarded_.reset();
    weapon_=distance;
    drawn_=drawn;
    provisional_=false;
    known_[static_cast<std::size_t>(View::normal)].reset();
    known_[static_cast<std::size_t>(View::aiming)].reset();
    turned_[static_cast<std::size_t>(View::normal)]=turned_[static_cast<std::size_t>(View::aiming)]=false;
    vote_.reset();
    votes_=0;
    turn_.clear();
}

double PlayerMovement::expected() const {
    const double back=menu_ ? menuBack : 0;
    if (auto known=known_[static_cast<std::size_t>(view_)]) return *known+back;
    if (rig_ && !(view_==View::aiming && weapon_==ranged)) return *rig_+back;
    // The same keys are a guard with a melee weapon, where the camera stays.
    return (view_==View::sheathed ? sheathed : view_==View::aiming && weapon_==ranged ? aiming : weapon_)+zoom_+back;
}

// Turning on the spot swings the camera around the character, which gives the
// distance on its own. Two turns must agree on one of the distances seen in
// the recordings. Any other distance needs four that agree closely.
void PlayerMovement::learn(PlayerInputState const& in) {
    Sample now{pivot(in),ray(in)};
    if (turn_.empty()) { turn_.push_back(now); return; }
    auto const& a=turn_.front();
    std::array<double,3> arc{now.ray.x-a.ray.x,now.ray.y-a.ray.y,now.ray.z-a.ray.z};
    std::array<double,3> moved{a.pivot.x-now.pivot.x,a.pivot.y-now.pivot.y,a.pivot.z-now.pivot.z};
    double weight=0,along=0;
    for (int i=0;i<3;++i) { weight+=arc[i]*arc[i]; along+=arc[i]*moved[i]; }
    if (weight<=.09*.09) {
        turn_.push_back(now);
        if (turn_.size()>6) turn_.pop_front();
        return;
    }
    double measured=along/weight,error=0;
    for (int i=0;i<3;++i) error+=(moved[i]-measured*arc[i])*(moved[i]-measured*arc[i]);
    turn_.assign(1,now);
    if (std::sqrt(error)>=.055 || measured<nearest || measured>furthest) return;
    bool listed=rig_ && std::abs(*rig_-measured)<.2;
    if (listed) measured=*rig_;
    else for (double seen:{sheathed,melee,ranged,aiming}) if (std::abs(seen+zoom_-measured)<.2) {
        measured=seen+zoom_;
        listed=true;
        break;
    }
    if (!vote_ || std::abs(*vote_-measured)>(listed ? 1e-9 : .15)) votes_=0;
    vote_=measured;
    if (++votes_>=(listed ? 2 : 4)) {
        // After the wheel the player may have stopped with a wrong distance.
        // This turn shows the place around which the camera goes.
        double off=std::hypot(now.pivot.x+measured*now.ray.x-feet_.x,now.pivot.y+measured*now.ray.y-feet_.y);
        if (wheeled_ && std::abs(measured-distance_)>.15 && off<=std::abs(measured-distance_)+.5) {
            feet_.x=now.pivot.x+measured*now.ray.x;
            feet_.y=now.pivot.y+measured*now.ray.y;
            distance_=measured;
            tracked_=false;
        }
        known_[static_cast<std::size_t>(view_)]=measured;
        turned_[static_cast<std::size_t>(view_)]=true;
        if (measured>widest) wide(measured);
        else if (!zoom_ && (view_==View::sheathed || !drawn_)) {
            if (std::abs(measured-sheathed)>.3) rig_=measured;
            else rig_.reset();
        }
        if (view_==View::normal) provisional_=false;
    }
}

// Where the server just placed the client the feet are known exactly, so any
// distance can be read off, if the height agrees as well. Later the feet came
// from the camera itself and can only confirm a distance from the recordings.
void PlayerMovement::measure(PlayerInputState const& in) {
    double flat=std::cos(in.pitch);
    if (flat<.4) return;
    double dx=feet_.x-in.camera.x,dy=feet_.y-in.camera.y,s=std::sin(in.yaw),c=std::cos(in.yaw);
    if (std::abs(dx*c+dy*s+shoulder)>.12) return; // a menu or a shop camera
    double seen=(dy*c-dx*s)/flat;
    if (seen<nearest || seen>furthest) return;
    auto& known=known_[static_cast<std::size_t>(view_)];
    if (!exact_) {
        // Only the drawn view has more than one usual distance to choose from.
        if (view_==View::normal)
            for (double listed:{sheathed,melee,ranged}) if (std::abs(listed+zoom_-seen)<.12) known=listed+zoom_;
        return;
    }
    if (std::abs(in.camera.z-seen*std::sin(in.pitch)-eye-feet_.z)<.25) {
        // With empty hands the recorded clients always show the wide camera.
        const bool empty=view_==View::sheathed || !drawn_;
        if (seen>widest) {
            wide(seen);
        } else if (empty && std::abs(seen-sheathed)>.3) rig_=seen;
        else {
            if (empty) rig_.reset();
            for (double usual:{sheathed,melee,ranged,aiming}) if (std::abs(usual-seen)<.12) { seen=usual; break; }
        }
        known=seen;
        // A client that just arrived holds nothing yet but does not always say
        // so. What the plain view shows then is gone once it takes a weapon.
        provisional_=view_==View::normal && seen==sheathed;
    }
}

// A grounded body right under the client stands on the same surface, so what
// remains of the height is an error of the camera estimate.
// Nothing but the wheel moves the camera of a character on foot this far out.
void PlayerMovement::wide(double seen) {
    rig_.reset();
    for (auto& known:known_) known.reset();
    zoom_=0;
    zoom_=seen-expected();
    known_[static_cast<std::size_t>(view_)]=seen;
}

// A player who stands still on solid ground: the height of the camera and the
// way it looks down give its distance. Only after the wheel, and only while
// the camera still looks over this player's shoulder.
void PlayerMovement::settleByHeight(PlayerInputState const& in,Context const& ctx,double dt) {
    constexpr double steep=.2,wrong=.35;
    auto p=pivot(in),r=ray(in);
    double s=std::sin(in.yaw),c=std::cos(in.yaw),dx=feet_.x-in.camera.x,dy=feet_.y-in.camera.y;
    bool usable=wheeled_ && !menu_ && !riding_ && ctx.body && ctx.grounded && !ctx.blocked && zooming_<=0 && age_>.5 &&
        mountAge_>=settleCamera && std::abs(r.z)>=steep && std::abs(dx*c+dy*s+shoulder)<=.2 &&
        std::hypot(feet_.x-ctx.body->x,feet_.y-ctx.body->y)<=.8;
    double seen=usable ? (ctx.body->z+eye-p.z)/r.z : 0;
    if (!usable || seen<nearest || seen>furthest || std::abs(seen-distance_)<wrong) { level_=0; return; }
    if (std::abs(seen-levelled_)>.1) { level_=0; levelled_=seen; }
    if ((level_+=dt)<.3) return;
    level_=0;
    tracked_=true;
    usual_=expected();
    track_.start(p.x+seen*r.x,p.y+seen*r.y,ctx.body->z,seen,0,.15);
    adopt();
    turn_.clear(); vote_.reset(); votes_=0;
    feet_={track_.x(),track_.y(),ctx.body->z};
    trim_[0]=0;
}

void PlayerMovement::track(PlayerInputState const& in,bool acting,bool riding,bool falling,Context const& ctx,double dt) {
    double usual=riding ? mounted+zoom_ : expected();
    if (!tracked_) {
        track_.start(feet_.x,feet_.y,feet_.z,distance_,pace_,exact_ ? .1 : .4);
        tracked_=true;
        usual_=usual;
        odd_=0;
    }
    // Another weapon, stance or saddle moves the camera by a known length.
    // A stance does not always move a camera the wheel has set. Measure again.
    if (std::abs(usual-usual_)>.01) {
        bool stance=wheeled_ && riding==saddle_;
        track_.shift(usual-usual_,stance ? .7 : .4);
        if (stance) leading_=true;
        usual_=usual;
    }
    saddle_=riding;
    if (wheel_) leading_=wheeled_=true; // see observe() for the later checks
    double hx=0,hy=0;
    if (in.forward || in.right) {
        double s=std::sin(in.yaw),c=std::cos(in.yaw),n=std::hypot(in.forward,in.right);
        hx=(in.right*c-in.forward*s)/n;
        hy=(in.forward*c+in.right*s)/n;
        if (track_.speed()<1) track_.pace(1);
    }
    const bool rest=resting(),gliding=zooming_>0 || mountAge_<settleCamera || age_<.5;
    double drift=rest ? 1e-5 : acting || pushed_>0 ? 6. : falling ? 1. : hx || hy ? .4 : .6;
    const bool floor=ctx.body && ctx.grounded && !ctx.blocked && !falling && !in.traversal && airborne_<=0;
    const bool loose=ctx.body && !rest && (!ctx.grounded || airborne_>0);
    track_.predict(hx,hy,loose ? 9.81 : 0.,dt,{drift,gliding ? 8. : .002,gliding ? .5 : riding ? 6. : 12.,
                   rest ? 1e-5 : .3,loose ? (in.jump ? 25./dt : 20.) : 2.});
    auto p=pivot(in),r=ray(in);
    // At rest a menu or shop may have moved the camera.
    double gate=rest ? 4. : 1e9,lag=rest ? 0. : cameraLag;
    double noise=.04+.02*std::abs(turnRate_);
    using T=CameraTrack;
    auto line=[&](T::Part at,double along,double moved,double seen,double deviation) {
        T::Row h{};
        h[at]=1; h[T::Distance]=-along; h[T::Speed]=-moved*lag;
        track_.observe(h,seen,deviation,gate);
    };
    line(T::X,r.x,hx,p.x,noise);
    line(T::Y,r.y,hy,p.y,noise);
    line(T::Z,r.z,0,p.z-(riding ? mountedEye : eye),.05);
    if (floor) {
        double gap=std::hypot(track_.x()-ctx.body->x,track_.y()-ctx.body->y);
        T::Row h{};
        h[T::Z]=1;
        track_.observe(h,ctx.body->z,(riding ? .35 : .6)+.5*gap,3.);
        h={}; h[T::Fall]=1;
        track_.observe(h,0,.5);
    }
    track_.limit(nearest,furthest,riding ? std::max(ctx.riding,10.4) : footSpeed);
}

// The camera stands still again and its distance is known.
void PlayerMovement::adopt() {
    double by=track_.distance()-usual_;
    if (std::abs(zoom_+by)<.5) by=-zoom_;
    zoom_+=by;
    for (auto& known:known_) if (known) *known+=by;
    if (rig_) *rig_+=by;
    usual_+=by;
    distance_=track_.distance();
    leading_=false;
    odd_=0;
}

void PlayerMovement::ground(Context const& ctx,double dt) {
    if (!ctx.body) return;
    double rise=evidence_.z-ctx.body->z;
    double apart=std::hypot(evidence_.x-ctx.body->x,evidence_.y-ctx.body->y);
    if (airborne_>0 || pushed_>0 || !ctx.grounded) { levelOpen_=true; return; }
    if (levelOpen_) {
        if (apart<=.8 && std::abs(rise)<.35) levelOpen_=false;
        return;
    }
    if (mountAge_<settleCamera) {
        // The camera still moves between the saddle and the ground.
        if (std::abs(rise)<=1.6) evidence_.z=ctx.body->z;
        return;
    }
    if (resting()) {
        // The camera may belong to a menu by now, so only the feet count.
        double lift=ctx.body->z-feet_.z;
        if (std::hypot(feet_.x-ctx.body->x,feet_.y-ctx.body->y)<=.8 && std::abs(lift)<=1.6)
            feet_.z+=lift*std::min(1.,dt*4);
        return;
    }
    // Anything larger is another surface, for example the top of a fence.
    if (ctx.blocked || apart>.8 || std::abs(rise)>.6) return;
    // On foot it stays below the .18 a landing on an obstacle may differ by.
    auto most=riding_ ? 1. : .15;
    trim_[riding_]=std::clamp(trim_[riding_]+rise*std::min(1.,dt*2),-most,most);
}

void PlayerMovement::led(PlayerInputState const& in,Vec3 before) {
    constexpr double enough=.8,similar=.3;
    double flat=std::cos(in.pitch),s=std::sin(in.yaw),c=std::cos(in.yaw);
    double dx=before.x-in.camera.x,dy=before.y-in.camera.y;
    double seen=(dy*c-dx*s)/flat;
    // Not while it glides, in a menu, or off this player's shoulder.
    bool usable=started_ && !menu_ && !riding_ && !in.zoom && zooming_<=0 && mountAge_>=settleCamera && age_>.5 && flat>=.4 &&
        std::abs(dx*c+dy*s+shoulder)<=.15 && seen>=nearest && seen<=furthest;
    if (!usable || (ledWeight_>0 && std::abs(seen-ledSum_/ledWeight_)>similar)) { ledSum_=ledWeight_=0; return; }
    double dt=in.seconds>0 && in.seconds<=.25 ? in.seconds : defaultFrame;
    // About the last two seconds.
    double keep=std::max(0.,1-dt/2);
    ledSum_=ledSum_*keep+seen*dt;
    ledWeight_=ledWeight_*keep+dt;
    if (ledWeight_<enough) return;
    double mean=ledSum_/ledWeight_;
    // A client still on its way to the body shows any distance. Without the
    // wheel only the usual ones are believed.
    bool usual=false;
    for (double listed:{sheathed,melee,ranged,aiming}) if (std::abs(listed+zoom_-mean)<.12) { mean=listed+zoom_; usual=true; break; }
    if ((!usual && !wheeled_) || std::abs(mean-distance_)<.15) return;
    known_[static_cast<std::size_t>(view_)]=distance_=mean;
    provisional_=false;
    leading_=tracked_=false;
}

void PlayerMovement::handOver(Vec3 feet) {
    if (!started_ || riding_) return;
    feet_=evidence_=feet;
    trim_[0]=0;
    tracked_=false;
}

Vec3 PlayerMovement::observe(PlayerInputState const& in,bool acting,Context const& ctx) {
    if (!started_) return feet_;
    // Records missing between two reports still took their time.
    auto skipped=hasRecord_ ? static_cast<std::uint16_t>(in.record-record_) : 1;
    record_=in.record;
    hasRecord_=true;
    double frame=in.seconds>0 && in.seconds<=.25 ? in.seconds : defaultFrame;
    double dt=std::min(.5,frame*std::clamp<int>(skipped,1,30));
    const bool riding=ctx.riding>0 || in.riding;

    if (in.jump) airborne_=jumpTime;
    else if (ctx.grounded) airborne_=std::max(0.,airborne_-dt);
    pushed_=std::max(0.,pushed_-dt);
    const bool falling=pushed_>0 || !ctx.grounded || airborne_>0 || in.traversal;
    const bool driven=in.moving() || acting || falling;
    still_=driven ? 0 : still_+dt;
    // Settling onto the floor after an arrival is not a move.
    if (in.moving() || in.jump || in.traversal || acting || pushed_>0) exact_=false;
    if (in.traversal) levelOpen_=true;

    if (riding!=riding_) {
        riding_=riding;
        mountAge_=0;
    }
    mountAge_+=dt;
    auto view=in.sheathedView ? View::sheathed : in.aimView ? View::aiming : View::normal;
    // A menu keeps the view it was opened from.
    bool menu=in.sheathedView && (menu_ || (in.menu && hasView_ && view_!=View::sheathed));
    if (menu!=menu_) { menu_=menu; age_=0; turn_.clear(); vote_.reset(); votes_=0; }
    if (menu_) view=view_;
    hasView_=true;
    if (guarded_ && (in.attack || in.ability)) weapon(*std::exchange(guarded_,std::nullopt));
    if (provisional_ && (in.attack || in.ability)) {
        known_[static_cast<std::size_t>(View::normal)].reset();
        provisional_=false;
    }
    if (view!=view_) {
        view_=view;
        age_=0;
        turn_.clear();
        vote_.reset();
        votes_=0;
    }
    age_+=dt;
    if (in.zoom && !wheel_) { zooming_=settleZoom; ++clicks_; }
    else zooming_=std::max(0.,zooming_-dt);
    wheel_=in.zoom;
    turnRate_=std::remainder(in.yaw-yaw_,2*std::numbers::pi)/dt;
    yaw_=in.yaw;
    if (exact_ && !riding && !menu_ && !distanceVerified()) {
        measure(in);
        if (auto known=known_[static_cast<std::size_t>(view_)]) distance_=*known;
    }
    distance_+=((riding ? mounted+zoom_ : expected())-distance_)*std::min(1.,dt*8);
    const double height=(riding ? mountedEye : eye)+trim_[riding_];
    if (resting() && age_>.5 && !riding && !leading_ && !menu_) {
        if (!exact_ && !distanceVerified()) measure(in);
        learn(in);
    } else turn_.clear();

    auto p=pivot(in),r=ray(in);
    evidence_={p.x+distance_*r.x+velocity_.x*cameraLag,p.y+distance_*r.y+velocity_.y*cameraLag,p.z+distance_*r.z-height};
    track(in,acting,riding,falling,ctx,dt);
    if (still_>.3) settleByHeight(in,ctx,dt);
    else level_=0;
    // Once the wheel was used, any distance is possible. Look again whenever
    // the keys and the ground agree on another one than the one in use.
    if (!wheeled_ || leading_ || riding || age_<=.5 || mountAge_<settleCamera || track_.spread()>=.25 ||
        std::abs(track_.distance()-distance_)<=.4) odd_=0;
    else if ((odd_+=dt)>.3) { leading_=true; odd_=0; }
    if (leading_) {
        distance_=track_.distance();
        // The own height leads. The body only levels it out on the ground.
        double z=track_.z();
        if (ctx.body && ctx.grounded && !falling && std::abs(z-ctx.body->z)<1. &&
            std::hypot(track_.x()-ctx.body->x,track_.y()-ctx.body->y)<=1.5) z=ctx.body->z;
        evidence_={track_.x(),track_.y(),z};
        double dx=evidence_.x-feet_.x,dy=evidence_.y-feet_.y,step=std::hypot(dx,dy);
        double most=(acting || pushed_>0 ? actionSpeed : riding ? 14. : footSpeed+4)*dt;
        if (step>most) { dx*=most/step; dy*=most/step; }
        velocity_.x+=(dx/dt-velocity_.x)*.35;
        velocity_.y+=(dy/dt-velocity_.y)*.35;
        velocity_.z=(z-feet_.z)/dt;
        feet_={feet_.x+dx,feet_.y+dy,z};
        pace_=track_.speed();
        discrepancy_=std::hypot(evidence_.x-feet_.x,evidence_.y-feet_.y);
        // The usual distance is by far the likeliest, so it needs less proof.
        bool plain=std::abs(zoom_+track_.distance()-usual_)<.3;
        if (!zooming_ && mountAge_>=settleCamera && track_.spread()<(plain ? .4 : .2)) adopt();
        return feet_;
    }
    ground(ctx,dt);
    if (resting()) {
        velocity_={};
        discrepancy_=std::hypot(evidence_.x-feet_.x,evidence_.y-feet_.y,evidence_.z-feet_.z);
        return adrift() ? evidence_ : feet_;
    }
    double limit=acting || pushed_>0 ? actionSpeed : riding ? std::max(ctx.riding,10.4) :
                 in.moving() || falling ? footSpeed : footSpeed*std::max(0.,1-still_/.5);
    // The keys and facing lead at an installed gait. A clip, a mount or a
    // fall continues its own motion. The camera then corrects a share.
    double sx=velocity_.x*dt*.7,sy=velocity_.y*dt*.7;
    if ((in.forward || in.right) && !acting && !riding && !falling) {
        double s=std::sin(in.yaw),c=std::cos(in.yaw),n=std::hypot(in.forward,in.right);
        double hx=(in.right*c-in.forward*s)/n,hy=(in.forward*c+in.right*s)/n;
        double along=(velocity_.x+2*(evidence_.x-feet_.x))*hx+(velocity_.y+2*(evidence_.y-feet_.y))*hy;
        pace_+=(std::clamp(along,0.,footSpeed)-pace_)*std::min(1.,dt*8);
        auto gait=*std::ranges::min_element(gaits,{},[&](double g){return std::abs(g-pace_);});
        double speed=std::abs(gait-pace_)<.6 ? gait : pace_;
        sx=hx*speed*dt;
        sy=hy*speed*dt;
    } else pace_=std::hypot(velocity_.x,velocity_.y);
    double share=follow;
    sx+=(evidence_.x-feet_.x-sx)*share;
    sy+=(evidence_.y-feet_.y-sy)*share;
    double step=std::hypot(sx,sy),most=limit*dt;
    if (step>most) { sx*=most/step; sy*=most/step; }
    double rise=evidence_.z-feet_.z;
    feet_.x+=sx;
    feet_.y+=sy;
    feet_.z=evidence_.z;
    velocity_.x+=(sx/dt-velocity_.x)*.35;
    velocity_.y+=(sy/dt-velocity_.y)*.35;
    velocity_.z=rise/dt;
    discrepancy_=std::hypot(evidence_.x-feet_.x,evidence_.y-feet_.y,evidence_.z-feet_.z);
    return adrift() ? evidence_ : feet_;
}
} // namespace everward
