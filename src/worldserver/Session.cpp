#include "worldserver/Session.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/WorldHost.hpp"
#include "worldserver/WorldSaves.hpp"

#include "database/Driver.hpp"
#include "game/Navigation.hpp"
#include "game/PlayerMovement.hpp"
#include "game/Trades.hpp"
#include "worldserver/Characters.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string_view>

namespace everward {
namespace {
using Clock = std::chrono::steady_clock;

// Local preview limits. A destination directs horizontal input. Only the
// controller may choose a supported height, including during reconciliation.
constexpr double speedLimit = 8.0;
constexpr double maxHorizontal = 32.0, maxVertical = 16.0;

std::optional<Vec3> destination(std::string_view args, Entity const& player, PhysicalMap const* map) {
    Vec3 goal;
    for (double* value : {&goal.x,&goal.y,&goal.z}) {
        if (!args.starts_with(' ')) return {};
        args.remove_prefix(1);
        auto [end,error] = std::from_chars(args.data(),args.data()+args.size(),*value);
        if (error!=std::errc{} || !std::isfinite(*value)) return {};
        args.remove_prefix(static_cast<std::size_t>(end-args.data()));
    }
    if (!args.empty() || std::hypot(goal.x-player.x,goal.y-player.y)>maxHorizontal ||
        std::abs(goal.z-player.z)>maxVertical || (map && !map->terrain().contains(goal.x,goal.y))) return {};
    return goal;
}

void vector(std::ostream& out, Vec3 v) {
    out << '[' << v.x << ',' << v.y << ',' << v.z << ']';
}

struct Preview {
    World& world;
    Combat& combat;
    Trades& trades;
    Checkpoint& state;
    CombatId id;
    WorldClock& clock;
    SessionMetrics metrics{};
    std::optional<Vec3> goal{};
    Vec3 velocity{};
    double riding{}, pace{speedLimit};
    bool edgeHeld{}, leftAtEdge{};
    std::uint64_t edgeSince{}, lastTrack{};
    // Player runtime only: how long an obstacle has held the body while the
    // client walked on, and until when the body may walk off it.
    bool const walkOff=PlayerMovement::enabled();
    std::uint64_t perchedSince{}, perchedAt{}, walkOffUntil{};
    std::optional<Vec3> strideFrom{}, stalled{};
    std::uint64_t stalledSince{}, contactSince{};
    // Preserve the first supported crest while a running client's subsequent
    // reports move beyond it. Only reconciliation may spend the elapsed stride
    // budget. A remembered report is never authority for height or clearance.
    std::optional<Vec3> crest{};
    std::uint64_t crestTick{}, climbs{}, crossings{}, vaults{};
    struct Rise {
        Vec3 origin, highest;
        std::uint64_t since;
    };
    std::optional<Rise> rise{};

    void clearStall(bool keepApproach=false) {
        stalled.reset();
        crest.reset();
        // A single unsupported or sliding stride can interrupt a jump.
        // Keep its observation briefly, never its elapsed movement budget.
        if (!keepApproach || (rise && world.tick()-rise->since>World::ticksPerSecond/3))
            rise.reset();
    }

    bool entered() const {
        return state.battle.population.participants.contains(id);
    }

