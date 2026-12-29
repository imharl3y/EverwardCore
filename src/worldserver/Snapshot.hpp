#pragma once
#include "database/Database.hpp"

namespace everward {
class Accounts;
class Levels;
class EquipmentRules;
struct ImportRules {
    Accounts const& accounts;
    Levels const& levels;
    EquipmentRules const& equipment;
};
Checkpoint readSnapshot(std::filesystem::path const& source, ImportRules const* rules = nullptr);
}
