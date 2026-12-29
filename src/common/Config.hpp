#pragma once

#include <filesystem>
#include <string>

namespace everward {

struct Config {
    std::filesystem::path database;  // SQLite only, resolved relative to the config
    std::filesystem::path log;       // empty selects stdout
    std::string backend;

    [[nodiscard]] static Config load(std::filesystem::path const& file);
};

}  // namespace everward
