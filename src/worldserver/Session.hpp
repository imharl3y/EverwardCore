#pragma once

#include "game/Battle.hpp"
#include <filesystem>

namespace everward {
class World;
class Combat;
class Trades;
class Characters;
struct Checkpoint;

// A single inherited pipe serves a single authenticated character. The
// caller owns the isolated world and must discard it when this returns.
int session(World&, Combat&, Trades&, Checkpoint&, Characters&, CombatId, std::filesystem::path const&);

} // namespace everward
