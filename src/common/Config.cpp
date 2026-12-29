#include "common/Config.hpp"
#include "common/OutputPath.hpp"

#include <fstream>
#include <stdexcept>
#include <string_view>

namespace everward {
namespace {
namespace fs = std::filesystem;

std::string_view trim(std::string_view text) {
    constexpr auto whitespace = " \t\r";
    auto begin = text.find_first_not_of(whitespace);
    if (begin == text.npos)
        return {};
    return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

[[noreturn]] void invalid(std::size_t line, std::string const& reason) {
    // Never include unrecognized input in errors. It may contain secrets.
    throw std::runtime_error("Config line " + std::to_string(line) + " - " + reason);
}

fs::path resolve(fs::path const& file, std::string_view value, bool isLog) {
    if (value.empty())
        return {};
    if (value == ":memory:" || value.starts_with("file:"))
        throw std::runtime_error("Expected a filesystem path");
    auto path = fs::path{std::u8string(value.begin(), value.end())};
    if (!path.is_absolute() && path.has_root_path())
        throw std::runtime_error("Use a fully qualified or relative path");
    auto resolved = detail::outputPath(file.parent_path() / path, isLog);
    if (detail::sameFile(resolved, file))
        throw std::runtime_error("The config file cannot also be an output");
    return resolved;
}
}  // namespace

Config Config::load(fs::path const& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input || !fs::is_regular_file(file))
        throw std::runtime_error("Cannot read configuration file");

    std::string backend, database, log, terrain, scene;
    bool terrainSeen = false, sceneSeen = false;
    std::string accounts, levels, equipment, combat;
    bool combatSeen = false;
    bool populationSeen = false;
    std::string population;
    bool tradesSeen = false;
    std::string trades;
    bool questsSeen = false;
    std::string quests;
    bool accountsSeen = false, levelsSeen = false, equipmentSeen = false;
    bool backendSeen = false, databaseSeen = false, logSeen = false;
    std::size_t number = 0;
    for (std::string line; std::getline(input, line);) {
        ++number;
        std::string_view entry{line};
        if (number == 1 && entry.starts_with("\xef\xbb\xbf"))
            entry.remove_prefix(3);
        if (entry.find('\0') != entry.npos)
            invalid(number, "Unexpected NUL byte");
        entry = trim(entry);
        if (entry.empty() || entry.starts_with('#'))
            continue;
        auto equal = entry.find('=');
        if (equal == entry.npos)
            invalid(number, "Expected key=value");
        auto key = trim(entry.substr(0, equal));
        auto value = trim(entry.substr(equal + 1));
        auto assign = [&](bool& seen, std::string& target) {
            if (seen)
                invalid(number, "Duplicate setting");
            seen = true;
            target = value;
        };
        if (key == "backend")
            assign(backendSeen, backend);
        else if (key == "database")
            assign(databaseSeen, database);
        else if (key == "log")
            assign(logSeen, log);
        else if (key == "terrain")
            assign(terrainSeen, terrain);
        else if (key == "scene")
            assign(sceneSeen, scene);
        else if (key == "accounts")
            assign(accountsSeen, accounts);
        else if (key == "levels")
            assign(levelsSeen, levels);
        else if (key == "equipment")
            assign(equipmentSeen, equipment);
        else if (key == "combat")
            assign(combatSeen, combat);
        else if (key == "population")
            assign(populationSeen, population);
        else if (key == "trades")
            assign(tradesSeen, trades);
        else if (key == "quests")
            assign(questsSeen, quests);
        else
            invalid(number, "Unknown configuration setting");
    }
    if (!input.eof() || input.bad())
        throw std::runtime_error("Failed while reading configuration");
    if (backend != "sqlite" && backend != "mysql")
        throw std::runtime_error("Set backend to sqlite or mysql");
    if (backend == "sqlite" && database.empty())
        throw std::runtime_error("SQLite requires a database path");
    if (backend == "mysql" && !database.empty())
        throw std::runtime_error("Remove database for MySQL and set EVERWARD_MYSQL_DATABASE");

