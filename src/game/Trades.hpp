#pragma once

#include "game/Combat.hpp"
#include "game/Crafting.hpp"
#include "game/Fishing.hpp"
#include "game/Gathering.hpp"
#include "game/Storage.hpp"
#include "game/TradeSkills.hpp"

namespace everward {

class Trades {
public:
    Trades(World const&, std::map<CombatId,Character>&, Battle&, Combat&, std::filesystem::path const&, Combat::Events);
    void sync();
    void attach(Quests& quests) { quests_ = &quests; }
    void tick();
    void requireIdle(CombatId) const;
    bool reserved(CombatId node) const;
    std::uint64_t completedChanges() const { return completedChanges_; }
    GatherPlan gather(CombatId, CombatId node);
    GatherResult const* lastGather(CombatId id) const {
        auto it = lastGather_.find(id);
        return it==lastGather_.end() ? nullptr : &it->second;
    }
    std::filesystem::path const& directory() const { return directory_; }
    void fish(CombatId, double x, double y);
    bool cancel(CombatId);
    CraftResult craft(CombatId, std::string const& station, std::uint32_t recipe, int quantity, std::vector<int> const&);
    void transfer(CombatId, bool deposit, std::string const& town, int slot, int count, std::string const& uuid,
                  ShedTransport const* session=nullptr);
    Storage const& storage() const { return storage_; }
    void addStackRules(std::map<int,std::pair<int,int>> const& missing) { storage_.addStackRules(missing,characters_); }
    Gathering const& gathering() const { return gathering_; }
    Crafting const& crafting() const { return crafting_; }
    void campStands(std::uint64_t id,int tier,Vec3 at) { crafting_.campStands(id,tier,at); }
    void campGone(std::uint64_t id) { crafting_.campGone(id); }
    TradeSkills const& skills() const { return skills_; }
    Fishing const& fishing() const;

private:
    World const& world_;
    std::map<CombatId,Character>& characters_;
    Battle& battle_;
    Combat& combat_;
    std::filesystem::path directory_;
    std::map<CombatId,GatherResult> lastGather_;
    std::uint64_t completedChanges_{};
    Levels levels_;
    TradeSkills skills_;
    Storage storage_;
    Gathering gathering_;
    Crafting crafting_;
    std::optional<Fishing> fishing_;
    Combat::Events emit_;
    Quests* quests_{};
    std::mt19937 random_{std::random_device{}()};
    Vec3 position(CombatId) const;
    void start(CombatId, WorkOrder);
    void publish(Character&&, std::uint32_t skill, std::int64_t xp, std::string const& event = {});
    void finish(CombatId, WorkOrder const&);
};

} // namespace everward
