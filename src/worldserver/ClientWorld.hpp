#pragma once

#include "game/Gathering.hpp"
#include <iosfwd>
#include <optional>

struct sqlite3;
namespace everward {
class Combat;
class Trades;
struct Checkpoint;
struct Gateway;

// Per-link view state only. The simulation owns jobs, rewards and proximity.
class ClientWorld {
public:
    static bool handles(std::string_view order) {
        return order=="gather" || order=="cancel-gather" || order=="loot-look" || order=="pickup" ||
               order=="storage-open" || order=="storage-view" || order=="storage-close" ||
               order=="storage-stock" || order=="storage-list" || order=="deposit" || order=="withdraw" ||
               order=="deposit-class" || order=="withdraw-class" ||
               order=="lore" || order=="lore-read" || order=="chests";
    }
    void init(Gateway&,sqlite3* queue);
    bool hasLore() const { return lore_; }
    void reset() {
        tracks_.clear();
        open_.clear();
        shown_.clear();
        job_=0;
        start_.clear();
        result_.clear();
    }
    std::optional<std::string> act(Gateway&,std::string_view,std::string_view,CombatId,
                                  sqlite3* db=nullptr,std::string_view payload={});
    void append(std::ostream&,World const&,Combat&,Trades const&,Checkpoint const&,CombatId);

private:
    struct Track {
        Vec3 position{}, velocity{};
        CombatId tick{-1}, cooldown{}, attacks{};
    };
    std::map<CombatId,std::string> actors_, places_, items_;
    std::map<int,std::pair<int,std::string>> stockRules_;
    std::map<std::string,CombatId> storageBonus_;
    bool lore_{};
    std::string open_, shown_;
    std::optional<std::string> shed(Gateway&,std::string_view,std::string_view,sqlite3*,std::string_view);
    void storage(std::ostream&,Vec3, Trades const&,Checkpoint const&,CombatId);
    std::map<CombatId,Track> tracks_;
    std::map<CombatId,Vec3> depleted_;
    std::vector<Resource> nodes_;
    std::optional<Vec3> center_;
    CombatId job_{};
    std::string start_, result_;
    void resources(std::ostream&, Vec3, Trades const&, WorkState const&);
    void actors(std::ostream&, World const&, Combat&, Battle const&);
    void gathering(std::ostream&, World const&, Trades const&, Checkpoint const&, CombatId);
    std::string itemName(int definition) const;
};
} // namespace everward
