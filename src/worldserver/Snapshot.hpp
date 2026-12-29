#pragma once
#include "database/Database.hpp"

namespace everward {
class Accounts;
class Levels;
class EquipmentRules;
class Combat;
class Trades;
struct QuestRules;
struct ImportRules {
    Accounts const& accounts;
    Levels const& levels;
    EquipmentRules const& equipment;
    Combat const* combat{};
    Trades const* trades{};
    QuestRules const* quests{};
};
Checkpoint readSnapshot(std::filesystem::path const& source, ImportRules const* rules = nullptr);
}
