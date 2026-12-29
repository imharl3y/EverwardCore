#pragma once

#include "game/Battle.hpp"
#include <filesystem>

namespace everward {
class World;
class Combat;
class Trades;
class Characters;
class Database;
class QuestCommands;
struct Checkpoint;

// The caller owns the isolated world. Only --gateway-save supplies a working
// database, which may be published after a successful saved close.
int session(World&, Combat&, Trades&, Checkpoint&, Characters&, CombatId, std::filesystem::path const&, Database*, QuestCommands*);

} // namespace everward
