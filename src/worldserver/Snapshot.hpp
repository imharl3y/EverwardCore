#pragma once
#include "database/Database.hpp"

namespace everward {
class Accounts;
class Levels;
class EquipmentRules;
class Combat;
class Trades;
struct ImportRules {
    Accounts const& accounts;
    Levels const& levels;
    EquipmentRules const& equipment;
    Combat const* combat{};
    Trades const* trades{};
};
Checkpoint readSnapshot(std::filesystem::path const& source, ImportRules const* rules = nullptr);
}
