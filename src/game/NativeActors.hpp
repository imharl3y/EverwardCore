#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Battle.hpp"
#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace everward {
class Combat;
class ShedStream;
class World;

// Per-player mapping. Simulation ids include spawnBase, client references
// are scoped to this binding and to one life of the creature.
class NativeActors {
public:
    using Ref=std::array<std::uint8_t,16>;
    NativeActors();
    ~NativeActors();
    void load(std::filesystem::path const& geometry);
    [[nodiscard]] std::size_t placements() const;
    // Each first record must be delivered before the simulation may apply
    // incoming damage from that life. Pose changes do not add barriers.
    [[nodiscard]] bool submitted(ShedStream const&);
    void acknowledge();
    [[nodiscard]] bool delivered(CombatId actor) const;
    // Called for confirmed direct hits. Only a matched, permitted full
    // reaction may interrupt the simulation's current action.
    void struck(CombatId actor,Vec3 attacker,std::optional<Vec3> victim={},
                std::optional<double> victimYaw={});
    [[nodiscard]] int staggerTicks(CombatId actor,std::string_view kind,std::string_view weapon);
    [[nodiscard]] std::uint32_t hitShake(std::string_view weapon,std::string_view kind,bool critical) const;
    void update(ShedStream&,World const&,Combat&,Battle const&,CombatId player,std::string const& worldId);
    void update(ShedStream&,World const&,Battle const&,CombatId player,std::string const& worldId,
                std::function<int(Enemy const&)> const& maximumHealth,
                std::chrono::steady_clock::time_point received=std::chrono::steady_clock::now(),
                std::function<CombatId(CombatId)> const& stunnedUntil={});
    [[nodiscard]] Ref reference(CombatId actor) const;
    [[nodiscard]] std::uint64_t entity(CombatId actor) const;
    // The name of a creature as the game's text tables know it, or nothing.
    [[nodiscard]] std::string title(CombatId actor) const;
    [[nodiscard]] CombatId actor(std::uint64_t entity) const;
    [[nodiscard]] CombatId marked(std::span<std::uint8_t const> mark) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace everward
#endif
