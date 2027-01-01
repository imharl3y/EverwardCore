#pragma once

#include "game/Geometry.hpp"
#include "game/Loot.hpp"
#include <set>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace everward {
// Creatures awake at once for each player. Players side by side share theirs.
inline constexpr std::size_t awakePerPlayer=16;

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
    // Live attack selection. Restored checkpoints without a selection use
    // the original single strike, never an inferred combo continuation.
    std::size_t action{},followup{};
    CombatId began{};
    // What the finishing move on a fallen player looks like, while it is
    // shown in place of the attack chosen above.
    struct Shown {
        unsigned fragment{},action{};
        bool operator==(Shown const&) const = default;
    } finisher{};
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
    // Default state already means a fresh spawn at home. Expired sleepers
    // must not carry a previous life's cooldown or patrol cursor into it.
    void expireDormant(CombatId now) {
        std::erase_if(asleep,[now](auto const& row){
            auto const& d=row.second;
            return d.health==0 && d.respawn>0 && d.respawn<=now;
        });
    }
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
