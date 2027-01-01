#pragma once

#include "common/SessionMetrics.hpp"
#include "common/Task.hpp"
#include "game/Homes.hpp"
#include "game/Battle.hpp"
#include "game/PlayerViews.hpp"

#include <chrono>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <streambuf>
#include <vector>

namespace everward {
class World;
struct CombatNotice;

// The place of the player whose code runs right now, counted from 1. Zero in
// a server for one player, where nothing needs to be told apart.
struct PlayerTurn {
    static inline thread_local int place{};
    explicit PlayerTurn(int next) : before_(place) { place=next; }
    ~PlayerTurn() { place=before_; }
    PlayerTurn(PlayerTurn const&)=delete;
private:
    int before_;
};

// Starts every line of the log with the player it is about. A line is kept
// by the thread that writes it until it is whole.
class PlayerLog : public std::streambuf {
public:
    explicit PlayerLog(std::streambuf* next) : next_(next) {}
protected:
    int overflow(int ch) override;
    int sync() override { return 0; } // cerr asks after every value
private:
    std::streambuf* next_;
    std::mutex writing_;
};

// The one clock of the world. Whoever comes first after a tick is due moves
// the world on for everybody. In a step all bodies move, then every player's
// contact, one combat tick, every player's actions, one trades tick, and every
// player's steering, in the order of their ids.
class WorldClock {
public:
    struct Player {
        virtual ~Player()=default;
        [[nodiscard]] virtual bool entered() const=0;
        virtual void contact()=0;
        virtual void act()=0;
        virtual void steer()=0;
        virtual SessionMetrics& measured()=0;
    };
    using Notice=std::function<void(CombatNotice const&)>;

    WorldClock(World& world,std::function<void()> combat,std::function<void()> trades,bool shared);
    [[nodiscard]] bool shared() const { return shared_; }
    void add(CombatId id,Player& player);
    void remove(CombatId id) { seats_.erase(id); shown.erase(id); helped.erase(id); }
    // Nobody is in the world, so no time passes in it.
    [[nodiscard]] bool idle() const;
    void start() { last_=Clock::now(); }
    // Throws what this player's own part of a step threw. The others go on.
    // A failure of the world itself ends the session of everybody.
    void advance(CombatId id);

    // What happened in combat goes to every player. Each picks their own.
    void observe(CombatId id,Notice sink) { seats_.at(id).notice=std::move(sink); }
    void notify(CombatNotice const& notice);
    // Players in the world as the others see them. Empty with one player.
    ShownPlayers shown{};
    // Who was just helped up, and by whom, until their own client is told.
    std::map<CombatId,CombatId> helped{};
    // By their owner. They stay when the owner leaves.
    Camps camps{};

private:
    using Clock=std::chrono::steady_clock;
    struct Seat {
        Player* player{};
        int place{};
        Notice notice{};
        std::exception_ptr failure{};
    };
    void each(std::function<void(Seat&)> const& part);
    World& world_;
    std::function<void()> combat_,trades_;
    bool shared_;
    std::map<CombatId,Seat> seats_;
    std::exception_ptr broken_{};
    Clock::time_point last_{};
};

// Does slow work on another thread while this player waits and the world goes
// on for the others. Only for work that touches nothing the world uses. What
// it throws is thrown here. A server for one player does it in place.
Task beside(std::function<void()> work);

// Runs one player to the end.
int runPlayer(Task player);
// Runs several in turn on this thread. One who fails ends alone.
// `between` runs after every round, when nobody's turn and no step of the world
// is half done. What it throws ends everybody.
int runPlayers(std::vector<Task> players,std::function<void()> const& between={});
} // namespace everward
