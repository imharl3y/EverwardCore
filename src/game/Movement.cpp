#include "game/Movement.hpp"
#include "game/CaveLayers.hpp"
#include "game/Hydrology.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {
constexpr double epsilon = 1e-7;
constexpr double gravity = 9.81;
constexpr double maxGrade = 1.0;
constexpr double radius = Stature{}.radius, height = 1.8;
// Existing local controller tuning from local_water, distinct from the
// authored water levels, volumes and signed flow in the placement export.
constexpr double immersion=1., floatDepth=1.2, verticalLimit=4., response=6.;

void project(Vec3& v, std::vector<Vec3> const& normals) {
    for (auto n : normals) {
        double inward = std::min(0.0, v.x * n.x + v.y * n.y + v.z * n.z);
        v.x -= inward * n.x;
        v.y -= inward * n.y;
        v.z -= inward * n.z;
    }
}
} // namespace

PhysicalMap::PhysicalMap(std::filesystem::path const& terrain,
                         std::filesystem::path const& scene, std::vector<Box> boxes)
    : terrain_(terrain), scene_(scene.empty() ? nullptr : std::make_unique<Scene>(scene)),
      boxes_(std::move(boxes)) {
    auto file=scene.parent_path()/"caves-expanded.sqlite";
    if (scene_ && std::filesystem::exists(file))
        caves_=std::make_shared<CaveLayers>(file,scene_->id(),terrain_.id());
    auto hydrology=(scene.empty()?terrain.parent_path():scene.parent_path())/"hydrology.json";
    if (std::filesystem::exists(hydrology)) water_=std::make_shared<Hydrology>(hydrology);
}

bool WaterContact::floating(Vec3 feet) const {
    return swimming && std::abs(feet.z-(level-floatDepth))<=.001;
}

WaterContact PhysicalMap::water(Vec3 p,Stature const& stature) const {
    if (!water_ || !terrain_.contains(p.x,p.y)) return {};
    auto floor=terrain_.height(p.x,p.y);
    WaterContact contact;
    if (auto box=water_->volume(p)) {
        contact=*box;
        if (box->level<floor) floor=box->bottom;
    } else {
        if (caves_ && caves_->at(p,floor)) return {};
        contact=water_->surface(p,floor,terrain_.ocean());
    }
    contact.wet=contact.level>floor && contact.level>p.z;
    if (stature.swims) contact.swimming=contact.wet && contact.level-p.z>=wadeDepth;
    else contact.swimming=contact.level-floor>(stature.wades ? wadeDepth : floatDepth) && contact.level-p.z>=immersion;
    return contact;
}

bool PhysicalMap::underground(Vec3 p) const {
    if (water_ && terrain_.contains(p.x,p.y))
        if (auto box=water_->volume(p)) return box->level<terrain_.height(p.x,p.y);
    return caves_ && terrain_.contains(p.x,p.y) && caves_->at(p,terrain_.height(p.x,p.y));
}

std::size_t PhysicalMap::caveLayerCount() const {
    return caves_ ? caves_->size() : 0;
}

// Places of the original server stand this much higher on hills of every slope
// up to 45 degrees, 27000 of them. Where the round foot touches a hill follows
// from its slope there. The second look finds the slope at that spot.
double PhysicalMap::ground(double x,double y,Stature const& stature) const {
    double const middle=terrain_.height(x,y),r=stature.radius;
    if (stature.footing==Stature{}.footing || !terrain_.contains(x-2*r,y-2*r) || !terrain_.contains(x+2*r,y+2*r)) return middle;
    double best=middle,u=0,v=0;
    for (double reach:{r,r/4}) {
        double gx=(terrain_.height(x+u+reach,y+v)-terrain_.height(x+u-reach,y+v))/(2*reach);
        double gy=(terrain_.height(x+u,y+v+reach)-terrain_.height(x+u,y+v-reach))/(2*reach);
        double part=1/std::sqrt(1+gx*gx+gy*gy);
        u=r*gx*part; v=r*gy*part;
        best=std::max(best,terrain_.height(x+u,y+v)-r*(1-part));
    }
    return best;
}

double PhysicalMap::floorAt(Vec3 p,Stature const& stature) const {
    auto z=terrain_.height(p.x,p.y);
    if (water_ && p.z<z)
        if (auto box=water_->volume(p);box && box->level<z) return box->bottom;
    if (auto layer=caves_ ? caves_->at(p,z) : nullptr) return layer->lower();
    return ground(p.x,p.y,stature);
}

std::string PhysicalMap::identity() const {
    return terrain_.id() + "/" + (scene_ ? scene_->id() : "none");
}

SweepResult PhysicalMap::trace(Vec3 p, Vec3 delta,SweepMode mode,Stature const& stature) const {
    std::vector<Triangle> faces;
    if (scene_) {
        // A collision can redirect the remaining motion in any direction.
        double reach = std::hypot(delta.x, delta.y, delta.z) + epsilon;
        double side = stature.radius + reach;
        faces = scene_->nearby({p.x - side, p.y - side, p.z - reach},
                               {p.x + side, p.y + side, p.z + height + reach});
    }
    return sweep(p, delta, faces, boxes_, stature.radius, height,mode,BodyShape::capsule,stature.footing);
}

