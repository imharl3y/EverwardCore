#pragma once

#include "game/Character.hpp"

#include <bitset>
#include <filesystem>

namespace everward {

void validateInventory(Inventory const& inventory);
[[nodiscard]] Inventory readInventory(std::string const& inventoryJson, std::string const& loadoutsJson);

// Rules operate on the caller's authorized character. The caller enforces level
// and privilege checks. Each edit publishes a complete validated inventory.
class EquipmentRules {
public:
    explicit EquipmentRules(std::filesystem::path const& file);
    [[nodiscard]] int stack(int definition) const {
        auto it = rules_.find(definition);
        return it == rules_.end() ? 0 : it->second.stack;
    }
    [[nodiscard]] int durabilityLimit(Item const& item) const;
    [[nodiscard]] std::bitset<50> slots(int definition) const {
        auto it=rules_.find(definition);
        return it==rules_.end() ? std::bitset<50>{} : it->second.slots;
    }
    [[nodiscard]] std::pair<int,int> condition(Item const& item) const;
    [[nodiscard]] std::array<int,5> visiblePerks(Item const&) const;
    [[nodiscard]] std::uint32_t carryBonus(Inventory const& inventory) const;
    void markUnsetCondition(Inventory& inventory, std::string const& source) const;
    void validate(Inventory const& inventory) const;
    bool initializeLegacyTools(Inventory& inventory, std::string const& source) const;
    void equip(Inventory& inventory, int bag, int slot, std::string const& expected) const;
    void unequip(Inventory& inventory, int slot, std::string const& expected) const;
    void move(Inventory& inventory, int from, int to, int count, std::string const& expected) const;
    void grant(Inventory& inventory, int definition, int count, bool bound=false) const;
    // Complete stack limits without adding equip permissions or changing
    // any of the rules used to validate pre-existing inventory.
    void addStackRules(std::map<int,std::pair<int,int>> const& missing,
                       std::map<std::int64_t,Character> const& loaded = {});

private:
    struct Rule {
        std::bitset<50> slots;
        int stack{}, durability{};
        bool binds{}, artifact{};
    };
    std::map<int, Rule> rules_;
    // Exact instance -> (definition, slot) from before supplemental stack data.
    std::map<std::string,std::pair<int,int>> importedWorn_;
    void publish(Inventory& inventory, Inventory next) const;
};

} // namespace everward
