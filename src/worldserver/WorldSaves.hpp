#pragma once

#include "common/SessionMetrics.hpp"
#include "database/Database.hpp"
#include "game/NativeProfile.hpp"

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <future>
#include <map>
#include <optional>

namespace everward {
class Combat;

// Only one job can borrow the connection at a time. The live session owns the
// lease, SQLite stage and world, none of which may be accessed by the job.
struct NativeWrites {
    using Clock=std::chrono::steady_clock;
    struct Receipt {
        std::uint64_t tick;
        int slot;
        Clock::duration profile, checkpoint;
        void report(bool active) const;
    };
    std::function<void(std::uint64_t)> committed; // told on the simulation thread, for a write beside it
    std::future<Receipt> pending{};
    std::exception_ptr failure{};

    // False while a write is still going on.
    bool poll(bool wait);
    void write(bool active,Database* working,Checkpoint copy,int slot,ProfilePublisher::Write journal);
};

// Where a body at rest can be put back after loading, or nothing in the air,
// under a low ceiling or held by an obstacle.
[[nodiscard]] std::optional<Vec3> restingPlace(World const&,CombatId,double tolerance);

// Food and its bonuses end with the session.
void endFood(Checkpoint&,Combat const&);

// Saves a world with several players. Every save holds the whole world of one
// tick: all bags, storages and loot together, so that nothing handed over is
// there twice or gone. Only the place of somebody who can't be left where they
// are, falling or dead, comes from a moment before, and holds up nobody.
class WorldSaves {
public:
    struct Player {
        // The display documents as they are now. Nothing until the player is in control.
        std::function<std::optional<ProfilePublisher::Documents>()> documents;
        std::function<bool()> steady;              // not held at an edge or by an obstacle
        std::function<void(std::uint64_t)> saved;  // a write with this tick is done
    };
    WorldSaves(World&,Combat&,Checkpoint const& live,Profiles& profiles,Database&,ProfilePublisher const&);

    void enter(CombatId,Player);
    // Out of the world, but still connected and maybe back later.
    void leave(CombatId);
    // The session ended, whatever the reason. What the player has stays in every later save.
    void end(CombatId);
    void request();
    [[nodiscard]] ProfilePublisher::Documents read(sqlite3* staged,CombatId) const;
    // Between two turns only, when no step of the world is half done. Throws when a
    // write failed: nobody may go on in a world that can't be saved.
    void poll();
    // Waits for everything that was asked for.
    void finish();

private:
    using Clock=std::chrono::steady_clock;
    struct Kept {
        Player player{};
        bool present{};
        Vec3 place{};
        // As loaded, until the documents that belong to the live one are known.
        std::optional<Character> before{};
        std::optional<ProfilePublisher::Documents> documents{};
    };
    void look(CombatId,Kept&,bool leaving=false) const;
    void document(Kept&);
    void save(bool beside);

    World& world_;
    Combat& combat_;
    Checkpoint const& live_;
    Profiles& profiles_;
    Database& db_;
    ProfilePublisher const& publisher_;
    std::map<CombatId,Kept> players_{};
    NativeWrites writes_;
    bool wanted_{};
    Clock::time_point earliest_{},looked_{};
};
} // namespace everward
