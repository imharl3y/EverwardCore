#pragma once

#include "game/Battle.hpp"
#include "game/Navigation.hpp"
#include "game/Population.hpp"

#include <deque>
#include <string_view>

namespace everward {
class Combat;

// The checkpoint owns the durable actors and drops. Route searches and
// failed-placement retries stay local to one world process.
class Encounters {
    using Id = CombatId;
public:
    Encounters(Combat&, std::filesystem::path const& dir);
    void sync();
    void enter(Id);
    void leave(Id);
    void refresh();
    void tick();
    void requireParticipant(Id) const;
    void hit(Id target, Id source);
    void kill(Id target, Id source);
    void clearTarget(Id player);
    Id stagger(Id actor, int ticks);
    Id stunned(Id actor) const {
        auto it=stunned_.find(actor);
        return it==stunned_.end() ? 0 : it->second;
    }
    void pickup(Id player, Id bag);
    static std::string_view modeName(Intent);
    Spawn const& source(Id actor) const { return sources_.at(actor); }
    std::deque<Vec3> const* path(Id actor) const {
        auto it = paths_.find(actor);
        return it==paths_.end() ? nullptr : &it->second.steps;
    }

private:
    struct Path {
        std::deque<Vec3> steps;
        Vec3 goal{};
        Id retry{};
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
    std::map<Id,Vec3> centers_;
    Id lastPlanner_{};
    int searches_{};

    Vec3 position(Id) const;
    bool activate(Spawn const&);
    void retire(Id);
    void update(Id, Brain&, Spawn const&, Enemy&);
    void move(Id, Brain&, Vec3 goal, double speed, double stop);
    void change(Id, Brain&, Intent);
    Id acquire(Vec3, Brain const&, Spawn const&) const;
};
} // namespace everward
