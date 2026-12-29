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

    std::string backend, database, log;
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
        else
            invalid(number, "Expected backend, database or log");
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
    Config result{resolve(location, database, false), resolve(location, log, true), backend};
    if (detail::sameFile(result.database, result.log))
        throw std::runtime_error("Database and log paths must be distinct");
    if (!result.database.empty() && !result.log.empty()) {
        for (auto suffix : {"-journal", "-wal", "-shm"}) {
            auto sidecar = result.database;
            sidecar += suffix;
            if (detail::sameFile(sidecar, result.log))
                throw std::runtime_error("The log path is reserved for SQLite");
        }
    }
    return result;
}

}  // namespace everward