// Chest-height sight line, with a narrow swept probe for static collision.
bool PhysicalMap::clear(Vec3 a, Vec3 b) const {
    a.z += 1;
    b.z += 1;
    Vec3 d{b.x-a.x,b.y-a.y,b.z-a.z};
    auto distance = std::hypot(d.x,d.y,d.z);
    if (!(distance <= World::regionSize)) return false;
    int samples = static_cast<int>(std::ceil(distance * 4));
    for (int i = 1; i < samples; ++i) {
        auto f = static_cast<double>(i) / samples;
        Vec3 ray{a.x+f*d.x,a.y+f*d.y,a.z+f*d.z};
        auto ground=terrain_.height(ray.x,ray.y);
        if (ground>ray.z) {
            auto layer=caves_ ? caves_->at({ray.x,ray.y,ray.z-1},ground) : nullptr;
            if ((!layer || ray.z>=layer->ceiling) && !(water_ && water_->volume(ray))) return false;
        }
    }
    std::vector<Triangle> faces;
    constexpr double pad = 0.01;
    if (scene_)
        faces = scene_->nearby({std::min(a.x,b.x)-pad,std::min(a.y,b.y)-pad,std::min(a.z,b.z)-pad},
                               {std::max(a.x,b.x)+pad,std::max(a.y,b.y)+pad,std::max(a.z,b.z)+pad});
    try {
        return sweep(a,d,faces,boxes_,pad,pad).normals.empty();
    } catch (std::invalid_argument const&) {
        return false;
    }
}

Kinematics PhysicalMap::place(Vec3 p,Stature const& stature) const {
    if (!std::isfinite(p.z))
        throw std::invalid_argument("Expected a finite altitude");
    double floor = floorAt(p,stature);
    p.z = std::max(p.z, floor);
    auto probe = trace(p, {0, 0, -epsilon},SweepMode::slide,stature);
    return {p, {}, probe.grounded || p.z <= floor + epsilon,false,false,{},stature};
}

// Stay on the first walkable surface in this vertical interval. Check
// support with the same full body as a stride, including the headroom.
std::optional<Vec3> PhysicalMap::supportBelow(Vec3 start,double drop,Stature const& stature) const {
    if (!terrain_.contains(start.x,start.y) || !(drop>0)) return {};
    double floor=floorAt(start,stature);
    if (start.z<floor-epsilon) return {};
    auto down=trace(start,{0,0,-drop},SweepMode::firstContact,stature);
    // The rounded foot can touch the outgoing platform's rim and
    // the next tread at exactly the same time. Retain the flat support.
    if ((down.blocked && !down.grounded) || down.ceiling) return {};
    auto q=down.position;
    if (q.z<=floor+epsilon) q.z=floor;
    else if (!down.grounded) return {};
    if (q.z<floorAt(q,stature)-epsilon) return {};
    auto foot=place(q,stature);
    if (foot.grounded && foot.feet==q) return q;
    return {};
}

// local_navigation.step_up: a grounded blocked stride can clear a low
// lip only when the return sweep finds a walkable mesh at the right layer.
std::optional<Vec3> PhysicalMap::stepUp(Vec3 p,Vec3 goal,double stride,Stature const& stature) const {
    double dx=goal.x-p.x,dy=goal.y-p.y;
    double distance=std::hypot(dx,dy);
    double step=std::min(stride,distance);
    if (!(step>0 && step<=1 && goal.z>=p.z-.18)) return {};
    try {
        // A report more than one tread ahead must itself refer to ground.
        if (goal.z>p.z+.48) {
            if (!terrain_.contains(goal.x,goal.y)) return {};
            if (std::abs(goal.z-terrain_.height(goal.x,goal.y))>.18) {
                // On a ramp the leading edge of the body contacts the
                // incline before the centre reaches the same elevation.
                double const leading=stature.radius*maxGrade;
                if (!supportBelow({goal.x,goal.y,goal.z+leading},leading+.18,stature)) return {};
            }
        }
        auto up=trace(p,{0,0,.30},SweepMode::slide,stature);
        if (!up.normals.empty()) return {};
        auto across=trace(up.position,{dx*step/distance,dy*step/distance,0},SweepMode::slide,stature);
        auto a=across.position;
        if (!across.normals.empty() || !terrain_.contains(a.x,a.y) ||
            floorAt({a.x,a.y,p.z},stature)>p.z+step*maxGrade) return {};
        // Probe only. Letting unused vertical travel slide down a sloping
        // tread changes the stride and can reject an otherwise valid step.
        auto down=trace(a,{0,0,-.30},SweepMode::firstContact,stature);
        auto q=down.position;
        // A running client can already be several treads ahead. Require a
        // real surface under this stride and agreement at the destination.
        if (!down.grounded || down.blocked || down.ceiling || q.z-p.z<=epsilon || q.z-p.z>.30+epsilon ||
            q.z>goal.z+.30+epsilon || (distance-step<=epsilon && q.z<goal.z-.18) ||
            std::hypot(q.x-p.x,q.y-p.y)>step+epsilon ||
            std::hypot(q.x-a.x,q.y-a.y)>.05 || !terrain_.contains(q.x,q.y)) return {};
        auto foot=place(q,stature);
        if (foot.feet==q && foot.grounded) return q;
    } catch (std::invalid_argument const&) {
        // A probe begins inside a solid. The original contact still holds.
    }
    return {};
}

