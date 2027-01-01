#include "game/Navigation.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <queue>
#include <set>
#include <stdexcept>
#include <tuple>

namespace everward {
namespace {
constexpr double epsilon = 1e-7;
constexpr double supportRange = 1.8;
constexpr int maxNodes = 64, maxEdges = 192;
constexpr double hz = World::ticksPerSecond;

bool finite(Vec3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
double distance(Vec3 p, Vec3 q) { return std::hypot(q.x-p.x,q.y-p.y,q.z-p.z); }
double horizontal(Vec3 p, Vec3 q) { return std::hypot(q.x-p.x,q.y-p.y); }

Vec3 towards(Vec3 a, Vec3 b, double travel) {
    double length = distance(a,b);
    if (travel >= length) return b;
    auto f = travel / length;
    return {a.x+(b.x-a.x)*f,a.y+(b.y-a.y)*f,a.z+(b.z-a.z)*f};
}

// Use the movement controller for both path probes and real strides. A
// segment must follow support throughout. Wall slides would invalidate the
// next edge, so reject them and try the same cell from a different parent.
std::optional<Vec3> walk(PhysicalMap const& map, Vec3 start, Vec3 end, bool planning = false,
                         bool* stepped = nullptr) try {
    if (!map.terrain().contains(end.x,end.y)) return {};
    double length = horizontal(start,end);
    if (length <= epsilon) return start;
    // A .25 m chord can cross the lip of a stair and a second contact
    // seam in one probe. Use the same .1 m sweep as climbing on meshes.
    double samples = std::ceil(length * (map.scene()?10:4) / std::min(1.,map.terrain().spacing()));
    if (samples > 1024) return {};
    auto current = start;
    for (int i = 1; i <= samples; ++i) {
        double x = std::lerp(start.x,end.x,i/samples);
        double y = std::lerp(start.y,end.y,i/samples);
        Vec3 velocity{(x-current.x)*hz,(y-current.y)*hz,0};
        // Use the player's downward sweep when a short stride leaves a
        // raised tread. Requiring a reverse step on a rounded nose can
        // reject real support that the capsule has already reached.
        auto body = map.advance({current,velocity,true},PhysicalMap::Descent::freeFall);
        bool descended=false;
        if (!body.grounded && !body.ceiling && !body.blocked && body.feet.z<current.z) {
            body=map.advance({current,velocity,true});
            descended=body.grounded;
        }
        if (body.ceiling) return {};
        double stride=length/samples;
        // A raised tread is not a ramp. Discover its height with a vertical
        // probe and verify the full body sweep with the player controller.
        // On descent require the reverse step too, never a blind drop.
        // Keep short, grounded slide corrections at ramp joins. Planning
        // must converge to the exact endpoint before the next edge.
        double error=std::hypot(body.feet.x-x,body.feet.y-y);
        if (!body.grounded || error>stride*.3 || (planning && i==samples && error>epsilon)) {
            constexpr double rise=.30;
            auto landing=map.advance({{x,y,current.z+rise},{0,0,-2*rise*hz},false});
            auto q=landing.feet;
            double dz=q.z-current.z;
            if (!landing.grounded || landing.blocked || landing.ceiling || map.water(q).swimming ||
                std::hypot(q.x-x,q.y-y)>epsilon || std::abs(dz)>rise+epsilon) return {};
            if (dz>epsilon) {
                auto up=map.stepUp(current,q,horizontal(current,q));
                if (!up || distance(*up,q)>epsilon) return {};
            } else if (dz < -epsilon) {
                auto reverse=map.stepUp(q,current,horizontal(current,q));
                if (!reverse || distance(*reverse,current)>epsilon) return {};
            } else return {};
            if (stepped) *stepped=true;
            current=q;
            continue;
        }
        if (map.water(body.feet).swimming) return {};
        if (descended && current.z>body.feet.z+epsilon && current.z-body.feet.z<=.30+epsilon &&
            !body.blocked) {
            if (stepped) *stepped=true;
            current=body.feet;
            continue;
        }
        if (std::abs(body.feet.z-current.z) > stride+epsilon) return {};
        // A quarter-cell chord can hide a steep lip in its average grade.
        // Probe terrain more finely so shorter ticks can follow it. Raised
        // walkways use their swept support rather than the terrain below.
        if (planning && current.z <= map.terrain().height(current.x,current.y)+epsilon &&
            body.feet.z <= map.terrain().height(x,y)+epsilon &&
            !map.underground(current) && !map.underground(body.feet)) {
            double previous = current.z;
            for (int j = 1; j <= 8; ++j) {
                auto z = map.terrain().height(std::lerp(current.x,x,j/8.),std::lerp(current.y,y,j/8.));
                if (std::abs(z-previous) > length/samples/8+epsilon) return {};
                previous = z;
            }
        }
        current = body.feet;
    }
    return current;
} catch (std::invalid_argument const&) {
    // A probe inside a solid rules out this edge, not the entire A* search.
    return {};
}

bool supported(PhysicalMap const& map, Vec3 p) {
    if (!map.terrain().contains(p.x,p.y)) return false;
    auto placed = map.place(p);
    return placed.grounded && distance(placed.feet,p) <= epsilon && !map.water(placed.feet).swimming;
}

struct Node {
    Vec3 point;
    int x, y;
    std::size_t parent;
    double cost;
};

struct Edge {
    double priority;
    int serial;
    Node node;
    bool operator<(Edge const& other) const {
        return std::tie(priority,serial) > std::tie(other.priority,other.serial);
    }
};
} // namespace

std::optional<Vec3> Navigation::stand(Vec3 marker) const {
    if (!finite(marker)) return {};
    if (!map_) return marker;
    if (!map_->terrain().contains(marker.x,marker.y)) return {};
    // Prefer the supplied layer. A marker inside a solid may have its
    // actual supporting surface immediately above it, within body height.
    for (double lift : {0.,0.3,0.9,supportRange}) {
        try {
            auto p = map_->place({marker.x,marker.y,marker.z+lift});
            if (!p.grounded) {
                p.velocity.z = -(supportRange+lift)*hz;
                p = map_->advance(p);
            }
            if (p.grounded && !p.ceiling && !p.blocked && horizontal(marker,p.feet) <= epsilon &&
                std::abs(p.feet.z-marker.z) <= supportRange+epsilon && supported(*map_,p.feet))
                return p.feet;
        } catch (std::invalid_argument const&) {
            // Intersecting a solid at this elevation is not a spawn site.
        }
    }
    return {};
}

std::optional<Vec3> Navigation::retarget(Vec3 endpoint,Vec3 marker,Vec3 target) const try {
    if (!finite(endpoint) || !finite(marker) || !finite(target)) return {};
    if (!map_) return marker;
    // An endpoint is already on a checked path. A vertical marker search
    // here could jump from the floor onto a rock or a different deck.
    if (distance(endpoint,marker)>range || !map_->terrain().contains(target.x,target.y) ||
        !supported(*map_,endpoint)) return {};
    auto next=walk(*map_,endpoint,marker,true);
    if (!next || !supported(*map_,*next) || !map_->clear(*next,target)) return {};
    return next;
} catch (std::invalid_argument const&) {
    return {};
}

std::optional<Vec3> Navigation::leg(Vec3 start,Vec3 goal,double length) const {
    if (!finite(start) || !finite(goal) || !std::isfinite(distance(start,goal)) ||
        !(length>0 && length<=range)) return {};
    auto marker=towards(start,goal,length);
    if (!map_) return marker;
    if (!map_->terrain().contains(marker.x,marker.y)) return {};
    if (auto supportedPoint=stand(marker)) return supportedPoint;
    // For a hill the chord may fall below or above the ground. Only use
    // the surface as a fallback when both endpoints are surface markers.
    if (map_->underground(start) || map_->underground(goal)) return {};
    marker.z=map_->terrain().height(marker.x,marker.y);
    return stand(marker);
}

struct Navigation::Search {
    PhysicalMap const* map{};
    Vec3 origin{},destination{};
    double gap{};
    std::uint64_t revision{};
    std::priority_queue<Edge> queue;
    std::vector<Node> nodes;
    std::set<std::pair<int,int>> visited;
    int serial{},budget=maxEdges;
};

std::vector<Vec3> Navigation::route(Vec3 start, Vec3 goal, double stopDistance) const {
    Cursor cursor;
    return resume(cursor,start,goal,stopDistance,maxEdges);
}

std::vector<Vec3> Navigation::resume(Cursor& cursor,Vec3 start, Vec3 goal, double stopDistance,
                                     unsigned edges) const {
    using Clock=std::chrono::steady_clock;
    auto deadline=Clock::now()+std::chrono::milliseconds(3);
    auto search=std::move(cursor);
    if (!edges) return {};
    if (!finite(start) || !finite(goal) || !(stopDistance >= 0) || !std::isfinite(stopDistance))
        return {};
    double length = distance(start,goal);
    if (!std::isfinite(length)) return {};
    if (!map_) {
        if (length <= stopDistance) return {};
        return {towards(start,goal,length-stopDistance)};
    }
    if (length > range || !map_->terrain().contains(goal.x,goal.y)) return {};
    try {
        auto revision=map_->scene() ? map_->scene()->revision() : 0;
        if (search && (search->map!=map_ || search->revision!=revision || search->origin!=start ||
                       search->destination!=goal || search->gap!=stopDistance)) search.reset();
        if (!search && !supported(*map_,start)) return {};
        auto reached = [&](Vec3 p) {
            return distance(p,goal) <= stopDistance+epsilon && map_->clear(p,goal);
        };
        if (!search && reached(start)) return {};

        // Bound the direct probe and each search edge independently.
        // An endpoint near the target must still have line of sight.
        auto finish = [&](Vec3 p) -> std::optional<Vec3> {
            // Project the requested gap onto the actual surface. The last
            // part of a hill may have a different grade than the whole leg.
            for (int i = 0; i < 4; ++i) {
                double d = distance(p,goal);
                if (d <= stopDistance) return {};
                double travel = std::max(d-stopDistance+epsilon,std::min(.01,d));
                auto q = walk(*map_,p,towards(p,goal,travel),true);
                if (!q || distance(*q,goal) >= d) return {};
                if (reached(*q)) return q;
                p = *q;
            }
            return {};
        };
        if (!search) {
            if (auto direct = finish(start)) return {*direct};
            search=std::make_shared<Search>();
            search->map=map_;
            search->origin=start;
            search->destination=goal;
            search->gap=stopDistance;
            search->revision=revision;
            search->nodes.reserve(maxNodes);
            search->nodes.push_back({start,0,0,0,0});
            search->visited.emplace(0,0);
        }

        // Weighted A* with lazy edge validation. Resolve equal costs in
        // insertion order so an unchanged scene yields an identical route.
        constexpr std::pair<int,int> offsets[]{
            {1,0},{0,1},{-1,0},{0,-1},{1,1},{-1,1},{-1,-1},{1,-1}};
        auto& queue=search->queue;
        auto& nodes=search->nodes;
        auto& visited=search->visited;
        auto& serial=search->serial;
        auto expand = [&](std::size_t index) {
            auto& p = nodes[index];
            for (auto [dx,dy] : offsets) {
                int x = p.x+dx, y = p.y+dy;
                if (visited.contains({x,y}) || std::hypot(x,y) > range) continue;
                Vec3 q{start.x+x,start.y+y,p.point.z};
                if (!map_->terrain().contains(q.x,q.y)) continue;
                double cost = p.cost+std::hypot(dx,dy);
                double estimate = std::max(0.,horizontal(q,goal)-stopDistance);
                queue.push({cost+1.2*estimate,serial++,{q,x,y,index,cost}});
            }
        };
        if (!serial) expand(0);
        auto& budget=search->budget;
        unsigned used=0;
        while (!queue.empty() && nodes.size() < maxNodes && budget > 0) {
            if (used>=edges || (edges<maxEdges && used && Clock::now()>=deadline)) {
                cursor=std::move(search);
                return {};
            }
            auto n = queue.top().node;
            queue.pop();
            if (visited.contains({n.x,n.y})) continue;
            --budget;
            ++used;
            auto q = walk(*map_,nodes[n.parent].point,n.point,true);
            if (!q) continue;
            n.point = *q;
            visited.emplace(n.x,n.y);
            nodes.push_back(n);
            std::optional<Vec3> last;
            if (reached(*q)) last = q;
            else if (horizontal(*q,goal) <= 1.5) last = finish(*q);
            if (last) {
                std::vector<Vec3> waypoints;
                if (distance(*last,*q) > epsilon) waypoints.push_back(*last);
                for (auto i = nodes.size()-1; i != 0; i = nodes[i].parent)
                    waypoints.push_back(nodes[i].point);
                std::reverse(waypoints.begin(),waypoints.end());
                // A grid search often alternates cardinal and diagonal
                // steps. Remove these artificial turns only where a swept
                // walk reaches the same layer. Keep work linear in the path.
                std::size_t kept=0;
                for (std::size_t i=0;i<waypoints.size();++i) {
                    auto endpoint=waypoints[i];
                    if (kept) {
                        auto from=kept==1 ? start : waypoints[kept-2];
                        if (horizontal(from,endpoint)<=4. && (edges>=maxEdges || Clock::now()<deadline)) {
                            auto shortcut=walk(*map_,from,endpoint,true);
                            if (shortcut && distance(*shortcut,endpoint)<=epsilon) --kept;
                        }
                    }
                    waypoints[kept++]=endpoint;
                }
                waypoints.resize(kept);
                return waypoints;
            }
            expand(nodes.size()-1);
        }
    } catch (std::invalid_argument const&) {
        // Invalid placement or collision probe. Propagate actual I/O errors.
    }
    return {};
}

Vec3 Navigation::step(Vec3 start, Vec3 waypoint, double metres) const {
    double cost{};
    return stride(start,waypoint,metres,cost);
}

Vec3 Navigation::stride(Vec3 start, Vec3 waypoint, double metres,double& cost) const {
    cost=0;
    if (!finite(start) || !finite(waypoint) || !(metres > 0) || !std::isfinite(metres)) return start;
    if (!std::isfinite(distance(start,waypoint))) return start;
    auto next = towards(start,waypoint,metres);
    if (!map_) {
        cost=distance(start,next);
        return next;
    }
    try {
        if (horizontal(start,next) > range || !supported(*map_,start)) return start;
        bool stepped=false;
        auto q = walk(*map_,start,next,false,&stepped);
        // The 3D chord shortens horizontal travel approaching a stair.
        // At a rounded lip that can leave the foot between two treads.
        // Retry one player-sized mesh sample within the available budget.
        if (!q && horizontal(start,next)+epsilon<metres && metres<=.30) {
            auto p=towards(start,{waypoint.x,waypoint.y,start.z},std::min(.1,metres));
            stepped=false;
            q=walk(*map_,start,p,false,&stepped);
        }
        if (!q) return start;
        // A discrete riser is vertical correction, not horizontal travel.
        // A 0.2 m step must remain traversable at a 0.05 m walking stride.
        if (stepped && horizontal(start,*q)<=metres+epsilon) {
            if (!supported(*map_,*q)) return start;
            cost=horizontal(start,*q);
            return *q;
        }
        // A changing grade can make the true stride longer than the chord.
        // Shorten it and recheck support, without interpolating through rock.
        if (distance(start,*q) > metres+epsilon) {
            q = walk(*map_,start,towards(start,*q,metres));
            if (!q || distance(start,*q) > metres+epsilon)
                q = walk(*map_,start,towards(start,next,metres/std::sqrt(2.)));
        }
        if (q && distance(start,*q) <= metres+epsilon && supported(*map_,*q)) {
            cost=distance(start,*q);
            return *q;
        }
    } catch (std::invalid_argument const&) {
        // Keep the last valid position on a blocked stride.
    }
    return start;
}
Vec3 Navigation::follow(Vec3 p,std::deque<Vec3>& steps,double metres,double* travelled) const {
    if (travelled) *travelled=0;
    if (!finite(p) || !std::isfinite(metres) || metres<=0) return p;
    while (!steps.empty() && metres>epsilon) {
        auto target=steps.front();
        if (distance(p,target)<=epsilon) {
            steps.pop_front();
            continue;
        }
        double cost{};
        auto next=stride(p,target,metres,cost);
        if (next==p) break;
        if (travelled) *travelled+=std::min(cost,metres);
        metres-=cost;
        p=next;
        if (distance(p,target)>epsilon) break;
        steps.pop_front();
    }
    return p;
}
} // namespace everward
