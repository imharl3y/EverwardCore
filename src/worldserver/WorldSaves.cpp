#include "worldserver/WorldSaves.hpp"

#include "database/Driver.hpp"
#include "game/Combat.hpp"
#include "game/Encounters.hpp"
#include "game/Navigation.hpp"
#include "game/World.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace everward {
using namespace std::chrono_literals;

void NativeWrites::Receipt::report(bool active) const {
    using namespace std::chrono;
    std::cerr<<"Native MySQL "<<(active ? "periodic" : "final")<<" save committed tick="
             <<tick<<" weapon-slot="<<slot
             <<" checkpoint_ms="<<duration_cast<milliseconds>(checkpoint).count()
             <<" profile_ms="<<duration_cast<milliseconds>(profile).count()<<'\n';
}

bool NativeWrites::poll(bool wait) {
    if (failure) std::rethrow_exception(failure);
    if (!pending.valid()) return true;
    if (!wait && pending.wait_for(Clock::duration::zero())!=std::future_status::ready) return false;
    try {
        auto saved=pending.get();
        if (committed) committed(saved.tick);
        saved.report(true);
        return true;
    } catch (...) {
        // Never reuse a connection or overwrite a journal after a failed write.
        failure=std::current_exception();
        std::cerr<<"Native MySQL periodic save failed\n";
        throw;
    }
}

void NativeWrites::write(bool active,Database* working,Checkpoint copy,int slot,ProfilePublisher::Write journal) {
    if (failure) std::rethrow_exception(failure);
    if (pending.valid()) throw std::logic_error("Overlapping native checkpoints");
    auto job=[working,copy=std::move(copy),slot,journal=std::move(journal)] {
        auto start=Clock::now();
        auto revision=working->revision();
        if (revision==std::numeric_limits<std::int64_t>::max())
            throw std::overflow_error("Checkpoint revision exhausted");
        journal(revision+1,copy.tick);
        auto staged=Clock::now();
        working->save(copy);
        return Receipt{copy.tick,slot,staged-start,Clock::now()-staged};
    };
    if (active) {
        pending=std::async(std::launch::async,[job=std::move(job)]() mutable {
            db::MySqlThread worker;
            // Release the snapshot here, even on implementations that keep
            // the async callable alive until the main thread consumes it.
            auto run=std::move(job);
            return run();
        });
    } else job().report(false);
}

std::optional<Vec3> restingPlace(World const& world,CombatId id,double tolerance) {
    auto const& body=world.body(id);
    auto water=world.map()->water(body.feet);
    bool afloat=water.floating(body.feet) && std::abs(body.velocity.z)<.01 &&
                world.map()->place(body.feet).feet==body.feet;
    if ((!body.grounded && !afloat) || body.ceiling || body.blocked) return {};
    // The next session restores a stationary body from the saved
    // coordinates. Require support on that same layer.
    auto point=afloat ? std::optional{body.feet} : Navigation(world.map()).stand(body.feet);
    if (!point || std::abs(point->z-body.feet.z)>tolerance) return {};
    return point;
}

void endFood(Checkpoint& copy,Combat const& combat) {
    for (auto& [key,profile]:copy.profiles) {
        profile.foodManaRate=0;
        if (profile.foodBonus==std::array<int,5>{}) continue;
        profile.foodBonus={};
        auto& hp=copy.battle.players.at(key).health;
        auto top=combat.damage().maxHealth(profile,combat.levels());
        hp=std::min(hp,double(top));
    }
}

WorldSaves::WorldSaves(World& world,Combat& combat,Checkpoint const& live,Profiles& profiles,Database& db,
                       ProfilePublisher const& publisher)
    : world_(world),combat_(combat),live_(live),profiles_(profiles),db_(db),publisher_(publisher) {
    writes_.committed=[this](std::uint64_t tick) {
        for (auto& [id,kept]:players_) if (kept.player.saved) kept.player.saved(tick);
    };
}

