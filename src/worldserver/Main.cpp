#include "common/Config.hpp"
#include "common/Logger.hpp"
#include "common/OutputPath.hpp"
#include "worldserver/Snapshot.hpp"
#include "worldserver/Characters.hpp"
#include "game/Interest.hpp"
#include "game/Combat.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace everward;
using namespace std::chrono;
namespace fs = std::filesystem;

volatile std::sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }

constexpr auto help = R"(EverwardCore worldserver 0.4
worldserver [--config FILE] [--sql DIR] [--watch ID RADIUS] ACTION
  --migrate                        apply schema migrations
  --status                         read the saved tick and population
  --region RX RY                   list entities by integer region indices
  --nearby X Y Z RADIUS            list entities within a sphere in metres
  --import-snapshot FILE           read standalone SQLite backup into an empty world
  --import-characters FILE         import owner-bound profiles into an empty world
Character actions require a valid session token via standard input.
  --characters                     list this account's characters
  --create NAME X Y Z              create a character owned by this account
  --profile ID                     display level, XP, copper and attributes
  --inventory ID                   list bag and equipped item instances
  --bag-move ID FROM TO COUNT UUID move, split, merge or swap items
  --equip ID BAG SLOT UUID         equip an item by instance
  --unequip ID SLOT UUID           return equipment to the first free bag slot
  --spend ID ATTRIBUTE COUNT       allocate points (0 CON, 1 FOC, 2 STR, 3 DEX, 4 INT)
  --respec ID                      refund spent points and pay the level cost
  --grant-item ID DEFINITION COUNT rank 3 only, own characters
  --grant-xp ID AMOUNT             rank 3 only, own characters
Combat actions require combat rules and a session token. Weapon slots are 24 and 25.
  --spawn-enemy ID BASE LV X Y Z   rank 3 only, create a creature by rule key
  --enemy ID                       inspect enemy health and timers (rank 3)
  --combat ID                      inspect own health, mana, cooldowns and counters
  --mastery ID SLOT                inspect weapon progress, bar and available nodes
  --learn ID SLOT NODE              spend one mastery point
  --bind ID SLOT INDEX NODE         assign to bar index 0..2, zero clears
  --attack ID TARGET SLOT KIND      light, heavy or charged melee attack
  --cast ID TARGET SLOT INDEX       use a bound direct attack
  --respawn ID                     return a dead character to its spawn
Simulation actions require ownership for protected character IDs.
  --spawn ID NAME X Y Z            add an entity and checkpoint
  --move ID X Y Z                  teleport to a valid placement and checkpoint
  --height X Y                     sample terrain in metres
  --body ID                        show feet, velocity and contacts
  --walk ID VX VY TICKS            simulate horizontal velocity with gravity
  --jump ID VX VY TICKS            jump from support and simulate movement
  --despawn ID                     remove an entity and checkpoint
  --velocity ID VX VY VZ TICKS     simulate motion for a fixed duration
  --ticks N                        advance N deterministic steps
  --run-for SECONDS                run the real-time scheduler for a bounded test
  --run                            run continuously until Ctrl+C or SIGTERM
Default paths: configs/worldserver.conf and sql relative to the working directory.
)";

template<typename T>
T number(std::string_view arg) {
    T v{};
    auto end = arg.data() + arg.size();
    auto [p, ec] = std::from_chars(arg.data(), end, v);
    if (ec != std::errc{} || p != end || arg.empty()) throw std::invalid_argument("Invalid numeric argument");
    return v;
}

#ifdef EVERWARD_MYSQL
std::string env(char const* name) {
    auto* value = std::getenv(name);
    if (!value || !*value) throw std::runtime_error(std::string("Missing ") + name);
    return value;
}
#endif