    // Do not correct a client walking level into an unsupported terrain cut.
    // A swept mesh spanning the cut still allows the step.
    bool unsupportedDrop() const {
        auto map = world.map();
        if (!map || !goal) return false;
        auto start = world.body(id);
        auto p = start.feet;
        constexpr double stepDown = .18; // local_navigation.STEP_DOWN
        if (!start.grounded || start.velocity.z > 0) return false;
        if (map->water(p).swimming || map->underground(p)) return false;
        auto const& terrain = map->terrain();
        // Camera-derived height can drift below the lip while the deck is
        // missing. Only release toward a lower destination near real support.
        if (goal->z < p.z-stepDown && goal->z <= terrain.height(goal->x,goal->y)+stepDown) return false;
        double dx = velocity.x/World::ticksPerSecond, dy = velocity.y/World::ticksPerSecond;
        auto aim = terrain.clampXY({p.x+dx,p.y+dy,p.z});
        double floor = terrain.height(aim.x,aim.y);
        double stride = std::hypot(aim.x-p.x,aim.y-p.y);
        if (stride <= 1e-7 || floor >= p.z) return false;
        // The last centimetre can cross a grid boundary. Averaging that
        // cliff over the whole stride can strand the body below its lip.
        double probe = std::min(stride,.01);
        auto behind = terrain.height(aim.x+(p.x-aim.x)*(probe/stride),
                                     aim.y+(p.y-aim.y)*(probe/stride));
        if (p.z-floor <= stride+1e-7 && behind-floor <= probe+1e-7) return false;
        start.velocity = velocity;
        auto next = map->advance(start);
        // A glancing stride can slide against a post while walking off
        // a rail. Test the swept endpoint, never the requested position.
        // leavingObstacle still requires progress and supported ground.
        if (!next.grounded && !next.ceiling &&
            map->leavingObstacle(p,next.feet,*goal)) return false;
        return next.feet.z < p.z && (!next.grounded || next.feet.z <= floor+1e-7);
    }

    // The ledge rule waits for a goal near the ground. A client that has
    // walked away from a fence is not on it, whatever its height says.
    bool leavesObstacle() {
        auto tick=world.tick();
        if (tick<walkOffUntil) return true;
        auto const& body=world.body(id);
        if (!goal || std::hypot(goal->x-body.feet.x,goal->y-body.feet.y)<=1.5) { perchedSince=0; return false; }
        if (!perchedSince || tick-perchedAt>World::ticksPerSecond/3) perchedSince=tick;
        perchedAt=tick;
        if (tick-perchedSince<World::ticksPerSecond/2 || !world.map()->offObstacle(body.feet,velocity)) return false;
        perchedSince=0;
        walkOffUntil=tick+World::ticksPerSecond/2;
        std::cerr<<"Native obstacle left tick="<<tick<<" z="<<body.feet.z
                 <<" remaining_m="<<std::hypot(goal->x-body.feet.x,goal->y-body.feet.y)<<'\n';
        return true;
    }

    void steer() {
        velocity = {};
        if (goal) {
            auto& player = world.entity(id);
            double dx = goal->x-player.x, dy = goal->y-player.y;
            double distance = std::hypot(dx,dy);
            if (distance < 1e-6 || state.battle.players.at(id).health<=0) goal.reset();
            else {
                // Do not overshoot the target on the final partial stride.
                double scale = std::min<double>(World::ticksPerSecond,pace/distance);
                velocity = {dx*scale,dy*scale,0};
            }
        }
        bool hold = unsupportedDrop();
        if (walkOff) hold = hold && !leavesObstacle();
        if (hold && !edgeHeld) edgeSince = world.tick();
        edgeHeld = hold;
        if (edgeHeld) velocity = {};
        strideFrom.reset();
        if (goal && world.map() && !hold && world.body(id).grounded && world.body(id).velocity.z<=0)
            strideFrom=world.body(id).feet;
        if (!strideFrom) clearStall(goal && !hold && !riding && world.map() && !world.body(id).ceiling);
        if (world.map()) world.walk(id,velocity.x,velocity.y);
        else world.setVelocity(id,velocity.x,velocity.y,0);
    }

    void rememberRise(Vec3 start,Vec3 target,std::uint64_t tick) {
        if (rise) {
            auto const& a=rise->origin;
            auto const& b=rise->highest;
            double dx=target.x-start.x,dy=target.y-start.y;
            double gap=std::hypot(dx,dy);
            double along=dx*(b.x-start.x)+dy*(b.y-start.y);
            double across=dx*(b.y-start.y)-dy*(b.x-start.x);
            if (tick-rise->since>World::ticksPerSecond || riding ||
                std::hypot(start.x-a.x,start.y-a.y,start.z-a.z)>.35 ||
                along<=0 || along>(gap+.05)*gap || std::abs(across)>.70*gap) rise.reset();
        }
        if (riding || target.z<=start.z+.30 ||
            std::hypot(target.x-start.x,target.y-start.y)>1.8) return;
        if (!rise) rise=Rise{start,target,tick};
        else if (target.z>rise->highest.z) rise->highest=target;
    }

