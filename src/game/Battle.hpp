#pragma once

#include "game/Geometry.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace everward {

using CombatId = std::int64_t;
struct Vitals {
    double health{}, mana{100};
    CombatId attackReady{}, respawn{}, healAt{}, manaAt{}, kills{}, deaths{};
    Vec3 home;
    std::map<std::string, CombatId> cooldowns;
    bool operator==(Vitals const&) const = default;
};

struct Enemy {
    std::string base;
    int level{}, health{};
    CombatId target{}, attackReady{}, respawn{};
    int slot{24};
    bool operator==(Enemy const&) const = default;
};

// Resolve delayed strikes against current distance and cover. Damage, owner
// and mastery pool are fixed at cast time so a weapon swap cannot redirect XP.
struct Impact {
    CombatId source{}, target{}, due{};
    std::uint32_t pool{};
    int slot{}, damage{};
    double reach{}, threshold{}, bonus{1};
    bool operator==(Impact const&) const = default;
};

struct Battle {
    std::map<CombatId, Vitals> players;
    std::map<CombatId, Enemy> enemies;
    std::vector<Impact> pending;
    bool operator==(Battle const&) const = default;
};

} // namespace everward