std::unique_ptr<Database> open(Config const& cfg, fs::path const& sql) {
    if (cfg.backend == "sqlite") {
        fs::create_directories(cfg.database.parent_path());
        return std::make_unique<Database>(cfg.database, sql);
    }
#ifdef EVERWARD_MYSQL
    MySqlOptions options{env("EVERWARD_MYSQL_HOST"), env("EVERWARD_MYSQL_USER"),
                         env("EVERWARD_MYSQL_PASSWORD"), env("EVERWARD_MYSQL_DATABASE")};
    if (auto* port = std::getenv("EVERWARD_MYSQL_PORT")) {
        options.port = number<unsigned>(port);
        if (options.port == 0 || options.port > 65535) throw std::invalid_argument("Invalid MySQL port");
    }
    return std::make_unique<Database>(options, sql);
#else
    throw std::runtime_error("Rebuild with EVERWARD_MYSQL=ON for the MySQL backend");
#endif
}

std::string status(World const& w) {
    return "tick=" + std::to_string(w.tick()) + " entities=" + std::to_string(w.size())
            + " regions=" + std::to_string(w.regionCount());
}

struct Monitor {
    Logger& logger;
    std::optional<Interest> watch;
    Combat* combat{};
    void step() const { if (combat) combat->tick(); }
    void poll(World const& w) {
        if (!watch) return;
        auto events = watch->poll(w);
        auto emit = [&](char const* event, std::int64_t id) {
            logger.info(event, "tick=" + std::to_string(w.tick()) + " id=" + std::to_string(id));
        };
        for (auto const& e : events.entered) emit("interest.enter", e.id);
        for (auto const& e : events.updated) emit("interest.update", e.id);
        for (auto id : events.left) emit("interest.leave", id);
    }
};

void streamStats(World const& w, Logger& logger) {
    if (auto map = w.map()) {
        auto const& t = map->terrain();
        auto scene = map->scene();
        logger.info("world.stream", "tiles=" + std::to_string(t.cachedTiles()) +
            " tile_loads=" + std::to_string(t.loads()) +
            " cells=" + std::to_string(scene ? scene->cachedCells() : 0) +
            " cell_loads=" + std::to_string(scene ? scene->loads() : 0));
    }
}

void reportBody(World const& w, Logger& logger, std::int64_t id) {
    auto const& b = w.body(id);
    std::ostringstream out;
    out << std::setprecision(17) << std::boolalpha << "id=" << id
        << " x=" << b.feet.x << " y=" << b.feet.y << " z=" << b.feet.z
        << " vx=" << b.velocity.x << " vy=" << b.velocity.y << " vz=" << b.velocity.z
        << " grounded=" << b.grounded << " blocked=" << b.blocked << " ceiling=" << b.ceiling;
    logger.info("world.body", out.str());
}

void run(World& w, Database& db, Monitor& monitor, unsigned duration, Checkpoint const& state) {
    auto& logger = monitor.logger;
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    logger.info("world.started", status(w) + " hz=30");
    auto previous = steady_clock::now();
    auto const start = previous;
    auto nextSave = start + seconds(5);
    std::uint64_t dropped = 0;
    while (!stopping) {
        std::this_thread::sleep_until(previous + w.untilNextStep());
        auto now = steady_clock::now();
        auto delta = duration_cast<nanoseconds>(now - previous);
        auto outcome = monitor.combat ? w.advance(delta,[&]{ monitor.step(); }) : w.advance(delta);
        if (outcome.steps) monitor.poll(w);
        previous = now;
        dropped += outcome.dropped;
        if (duration && now - start >= seconds(duration)) break;
        if (now >= nextSave) {
            db.save({w.tick(), w.snapshot(), state.profiles, state.battle});
            logger.info("world.checkpoint", status(w) + " dropped=" + std::to_string(dropped));
            streamStats(w, logger);
            nextSave = now + seconds(5);
        }
    }
    logger.info("world.stopping", status(w) + " dropped=" + std::to_string(dropped));
}

void manual(World& w, Monitor& monitor, std::string_view arg) {
    auto steps = number<std::uint64_t>(arg);
    if (steps == 0 || steps > 10'000'000 || steps > World::maxTick - w.tick())
        throw std::invalid_argument("Expected 1..10000000 steps within the clock range");
    for (std::uint64_t i = 0; i < steps; ++i) {
        w.step();
        monitor.step();
        monitor.poll(w);
    }
}

