#pragma once

#include "game/Battle.hpp"
#include "game/Navigation.hpp"
#include "game/Population.hpp"

#include <deque>
#include <optional>
#include <set>
#include <string_view>

namespace everward {
class Combat;
struct Entity;

// The checkpoint owns the durable actors and drops. Route searches and
// failed-placement retries stay local to one world process.
class Encounters {
    using Id = CombatId;
public:
    Encounters(Combat&, std::filesystem::path const& dir);
    void sync();
    void enter(Id,bool dead=false); // dead: also somebody who still has to return
    void leave(Id);
    // Project the single-player gateway onto the same offline state as leave().
    // Never change the running AI, path planner or active actor list.
    void offlineSnapshot(Battle& copy, std::vector<Entity>& entities) const;
    void refresh();
    void tick();
    [[nodiscard]] std::string diagnostics(Id player) const;
    void requireParticipant(Id) const;
    void hit(Id target, Id source);
    void kill(Id target, Id source);
    void clearTarget(Id player);
    // Somebody who lies down for a while before they die, as players of the
    // real client do. An enemy may finish them off until that is over.
    void deathsDoor(Id player,bool open);
    void fell(Id player,bool outright=false); // outright: no death's door for them
    void stood(Id player);
    [[nodiscard]] bool finishing(Id actor) const { return finishing_.contains(actor); }
    // Once, after an enemy's finishing blow.
    [[nodiscard]] bool finishedOff(Id player) { return finished_.erase(player)!=0; }
    // Whether that enemy's blow, or the effect it left behind, kills outright.
    [[nodiscard]] bool outright(Id player,Id enemy,std::string const& effect) const;
    [[nodiscard]] bool diedOutright(Id player) const { return outright_.contains(player); }
    Id stagger(Id actor, int ticks);
    Id stunned(Id actor) const {
        auto it=stunned_.find(actor);
        return it==stunned_.end() ? 0 : it->second;
    }
    void pickup(Id player, Id bag);
    void initializeGear(Loot::InitializeGear f) { loot_.initializeGear(std::move(f)); }
    static std::string_view modeName(Intent);
    Spawn const& source(Id actor) const { return sources_.at(actor); }
    double sightAdjustment(int gap) const { return population_.visionAdjustment(gap); }
    std::deque<Vec3> const* path(Id actor) const {
        auto it = paths_.find(actor);
        return it==paths_.end() ? nullptr : &it->second.steps;
    }

private:
    struct Path {
        Navigation::Cursor search;
        Vec3 endpoint{};
        std::deque<Vec3> steps;
        Vec3 goal{};
        Id retry{};
        std::optional<Vec3> ambientGoal;
        Vec3 trackedGoal{};
        bool finalLeg{};
        bool spacing{};
        Id movedAt{-1};
        double actualSpeed{};
        std::uint64_t geometry{};
    };
    Combat& combat_;
    PopulationState& state_;
    Population population_;
    Navigation nav_;
    Loot loot_;
    std::map<Id,Spawn> sources_;
    std::map<Id,Path> paths_;
    std::map<Id,Id> rejected_;
    std::map<Id,Id> stunned_;
    struct Finishing {
        Id due{};   // when it may strike
        Id until{}; // how long its blow is still seen
    };
    std::map<Id,Finishing> finishing_; // by the enemy, whose target lies there
    std::set<Id> doors_,lying_,finished_,outright_;
    std::map<Id,Vec3> centers_;
    Id lastPlanner_{};
    int searches_{};
    std::uint64_t planned_{},failed_{},blocked_{},assists_{},replanned_{},yielded_{},separated_{};

    Vec3 position(Id) const;
    bool activate(Spawn const&);
    void retire(Id);
    void update(Id, Brain&, Spawn const&, Enemy&);
    bool finish(Id, Brain&, Spawn const&, Enemy&, Finishing&);
    void move(Id, Brain&, Vec3 goal, double speed, double stop);
    void change(Id, Brain&, Intent);
    Id acquire(Vec3, Brain const&, Spawn const&) const;
    void shareThreat(Id caller,Id actor);
    std::optional<Vec3> approach(Id id,Id victim,Vec3 p,Vec3 target,double stop,double reach);
};
} // namespace everward