void WorldSaves::enter(CombatId id,Player player) {
    auto& kept=players_[id];
    if (kept.player.documents) throw std::logic_error("Player is saved twice");
    kept.player=std::move(player);
    kept.present=true;
    auto const& at=world_.entity(id);
    kept.place={at.x,at.y,at.z};
    if (!kept.documents) kept.before=profiles_.at(id);
}

ProfilePublisher::Documents WorldSaves::read(sqlite3* staged,CombatId id) const {
    return publisher_.read(staged,profiles_.at(id),world_.entity(id).name);
}

void WorldSaves::look(CombatId id,Kept& kept,bool leaving) const {
    if (!kept.present || (!leaving && !live_.battle.population.participants.contains(id)) ||
        live_.battle.players.at(id).health<=0 || (kept.player.steady && !kept.player.steady())) return;
    if (auto place=restingPlace(world_,id,.001)) kept.place=*place;
}

void WorldSaves::document(Kept& kept) {
    if (!kept.player.documents) return;
    try {
        if (auto now=kept.player.documents()) {
            kept.documents=std::move(now);
            kept.before.reset();
        }
    } catch (std::exception const&) {
        // Their own session finds out and ends. The others are saved all the same.
        std::cerr<<"Native display profile unavailable, keeping the last one\n";
    }
}

void WorldSaves::leave(CombatId id) {
    auto& kept=players_.at(id);
    look(id,kept,true);
    document(kept);
    wanted_=true;
    earliest_={};
}

void WorldSaves::end(CombatId id) {
    auto at=players_.find(id);
    if (at==players_.end()) return;
    auto& kept=at->second;
    look(id,kept);
    kept.player={};
    kept.present=false;
    if (kept.before) {
        // Never got as far as playing. Nobody can have given or taken anything.
        profiles_.at(id)=std::move(*kept.before);
        players_.erase(at);
        return;
    }
    wanted_=true;
    earliest_={};
}

void WorldSaves::request() { wanted_=true; }

void WorldSaves::poll() {
    auto now=Clock::now();
    if (now>=looked_) {
        for (auto& [id,kept]:players_) look(id,kept);
        looked_=now+1s;
    }
    if (writes_.poll(false) && wanted_ && now>=earliest_) {
        save(true);
        earliest_=Clock::now()+3s;
        auto held=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-now);
        std::cerr<<"Native world snapshot tick="<<world_.tick()<<" players="<<players_.size()
                 <<" held_ms="<<held.count()<<'\n';
    }
}

void WorldSaves::finish() {
    writes_.poll(true);
    if (wanted_) save(false);
}

void WorldSaves::save(bool beside) {
    std::vector<ProfilePublisher::Documents> documents;
    for (auto& [id,kept]:players_) {
        look(id,kept);
        document(kept);
        if (kept.documents) documents.push_back(*kept.documents);
    }
    wanted_=false;
    if (documents.empty()) return; // nobody has played yet
    Checkpoint copy{world_.tick(),world_.snapshot(),profiles_,live_.battle};
    for (auto const& [id,kept]:players_) if (kept.before) copy.profiles.at(id)=*kept.before;
    endFood(copy,combat_);
    // Blows that haven't landed and work in progress end, as on leaving.
    copy.battle.pending.clear();
    copy.battle.work.jobs.clear();
    if (!copy.battle.population.participants.empty())
        combat_.encounters().offlineSnapshot(copy.battle,copy.entities);
    for (auto const& [id,kept]:players_) {
        auto place=kept.place;
        auto& vitals=copy.battle.players.at(id);
        if (vitals.health<=0) {
            // The dead come back at their home, as Combat::respawn does it.
            place=vitals.home;
            vitals.health=combat_.damage().maxHealth(copy.profiles.at(id),combat_.levels());
            vitals.mana=100;
            vitals.attackReady=vitals.respawn=vitals.healAt=vitals.manaAt=0;
        }
        auto at=std::ranges::find(copy.entities,id,&Entity::id);
        if (at==copy.entities.end()) throw std::logic_error("A player is missing from the world");
        at->x=place.x; at->y=place.y; at->z=place.z;
    }
    writes_.write(beside,&db_,std::move(copy),0,publisher_.write(std::move(documents)));
}
} // namespace everward
