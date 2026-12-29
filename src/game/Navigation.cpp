#include "game/Navigation.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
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
std::optional<Vec3> walk(PhysicalMap const& map, Vec3 start, Vec3 end, bool planning = false) {
    if (!map.terrain().contains(end.x,end.y)) return {};
    double length = horizontal(start,end);
    if (length <= epsilon) return start;
    double samples = std::ceil(length * 4 / std::min(1.,map.terrain().spacing()));
    if (samples > 1024) return {};
    auto current = start;
    for (int i = 1; i <= samples; ++i) {
        double x = std::lerp(start.x,end.x,i/samples);
        double y = std::lerp(start.y,end.y,i/samples);
        Vec3 velocity{(x-current.x)*hz,(y-current.y)*hz,0};
        auto body = map.advance({current,velocity,true});
        if (!body.grounded || body.blocked || body.ceiling ||
            std::hypot(body.feet.x-x,body.feet.y-y) > epsilon ||
            std::abs(body.feet.z-current.z) > length/samples+epsilon) return {};
        // A quarter-cell chord can hide a steep lip in its average grade.
        // Probe terrain more finely so shorter ticks can follow it. Raised
        // walkways use their swept support rather than the terrain below.
        if (planning && current.z <= map.terrain().height(current.x,current.y)+epsilon &&
            body.feet.z <= map.terrain().height(x,y)+epsilon) {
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
}

bool supported(PhysicalMap const& map, Vec3 p) {
    if (!map.terrain().contains(p.x,p.y)) return false;
    auto placed = map.place(p);
    return placed.grounded && distance(placed.feet,p) <= epsilon;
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
            if (p.grounded && horizontal(marker,p.feet) <= epsilon &&
                std::abs(p.feet.z-marker.z) <= supportRange+epsilon)
                return p.feet;
        } catch (std::invalid_argument const&) {
            // Intersecting a solid at this elevation is not a spawn site.
        }
    }
    return {};
}

std::vector<Vec3> Navigation::route(Vec3 start, Vec3 goal, double stopDistance) const {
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
        if (!supported(*map_,start)) return {};
        auto reached = [&](Vec3 p) {
            return distance(p,goal) <= stopDistance+epsilon && map_->clear(p,goal);
        };
        if (reached(start)) return {};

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
        if (auto direct = finish(start)) return {*direct};

        // Weighted A* with lazy edge validation. Resolve equal costs in
        // insertion order so an unchanged scene yields an identical route.
        constexpr std::pair<int,int> offsets[]{
            {1,0},{0,1},{-1,0},{0,-1},{1,1},{-1,1},{-1,-1},{1,-1}};
        std::priority_queue<Edge> queue;
        std::vector<Node> nodes{{start,0,0,0,0}};
        nodes.reserve(maxNodes);
        std::set<std::pair<int,int>> visited{{0,0}};
        int serial = 0;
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
        expand(0);
        int budget = maxEdges;
        while (!queue.empty() && nodes.size() < maxNodes && budget > 0) {
            auto n = queue.top().node;
            queue.pop();
            if (visited.contains({n.x,n.y})) continue;
            --budget;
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
    if (!finite(start) || !finite(waypoint) || !(metres > 0) || !std::isfinite(metres)) return start;
    if (!std::isfinite(distance(start,waypoint))) return start;
    auto next = towards(start,waypoint,metres);
    if (!map_) return next;
    try {
        if (horizontal(start,next) > range || !supported(*map_,start)) return start;
        auto q = walk(*map_,start,next);
        if (!q) return start;
        // A changing grade can make the true stride longer than the chord.
        // Shorten it and recheck support, without interpolating through rock.
        if (distance(start,*q) > metres+epsilon) {
            q = walk(*map_,start,towards(start,*q,metres));
            if (!q || distance(start,*q) > metres+epsilon)
                q = walk(*map_,start,towards(start,next,metres/std::sqrt(2.)));
        }
        if (q && distance(start,*q) <= metres+epsilon) return *q;
    } catch (std::invalid_argument const&) {
        // Keep the last valid position on a blocked stride.
    }
    return start;
}
} // namespace everward