// Probe a short terrain cut with the same full-size swept body as walking.
// These intermediate points test clearance only, never support a player.
// A wall, ceiling, intervening ridge or drop deeper than a storey fails closed.
bool PhysicalMap::cutClear(Vec3 start,Vec3 end,double budget) const try {
    auto distance=std::hypot(end.x-start.x,end.y-start.y);
    if (!(distance>1.5 && distance<=16 && distance<=budget && std::abs(start.z-end.z)<=.5 &&
          terrain_.contains(start.x,start.y) && terrain_.contains(end.x,end.y))) return false;
    auto a=place(start),b=place(end);
    if (!a.grounded || !b.grounded || a.feet!=start || b.feet!=end) return false;
    constexpr double hz = World::ticksPerSecond;
    double steps = std::ceil(8*distance/std::min(1.,terrain_.spacing()));
    if (steps>512 || !clear(start,end)) return false;
    auto previous = start;
    double depth = 0;
    for (int i=1; i<=steps; ++i) {
        double t = i/steps;
        Vec3 next{std::lerp(start.x,end.x,t),std::lerp(start.y,end.y,t),std::lerp(start.z,end.z,t)};
        double floor = terrain_.height(next.x,next.y);
        if (floor>next.z+.18 || next.z-floor>4) return false;
        depth = std::max(depth,next.z-floor);
        next.z = std::max(next.z,floor);
        // Counter one substep of gravity to sweep along the chord. Reject
        // slides and contact adjustments rather than accepting a detour.
        Vec3 motion{(next.x-previous.x)*hz,(next.y-previous.y)*hz,(next.z-previous.z)*hz+gravity/hz};
        auto probe = advance({previous,motion,false});
        if (probe.blocked || probe.ceiling ||
            std::hypot(probe.feet.x-next.x,probe.feet.y-next.y,probe.feet.z-next.z)>1e-6) return false;
        previous = next;
    }
    return depth>.3;
} catch (std::invalid_argument const&) {
    // A point on the heightfield can be inside an authored rock or abutment.
    // A failed support probe must not abort simulation or permit a shortcut.
    return false;
}

// A held client may already have climbed a short steep section of the
// heightfield. Require continuous rising ground and sweep the entire body
// on each pair of vertical/horizontal legs. No unsupported landing, wall
// traversal, or head clearance inferred from the requested altitude.
bool PhysicalMap::climbClear(Vec3 start,Vec3 end,double budget) const try {
    double gap=std::hypot(end.x-start.x,end.y-start.y), rise=end.z-start.z;
    if (gap<.05 || gap>6 || rise<=0 || rise>5.5 || std::hypot(gap,rise)>budget ||
        std::abs(start.z-terrain_.height(start.x,start.y))>epsilon ||
        std::abs(end.z-terrain_.height(end.x,end.y))>epsilon) return false;
    double density=10/std::min(1.,terrain_.spacing());
    // Test the terrain first. Only sweep a proposed route once it fits
    // the travel budget. Both legs share the same distance and descent caps.
    struct Path {
        std::vector<Vec3> points;
        double run{}, cost{}, descent{};
        bool steep{};
    };
    auto sample=[&](Path& route,Vec3 from,Vec3 to) {
        double length=std::hypot(to.x-from.x,to.y-from.y);
        double steps=std::ceil(length*density);
        route.run+=length;
        if (route.run>6 || route.points.size()+steps>128) return false;
        double dzLimit=length/steps;
        double last=from.z;
        for (int i=1;i<=steps;++i) {
            double x=std::lerp(from.x,to.x,i/steps),y=std::lerp(from.y,to.y,i/steps);
            double z=terrain_.height(x,y),dz=z-last;
            route.steep |= dz>3*dzLimit+epsilon;
            route.descent+=std::max(0.,-dz);
            route.cost+=std::hypot(dzLimit,dz);
            if (route.descent>.18 || dz < -dzLimit-epsilon || route.cost>budget) return false;
            route.points.push_back({x,y,z});
            last=z;
        }
        return true;
    };
    auto swept=[&](Path const& route) {
        auto p=start;
        for (auto q : route.points) {
            double dz=q.z-p.z;
            if (dz>0) {
                auto up=trace(p,{0,0,dz});
                if (!up.normals.empty()) return false;
                p=up.position;
            }
            auto across=trace(p,{q.x-p.x,q.y-p.y,0});
            if (!across.normals.empty()) return false;
            p=across.position;
            if (dz<0) {
                auto down=trace(p,{0,0,dz});
                if (!down.normals.empty()) return false;
                p=down.position;
            }
        }
        return true;
    };
    Path direct;
    if (!sample(direct,start,end) || !swept(direct) || !place(end).grounded) return false;
    if (!direct.steep) return true;

    // A narrow strip of a bilinear bank may be too steep where its
    // neighbour is traversable. Allow one bend within a body width.
    // The direct sweep above rules out detours around walls or ceilings.
    // Require a parallel strip within grade as well, so zigzagging across
    // a uniform cliff cannot make it climbable.
    double ux=(end.x-start.x)/gap,uy=(end.y-start.y)/gap;
    for (double side : {radius,-radius,2*radius,-2*radius}) {
        auto offset=[&](Vec3 p) { return Vec3{p.x+uy*side,p.y-ux*side,0}; };
        auto a=offset(start),b=offset(end);
        if (!terrain_.contains(a.x,a.y) || !terrain_.contains(b.x,b.y)) continue;
        a.z=terrain_.height(a.x,a.y);
        Path strip;
        if (!sample(strip,a,b) || strip.steep) continue;
        for (double forward : {radius,2*radius,3*radius,0.}) {
            if (forward>=gap) continue;
            Vec3 bend{a.x+ux*forward,a.y+uy*forward,0};
            bend.z=terrain_.height(bend.x,bend.y);
            Path route;
            if (sample(route,start,bend) && !route.steep && sample(route,bend,end) &&
                !route.steep && swept(route)) return true;
        }
    }
    return false;
} catch (std::invalid_argument const&) {
    // The terrain shortcut is unavailable underneath physical stairs.
    return false;
}

