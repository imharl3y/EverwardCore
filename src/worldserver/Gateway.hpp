#pragma once

#include "game/Combat.hpp"
#include "worldserver/Characters.hpp"

#include <filesystem>
#include <functional>

namespace everward {

// Immutable presentation fields come from the same private import as the
// character. All positions, vitals and participants belong to the world.
struct Presentation {
    std::string worldId, fields, company, hand;
    double reach{};
    CombatId warps{};
};

struct Gateway {
    Characters& auth;
    World& world;
    Combat& combat;
    Trades& trades;
    Checkpoint& state;
    CombatId id;
    std::function<bool(std::string_view)> apply;
    std::function<std::string(Presentation const&)> view;
    std::function<bool()> checkpoint;
    int run(std::filesystem::path const& queue, std::string const& ready);
};

} // namespace everward
