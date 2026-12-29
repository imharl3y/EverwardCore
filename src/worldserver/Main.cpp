#include "common/Config.hpp"
#include "common/Logger.hpp"
#include "common/OutputPath.hpp"
#include "worldserver/Snapshot.hpp"
#include "worldserver/Session.hpp"
#include "worldserver/Characters.hpp"
#include "worldserver/TradeCommands.hpp"
#include "worldserver/QuestCommands.hpp"
#include "game/Interest.hpp"
#include "game/Combat.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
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

constexpr auto help = R"(EverwardCore worldserver 0.7
worldserver [--config FILE] [--sql DIR] [--watch ID RADIUS] ACTION
  --migrate                        apply schema migrations
  --seed-sqlite FILE               copy or verify a native SQLite checkpoint in a migrated MySQL world
  --session ID                     disposable local world over stdin/stdout (token first)
  --gateway ID QUEUE               serve the private launcher queue directly (token on stdin)
  --gateway-save ID QUEUE          checkpoint the configured world on a safe, authenticated leave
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
Population actions require population=on and ownership of the character.
  --enter ID                       stream spawns and join the simulation until leave
  --leave ID                       leave the simulation and release nearby spawns
  --population ID                  show nearby active actors and their behavior
  --loot ID                        list personal drops, contents and expiry ticks
  --pickup ID BAG                  collect a nearby personal bag
Trade actions require trades=on and ownership. Enter before gathering or fishing.
  --trades ID                      list skill ranks and XP
  --resources ID RADIUS            list resources, tool slots and ready ticks
  --gather ID NODE                 start gathering or skinning
  --waters ID                      find ordinary water with an equipped pole
  --fish ID X Y                    start an unbaited cast
  --activity ID                    inspect a timed job
  --cancel ID                      release a job without rewards
  --stations ID RADIUS             list stations by type and tier
  --recipes ID STATION             list compatible recipes
  --recipe ID RECIPE               list ingredients and alternatives
  --craft ID STATION RECIPE COUNT [CHOICES...]   craft or refine locally
  --sheds ID RADIUS                find nearby settlement keys
  --storage ID KEY                 inspect stored stacks
  --deposit ID KEY SLOT COUNT UUID transfer from bag to a local shed
  --withdraw ID KEY SLOT COUNT UUID transfer from a local shed to bag
Quest actions require quests=on and ownership. Enter before talking to an NPC.
  --npcs ID RADIUS                 list nearby speakers and interaction ranges
  --talk ID NPC [TOPIC]            talk to an NPC or choose an available response
  --accept ID NPC QUEST            accept an offered quest
  --journal ID                     list tracked, active and completed quests
  --quest ID QUEST                 inspect objectives and base rewards
  --pin ID QUEST                   track an active quest
  --unpin ID QUEST                 stop tracking
  --abandon ID QUEST               abandon an eligible quest
  --turn-in ID NPC QUEST           return required items and claim rewards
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
    Trades* trades{};
    void step() const {
        if (combat) combat->tick();
        if (trades) trades->tick();
    }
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
    if (action == "--enter" || action == "--leave" || action == "--population" || action == "--loot") return 1;
    if (action == "--pickup") return 2;
    if (action == "--spawn-enemy") return 6;
    if (action == "--enemy" || action == "--combat" || action == "--respawn") return 1;
    if (action == "--mastery") return 2;
    if (action == "--learn") return 3;
    if (action == "--bind" || action == "--attack" || action == "--cast") return 4;
    return -1;
}