    // Only retry a stride after the physics tick it belongs to. Multiple
    // tracking requests in the same tick must not grant extra movement.
    void contact() {
        if (!strideFrom || !goal) return;
        auto const& body=world.body(id);
        auto p=body.feet;
        if (body.ceiling || state.battle.players.at(id).health<=0) {
            clearStall();
            return;
        }
        if (body.blocked) rememberRise(p,*goal,world.tick());
        if (!body.blocked || !body.grounded) {
            clearStall(true);
            return;
        }
        auto stride=std::hypot(velocity.x,velocity.y)/World::ticksPerSecond;
        auto progress=std::hypot(goal->x-strideFrom->x,goal->y-strideFrom->y)-std::hypot(goal->x-p.x,goal->y-p.y);
        // A toe can hit the riser late in a stride. Retry the original
        // sweep from its start, without adding a second stride of travel.
        if (auto step=world.map()->stepUp(*strideFrom,*goal,stride)) {
            world.move(id,step->x,step->y,step->z);
            clearStall();
        } else if (progress>=stride*.25) {
            clearStall(true);
        } else if (!stalled || std::hypot(stalled->x-p.x,stalled->y-p.y,stalled->z-p.z)>.05) {
            crest.reset();
            // Small lateral slides along a diagonal fence reset the generic
            // climb probe. They do not break continuous grounded contact.
            if (!stalled) contactSince=world.tick();
            stalled=p;
            stalledSince=world.tick();
        }
    }