// The client can reach a lower stair landing before its camera-derived
// height converges to the ground. Find the first level stretch on that
// layer, then require the same supported path as climbing it in reverse.
// Only the terrain supplies a height. A missing deck, an elevated starting
// platform or a report still at the lip cannot authorize a descent.
std::optional<Vec3> PhysicalMap::descentLanding(Vec3 p,Vec3 goal,double budget) const {
    if (!terrain_.contains(p.x,p.y) || !terrain_.contains(goal.x,goal.y) ||
        !std::isfinite(goal.z) || !std::isfinite(p.z) || !std::isfinite(budget) || budget<=0 ||
        goal.z>=p.z-.5 || std::abs(p.z-terrain_.height(p.x,p.y))>epsilon) return {};
    double floor=terrain_.height(goal.x,goal.y);
    double gap=std::hypot(goal.x-p.x,goal.y-p.y);
    if (gap<=1.5 || gap>16 || p.z-floor<=.5 || p.z-floor>5.5 || std::abs(goal.z-floor)>.75) return {};
    auto along=[&](double run) {
        double x=std::lerp(p.x,goal.x,run/gap), y=std::lerp(p.y,goal.y,run/gap);
        return Vec3{x,y,terrain_.height(x,y)};
    };
    constexpr double probe=.25;
    double limit=std::min(gap,5.5);
    for (double run=probe;run<limit;run+=probe) {
        auto a=along(run);
        if (std::abs(a.z-floor)>.18) continue;
        double next=std::min(run+probe,limit);
        auto b=along(next);
        if (std::abs(b.z-floor)>.18 || std::abs(b.z-goal.z)>.75 ||
            std::abs(b.z-a.z)>(next-run)*maxGrade+epsilon) continue;
        if (climbClear(b,p,budget) && place(b).grounded) return b;
        break; // A failed sweep is a barrier. Do not search behind it.
    }
    return {};
}