void report(Logger& logger, std::vector<Entity> const& matches) {
    for (auto const& e : matches) {
        std::ostringstream out;
        out << std::setprecision(std::numeric_limits<double>::max_digits10)
            << "id=" << e.id << " name=" << std::quoted(e.name)
            << " x=" << e.x << " y=" << e.y << " z=" << e.z;
        logger.info("world.entity", out.str());
    }
    logger.info("world.query", "matches=" + std::to_string(matches.size()));
}

int combatArity(std::string_view action) {
    if (action == "--spawn-enemy") return 6;
    if (action == "--enemy" || action == "--combat" || action == "--respawn") return 1;
    if (action == "--mastery") return 2;
    if (action == "--learn") return 3;
    if (action == "--bind" || action == "--attack" || action == "--cast") return 4;
    return -1;
}

bool fight(Combat& combat, Characters& auth, Checkpoint& state, std::string_view action, char** args) {
    using Id = CombatId;
    auto id = number<Id>(args[0]);
    Logger output({});
    std::ostringstream s;
    s << "id=" << id;
    if (action == "--spawn-enemy" || action == "--enemy") {
        auth.requireAdmin();
        if (action == "--spawn-enemy") {
            combat.spawn({id,args[1],number<double>(args[3]),number<double>(args[4]),number<double>(args[5])},
                         number<int>(args[2]));
            return true;
        }
        auto& e = state.battle.enemies.at(id);
        s << " base=" << std::quoted(e.base) << " level=" << e.level << " health=" << e.health
          << " maximum=" << combat.damage().enemyHealth(e.base,e.level) << " respawn=" << e.respawn;
        output.info("combat.enemy",s.str());
        return false;
    }
    auth.requirePlayer(id);
    if (action == "--combat") {
        auto& v = state.battle.players.at(id);
        s << " health=" << v.health << " maximum=" << combat.maximum(id) << " mana=" << v.mana
          << " kills=" << v.kills << " deaths=" << v.deaths << " ready=" << v.attackReady << " respawn=" << v.respawn;
        output.info("combat.player",s.str());
        for (auto& [name,ready] : v.cooldowns)
            output.info("combat.cooldown","ability="+name+" ready="+std::to_string(ready));
        return false;
    }
    if (action == "--respawn") {
        combat.respawn(id);
        return true;
    }
    if (action != "--mastery") combat.requireAlive(id);
    if (action == "--attack") combat.attack(id,number<Id>(args[1]),number<int>(args[2]),args[3]);
    else if (action == "--cast") combat.cast(id,number<Id>(args[1]),number<int>(args[2]),number<int>(args[3]));
    else {
        auto& c = state.profiles.at(id);
        auto key = combat.pool(id,number<int>(args[1]));
        auto& mastery = combat.mastery();
        if (action == "--learn") mastery.buy(c,key,number<std::uint32_t>(args[2]));
        else if (action == "--bind") mastery.assign(c,key,number<int>(args[2]),number<std::uint32_t>(args[3]));
        else {
            auto m = c.mastery.contains(key) ? c.mastery.at(key) : MasteryState{};
            s << " pool=" << key << " rank=" << m.rank << " xp=" << m.xp << " points=" << mastery.unspent(c,key)
              << " slots=" << m.slots[0] << ',' << m.slots[1] << ',' << m.slots[2] << " bought=";
            for (auto node : m.bought) s << node << ',';
            output.info("combat.mastery",s.str());
            for (auto& [node,name] : mastery.available(c,key))
                output.info("combat.available","node="+std::to_string(node)+" name="+name);
            return false;
        }
    }
    return true;
}