    // Like local_runtime.track, retry after half a second on a fresh report.
    // Bank crossings and steep ground have separate clearance checks.
    void reconcile() {
        auto tick = world.tick();
        if (tick-lastTrack > World::ticksPerSecond/3) {
            edgeSince=stalledSince=contactSince=tick;
            crest.reset();
            rise.reset();
        }
        lastTrack=tick;
        if (!goal || !world.map()) return;
        auto held=tick-(edgeHeld ? edgeSince : stalledSince);
        auto start = world.body(id).feet;
        double gap = std::hypot(goal->x-start.x,goal->y-start.y);
        if (gap>16) { rise.reset(); return; }
        auto map = world.map();
        // The camera crest may reach the server before the first fully
        // grounded stall. Keep it across that contact, but only attempt
        // traversal after a sustained stall with a fresh grounded stride.
        if (!edgeHeld && !riding && !world.body(id).ceiling && (world.body(id).blocked || rise))
            rememberRise(start,*goal,tick);
        else rise.reset();
        if (!edgeHeld && !stalled) return;
        if (stalled && !edgeHeld && tick-contactSince==World::ticksPerSecond/2) {
            auto peak=rise ? rise->highest : start;
            std::ostringstream log;
            log<<std::setprecision(13)<<"Native obstacle held="<<held<<" tick="<<tick
               <<" origin="<<start.x<<","<<start.y<<","<<start.z<<" ground="<<map->terrain().height(start.x,start.y)
               <<" peak="<<peak.x<<","<<peak.y<<","<<peak.z<<" age="<<(rise?tick-rise->since:0)
               <<" goal="<<goal->x<<","<<goal->y<<","<<goal->z;
            std::cerr<<log.str()<<'\n';
        }
        if (stalled && !edgeHeld && rise && world.body(id).grounded) {
            auto elapsed=tick-std::max(contactSince,rise->since);
            // The player can turn off a narrow rail before the generic
            // vault delay expires. For a swept landing on the actual rail
            // the cost of the ascent and horizontal stride is the gate.
            if (elapsed>0) {
                auto drift=std::hypot(start.x-rise->origin.x,start.y-rise->origin.y);
                auto distance=pace*static_cast<double>(elapsed)/World::ticksPerSecond-drift;
                auto land=[&](Vec3 top,bool turned) {
                    world.move(id,top.x,top.y,top.z);
                    ++vaults;
                    std::cerr<<"Native obstacle landing tick="<<tick<<" height="<<top.z-start.z
                             <<" prior_crest="<<turned<<'\n';
                    clearStall();
                    steer();
                    combat.encounters().refresh();
                };
                if (auto top=map->obstacleTop(start,rise->highest,*goal,distance)) {
                    land(*top,false);
                    return;
                }
                if (elapsed>=World::ticksPerSecond/2) {
                    if (auto q=map->vaultLanding(start,rise->highest,*goal,distance)) {
                        world.move(id,q->x,q->y,q->z);
                        ++vaults;
                        std::cerr << "Native supported vault tick=" << tick << " rise_ticks=" << tick-rise->since
                                  << " landing_m=" << std::hypot(q->x-start.x,q->y-start.y) << '\n';
                        clearStall();
                        steer();
                        combat.encounters().refresh();
                        return;
                    }
                }
                // A player can land on the rail then turn along it before
                // we have the budget to reconcile. The new straight line
                // may run into a post. Retry only the observed rise, never
                // a retreat, and walk the remaining path one stride at a time.
                auto peak=rise->highest;
                auto beyond=(goal->x-peak.x)*(peak.x-start.x)+(goal->y-peak.y)*(peak.y-start.y);
                if (peak.z>goal->z+.30 && beyond>=0) {
                    if (auto top=map->obstacleTop(start,peak,peak,distance)) {
                        land(*top,true);
                        return;
                    }
                }
            }
        }
        if (held<World::ticksPerSecond/2) return;
        double budget=pace*static_cast<double>(held)/World::ticksPerSecond;
        bool resume=false;
        try {
            if (edgeHeld) {
                if (auto lower=map->descentLanding(start,*goal,budget)) {
                    world.move(id,lower->x,lower->y,lower->z);
                    std::cerr << "Native supported descent tick=" << tick << " held_ticks=" << held
                              << " drop_m=" << start.z-lower->z << " remaining_m="
                              << std::hypot(goal->x-lower->x,goal->y-lower->y) << '\n';
                    ++crossings;
                    resume=true; // Walk the remaining distance on the lower layer.
                } else {
                    if (gap<=1.5 || gap>budget) return;
                    auto landing=Navigation(map).stand({goal->x,goal->y,start.z});
                    if (!landing || std::abs(landing->z-start.z)>.5 || std::abs(goal->z-landing->z)>.75 ||
                        !map->cutClear(start,*landing,budget)) return;
                    world.move(id,landing->x,landing->y,landing->z);
                    ++crossings;
                }
            } else {
                Vec3 end{goal->x,goal->y,map->terrain().height(goal->x,goal->y)};
                if (std::abs(end.z-goal->z)>.75 || end.z<=start.z) {
                    crest.reset();
                    return;
                }
                if (crest) {
                    double vx=end.x-start.x,vy=end.y-start.y;
                    double dx=crest->x-start.x,dy=crest->y-start.y;
                    // Forget an old route when the player backs up, changes
                    // direction or moves on to a different floor.
                    if (tick-crestTick>World::ticksPerSecond || std::abs(crest->z-end.z)>.18 ||
                        dx*vx+dy*vy<dx*dx+dy*dy || std::abs(dx*vy-dy*vx)>.75*gap)
                        crest.reset();
                }
                if (!crest && gap<=5.5) {
                    crest=end;
                    crestTick=tick;
                }
                // Prefer the near side of the supported landing. Waiting
                // for enough budget to cover the flat run after the crest
                // needlessly separates a runner from the simulated body.
                constexpr double terrainProbe=speedLimit/World::ticksPerSecond;
                auto along=[&](double run) {
                    double x=std::lerp(start.x,goal->x,run/gap);
                    double y=std::lerp(start.y,goal->y,run/gap);
                    return Vec3{x,y,map->terrain().height(x,y)};
                };
                std::optional<Vec3> near;
                for (double run=terrainProbe; run<std::min(5.5,gap); run+=terrainProbe) {
                    auto probe=along(run);
                    if (std::abs(probe.z-end.z)>.18 || std::abs(probe.z-goal->z)>.75) continue;
                    auto next=along(std::min(gap,run+terrainProbe));
                    if (std::abs(next.z-probe.z)<=terrainProbe && std::abs(next.z-end.z)<=.18) {
                        near=next;
                        break;
                    }
                }
                if (gap>5.5) {
                    end=along(5.5);
                    resume=true;
                }
                if (near && std::abs(near->z-goal->z)<=.75 && map->climbClear(start,*near,budget)) {
                    end=*near;
                    resume=true;
                } else if (std::abs(end.z-goal->z)>.75 || !map->climbClear(start,end,budget)) {
                    if (!crest || *crest==end || std::abs(crest->z-goal->z)>.75 ||
                        !map->climbClear(start,*crest,budget)) return;
                    end=*crest;
                    resume=true;
                }
                world.move(id,end.x,end.y,end.z);
                ++climbs;
            }
        } catch (std::invalid_argument const&) {
            return; // Solid geometry overlaps a clearance probe.
        }
        clearStall();
        if (!resume) goal.reset();
        steer();
        combat.encounters().refresh();
    }

