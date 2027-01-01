#pragma once

#include "common/Task.hpp"
#include "game/Battle.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>

struct sqlite3;

namespace everward {
struct ListenOptions;
struct NativeClient;
class World;
class Combat;
class Trades;
class Characters;
class WorldSaves;
class Database;
class QuestCommands;
class WorldClock;
struct Checkpoint;

#ifdef EVERWARD_NATIVE_TRANSPORT
// Everything passed by reference has to outlive the task.
Task nativeLogin(ListenOptions&,Characters&,World const&,std::filesystem::path const& accounts,
                std::filesystem::path const& profile,std::function<Task(CombatId)> enter,NativeClient* client=nullptr,
                bool persistent=false);
#endif

// Capture on the simulation thread. The returned task journals immutable
// profile data against the upcoming world revision and tick.
using ProfileCapture = std::function<std::function<void(std::int64_t,std::uint64_t)>(sqlite3*,CombatId)>;
Task session(WorldClock&, World&, Combat&, Trades&, Checkpoint&, Characters&, CombatId, std::filesystem::path const&,
            Database*, QuestCommands*, bool periodic, ListenOptions const* listener=nullptr,
            ProfileCapture publish={},WorldSaves* saves=nullptr);

} // namespace everward