int execute(int argc, char** argv) {
    if (argc == 1 || std::string_view(argv[1]) == "--help") {
        std::cout << help;
        return 0;
    }
    fs::path config = "configs/worldserver.conf", sql = "sql";
    std::optional<Interest> observer;
    std::optional<std::int64_t> observerId;
    int i = 1;
    while (i + 1 < argc) {
        std::string_view flag(argv[i]);
        if (flag == "--config") config = argv[i + 1];
        else if (flag == "--sql") sql = argv[i + 1];
        else if (flag == "--watch" && i + 2 < argc && !observer) {
            observerId = number<std::int64_t>(argv[i + 1]);
            observer.emplace(*observerId, number<double>(argv[i + 2]));
            ++i;
        }
        else break;
        i += 2;
    }
    if (i >= argc) throw std::invalid_argument("Missing action. See --help");
    std::string_view action(argv[i++]);
    auto count = argc - i;
    bool travel = action == "--walk" || action == "--jump";
    bool importing = action == "--import-snapshot" || action == "--import-characters";
    bool characterAction = Characters::arity(action) == count;
    bool combatAction = combatArity(action) == count;
    if (observer && !travel && action != "--velocity" && action != "--ticks" &&
        action != "--run-for" && action != "--run")
        throw std::invalid_argument("Use --watch with a simulation action");
    if (!(combatAction || characterAction || (count == 0 && (action == "--status" || action == "--migrate" || action == "--run")) ||
          (count == 1 && (action == "--ticks" || importing ||
                          action == "--despawn" || action == "--run-for" || action == "--body")) ||
          (count == 2 && (action == "--region" || action == "--height")) ||
          (count == 4 && (action == "--move" || action == "--nearby" || travel)) ||
          (count == 5 && (action == "--spawn" || action == "--velocity"))))
        throw std::invalid_argument("Unknown action or incorrect arguments. See --help");

    auto cfg = Config::load(config);
    std::shared_ptr<PhysicalMap> map;
    if (!cfg.terrain.empty()) map = std::make_shared<PhysicalMap>(cfg.terrain, cfg.scene);
    if (!map && (travel || action == "--height" || action == "--body"))
        throw std::invalid_argument("Set terrain in the configuration to enable physics");
    fs::path source;
    if (importing) {
        if (action == "--import-snapshot" && !cfg.accounts.empty())
            throw std::invalid_argument("Use --import-characters for an account-backed world");
        source = fs::canonical(argv[i]);
        if (detail::sameFile(source, cfg.database) || detail::sameFile(source, cfg.log))
            throw std::runtime_error("Cannot write to source snapshot");
    }
    Logger logger(cfg.log);
    Monitor monitor{logger, std::move(observer)};
    auto db = open(cfg, sql);
    auto applied = db->migrate();
    if (applied || action == "--migrate")
        logger.info("database.migrated", "backend=" + cfg.backend + " applied=" + std::to_string(applied));
    if (action == "--migrate") return 0;
    auto state = db->load(map ? map->identity() : "");
    Characters characters(cfg, state.profiles);
    characters.validate();
    if (observerId) characters.authorize(*observerId);
    if (travel || action == "--move" || action == "--velocity" || action == "--body")
        characters.authorize(number<std::int64_t>(argv[i]));
    World world(map);
    world.restore(state.tick, std::move(state.entities));
    std::unique_ptr<Combat> combat;
    if (!cfg.combat.empty()) {
        combat = std::make_unique<Combat>(world,state.profiles,state.battle,cfg.combat,
            [&](auto const& event,auto const& message) {
                logger.info(event,"tick="+std::to_string(world.tick())+" "+message);
            });
        monitor.combat = combat.get();
    } else if (combatAction || state.battle != Battle{}) {
        throw std::invalid_argument("Set combat to the combat rules directory");
    }
    if (combat && (travel || action == "--move" || action == "--velocity" || action == "--despawn"))
        combat->requireAlive(number<CombatId>(argv[i]));
    monitor.poll(world);
    if (action == "--height") {
        std::ostringstream out;
        out << std::setprecision(17) << "height=" << map->terrain().height(number<double>(argv[i]),
                                                                            number<double>(argv[i+1]));
        logger.info("terrain.height", out.str());
        return 0;
    }
    if (action == "--body") {
        streamStats(world, logger);
        reportBody(world, logger, number<std::int64_t>(argv[i]));
        return 0;
    }
    if (action == "--status") {
        streamStats(world, logger);
        if (combat) logger.info("combat.status","abilities="+std::to_string(combat->abilityCount())+
                                " enemies="+std::to_string(state.battle.enemies.size()));
        logger.info("world.status", status(world) + " characters=" + std::to_string(state.profiles.size()));
        return 0;
    }
    if (action == "--region") {
        auto rows = world.inRegion({number<std::int32_t>(argv[i]), number<std::int32_t>(argv[i+1])});
        characters.filter(rows);
        report(logger, rows);
        return 0;
    }
    if (action == "--nearby") {
        auto rows = world.nearby(number<double>(argv[i]), number<double>(argv[i+1]),
                                 number<double>(argv[i+2]), number<double>(argv[i+3]));
        characters.filter(rows);
        report(logger, rows);
        return 0;
    }
    if (combatAction) {
        if (!fight(*combat,characters,state,action,argv+i)) return 0;
    } else if (characterAction) {
        CombatId actor{};
        int before{};
        if (combat && action != "--create" && action != "--characters" && action != "--inventory" && action != "--profile") {
            actor = number<CombatId>(argv[i]);
            characters.requirePlayer(actor);
            combat->requireAlive(actor);
            before = combat->maximum(actor);
        }
        if (!characters.execute(world, action, {argv+i, static_cast<std::size_t>(count)})) return 0;
        if (actor) combat->resize(actor,before);
        if (combat && action == "--create") combat->sync();
    } else if (importing) {
        if (world.tick() || world.size()) throw std::runtime_error("Import requires an empty, unticked world");
        auto seed = action == "--import-characters" ? characters.importSnapshot(source,combat.get()) : readSnapshot(source);
        world.restore(seed.tick, std::move(seed.entities));
        state.profiles = std::move(seed.profiles);
        state.battle = std::move(seed.battle);
        if (combat) combat->sync();
    } else if (action == "--run" || action == "--run-for") {
        unsigned duration = 0;
        if (action == "--run-for") {
            duration = number<unsigned>(argv[i]);
            if (duration == 0) throw std::invalid_argument("Duration must be positive");
        }
        run(world, *db, monitor, duration, state);
    } else if (action == "--ticks") {
        manual(world, monitor, argv[i]);
    } else if (travel) {
        auto id = number<std::int64_t>(argv[i]);
        world.walk(id, number<double>(argv[i+1]), number<double>(argv[i+2]), action == "--jump");
        manual(world, monitor, argv[i+3]);
        reportBody(world, logger, id);
    } else {
        auto id = number<std::int64_t>(argv[i]);
        if (action == "--despawn") {
            if (state.profiles.contains(id)) throw std::invalid_argument("Cannot despawn a character");
            world.despawn(id);
        } else if (action == "--spawn") {
            if (!cfg.accounts.empty()) throw std::invalid_argument("Use --create in character mode");
            world.spawn({id, argv[i+1], number<double>(argv[i+2]), number<double>(argv[i+3]), number<double>(argv[i+4])});
        } else {
            auto x = number<double>(argv[i+1]), y = number<double>(argv[i+2]), z = number<double>(argv[i+3]);
            if (action == "--move") world.move(id, x, y, z);
            else {
                world.setVelocity(id, x, y, z);
                manual(world, monitor, argv[i+4]);
                if (map) reportBody(world, logger, id);
            }
        }
    }
    characters.recheck();
    db->save({world.tick(), world.snapshot(), state.profiles, state.battle});
    streamStats(world, logger);
    logger.info("world.saved", status(world));
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try { return execute(argc, argv); }
    catch (std::exception const& failure) {
        everward::Logger({}).error("world.error", failure.what());
        return 1;
    }
}