    bool command(std::string_view line) {
        clock.advance(id);
        metrics.frame.climbs=climbs;
        metrics.frame.vaults=vaults;
        return applyCurrent(line);
    }

    bool applyCurrent(std::string_view line) {
        if (line=="view") return true;
        // The game itself lets a dead player in and shows the respawn screen.
        if (line=="enter" || line=="enter-dead") {
            if (!entered()) {
                if (line=="enter" && state.battle.players.at(id).health<=0) return false;
                // Time stands still while nobody is in.
                bool first=clock.idle();
                combat.encounters().enter(id,line=="enter-dead");
                if (first) clock.start();
            }
            return true;
        }
        if (line=="quit" || line=="leave") {
            if (!entered()) return line=="quit";
            riding=0;
            leftAtEdge = edgeHeld;
            goal.reset();
            steer();
            trades.cancel(id);
            combat.encounters().leave(id);
            return true;
        }
        if (!entered() || state.battle.players.at(id).health<=0) return false;
        if (line=="stop") {
            goal.reset();
            clearStall();
            steer();
        } else if (line=="jump") {
            if (!world.map() || !world.body(id).grounded) return false;
            auto current = world.body(id).velocity;
            trades.cancel(id);
            world.walk(id,current.x,current.y,true);
            edgeHeld = false;
            strideFrom.reset();
            clearStall();
        } else if (line.starts_with("track ")) {
            auto point = destination(line.substr(5),world.entity(id),world.map());
            if (!point) return false;
            trades.cancel(id);
            // One-tick input goals already include the remaining distance.
            // Applying a second quarter-second taper here slows each step.
            pace=riding>0 ? riding : speedLimit;
            goal = point;
            steer();
            reconcile();
        } else return false;
        return true;
    }

