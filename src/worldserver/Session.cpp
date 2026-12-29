#include "worldserver/Session.hpp"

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

// Local preview limits. A destination directs horizontal input, never a
// position assignment. Height, ground contact and gravity belong to the map.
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
    Clock::time_point last{};
    std::optional<Vec3> goal{};
    Vec3 velocity{};
    bool edgeHeld{};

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
        if (!start.grounded || start.velocity.z > 0 || goal->z < p.z-stepDown) return false;
        auto const& terrain = map->terrain();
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
        return next.feet.z < p.z && (!next.grounded || next.feet.z <= floor+1e-7);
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
                double scale = std::min<double>(World::ticksPerSecond,speedLimit/distance);
                velocity = {dx*scale,dy*scale,0};
            }
        }
        edgeHeld = unsupportedDrop();
        if (edgeHeld) velocity = {};
        if (world.map()) world.walk(id,velocity.x,velocity.y);
        else world.setVelocity(id,velocity.x,velocity.y,0);
    }

    void advance() {
        if (!entered()) return;
        auto now = Clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now-last);
        last = now;
        world.advance(elapsed,[&] {
            combat.tick();
            trades.tick();
            if (goal) steer();
        });
    }

    bool command(std::string_view line) {
        advance();
        if (line=="view") return true;
        if (line=="enter") {
            if (!entered()) {
                if (state.battle.players.at(id).health<=0) return false;
                combat.encounters().enter(id);
                last = Clock::now();
            }
            return true;
        }
        if (line=="quit" || line=="leave") {
            if (!entered()) return line=="quit";
            goal.reset();
            steer();
            trades.cancel(id);
            combat.encounters().leave(id);
            return true;
        }
        if (!entered() || state.battle.players.at(id).health<=0) return false;
        if (line=="stop") {
            goal.reset();
            steer();
        } else if (line=="jump") {
            if (!world.map() || !world.body(id).grounded) return false;
            auto current = world.body(id).velocity;
            trades.cancel(id);
            world.walk(id,current.x,current.y,true);
            edgeHeld = false;
        } else if (line.starts_with("track ")) {
            auto point = destination(line.substr(5),world.entity(id),world.map());
            if (!point) return false;
            trades.cancel(id);
            goal = point;
            steer();
        } else return false;
        return true;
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
            out << R"({"id":)" << actor-spawnBase << R"(,"base":)" << std::quoted(entity.name)
                << R"(,"level":)" << level << R"(,"position":)";
            vector(out,{entity.x,entity.y,entity.z});
            out << R"(,"home":)";
            vector(out,brain.home);
            out << R"(,"target":)";
            if (target) out << target;
            else out << "null";
            out << R"(,"respawn":)" << respawn << R"(,"cooldown":)" << cooldown;
            out << R"(,"health":)" << health << R"(,"maximum":)" << maximum
                << R"(,"mode":")" << Encounters::modeName(brain.mode)
                << R"(","yaw":)" << brain.yaw << '}';
        }
        out << "]}";
        return out.str();
    }
};

constexpr auto rejected = R"({"event":"rejected"})";
} // namespace

int session(World& world, Combat& combat, Trades& trades, Checkpoint& state, Characters& auth, CombatId id) {
    try {
        auth.requirePlayer(id);
        if (!state.battle.population.participants.empty()) {
            std::cout << rejected << std::endl;
            return 1;
        }
        Preview preview{world,combat,trades,state,id};
        std::cout << preview.snapshot("ready") << std::endl;
        while (std::cout) {
            // Bound input without ever treating embedded NULs as terminators.
            char buffer[256];
            std::cin.getline(buffer,sizeof buffer);
            if (std::cin.eof()) {
                auth.recheck();
                return 0;
            }
            if (std::cin.bad()) return 1;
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
            if (line=="quit") return 0;
        }
    } catch (std::exception const&) {
        std::cout << rejected << std::endl;
    }
    return 1;
}

} // namespace everward
