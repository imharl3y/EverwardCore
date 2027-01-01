#pragma once

#include "game/World.hpp"
#include "game/Character.hpp"
#include "game/Battle.hpp"
#include <filesystem>
#include <memory>

namespace everward {

using Profiles = std::map<std::int64_t, Character>;

struct Checkpoint {
    std::uint64_t tick{};
    std::vector<Entity> entities;
    Profiles profiles{};
    Battle battle{};
    bool operator==(Checkpoint const&) const = default;
};

struct MySqlOptions {
    std::string host, user, password, database;
    unsigned int port = 3306;
};

// Single-owner connection. The revision read with a snapshot is checked on
// save, so a stale simulation cannot overwrite a later commit.
class Database {
public:
    Database(std::filesystem::path sqliteFile, std::filesystem::path sqlRoot);
    Database(MySqlOptions options, std::filesystem::path sqlRoot);
    ~Database();
    Database(Database const&) = delete;
    Database& operator=(Database const&) = delete;

    std::size_t migrate(bool allowUpgrade = true, bool enableExtensions = false);
    [[nodiscard]] bool hasExtensions() const;
    // A terrain world binds its asset UUIDs atomically on its first save.
    [[nodiscard]] Checkpoint load(std::string const& mapId = {});
    [[nodiscard]] std::int64_t revision() const;
    [[nodiscard]] std::uint64_t tick() const;
    void save(Checkpoint const& snapshot);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace everward
