#pragma once

#include "game/Geometry.hpp"
#include "game/Inventory.hpp"
#include "game/Levels.hpp"
#include "game/QuestRules.hpp"

#include <random>
#include <functional>

namespace everward {

struct QuestStep {
    int index{}, count{};
    bool done{};
};

// Only simulation code supplies these events. The client may report a UI
// screen on its own objective component, never a kill, reward or match.
enum class QuestEvent { ScreenOpened, ItemUsed, Interaction, GameEvent, ModeEntered };

// The world validates ownership, life, NPC placement and conversation options.
// This component owns task transitions. All events come from the simulation.
class Quests {
public:
    explicit Quests(std::filesystem::path const& directory);
    [[nodiscard]] QuestRules const& rules() const { return rules_; }
    [[nodiscard]] std::filesystem::path const& directory() const { return directory_; }
    [[nodiscard]] static bool meets(Character const&, std::string_view expression);
    [[nodiscard]] std::string_view blocker(Character const&, std::uint32_t, std::string const& npc) const;
    [[nodiscard]] std::string_view ruleBlocker(std::uint32_t) const;
    [[nodiscard]] bool supportsTask(QuestTask const&) const;
    bool event(Character&, QuestEvent, std::uint32_t target, int count=1) const;
    [[nodiscard]] bool started(Character const&, std::uint32_t quest, std::string const& task) const;
    [[nodiscard]] bool available(Character const&, std::uint32_t quest, std::string const& npc) const;
    [[nodiscard]] bool ready(Character const&, std::uint32_t quest) const;
    [[nodiscard]] std::vector<QuestStep> steps(Character const&, std::uint32_t quest) const;
    void validate(Character const&) const;
    void accept(Character&, std::uint32_t quest, std::string const& npc) const;
    void complete(Character&, std::uint32_t quest, std::string const& npc, int territory = 0) const;
    void initializeGear(std::function<void(Item&)> f) { initialize_=std::move(f); }
    void abandon(Character&, std::uint32_t quest) const;
    void pin(Character&, std::uint32_t quest, bool enabled) const;
    void talk(Character&, std::string const& npc, std::string const& topic = {}) const;
    void refresh(Character&) const;
    void visit(Character&, Vec3) const;
    void killed(Character&, std::string const& base);
    void gathered(Character&, std::string const& resource);
    void crafted(Character&, std::string const& recipe, int count) const;
    void died(Character&) const;

private:
    std::filesystem::path directory_;
    QuestRules rules_;
    EquipmentRules equipment_;
    std::function<void(Item&)> initialize_;
    Levels levels_;
    std::mt19937 rng_{std::random_device{}()};
    std::set<std::uint32_t> supported_;
    std::map<std::uint32_t,std::string> blocked_;
    std::set<int> rewards_;
    void settle(Character&, std::uint32_t accepting = 0) const;
    void drops(Character&, std::string const&, bool gather);
};

} // namespace everward
