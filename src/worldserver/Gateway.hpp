#pragma once

#include "game/Combat.hpp"
#include "common/SessionMetrics.hpp"
#include "common/Task.hpp"
#include "game/NativeProfile.hpp"
#include "worldserver/Characters.hpp"
#include "worldserver/ClientCombat.hpp"
#include "worldserver/ClientCraft.hpp"
#include "worldserver/ClientWorld.hpp"
#include "worldserver/ClientQuests.hpp"

#include <filesystem>
#include <functional>
#include <optional>

namespace everward {
class QuestCommands;
class WorldClock;
struct ListenOptions;
#ifdef EVERWARD_NATIVE_TRANSPORT
void checkNativeLocomotion(std::filesystem::path const& rules);
#endif

// Immutable presentation fields come from the same private import as the
// character. All positions, vitals and participants belong to the world.
struct Presentation {
    std::string worldId, fields, company, hand;
    double reach{};
    CombatId warps{};
    ClientCombat live{};
    ClientCraft craft{};
    mutable ClientWorld clientWorld{};
    mutable ClientQuests journal{};
};

struct Gateway {
    Characters& auth;
    World& world;
    Combat& combat;
    Trades& trades;
    Checkpoint& state;
    CombatId id;
    SessionMetrics& metrics;
    std::function<bool(std::string_view)> apply;
    std::function<std::string(Presentation const&)> view;
    std::function<bool(bool,sqlite3*,int)> checkpoint;
    bool periodic{};
    std::string_view stage{"setup"};
    QuestCommands* quests{};
    double* riding{};
    bool legacyShedClasses{};
    bool disposable{};
    bool publishProfile{};
    std::function<bool(bool)> pollSave{};
    // With several players: the display documents that go with the player's
    // live state. Empty while there is no connection to read them from.
    std::function<std::optional<ProfilePublisher::Documents>()> documents{};
    std::function<ProfilePublisher::Documents(sqlite3*)> readDocuments{};
    std::function<void()> nativeCombatStep{};
    // Called inside World::advance. Applying a goal must not advance time again.
    std::function<bool(std::string_view)> applyMotion{};
    WorldClock* clock{};
    Task run(std::filesystem::path const& queue, std::string ready, ListenOptions const* listener=nullptr);
};

} // namespace everward
