#pragma once

#include <filesystem>
#include <string>

namespace everward {

struct Config {
    std::filesystem::path database;  // SQLite only, resolved relative to the config
    std::filesystem::path log;       // empty selects stdout
    std::string backend;
    std::filesystem::path terrain, scene; // optional local read-only inputs
    std::filesystem::path accounts, levels, equipment;
    std::filesystem::path combat{};
    bool population{};
    bool trades{};
    bool quests{};

    [[nodiscard]] static Config load(std::filesystem::path const& file);
};

}  // namespace everward
