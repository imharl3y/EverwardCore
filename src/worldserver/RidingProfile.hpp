#pragma once
#include <filesystem>

struct sqlite3;
namespace everward {
struct Character;
struct WorldEntryOptions;
void loadRidingProfile(sqlite3*, Character const&, std::filesystem::path const&, WorldEntryOptions&);
}