bool fight(Combat& combat, Characters& auth, Checkpoint& state, World const& world, std::string_view action, char** args) {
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
    if (action == "--leave") state.battle.work.jobs.erase(id);
    if (state.battle.work.jobs.contains(id) && (action == "--pickup" || action == "--attack" || action == "--cast"))
        throw std::invalid_argument("Finish or cancel the active job first");
    if (action == "--enter" || action == "--leave" || action == "--pickup") {
        auto& sim = combat.encounters();
        if (action == "--enter") sim.enter(id);
        else if (action == "--leave") sim.leave(id);
        else sim.pickup(id,number<Id>(args[1]));
        return true;
    }
    if (action == "--population" || action == "--loot") {
        combat.encounters().requireParticipant(id);
        auto& p = state.battle.population;
        auto& player = world.entity(id);
        auto distance = [&](Vec3 v){ return std::hypot(player.x-v.x,player.y-v.y,player.z-v.z); };
        if (action == "--population") {
            std::size_t count{};
            for (auto& [key,b] : p.active) {
                auto& e = world.entity(key);
                auto d = distance({e.x,e.y,e.z});
                if (d > 192) continue;
                std::ostringstream row;
                row << "id=" << key << " name=" << std::quoted(e.name) << " mode=" << Encounters::modeName(b.mode)
                    << " x=" << e.x << " y=" << e.y << " z=" << e.z << " distance=" << d;
                if (b.mode != Intent::civilian) {
                    auto& enemy = state.battle.enemies.at(key);
                    row << " level=" << enemy.level << " health=" << enemy.health << " targeting_me=" << (enemy.target == id)
                        << " due=" << b.due << " respawn=" << enemy.respawn;
                }
                output.info("population.actor",row.str());
                ++count;
            }
            output.info("population.count","count="+std::to_string(count));
        } else {
            std::size_t count{};
            for (auto& [key,bag] : p.bags) {
                if (bag.owner != id) continue;
                for (auto& drop : bag.items) {
                    std::ostringstream row;
                    row << "bag=" << key << " definition=" << drop.definition << " count=" << drop.count
                        << " score=" << drop.score << " expires=" << bag.expires << " distance=" << distance(bag.position)
                        << " x=" << bag.position.x << " y=" << bag.position.y << " z=" << bag.position.z;
                    output.info("loot.item",row.str());
                }
                ++count;
            }
            output.info("loot.count","bags="+std::to_string(count));
        }
        return false;
    }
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
    bool seeding = action == "--seed-sqlite";
    bool saving = action == "--gateway-save";
    bool gateway = saving || action == "--gateway";
    bool serving = gateway || action == "--session";
    bool travel = action == "--walk" || action == "--jump";
    bool importing = action == "--import-snapshot" || action == "--import-characters";
    bool characterAction = Characters::arity(action) == count;
    bool combatAction = combatArity(action) == count;
    bool trading = tradeAction(action,count);
    bool questing = questAction(action,count);
    if (observer && !travel && action != "--velocity" && action != "--ticks" &&
        action != "--run-for" && action != "--run")
        throw std::invalid_argument("Use --watch with a simulation action");
    if (!(questing || trading || combatAction || characterAction || (count == 0 && (action == "--status" || action == "--migrate" || action == "--run")) ||
          (count == 1 && (action == "--ticks" || importing || seeding || action == "--session" ||
                          action == "--despawn" || action == "--run-for" || action == "--body")) ||
          (count == 2 && (gateway || action == "--region" || action == "--height")) ||
          (count == 4 && (action == "--move" || action == "--nearby" || travel)) ||
          (count == 5 && (action == "--spawn" || action == "--velocity"))))
        throw std::invalid_argument("Unknown action or incorrect arguments. See --help");

    auto cfg = Config::load(config);
    if (serving && (!cfg.quests || cfg.accounts.empty() ||
                    (cfg.backend == "sqlite" ? !fs::is_regular_file(cfg.database) : !saving)))
        throw std::invalid_argument("Session requires a configured world with accounts and quests. MySQL requires --gateway-save");
    if (seeding && (cfg.backend != "mysql" || !cfg.quests || cfg.terrain.empty()))
        throw std::invalid_argument("Seeding requires a MySQL world with terrain, accounts and quests");
    auto queue = gateway ? fs::canonical(argv[i+1]) : fs::path{};
    if (gateway && (detail::sameFile(queue,cfg.database) || detail::sameFile(queue,cfg.accounts) ||
                    detail::sameFile(queue,cfg.log)))
        throw std::invalid_argument("Gateway requires a separate queue");
    std::shared_ptr<PhysicalMap> map;
    if (!cfg.terrain.empty()) map = std::make_shared<PhysicalMap>(cfg.terrain, cfg.scene);
    if (!map && (travel || action == "--height" || action == "--body"))
        throw std::invalid_argument("Set terrain in the configuration to enable physics");
    fs::path source;
    if (importing || seeding) {
        if (action == "--import-snapshot" && !cfg.accounts.empty())
            throw std::invalid_argument("Use --import-characters for an account-backed world");
        source = fs::canonical(argv[i]);
        if (!fs::is_regular_file(source) || detail::sameFile(source, cfg.database) ||
            detail::sameFile(source, cfg.log) || detail::sameFile(source, cfg.accounts))
            throw std::runtime_error("Cannot write to source snapshot");
    }
    Logger logger(cfg.log);
    Monitor monitor{logger, std::move(observer)};
    auto db = open(cfg, sql);
    auto applied = db->migrate(!serving && !seeding);
    if (applied || action == "--migrate")
        logger.info("database.migrated", "backend=" + cfg.backend + " applied=" + std::to_string(applied));
    if (action == "--migrate") return 0;
    auto mapId = map ? map->identity() : "";
    auto state = db->load(mapId);
    std::optional<Checkpoint> seedCheckpoint;
    bool emptyTarget = false;
    if (seeding) {
        Database original(source, sql);
        original.migrate(false);
        seedCheckpoint = original.load(mapId);
        if (seedCheckpoint->profiles.empty() || !seedCheckpoint->battle.population.participants.empty())
            throw std::runtime_error("Seed requires an offline world with imported characters");
        emptyTarget = state == Checkpoint{};
        if (!emptyTarget && state != *seedCheckpoint)
            throw std::runtime_error("Existing MySQL world differs from seed. Refusing to overwrite it");
        // Run the regular account, terrain and rule checks before writing.
        // Retain the exact source checkpoint independently of runtime setup.
        state = *seedCheckpoint;
    }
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
                if (!serving) logger.info(event,"tick="+std::to_string(world.tick())+" "+message);
            },cfg.population);
        monitor.combat = combat.get();
    } else if (combatAction || state.battle != Battle{}) {
        throw std::invalid_argument("Set combat to the combat rules directory");
    }
    std::unique_ptr<Trades> trades;
    if (cfg.trades) {
        trades = std::make_unique<Trades>(world,state.profiles,state.battle,*combat,cfg.combat,
            [&](auto const& event, auto const& message) {
                if (!serving) logger.info(event,"tick="+std::to_string(world.tick())+" "+message);
            });
        monitor.trades = trades.get();
    } else if (trading || !state.battle.work.catalog.empty()) {
        throw std::invalid_argument("Enable trades in the world config");
    }
    std::unique_ptr<QuestCommands> quests;
    if (cfg.quests) {
        quests = std::make_unique<QuestCommands>(cfg.combat,world,*combat,*trades,state);
    } else if (questing || !state.battle.questCatalog.empty()) {
        throw std::invalid_argument("Enable quests in the world config");
    }
    if (seedCheckpoint) {
        if (emptyTarget) db->save(*seedCheckpoint);
        if (db->load(mapId) != *seedCheckpoint)
            throw std::runtime_error("MySQL checkpoint verification failed");
        logger.info(emptyTarget ? "world.seeded" : "world.verified", status(world));
        return 0;
    }
    if (serving) return session(world,*combat,*trades,state,characters,number<CombatId>(argv[i]),
                                queue,saving ? db.get() : nullptr,quests.get());
    if (combat && (travel || action == "--move" || action == "--velocity" || action == "--despawn"))
        combat->requireAlive(number<CombatId>(argv[i]));
    if (trades && (travel || action == "--move" || action == "--velocity"))
        trades->cancel(number<CombatId>(argv[i]));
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
        if (quests) {
            std::size_t active{}, completed{};
            for (auto& [id,c] : state.profiles) {
                active += c.quests.active.size();
                completed += c.quests.completed.size();
            }
            logger.info("quest.status","templates="+std::to_string(quests->journal().rules().quests.size())+
                        " active="+std::to_string(active)+" completed="+std::to_string(completed));
        }
        if (trades) logger.info("trade.status","jobs="+std::to_string(state.battle.work.jobs.size())+
                                " depleted="+std::to_string(state.battle.work.depleted.size()));
        if (cfg.population) {
            auto& p = state.battle.population;
            logger.info("population.status","participants="+std::to_string(p.participants.size())+
                        " active="+std::to_string(p.active.size())+" dormant="+std::to_string(p.asleep.size())+
                        " bags="+std::to_string(p.bags.size()));
        }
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
    if (questing) {
        if (!quests->execute(characters,action,{argv+i,static_cast<std::size_t>(count)})) {
            quests->report();
            return 0;
        }
    } else if (trading) {
        if (!tradeCommand(*trades,characters,state,world,action,{argv+i,static_cast<std::size_t>(count)})) return 0;
    } else if (combatAction) {
        if (!fight(*combat,characters,state,world,action,argv+i)) return 0;
    } else if (characterAction) {
        CombatId actor{};
        int before{};
        if (combat && action != "--create" && action != "--characters" && action != "--inventory" && action != "--profile") {
            actor = number<CombatId>(argv[i]);
            characters.requirePlayer(actor);
            combat->requireAlive(actor);
            if (trades) trades->requireIdle(actor);
            before = combat->maximum(actor);
        }
        if (!characters.execute(world, action, {argv+i, static_cast<std::size_t>(count)})) return 0;
        if (actor && quests) quests->journal().refresh(state.profiles.at(actor));
        if (actor) combat->resize(actor,before);
        if (combat && action == "--create") combat->sync();
    } else if (importing) {
        if (world.tick() || world.size()) throw std::runtime_error("Import requires an empty, unticked world");
        auto seed = action == "--import-characters" ? characters.importSnapshot(source,combat.get(),trades.get(),
                    quests ? &quests->journal().rules() : nullptr) : readSnapshot(source);
        world.restore(seed.tick, std::move(seed.entities));
        state.profiles = std::move(seed.profiles);
        state.battle = std::move(seed.battle);
        if (combat) combat->sync();
        if (trades) trades->sync();
        if (quests) quests->sync();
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
            if (action == "--move") {
                world.move(id, x, y, z);
                if (cfg.population) combat->encounters().refresh();
            }
            else {
                world.setVelocity(id, x, y, z);
                manual(world, monitor, argv[i+4]);
                if (map) reportBody(world, logger, id);
            }
        }
    }
    characters.recheck();
    db->save({world.tick(), world.snapshot(), state.profiles, state.battle});
    if (questing) quests->report();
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