// A jump can end on the obstacle itself. Only the collision sweep can
// establish a floor. The reported height merely identifies the layer.
std::optional<Vec3> PhysicalMap::obstacleTop(Vec3 p,Vec3 peak,Vec3 goal,double budget) const {
    constexpr double apex=jumpSpeed*jumpSpeed/(2*gravity);
    constexpr double tolerance=.18;
    double dx=goal.x-p.x,dy=goal.y-p.y,run=std::hypot(dx,dy);
    double along=(peak.x-p.x)*dx+(peak.y-p.y)*dy;
    // player.dynamicslice traversal parameters: the mantle checks a ledge
    // 1.2–3 m high within 1 m. Never use the longer vault probe to clear it.
    // A high report must correspond to the near edge AND the standing spot.
    constexpr double mantleMin=1.2,mantleMax=3.,mantleRange=1.;
    bool mantle=peak.z>p.z+apex+tolerance;
    if (!(run>epsilon && run<=height && budget>0 && along>0 &&
          std::hypot(peak.x-p.x,peak.y-p.y)<=height &&
          std::abs((peak.x-p.x)*dy-(peak.y-p.y)*dx)<=radius*run &&
          goal.z>p.z+.30 && goal.z<=peak.z+tolerance && peak.z<=p.z+mantleMax+tolerance &&
          terrain_.contains(goal.x,goal.y))) return {};
    try {
        auto origin=place(p);
        if (!origin.grounded || origin.feet!=p ||
            !trace(p,{radius*dx/run,radius*dy/run,0}).blocked) return {};
        if (mantle && (run>mantleRange || goal.z<p.z+mantleMin ||
            std::abs(peak.z-goal.z)>tolerance)) return {};
        double lift=mantle ? goal.z-p.z+tolerance : std::min(apex,peak.z-p.z+tolerance);
        if (lift+run>budget) return {};
        auto up=trace(p,{0,0,lift});
        if (!up.normals.empty()) return {};
        auto across=trace(up.position,{dx,dy,0});
        // The camera crest can sit below the cap touched by the leading
        // edge of the body. Only retry for a verified landing within the
        // accepted jump envelope. Sweep both legs again at the cap height.
        if (across.blocked && lift==apex) {
            double limit=std::min(p.z+apex+tolerance,goal.z+radius);
            if (limit<=p.z+lift) return {};
            auto top=supportBelow({goal.x,goal.y,limit},limit-goal.z+tolerance);
            if (!top || top->z<=p.z+lift) return {};
            lift=std::min(limit-p.z,top->z-p.z+epsilon);
            if (lift+run>budget) return {};
            up=trace(p,{0,0,lift});
            if (!up.normals.empty()) return {};
            across=trace(up.position,{dx,dy,0});
        }
        if (!across.normals.empty()) return {};
        // Sliding the unused downward probe along a sloping rail moves
        // the candidate sideways and can reject the correct support.
        auto down=trace(across.position,{0,0,-lift},SweepMode::firstContact);
        auto q=down.position;
        if (mantle) {
            if (q.z<p.z+mantleMin || q.z>p.z+mantleMax) return {};
            // Require a full landing beyond the lip. A thin tall divider
            // can block a stride but has no walkable ledge behind it.
            auto over=trace(across.position,{radius*dx/run,radius*dy/run,0});
            if (!over.normals.empty()) return {};
            auto back=supportBelow(over.position,2*tolerance);
            if (!back || std::abs(back->z-q.z)>tolerance) return {};
        }
        if (!down.grounded || down.blocked || down.ceiling ||
            std::hypot(q.x-goal.x,q.y-goal.y)>.05 ||
            std::abs(q.z-goal.z)>(lift>apex && !mantle ? radius : tolerance) ||
            q.z<=p.z+.30 || q.z<=terrain_.height(q.x,q.y)+epsilon ||
            lift+run+across.position.z-q.z>budget) return {};
        auto foot=place(q);
        if (foot.grounded && foot.feet==q) return q;
    } catch (std::invalid_argument const&) {}
    return {};
}

// A grounded player on a low mesh can walk off before the camera settles.
// Require support immediately below the next stride, including raised decks.
// The caller still executes the ordinary swept stride and fall.
bool PhysicalMap::offObstacle(Vec3 feet,Vec3 velocity) const try {
    constexpr double apex=jumpSpeed*jumpSpeed/(2*gravity);
    constexpr double most=apex+.18;
    if (!terrain_.contains(feet.x,feet.y)) return false;
    // Terrain edges, where a deck can be missing, keep their own rules.
    double above=feet.z-terrain_.height(feet.x,feet.y);
    if (above<=.30 || above>most) return false;
    auto body=place(feet);
    if (!body.grounded) return false;
    body.velocity.x=velocity.x;
    body.velocity.y=velocity.y;
    for (int tick=0;tick<World::ticksPerSecond;++tick) {
        body=advance(body,Descent::freeFall);
        if (body.ceiling || feet.z-body.feet.z>most) return false;
        if (body.grounded && feet.z-body.feet.z>.30) return true;
        if (body.grounded) { body.velocity.x=velocity.x; body.velocity.y=velocity.y; }
    }
    return false;
} catch (std::invalid_argument const&) {
    return false;
}

bool PhysicalMap::leavingObstacle(Vec3 feet,Vec3 next,Vec3 goal) const try {
    constexpr double apex=jumpSpeed*jumpSpeed/(2*gravity);
    double run=std::hypot(next.x-feet.x,next.y-feet.y);
    if (!(run>epsilon && run<=radius && goal.z<feet.z-.30 &&
          terrain_.contains(goal.x,goal.y) && terrain_.contains(next.x,next.y))) return false;
    if (!trace(feet,{0,0,-epsilon},SweepMode::firstContact).grounded) return false;
    auto canLand=[&](Vec3 edge) {
        auto lower=supportBelow(edge,apex+.18);
        return lower && feet.z-lower->z>.30 && std::abs(goal.z-lower->z)<=.75;
    };
    // The rounded foot can ride a curved rim a few millimetres upward
    // during the last glancing stride. Start at the swept height.
    Vec3 edge{next.x,next.y,std::max(feet.z,next.z)};
    if (canLand(edge)) return true;
    // A post can flare at its base. At the first unsupported stride a
    // vertical probe may hit its side. Check a short continuation of the
    // swept tangent before treating this as a cliff. Do not move the body.
    auto side=trace(edge,{0,0,-(apex+.18)},SweepMode::firstContact);
    if ((!side.blocked && !side.grounded) || side.ceiling) return false;
    Vec3 extension{next.x-feet.x,next.y-feet.y,0};
    if (extension.x*(goal.x-next.x)+extension.y*(goal.y-next.y)<=0) return false;
    double scale=std::min(radius,std::hypot(goal.x-next.x,goal.y-next.y))/run;
    auto exit=trace(edge,{extension.x*scale,extension.y*scale,0},SweepMode::firstContact);
    if (exit.normals.empty() && canLand(exit.position)) return true;
    // A curved corner changes the tangent at each contact. Probe at most
    // one body width of the actual descending path. Never grant movement
    // from this probe, and reject a wall, a ceiling or a larger drop.
    Kinematics probe{next,{},false};
    for (int i=0;i<4;++i) {
        double dx=goal.x-probe.feet.x,dy=goal.y-probe.feet.y;
        double distance=std::hypot(dx,dy);
        if (distance<=epsilon) return false;
        auto speed=World::ticksPerSecond*std::min(radius/2,distance)/distance;
        probe.velocity.x=dx*speed;
        probe.velocity.y=dy*speed;
        probe=advance(probe,Descent::freeFall);
        auto p=probe.feet;
        if (probe.ceiling || p.z>edge.z+epsilon ||
            std::hypot(goal.x-p.x,goal.y-p.y)>=distance-epsilon) return false;
        if (canLand(p)) return true;
    }
    return false;
} catch (std::invalid_argument const&) {
    return false;
}