    std::string clientView(Presentation const& display) const {
        auto& player = world.entity(id);
        auto& vitals = state.battle.players.at(id);
        auto const& body = world.body(id);
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<double>::max_digits10) << std::boolalpha
            << '{' << display.fields << R"(,"world_id":)" << std::quoted(display.worldId)
            << R"(,"character_id":)" << id << R"(,"character":)" << std::quoted(player.name)
            << R"(,"tick":)" << world.tick() << R"(,"position":)";
        vector(out,body.feet);
        out << R"(,"gm_warp":)" << display.warps;
        auto water=world.map()->water(body.feet);
        out << R"(,"motion":{"water":)" << std::quoted(water.swimming?"swimming":water.wet?"wading":"dry")
            << R"(,"velocity":)";
        vector(out,body.velocity);
        out << R"(,"grounded":)" << body.grounded << R"(,"edgeHeld":)" << edgeHeld
            << R"(,"blocked":)" << (body.blocked || edgeHeld)
            << R"(,"climbs":)" << climbs << R"(,"crossings":)" << crossings << R"(,"vaults":)" << vaults
            << R"(},"route":[],"players":[])";
        display.clientWorld.append(out,world,combat,trades,state,id);
        display.journal.append(out);
        display.craft.append(out,state.profiles.at(id),trades.crafting());
        // The host selects the active weapon's bar by mastery pool. Keep the
        // pool and slots from the same refresh, including on weapon swaps.
        if (auto pool=display.live.activePool())
            out << R"(,"mastery":{"pool":)" << pool << '}';
        out << R"(,"combat":{"health":)" << vitals.health << R"(,"max_health":)" << combat.maximum(id)
            << R"(,"alive":)" << (vitals.health>0) << R"(,"level":)" << combat.level(id)
            << R"(,"mana":{"cur":)" << vitals.mana << R"(,"max":100,"wait":0,"rate":)" << 2.0/World::ticksPerSecond
            << R"(},"respawn_tick":)" << vitals.respawn << R"(,"heal_tick":)" << vitals.healAt
            << R"(,"cooldown":)" << vitals.attackReady << R"(,"kills":)" << vitals.kills
            << R"(,"deaths":)" << vitals.deaths << R"(,"tick":)" << world.tick()
            << R"(,"weapon_slot":)" << display.hand << R"(,"reach":)" << display.reach
            << display.live.fields(state.battle,id,world.tick()) << R"(,"position":)";
        vector(out,body.feet);
        out << "}}";
        return out.str();
    }

    std::string snapshot(std::string_view event) const {
        auto& player = world.entity(id);
        auto& vitals = state.battle.players.at(id);
        auto body = world.map() ? world.body(id) : Kinematics{{},velocity,false,false,false};
        std::ostringstream out;
        out.imbue(std::locale::classic());
        // World::validate rejects control characters and invalid UTF-8 in all
        // entity names. Quoted strings escape both double quotes and backslashes.
        out << std::setprecision(std::numeric_limits<double>::max_digits10) << std::boolalpha
            << R"({"event":")" << event << R"(","id":)" << id
            << R"(,"uuid":)" << std::quoted(state.profiles.at(id).uuid)
            << R"(,"name":)" << std::quoted(player.name)
            << R"(,"tick":)" << world.tick() << R"(,"participant":)" << entered()
            << R"(,"health":)" << vitals.health << R"(,"maximum":)" << combat.maximum(id)
            << R"(,"level":)" << combat.level(id) << R"(,"mana":)" << vitals.mana
            << R"(,"respawn":)" << vitals.respawn << R"(,"position":)";
        vector(out,{player.x,player.y,player.z});
        out << R"(,"velocity":)";
        vector(out,body.velocity);
        out << R"(,"grounded":)" << body.grounded << R"(,"blocked":)" << (body.blocked || edgeHeld)
            << R"(,"edgeHeld":)" << edgeHeld << R"(,"mobs":[)";
        population(out);
        out << "]}";
        return out.str();
    }

