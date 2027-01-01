#pragma once

#include "game/Gathering.hpp"
#include "game/ShedTransport.hpp"
#include <functional>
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
    // Reads the files only, so init does not have to.
    void prepare(Trades const& trades,Checkpoint const& state) {
        loadCatalog(trades,state,false);
        prepared_=true;
    }
    void init(Gateway&,sqlite3* queue);
    static StorageReadiness preflight(Trades const&,Checkpoint const&,Character const* selected=nullptr,
                                      ShedTransport::StockRules* loaded=nullptr, std::size_t* masterCount=nullptr);
    // The player runtime places the body, so its velocity says nothing.
    std::function<bool()> walking{};
    void useNativeStorage(bool selector) { nativeStorage_=true; selectorEnabled_=selector; }
    ShedTransport::StockRules const& stockRules() const { return stockRules_; }
    std::size_t masterItems() const { return masterItems_; }
    ShedTransport::Bonuses const& storageBonus() const { return storageBonus_; }
    void validateShed(World const&,Trades const&,Checkpoint const&,CombatId);
    std::string_view placement(CombatId node) const {
        auto it=places_.find(node);
        return it==places_.end() ? std::string_view{} : std::string_view(it->second);
    }
    bool hasLore() const { return lore_; }
    ShedTransport const& shedSelection() const { return shedTransport_; }
    void beginShedView() { shedTransport_.beginView(); }
    void visitSheds(Storage const& storage,SettlementPhases const& phases,std::set<std::uint32_t> const& visited) {
        shedTransport_.visit(storage,phases,visited);
    }
    void foundShrine(std::uint64_t id) { shrines_.insert(id); }
    void saveShrines(sqlite3*,Character const&) const;
    void saveShedVisits(sqlite3*,Storage const&,Character const&) const;
    [[nodiscard]] std::string_view refusal() const { return refusal_; }
    void reset() {
        tracks_.clear();
        shedTransport_=ShedTransport{}; // a new link has its own discovery history
        shrines_.clear();
        job_=0;
        start_.clear();
        result_.clear();
    }
    std::optional<std::string> act(Gateway&,std::string_view,std::string_view,CombatId,
                                  sqlite3* db=nullptr,std::string_view payload={});
    void append(std::ostream&,World const&,Combat&,Trades const&,Checkpoint const&,CombatId);

private:
    void loadCatalog(Trades const&,Checkpoint const&,bool stockOnly);
    bool prepared_{};
    struct Track {
        Vec3 position{}, velocity{};
        CombatId tick{-1}, cooldown{}, attacks{};
    };
    std::map<CombatId,std::string> actors_, places_, items_;
    ShedTransport::StockRules stockRules_;
    std::size_t masterItems_{};
    ShedTransport::Bonuses storageBonus_;
    bool nativeStorage_{}, selectorEnabled_{};
    bool lore_{};
    std::string_view refusal_{};
    ShedTransport shedTransport_;
    std::set<std::uint64_t> shrines_; // found by this character
    std::optional<std::string> shed(Gateway&,std::string_view,std::string_view,sqlite3*,std::string_view);
    void storage(std::ostream&,World const&,Trades const&,Checkpoint const&,CombatId);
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
