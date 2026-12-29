#include "common/Config.hpp"
#include "common/Logger.hpp"
#include "common/OutputPath.hpp"
#include "worldserver/Snapshot.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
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

constexpr auto help = R"(EverwardCore worldserver 0.1
worldserver [--config FILE] [--sql DIR] ACTION
  --migrate                        apply schema migrations
  --status                         read the saved tick and population
  --region RX RY                   list entities by integer region indices
  --nearby X Y Z RADIUS            list entities within a sphere in metres
  --import-snapshot FILE           read standalone SQLite backup into an empty world
  --spawn ID NAME X Y Z            add an entity and checkpoint
  --move ID X Y Z                  relocate an entity and checkpoint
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

void run(World& w, Database& db, Logger& logger, unsigned duration) {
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
        auto outcome = w.advance(delta);
        previous = now;
        dropped += outcome.dropped;
        if (duration && now - start >= seconds(duration)) break;
        if (now >= nextSave) {
            db.save({w.tick(), w.snapshot()});
            logger.info("world.checkpoint", status(w) + " dropped=" + std::to_string(dropped));
            nextSave = now + seconds(5);
        }
    }
    logger.info("world.stopping", status(w) + " dropped=" + std::to_string(dropped));
}

void manual(World& w, std::string_view arg) {
    auto steps = number<std::uint64_t>(arg);
    if (steps == 0 || steps > 10'000'000 || steps > World::maxTick - w.tick())
        throw std::invalid_argument("Expected 1..10000000 steps within the clock range");
    for (std::uint64_t i = 0; i < steps; ++i) w.step();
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

int execute(int argc, char** argv) {
    if (argc == 1 || std::string_view(argv[1]) == "--help") {
        std::cout << help;
        return 0;
    }
    fs::path config = "configs/worldserver.conf", sql = "sql";
    int i = 1;
    while (i + 1 < argc) {
        std::string_view flag(argv[i]);
        if (flag == "--config") config = argv[i + 1];
        else if (flag == "--sql") sql = argv[i + 1];
        else break;
        i += 2;
    }
    if (i >= argc) throw std::invalid_argument("Missing action. See --help");
    std::string_view action(argv[i++]);
    auto count = argc - i;
    if (!((count == 0 && (action == "--status" || action == "--migrate" || action == "--run")) ||
          (count == 1 && (action == "--ticks" || action == "--import-snapshot" ||
                          action == "--despawn" || action == "--run-for")) ||
          (count == 2 && action == "--region") ||
          (count == 4 && (action == "--move" || action == "--nearby")) ||
          (count == 5 && (action == "--spawn" || action == "--velocity"))))
        throw std::invalid_argument("Unknown action or incorrect arguments. See --help");

    auto cfg = Config::load(config);
    Checkpoint seed;
    if (action == "--import-snapshot") {
        auto source = fs::canonical(argv[i]);
        if (detail::sameFile(source, cfg.database) || detail::sameFile(source, cfg.log))
            throw std::runtime_error("Cannot write to source snapshot");
        seed = readSnapshot(source);
    }
    Logger logger(cfg.log);
    auto db = open(cfg, sql);
    auto applied = db->migrate();
    if (applied || action == "--migrate")
        logger.info("database.migrated", "backend=" + cfg.backend + " applied=" + std::to_string(applied));
    if (action == "--migrate") return 0;
    auto state = db->load();
    World world;
    world.restore(state.tick, std::move(state.entities));
    if (action == "--status") {
        logger.info("world.status", status(world));
        return 0;
    }
    if (action == "--region") {
        report(logger, world.inRegion({number<std::int32_t>(argv[i]), number<std::int32_t>(argv[i+1])}));
        return 0;
    }
    if (action == "--nearby") {
        report(logger, world.nearby(number<double>(argv[i]), number<double>(argv[i+1]),
                                    number<double>(argv[i+2]), number<double>(argv[i+3])));
        return 0;
    }
    if (action == "--import-snapshot") {
        if (world.tick() || world.size()) throw std::runtime_error("Import requires an empty, unticked world");
        world.restore(seed.tick, std::move(seed.entities));
    } else if (action == "--run" || action == "--run-for") {
        unsigned duration = 0;
        if (action == "--run-for") {
            duration = number<unsigned>(argv[i]);
            if (duration == 0) throw std::invalid_argument("Duration must be positive");
        }
        run(world, *db, logger, duration);
    } else if (action == "--ticks") {
        manual(world, argv[i]);
    } else {
        auto id = number<std::int64_t>(argv[i]);
        if (action == "--despawn") world.despawn(id);
        else if (action == "--spawn")
            world.spawn({id, argv[i+1], number<double>(argv[i+2]), number<double>(argv[i+3]), number<double>(argv[i+4])});
        else {
            auto x = number<double>(argv[i+1]), y = number<double>(argv[i+2]), z = number<double>(argv[i+3]);
            if (action == "--move") world.move(id, x, y, z);
            else {
                world.setVelocity(id, x, y, z);
                manual(world, argv[i+4]);
            }
        }
    }
    db->save({world.tick(), world.snapshot()});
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