    void population(std::ostream& out) const {
        bool first = true;
        if (entered()) for (auto& [actor,brain] : state.battle.population.active) {
            auto& entity = world.entity(actor);
            if (!first) out << ',';
            first = false;
            int level{}, health{}, maximum{};
            CombatId target{}, respawn{}, cooldown{};
            if (brain.mode!=Intent::civilian) {
                auto& enemy = state.battle.enemies.at(actor);
                level = enemy.level;
                health = enemy.health;
                maximum = combat.damage().enemyHealth(enemy.base,level);
                target = enemy.target;
                respawn = enemy.respawn;
                cooldown = enemy.attackReady;
            }
            out << R"({"id":)" << actor-spawnBase;
            out << R"(,"base":)" << std::quoted(entity.name) << R"(,"level":)" << level
                << R"(,"health":)" << health << R"(,"maximum":)" << maximum;
            out << R"(,"position":)";
            vector(out,{entity.x,entity.y,entity.z});
            out << R"(,"home":)";
            vector(out,brain.home);
            out << R"(,"target":)";
            if (target) out << target;
            else out << "null";
            out << R"(,"respawn":)" << respawn << R"(,"cooldown":)" << cooldown;
            out << R"(,"mode":")" << Encounters::modeName(brain.mode)
                << R"(","yaw":)" << brain.yaw << '}';
        }
    }
};

// This player's part of every step of the world, and their place in it.
struct Seat final : WorldClock::Player {
    Preview& preview;
    std::function<void()> const* step{};
    explicit Seat(Preview& p) : preview(p) { preview.clock.add(preview.id,*this); }
    ~Seat() override {
        // One of several whose session failed must not stay behind in the world.
        if (preview.clock.shared()) try { (void)preview.applyCurrent("quit"); }
        catch (...) { std::cerr<<"Native player could not leave the world\n"; }
        preview.clock.remove(preview.id);
    }
    Seat(Seat const&)=delete;
    bool entered() const override { return preview.entered(); }
    void contact() override { preview.contact(); }
    void act() override { if (step && *step) (*step)(); }
    void steer() override {
        if (preview.goal) preview.steer();
        if (preview.world.map() && (preview.world.body(preview.id).blocked || preview.edgeHeld))
            ++preview.metrics.frame.blocked;
    }
    SessionMetrics& measured() override { return preview.metrics; }
};

constexpr auto rejected = R"({"event":"rejected"})";
} // namespace