// Reconcile only a reported rise and descent over a low obstruction.
// The path is a conservative clearance test, not a client-provided warp.
// It uses the controller's existing jump envelope and full standing body.
std::optional<Vec3> PhysicalMap::vaultLanding(Vec3 p, Vec3 peak, Vec3 goal, double budget) const {
    double dx=goal.x-p.x, dy=goal.y-p.y;
    double gap=std::hypot(dx,dy);
    if (!(gap>2*radius && gap<=16 && budget>0 && terrain_.contains(goal.x,goal.y))) return {};
    dx/=gap;
    dy/=gap;
    double along=(peak.x-p.x)*dx+(peak.y-p.y)*dy;
    double across=(peak.x-p.x)*dy-(peak.y-p.y)*dx;
    constexpr double apex=jumpSpeed*jumpSpeed/(2*gravity);
    if (!(along>0 && along<gap && along<=height && std::abs(across)<=2*radius &&
          peak.z>std::max(p.z,goal.z)+.30 && peak.z<=p.z+apex+.18)) return {};
    double lift=std::min(apex,peak.z-p.z+.18);
    try {
        auto origin=place(p);
        if (!origin.grounded || origin.feet!=p) return {};
        bool onTerrain=std::abs(terrain_.height(p.x,p.y)-p.z)<=epsilon;
        if (std::abs(terrain_.height(goal.x,goal.y)-goal.z)>.75 &&
            !supportBelow({goal.x,goal.y,goal.z+.75},1.5)) return {};
        // A mesh must block forward movement at the takeoff point.
        if (!trace(p,{dx*radius,dy*radius,0}).blocked) return {};
        auto up=trace(p,{0,0,lift});
        if (!up.normals.empty()) return {};
        // Stop at the first safe landing, never the distant report. Preserve
        // the grade guard on terrain. On decks the raw ground can be many
        // metres below, so probe from the swept body's actual altitude.
        constexpr double step=radius/2;
        double floor=p.z;
        // Include the reported endpoint. For a stop immediately beyond
        // the rail the final fraction of a sample can be the only place
        // with full clearance. Never extend the sweep past the goal.
        double limit=std::min(gap,height+2*radius);
        for (double run=0; run<limit;) {
            run=std::min(run+step,limit);
            auto ground=terrain_.height(p.x+run*dx,p.y+run*dy);
            if (ground>=up.position.z || (onTerrain &&
                (std::abs(ground-floor)>step*maxGrade+epsilon || std::abs(ground-p.z)>.5))) break;
            floor=ground;
            if (run<=along || run<=2*radius) continue;
            if (lift+run>budget) break;
            auto over=trace(up.position,{run*dx,run*dy,0});
            if (!over.normals.empty()) return {};
            auto q=supportBelow(over.position,lift+.5);
            if (!q || std::abs(q->z-p.z)>.5 || peak.z<=q->z+.30) continue;
            if (lift+run+over.position.z-q->z<=budget) return q;
        }
    } catch (std::invalid_argument const&) {
        // No safe path through intersecting meshes.
    }
    return {};
}

Kinematics PhysicalMap::advance(Kinematics state,Descent descent,double seconds) const {
    auto next=travel(state,descent,seconds);
    next.stature=state.stature;
    return next;
}

