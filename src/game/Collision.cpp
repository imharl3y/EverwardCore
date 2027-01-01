#include "game/Collision.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace everward {
namespace {

constexpr std::array<Vec3, 3> basis{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
constexpr double infinity = std::numeric_limits<double>::infinity();
constexpr std::size_t maxSlidePlanes=16;

Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 scale(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

double magnitude(Vec3 p) {
    return std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
}

void validate(Vec3 p) {
    // Keep even the cross products and their squared lengths representable.
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || magnitude(p) > 1e70)
        throw std::invalid_argument("Invalid collision coordinate");
}

struct Body {
    Vec3 center, half, delta;
    double speed, tolerance;
    Vec3 low, high;
};

// Clip the time interval over which the moving body overlaps every separating
// axis. Express each obstacle relative to the body center to retain precision.
struct Window {
    Body const& body;
    double enter = -infinity, leave = infinity;
    std::array<Vec3, 3> normals{};
    unsigned count = 0;

    bool clip(Vec3 axis, double low, double high, bool box = false) {
        auto const& half = body.half;
        double extent = std::abs(axis.x) * half.x + std::abs(axis.y) * half.y + std::abs(axis.z) * half.z;
        low -= extent;
        high += extent;
        double rate = dot(axis, body.delta);
        if (std::abs(rate) <= std::max(1e-13, body.speed * 1e-14))
            return low < -body.tolerance && high > body.tolerance; // Parallel grazing is free.
        if (rate < 0) {
            rate = -rate;
            axis = scale(axis, -1);
            std::swap(low, high);
            low = -low;
            high = -high;
        }
        if (high <= body.tolerance)
            return false; // Leaving contact.
        double first = std::abs(low) <= body.tolerance ? 0 : low / rate;
        if (first > 1 && low - rate <= body.tolerance)
            first = 1;
        // Prefer the triangle normal at a face/edge tie. A solid box can
        // block two or three independent axes at the same corner.
        bool tied = count && std::abs(first - enter) * body.speed <= body.tolerance;
        if (first > enter && !tied)
            count = 0;
        if (!count || (box && tied))
            normals[count++] = scale(axis, -1);
        enter = std::max(enter, first);
        leave = std::min(leave, high / rate);
        return enter <= 1 && enter < leave;
    }
};

bool intersects(Window& w, Box const& box) {
    Vec3 a = sub(box.min, w.body.center), b = sub(box.max, w.body.center);
    return w.clip(basis[0], a.x, b.x, true) && w.clip(basis[1], a.y, b.y, true)
           && w.clip(basis[2], a.z, b.z, true);
}

bool intersects(Window& w, Triangle const& face) {
    // Scene queries include room for secondary slides. Cull that excess on
    // every pass before building the triangle's separating axes.
    auto lo = w.body.low, hi = w.body.high;
    auto outside = [](double x, double y, double z, double lower, double upper) {
        return (x < lower && y < lower && z < lower) || (x > upper && y > upper && z > upper);
    };
    if (outside(face.a.x, face.b.x, face.c.x, lo.x, hi.x) ||
        outside(face.a.y, face.b.y, face.c.y, lo.y, hi.y) ||
        outside(face.a.z, face.b.z, face.c.z, lo.z, hi.z))
        return false;
    Vec3 a = sub(face.a, w.body.center), b = sub(face.b, w.body.center), c = sub(face.c, w.body.center);
    Vec3 ab = sub(face.b, face.a), ac = sub(face.c, face.a), bc = sub(face.c, face.b);
    Vec3 normal = cross(ab, ac);
    if (magnitude(normal) == 0)
        return false;
    auto test = [&](Vec3 axis) {
        auto length = std::hypot(axis.x, axis.y, axis.z);
        if (!length)
            return true;
        Vec3 n{axis.x / length, axis.y / length, axis.z / length};
        auto [lo, hi] = std::minmax({dot(n, a), dot(n, b), dot(n, c)});
        return w.clip(n, lo, hi);
    };
    // One triangle normal, three body normals and nine edge cross products.
    if (!test(normal))
        return false;
    for (auto axis : basis)
        if (!test(axis) || !test(cross(ab, axis)) || !test(cross(ac, axis)) || !test(cross(bc, axis)))
            return false;
    return true;
}

// Continuous collision of an upright segment thickened by the body radius.
// The closest features are a cap against the triangle, or its axis against
// an edge or vertex. Express all distances in the starting body's frame.
// Each distance is linear in time until the closest feature changes. Test
// the roots on each feature and discard any outside its finite extent.
template<class Hit>
void capsule(Body const& b, Triangle const& tri, Hit hit) {
    auto lo=b.low,hi=b.high;
    auto outside=[](double x,double y,double z,double l,double h) {
        return (x<l && y<l && z<l) || (x>h && y>h && z>h);
    };
    if (outside(tri.a.x,tri.b.x,tri.c.x,lo.x,hi.x) ||
        outside(tri.a.y,tri.b.y,tri.c.y,lo.y,hi.y) ||
        outside(tri.a.z,tri.b.z,tri.c.z,lo.z,hi.z)) return;
    Vec3 a=sub(tri.a,b.center),c=sub(tri.b,b.center),d=sub(tri.c,b.center);
    Vec3 normal=cross(sub(c,a),sub(d,a));
    double length=std::sqrt(dot(normal,normal));
    if (length<1.e-15) return;
    normal=scale(normal,1./length);
    double r=b.half.x,h=b.half.z-r,tol=b.tolerance;
    Vec3 v=b.delta;
    auto inside=[&](Vec3 p) {
        return dot(cross(sub(c,a),sub(p,a)),normal)>=-tol &&
               dot(cross(sub(d,c),sub(p,c)),normal)>=-tol &&
               dot(cross(sub(a,d),sub(p,d)),normal)>=-tol;
    };
    auto penetration=[] { throw SolidOverlap{}; };
    double plane=dot(normal,a);
    if (std::abs(plane)<=h*std::abs(normal.z) && normal.z!=0 &&
        inside({0,0,plane/normal.z})) penetration();
    // Treat an initial tangency as zero time, but never block an outgoing
    // or parallel displacement. The closest point is u + t*w relative to
    // a fixed vertex, an edge line, or a face plane.
    auto contact=[&](Vec3 u,Vec3 w,auto valid) {
        double distance2=dot(u,u);
        // Nearly coplanar tessellated treads can differ by a few tens
        // of nanometres at their shared edge.
        double skin=std::min(r*.001,std::max(tol,1.e-7));
        if (distance2<(r-skin)*(r-skin) && valid(0.)) penetration();
        double into=-dot(u,w);
        if (into<=r*std::max(1.e-13,b.speed*1.e-12)) return;
        double travel=0.;
        if (distance2>(r+tol)*(r+tol)) {
            double speed2=dot(w,w);
            // Closest distance to the line avoids cancellation on long casts.
            auto perpendicular=cross(u,w);
            double disc=r*r*speed2-dot(perpendicular,perpendicular);
            if (disc<=0) return;
            travel=(distance2-r*r)/(into+std::sqrt(disc));
            if (travel>1 && (travel-1)*b.speed>tol) return;
            travel=std::min(1.,travel);
        }
        if (!valid(travel)) return;
        auto n=add(u,scale(w,travel));
        double n2=dot(n,n);
        if (n2>0) hit(travel,scale(n,1./std::sqrt(n2)));
    };
    auto edge=[&](Vec3 p,Vec3 q) {
        Vec3 e=sub(q,p),xy{e.x,e.y,0},speed{v.x,v.y,0};
        // End spheres against a vertex and the open edge.
        double ee=dot(e,e);
        if (!ee) return;
        for (double z:{-h,h}) {
            Vec3 diff=sub({0,0,z},p);
            contact(diff,v,[](double){return true;});
            double s=dot(diff,e)/ee,rate=dot(v,e)/ee;
            contact(sub(diff,scale(e,s)),sub(v,scale(e,rate)),[&](double t) {
                double f=s+t*rate;
                return f>=0 && f<=1;
            });
        }
        // The cylindrical side against the same pair of features.
        Vec3 to{-p.x,-p.y,0};
        contact(to,speed,[&](double t){return std::abs(p.z-v.z*t)<=h;});
        double run=dot(xy,xy);
        if (run>0) {
            double s=dot(to,xy)/run,rate=dot(speed,xy)/run;
            contact(sub(to,scale(xy,s)),sub(speed,scale(xy,rate)),[&](double t) {
                double f=s+t*rate;
                return f>=0 && f<=1 && std::abs(p.z+f*e.z-v.z*t)<=h;
            });
        }
    };
    for (double z:{-h,h}) {
        double offset=normal.z*z-plane,rate=dot(v,normal);
        contact(scale(normal,offset),scale(normal,rate),[&](double t){
            return inside(sub(add({0,0,z},scale(v,t)),scale(normal,offset+rate*t)));
        });
    }
    edge(a,c);
    edge(c,d);
    edge(d,a);
}

void registerContact(SweepResult& out, Vec3 n, double footing) {
    if (std::ranges::any_of(out.normals, [&](Vec3 other) { return dot(n, other) > 1 - 1e-12; }))
        return;
    out.normals.push_back(n);
    if (n.z >= footing)
        out.grounded = true;
    else if (n.z <= -0.707)
        out.ceiling = true;
    else
        out.blocked = true;
}

// At a joint between angled walls, a second projection can push the body
// back into the first wall or kick it sideways along a rock or trunk.

// For vertical faces the closest feasible horizontal velocity is either
// the original vector, its projection on one wall, or zero. Keep gravity.
Vec3 slideAlong(Vec3 motion, std::span<Vec3 const> planes, double tolerance, bool rounded,
                double footing) {
    auto project=[rounded,footing](Vec3 v,Vec3 n) {
        double inward=std::min(0.,dot(v,n));
        // Pressure against a steep wall cannot lift the capsule. Keep
        // the vertical component and resolve penetration horizontally.
        if (rounded && n.z>0 && n.z<footing && v.z<=0) {
            n.z=0;
            inward/=dot(n,n);
        }
        return sub(v,scale(n,inward));
    };
    if (planes.size()==1) return project(motion,planes.front());
    // A wall and a walkable surface can pinch a rounded foot. Projecting
    // onto one face can point back into the other, repeating at zero time
    // until the sweep budget runs out. Retain a legal slide along their
    // crease. Re-sweep it normally so a third obstacle still stops travel.
    auto wall=[footing](Vec3 n){return std::abs(n.z)<footing;};
    if (rounded && planes.size()<=maxSlidePlanes && std::ranges::any_of(planes,wall) &&
        std::ranges::none_of(planes,[](Vec3 n){return n.z<=-.707;})) {
        Vec3 best{};
        double error=dot(motion,motion);
        auto consider=[&](Vec3 v) {
            Vec3 d=sub(v,motion);
            double loss=dot(d,d);
            if (loss>=error || std::ranges::any_of(planes,[&](Vec3 p){return dot(v,p)<-1e-13;})) return;
            best=v;
            error=loss;
        };
        for (auto n:planes) consider(project(motion,n));
        for (std::size_t i=0;i<planes.size();++i)
            for (std::size_t j=i+1;j<planes.size();++j) {
                auto a=planes[i],b=planes[j];
                if (!wall(a) && !wall(b)) continue;
                auto tangent=cross(a,b);
                double length2=dot(tangent,tangent);
                if (length2<=1.e-12) continue;
                auto along=scale(tangent,dot(motion,tangent)/length2);
                // Two almost vertical sides can also pinch a falling capsule.
                // Permit descent along their seam, without converting pressure
                // into a climb or accelerating the fall.
                if (wall(a) && wall(b) && along.z!=0) {
                    if (along.z*motion.z<=0) continue;
                    if (std::abs(along.z)>std::abs(motion.z))
                        along=scale(along,motion.z/along.z);
                }
                consider(along);
            }
        return best;
    }
    // Keep the existing grade response and bound work on complex meshes.
    if (planes.size()>maxSlidePlanes || std::ranges::any_of(planes,[](Vec3 n){return std::abs(n.z)>1e-12;})) {
        for (auto n:planes) motion=project(motion,n);
        return motion;
    }
    Vec3 best{0,0,motion.z};
    double error=motion.x*motion.x+motion.y*motion.y;
    for (auto n:planes) {
        auto candidate=project(motion,n);
        auto change=sub(candidate,motion);
        auto loss=dot(change,change);
        if (loss>=error) continue;
        if (std::ranges::any_of(planes,[&](Vec3 p){return dot(candidate,p)<-tolerance;})) continue;
        best=candidate;
        error=loss;
    }
    return best;
}

} // namespace

SweepResult sweep(Vec3 feet, Vec3 delta, std::span<Triangle const> faces,
                  std::span<Box const> boxes, double radius, double height, SweepMode mode,
                  BodyShape shape, double footing) {
    validate(feet);
    validate(delta);
    validate({radius, radius, height});
    double scaleMax = std::max({magnitude(feet), magnitude(delta), radius, height});
    double tolerance = std::max(1e-9, 8 * std::numeric_limits<double>::epsilon() * scaleMax);
    if (radius <= tolerance || height <= 2 * tolerance || (shape==BodyShape::capsule && height<2*radius))
        throw std::invalid_argument("Body size must be positive and resolvable at this scale");
    for (auto const& box : boxes) {
        validate(box.min);
        validate(box.max);
        if (box.min.x >= box.max.x || box.min.y >= box.max.y || box.min.z >= box.max.z)
            throw std::invalid_argument("Expected positive box extents");
    }
    for (auto const& face : faces) {
        validate(face.a);
        validate(face.b);
        validate(face.c);
    }

    SweepResult out{feet, false, false, false, {}};
    std::vector<Vec3> hits;
    std::array<Vec3,maxSlidePlanes> local;
    std::size_t count{};
    // Re-sweep the projected displacement after each impact. Deep wedges can
    // alternate between planes, so stop at the last checked point after eight.
    for (int pass = 0; pass < 8; ++pass) {
        Vec3 p = out.position, q = add(p, delta);
        Body body{add(out.position, {0, 0, height / 2}), {radius, radius, height / 2},
                  delta, std::hypot(delta.x, delta.y, delta.z), tolerance,
                  {std::min(p.x, q.x) - radius - tolerance, std::min(p.y, q.y) - radius - tolerance,
                   std::min(p.z, q.z) - tolerance},
                  {std::max(p.x, q.x) + radius + tolerance, std::max(p.y, q.y) + radius + tolerance,
                   std::max(p.z, q.z) + height + tolerance}};
        hits.clear();
        double first = infinity;
        auto consider = [&](auto const& obstacle) {
            Window w{body};
            if (!intersects(w, obstacle))
                return;
            if (w.enter < 0)
                throw SolidOverlap{};
            if ((w.leave - w.enter) * body.speed <= tolerance)
                return;
            if ((first - w.enter) * body.speed > tolerance)
                hits.clear();
            first = std::min(first, w.enter);
            if ((w.enter - first) * body.speed <= tolerance)
                for (unsigned i = 0; i < w.count; ++i)
                    hits.push_back(w.normals[i]);
        };
        for (auto const& box : boxes)
            consider(box);
        for (auto const& face : faces) {
            if (shape==BodyShape::box) consider(face);
            else capsule(body,face,[&](double t,Vec3 n) {
                if ((first-t)*body.speed>tolerance) hits.clear();
                first=std::min(first,t);
                if ((t-first)*body.speed<=tolerance) hits.push_back(n);
            });
        }
        if (hits.empty()) {
            out.position = add(out.position, delta);
            break;
        }
        out.position = add(out.position, scale(delta, first));
        delta = scale(delta, 1 - first);
        // Keep contacts at this exact point when a slide discovers a
        // second face. Any actual travel releases the previous constraints.
        if (count && first*body.speed<=tolerance)
            hits.insert(hits.end(),local.begin(),local.begin()+count);
        std::ranges::sort(hits, [](Vec3 a, Vec3 b) {
            return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
        });
        auto duplicates=std::ranges::unique(hits);
        hits.erase(duplicates.begin(),duplicates.end());
        count=0;
        if (shape==BodyShape::capsule && mode==SweepMode::slide && hits.size()<=local.size()) {
            std::ranges::copy(hits,local.begin());
            count=hits.size();
        }
        for (auto n : hits) registerContact(out,n,footing);
        if (mode==SweepMode::slide) delta=slideAlong(delta,hits,tolerance,shape==BodyShape::capsule,footing);
        if (mode==SweepMode::firstContact || magnitude(delta) <= tolerance)
            break;
    }
    return out;
}

} // namespace everward