Task session(WorldClock& clock, World& world, Combat& combat, Trades& trades, Checkpoint& state, Characters& auth, CombatId id,
            std::filesystem::path const& queue, Database* working, QuestCommands* quests, bool periodic,
            ListenOptions const* listener,ProfileCapture publish,WorldSaves* saves) {
    try {
        auth.requirePlayer(id);
        auto const& present=state.battle.population.participants;
        if (clock.shared() && working && !saves) throw std::logic_error("A shared world is saved as a whole");
        if (clock.shared() ? present.contains(id) : !present.empty()) {
            std::cout << rejected << std::endl;
            co_return 1;
        }
        Preview preview{world,combat,trades,state,id,clock};
        Seat seat(preview);
        if (!queue.empty()) {
            if (!world.map()) throw std::runtime_error("Gateway requires terrain");
            NativeWrites writes{[&](std::uint64_t tick){ preview.metrics.saved(true,tick); }};
            Gateway gateway{auth,world,combat,trades,state,id,preview.metrics,
                [&](std::string_view line){return preview.command(line);},
                [&](Presentation const& display){return preview.clientView(display);},
                [&](bool active,sqlite3* staged,int slot) {
                    if (!working) return false;
                    if (saves) {
                        // Everybody together, between two turns.
                        if (active) saves->request();
                        else saves->leave(id);
                        return true;
                    }
                    auto const& battle=state.battle;
                    if (active) {
                        if (!preview.entered() || preview.edgeHeld || preview.stalled || combat.awaitingImpact() ||
                            !battle.work.jobs.empty() || battle.population.participants.size()!=1 ||
                            std::ranges::any_of(battle.enemies,[&](auto const& e){ return e.second.target==id; }))
                            return false;
                    } else if (preview.leftAtEdge || !battle.population.participants.empty()) return false;
                    auto const& player = state.battle.players.at(id);
                    if (player.health<=0 || player.respawn) return false;
                    auto point=restingPlace(world,id,publish ? 0.001 : 1e-7);
                    if (!point) return false;
                    Checkpoint copy{world.tick(),world.snapshot(),state.profiles,battle};
                    endFood(copy,combat);
                    if (active) combat.encounters().offlineSnapshot(copy.battle,copy.entities);
                    if (publish) {
                        // Normalize only sub-millimetre support drift. Never
                        // choose a new layer or a fallback spawn on logout.
                        auto at=std::ranges::find(copy.entities,id,&Entity::id);
                        if (at==copy.entities.end()) return false;
                        at->z=point->z;
                        auth.requirePlayer(id);
                        auth.recheck();
                        writes.write(active,working,std::move(copy),slot,publish(staged,id));
                    } else working->save(copy);
                    return true;
                },periodic};
            seat.step=&gateway.nativeCombatStep;
            gateway.clock=&clock;
            gateway.quests=quests;
            gateway.applyMotion=[&](std::string_view line){return preview.applyCurrent(line);};
            gateway.riding=&preview.riding;
            gateway.disposable=working==nullptr;
            gateway.publishProfile=static_cast<bool>(publish);
            if (publish) gateway.pollSave=[&](bool wait){return writes.poll(wait);};
            struct Kept {
                WorldSaves* saves;
                CombatId id;
                ~Kept() { if (saves) saves->end(id); }
            } kept{saves,id};
            if (saves) gateway.readDocuments=[saves,id](sqlite3* staged){ return saves->read(staged,id); };
            if (saves) saves->enter(id,{[&gateway]()->std::optional<ProfilePublisher::Documents> {
                    if (!gateway.documents) return {};
                    return gateway.documents();
                },
                [&preview]{ return !(preview.entered() ? preview.edgeHeld : preview.leftAtEdge) && !preview.stalled; },
                [&preview](std::uint64_t tick){ preview.metrics.saved(true,tick); }});
            try {
                auto result=co_await gateway.run(queue,preview.snapshot("ready"),listener);
                writes.poll(true);
                co_return result;
            } catch (std::exception const& error) {
                // Never reflect credentials, file paths or request values from exceptions.
                std::string_view reason="internal";
                std::string_view message=error.what();
                if (message=="Local world queue unavailable") reason="queue";
                else if (message=="Account authorization failed") reason="account";
                else if (message=="Starting position penetrates a solid") reason="solid";
                else if (message=="Stale checkpoint. Reload before saving.") reason="revision";
                else if (dynamic_cast<std::out_of_range const*>(&error)) reason="range";
                else if (dynamic_cast<std::invalid_argument const*>(&error)) reason="invalid";
                std::cerr << "Native world stopped stage=" << gateway.stage << " reason=" << reason
                          << " tick=" << world.tick() << '\n';
                writes.poll(true);
                throw;
            }
        }
        std::cout << preview.snapshot("ready") << std::endl;
        while (std::cout) {
            // Bound input without ever treating embedded NULs as terminators.
            char buffer[256];
            std::cin.getline(buffer,sizeof buffer);
            if (std::cin.eof()) {
                auth.recheck();
                co_return 0;
            }
            if (std::cin.bad()) co_return 1;
            if (std::cin.fail()) {
                std::cin.clear();
                std::cin.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
                auth.recheck();
                std::cout << rejected << std::endl;
                continue;
            }
            std::string_view line(buffer,static_cast<std::size_t>(std::cin.gcount()-1));
            if (line.ends_with('\r')) line.remove_suffix(1);
            auto accepted = preview.command(line);
            // Commands only modify this disposable in-memory world. Recheck
            // once per response, after any expensive streaming work.
            auth.recheck();
            std::cout << (accepted ? preview.snapshot("state") : rejected) << std::endl;
            if (line=="quit") co_return 0;
        }
    } catch (std::exception const&) {
        std::cout << rejected << std::endl;
    }
    co_return 1;
}

} // namespace everward