Kinematics PhysicalMap::travel(Kinematics state,Descent descent,double tick) const {
    static_assert(worldStep==1.0/World::ticksPerSecond);
    if (!(tick>0 && tick<=1)) throw std::invalid_argument("Invalid physics step");
    auto& [p, v, grounded, blocked, ceiling, requested, stature] = state;
    auto target=std::exchange(requested,std::nullopt);
    auto const strideStart=p;
    bool const startedStanding=grounded && v.z<=0;
    blocked = ceiling = false;
    double cells = std::hypot(v.x, v.y) * tick / terrain_.spacing();
    if (!std::isfinite(cells) || cells > 1024 || !std::isfinite(v.z) || std::abs(v.z) * tick > 1024)
        throw std::invalid_argument("Displacement exceeds physics sampling budget");
    // Sample at least four times per horizontal grid spacing. Limit vertical
    // sweeps too so a fast fall never requests a world-sized mesh query.
    int count = static_cast<int>(std::ceil(std::max({1.0, cells * 4, std::abs(v.z) * tick})));
    double dt = tick / count;
    for (int i = 0; i < count; ++i) {
        auto contactWater=water(p,stature);
        if (contactWater.swimming && stature.swims) {
            grounded=false;
            v.z=0; // a fall of 8 m/s ended within one record
        } else if (contactWater.swimming) {
            grounded=false;
            auto speed=std::hypot(v.x,v.y);
            if (speed>swimSpeed) {
                v.x*=swimSpeed/speed;
                v.y*=swimSpeed/speed;
            }
            auto error=contactWater.level-floatDepth-p.z;
            auto damping=1+response*dt;
            v.z=std::clamp((v.z+dt*response*response*error)/(damping*damping),-verticalLimit,verticalLimit);
        } else v.z-=gravity*dt;
        // Currents advect the body, never its stored velocity. Waterfall
        // sheets report contact only and do not create a standing surface.
        auto drag=contactWater.wet?std::min(1.,contactWater.level-p.z):0.;
        Vec3 goal{p.x + (v.x+drag*contactWater.flow.x)*dt,
                  p.y + (v.y+drag*contactWater.flow.y)*dt,p.z+v.z*dt};
        Vec3 bounded = terrain_.clampXY(goal);
        if (bounded.x != goal.x) { v.x = 0; blocked = true; }
        if (bounded.y != goal.y) { v.y = 0; blocked = true; }
        Vec3 delta{bounded.x - p.x, bounded.y - p.y, v.z * dt};
        if (target && !contactWater.swimming && !ceiling) {
            // Use the ordinary terrain, capsule and ceiling sweep below.
            // A client height sample expires after this step, even if the
            // server is catching up several steps at once.
            delta.z=std::clamp(*target-p.z,-jumpSpeed*dt,jumpSpeed*dt);
            if (delta.z>0) grounded=false;
            v.z=0;
        }
        // Select by the current altitude, never by the requested end height.
        // A downward sweep from outdoors cannot select a tunnel through its roof.
        double rise = floorAt({bounded.x,bounded.y,p.z},stature) - p.z;
        if (rise > std::max(delta.z, maxGrade * std::hypot(delta.x, delta.y)) + epsilon) {
            delta.x = delta.y = v.x = v.y = 0;
            blocked = true;
        }

        bool vertical = delta.x == 0 && delta.y == 0;
        // A vertical fall, including a navigation support probe, ends
        // at first contact. Projecting unused descent along a sloping
        // bridge deck would move the feet sideways off their marker.
        auto contact = trace(p, delta, vertical && delta.z<0 ?
                             SweepMode::firstContact : SweepMode::slide,stature);
        // The rounded foot can tuck under a riser's edge when the head
        // cannot complete the step. Keep the last supported stride origin
        // on a head-on approach. Leave glancing wall slides uninterrupted.
        if (startedStanding && grounded && !vertical && contact.blocked && !contactWater.swimming &&
            std::ranges::any_of(contact.normals,[&](Vec3 n) {
                return n.z>epsilon && n.z<.707 &&
                       -(n.x*delta.x+n.y*delta.y)>.707*std::hypot(delta.x,delta.y);
            }) && trace(p,{0,0,.30},SweepMode::firstContact,stature).ceiling)
            return {strideStart,{},true,true,true};
        // Pushing on a slightly tapered post otherwise projects lateral
        // velocity upwards on every substep. Keep tangential motion but
        // never let an unwalkable side lift grounded feet off their support.
        // A real supporting face can raise the foot along its intersection
        // with the wall. Flattening that motion pins the body at the joint.
        if (grounded && !vertical && delta.z<=0 && contact.blocked && !contact.grounded && !contact.ceiling &&
            contact.position.z>p.z+epsilon && !contactWater.swimming) {
            auto side=trace(p,{delta.x,delta.y,0},SweepMode::firstContact,stature);
            if (side.blocked && !side.grounded && !side.ceiling) {
                Vec3 tangent{p.x+delta.x-side.position.x,p.y+delta.y-side.position.y,0};
                for (auto& n:side.normals) {
                    double length=std::hypot(n.x,n.y);
                    n={n.x/length,n.y/length,0};
                }
                project(tangent,side.normals);
                if (std::hypot(tangent.x,tangent.y)>epsilon) {
                    auto slide=trace(side.position,tangent,SweepMode::firstContact,stature);
                    side.position=slide.position;
                }
                contact=std::move(side);
            }
        }
        auto q = contact.position;
        // A grounded stride across a sloped mesh must preserve its XY
        // direction. Projecting gravity onto the face otherwise adds
        // sideways travel, and a downhill stride may briefly lose contact.
        // Only retry on an existing walkable incline, with full-body
        // clearance and continuous grade. Never turn a wall into a step.
        if (scene_ && grounded && !vertical && delta.z<0 && !blocked &&
            !contact.blocked && !contact.ceiling &&
            ((!contact.grounded && p.z>floorAt(p,stature)+epsilon) ||
              std::hypot(q.x-bounded.x,q.y-bounded.y)>epsilon)) {
            auto base=trace(p,{0,0,-epsilon},SweepMode::firstContact,stature);
            double lift=std::hypot(delta.x,delta.y)*maxGrade;
            auto incline=[](Vec3 n){return n.z>=.707 && n.z<1-epsilon;};
            if (!base.blocked && lift>epsilon && lift<=.30 &&
                (std::ranges::any_of(base.normals,incline) ||
                 std::ranges::any_of(contact.normals,incline))) {
                auto up=trace(p,{0,0,lift},SweepMode::firstContact,stature);
                if (up.normals.empty()) {
                    auto over=trace(up.position,{delta.x,delta.y,0},SweepMode::firstContact,stature);
                    if (over.normals.empty()) {
                        auto down=trace(over.position,{0,0,-2*lift-epsilon},SweepMode::firstContact,stature);
                        if (down.grounded && !down.blocked && !down.ceiling &&
                            down.position.z>=floorAt({bounded.x,bounded.y,p.z},stature) &&
                            down.position.z>=floorAt(down.position,stature)) {
                            p=down.position;
                            v.z=0;
                            continue;
                        }
                    }
                }
            }
        }
        // A curved contact can deflect a stride up a nose, but it cannot
        // turn horizontal input into a jump on the next substep.
        auto priorZ=v.z;
        project(v, contact.normals);
        if (!contactWater.swimming && v.z>std::max(0.,priorZ))
            v.z=std::max(0.,priorZ);
        blocked |= contact.blocked;
        ceiling |= contact.ceiling;
        if (!terrain_.contains(q.x, q.y))
            return {p, {}, grounded, true, ceiling};
        double floor=terrain_.height(q.x,q.y);
        auto box=water_ && p.z<floor ? water_->volume({q.x,q.y,p.z}) : std::nullopt;
        if (box && box->level<floor) {
            if (q.z>box->level) return {p,{v.x,v.y,0},grounded,blocked,true};
            floor=box->bottom;
        } else if (caves_ || contactWater.volume) {
            auto layer=caves_?caves_->at({q.x,q.y,p.z},floor):nullptr;
            if (layer) {
                if (q.z>layer->upper() || q.z>=floor-.5)
                    return {p,{v.x,v.y,0},grounded,blocked,true};
                floor=layer->lower();
            } else if (floor>p.z+std::max(0.,delta.z)+epsilon && underground(p)) {
                // A slide can cross a different cell than the desired stride.
                // Never correct a tunnel position up to the mountain above.
                return {p,{},grounded,true,ceiling};
            }
        }
        if (floor==terrain_.height(q.x,q.y)) floor=ground(q.x,q.y,stature);
        double stride = std::hypot(q.x - p.x, q.y - p.y);
        bool follow = grounded && v.z <= 0 && std::abs(p.z - floor) <= maxGrade * stride + epsilon;
        bool support = contact.grounded;
        if (q.z <= floor || (follow && !support)) {
            // Sweep the floor correction as well. Never push through a low
            // ceiling, and stop a downhill snap on top of a platform.
            auto correction = trace(q, {0, 0, floor - q.z},SweepMode::firstContact,stature);
            auto adjusted = correction.position;
            if (std::hypot(adjusted.x - q.x, adjusted.y - q.y) > epsilon || adjusted.z < floor - epsilon)
                return {p, {}, grounded, true, ceiling || correction.ceiling};
            q.z = std::max(adjusted.z, floor);
            v.z = 0;
            support = true;
        }
        if ((support || (grounded && contact.blocked)) && q.z > floor + epsilon)
            support = trace(q, {0, 0, -epsilon},SweepMode::slide,stature).grounded;
        // Crossing the edge of a raised tread loses contact for a frame.
        // Resolve a small drop here, before the session's cliff guard
        // mistakes an ordinary stair for the void beneath the structure.
        // Continue from the already swept position and only move downward.
        if (descent==Descent::followTreads && !support && grounded && !vertical && !blocked && !ceiling &&
            p.z>floorAt(p,stature)+epsilon && q.z<=p.z+epsilon && p.z-q.z<.30 &&
            stride<=stature.radius && !contactWater.swimming) {
            if (auto tread=supportBelow(q,.30-(p.z-q.z)+epsilon,stature)) {
                q=*tread;
                v.z=0;
                support=true;
            }
        }
        // Two triangles on a level deck can return slightly different
        // roots for the same resting capsule. Carry the supported height
        // across their seam within the solver's contact tolerance.
        if (grounded && support && p.z>=floor && std::abs(p.z-q.z)<1e-9 &&
            std::ranges::any_of(contact.normals,[](Vec3 n){return n.x==0 && n.y==0 && n.z==1;}))
            q.z=p.z;
        // A vertical landing on walkable sloped geometry must not turn
        // gravity into persistent sideways input on subsequent ticks.
        if (vertical && support) v = {};
        p = q;
        grounded = support;
    }
    return state;
}
} // namespace everward
