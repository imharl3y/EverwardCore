#pragma once

#include "game/Geometry.hpp"
#include "game/Loot.hpp"
#include <set>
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

// Spawn IDs occupy a separate range from characters and operator test targets.
inline constexpr CombatId spawnBase = 1'000'000'000'000;
enum class Intent { idle, patrol, wander, chase, flee, returning, attack, dead, alert, civilian };

struct Brain {
    Vec3 home;
    double yaw{};
    Intent mode{};
    CombatId waypoint{}, due{};
    bool operator==(Brain const&) const = default;
};

struct Dormant {
    int health{};
    CombatId respawn{}, ready{}, waypoint{};
    bool operator==(Dormant const&) const = default;
};

struct Bag {
    CombatId owner{}, expires{};
    Vec3 position;
    std::vector<Drop> items;
    bool operator==(Bag const&) const = default;
};

struct PopulationState {
    std::string catalog, loot;
    CombatId nextBag{1};
    std::set<CombatId> participants;
    std::map<CombatId,Brain> active;
    std::map<CombatId,Dormant> asleep;
    std::map<CombatId,Bag> bags;
    bool operator==(PopulationState const&) const = default;
};

struct WorkOrder {
    CombatId node{}, due{};
    std::string tool;
    Vec3 origin{};
    bool fishing{};
    double x{}, y{};
    int definition{}, xp{}, ticks{};
    bool operator==(WorkOrder const&) const = default;
};

struct WorkState {
    std::string catalog;
    std::map<CombatId,WorkOrder> jobs;
    std::map<CombatId,CombatId> depleted;
    bool operator==(WorkState const&) const = default;
};

struct Battle {
    std::map<CombatId, Vitals> players;
    std::map<CombatId, Enemy> enemies;
    std::vector<Impact> pending;
    PopulationState population{};
    WorkState work{};
    std::string questCatalog{};
    bool operator==(Battle const&) const = default;
};

} // namespace everward
