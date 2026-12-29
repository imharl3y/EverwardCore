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
    void validate(Inventory const& inventory) const;
    void equip(Inventory& inventory, int bag, int slot, std::string const& expected) const;
    void unequip(Inventory& inventory, int slot, std::string const& expected) const;
    void move(Inventory& inventory, int from, int to, int count, std::string const& expected) const;
    void grant(Inventory& inventory, int definition, int count) const;

private:
    struct Rule {
        std::bitset<50> slots;
        int stack{}, durability{};
        bool binds{}, artifact{};
    };
    std::map<int, Rule> rules_;
    void publish(Inventory& inventory, Inventory next) const;
};

} // namespace everward