    auto location = fs::absolute(file);
    auto asset = [&](std::string const& name) -> fs::path {
        if (name.empty()) return {};
        auto path = fs::canonical(location.parent_path() / fs::path{std::u8string(name.begin(), name.end())});
        if (!fs::is_regular_file(path))
            throw std::runtime_error("Expected a regular input file");
        return path;
    };
    if (!scene.empty() && terrain.empty())
        throw std::runtime_error("A collision scene requires terrain");
    if ((!accounts.empty() || !levels.empty() || !equipment.empty()) &&
        (accounts.empty() || levels.empty() || equipment.empty()))
        throw std::runtime_error("Character mode requires accounts, levels and equipment");
    Config result{resolve(location, database, false), resolve(location, log, true), backend, asset(terrain),
                  asset(scene), asset(accounts), asset(levels), asset(equipment)};
    auto protect = [&](fs::path const& path) {
        if (detail::sameFile(path, result.database) || detail::sameFile(path, result.log))
            throw std::runtime_error("Cannot write to a configured input");
        if (!result.database.empty()) {
            for (auto suffix : {"-journal", "-wal", "-shm"}) {
                auto sidecar = result.database;
                sidecar += suffix;
                if (detail::sameFile(sidecar, path))
                    throw std::runtime_error("Path reserved for SQLite");
            }
        }
    };
    for (auto const& path : {result.terrain, result.scene, result.accounts, result.levels, result.equipment})
        protect(path);
    if (populationSeen && population != "on" && population != "off")
        throw std::runtime_error("Set population to on or off");
    result.population = population == "on";
    if (result.population && combat.empty()) throw std::runtime_error("Population requires combat rules");
    if (tradesSeen && trades != "on" && trades != "off")
        throw std::runtime_error("Set trades to on or off");
    result.trades = trades == "on";
    if (result.trades && !result.population) throw std::runtime_error("Trades require population mode");
    if (questsSeen && quests != "on" && quests != "off")
        throw std::runtime_error("Set quests to on or off");
    result.quests = quests == "on";
    if (result.quests && !result.trades) throw std::runtime_error("Quests require trades mode");
    if (!result.equipment.empty())
        for (auto name : {"loot.json","gathering-items.json","fishing-items.json","quest-items.json"})
            protect(result.equipment.parent_path() / name);
    if (!combat.empty()) {
        result.combat = fs::canonical(location.parent_path() / fs::path{std::u8string(combat.begin(),combat.end())});
        if (result.accounts.empty() || result.combat / "levels.json" != result.levels ||
            result.combat / "equipment.json" != result.equipment)
            throw std::runtime_error("Combat requires character mode with levels.json and equipment.json in its directory");
        for (auto name : {"combat.json","gear.json","damage-extra.json","attribute-perks.json","crafting.json",
                          "mastery.sqlite","ability-rules.sqlite","population.sqlite","stations.json",
                          "gathering.sqlite","trades.sqlite","fishing.sqlite","quests.sqlite","dialogue.sqlite"}) {
            auto path = result.combat / name;
            protect(path);
            if (path.extension() == ".sqlite")
                for (auto suffix : {"-journal","-wal","-shm"}) protect(fs::path(path) += suffix);
        }
    }
    if (detail::sameFile(result.scene, result.terrain))
        throw std::runtime_error("Terrain and scene must be separate inputs");
    for (auto const& inputDb : {result.scene, result.accounts}) {
        if (inputDb.empty()) continue;
        for (auto suffix : {"-journal", "-wal", "-shm"}) {
            auto sidecar = inputDb;
            sidecar += suffix;
            if (detail::sameFile(sidecar, result.log) || detail::sameFile(sidecar, result.database))
                throw std::runtime_error("Cannot write to an input database sidecar");
        }
    }
    if (detail::sameFile(result.database, result.log))
        throw std::runtime_error("Database and log paths must be distinct");
    if (!result.database.empty()) {
        for (auto suffix : {"-journal", "-wal", "-shm"}) {
            auto sidecar = result.database;
            sidecar += suffix;
            if (detail::sameFile(sidecar, result.log))
                throw std::runtime_error("Path reserved for SQLite");
        }
    }
    return result;
}

}  // namespace everward
