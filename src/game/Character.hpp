#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

namespace everward {

// Local trade progression keys use the lower-case ASCII skill name.
constexpr std::uint32_t tradeKey(std::string_view name) {
    std::uint32_t id = 0xffffffffu;
    for (char ch : name) {
        auto byte = static_cast<unsigned char>(ch);
        if (byte >= 'A' && byte <= 'Z') byte += 'a'-'A';
        id ^= byte;
        for (int i = 0; i < 8; ++i) id = (id >> 1) ^ (id & 1 ? 0xedb88320u : 0u);
    }
    return ~id;
}

struct Item {
    std::string instance;
    int definition{}, count{}, durability{}, score{}, flags{};
    std::array<int, 5> perks{};
    std::int64_t x32{};
    // Session-only display metadata. Never write a projected condition back
    // to the character database or change the simulation's wear counter.
    bool unsetCondition{};
    bool operator==(Item const&) const = default;
};

struct Inventory {
    std::map<int, Item> bag, worn, reserve;
    bool operator==(Inventory const&) const = default;
};

struct MasteryState {
    int rank{};
    std::int64_t xp{};
    std::vector<std::uint32_t> bought;
    std::array<std::uint32_t, 3> slots{};
    bool operator==(MasteryState const&) const = default;
};

struct TradeProgress {
    int rank{};
    std::int64_t xp{};
    bool operator==(TradeProgress const&) const = default;
};

struct QuestState {
    std::map<std::uint32_t,std::map<int,int>> active;
    std::set<std::uint32_t> completed;
    std::set<std::string> achievements;
    std::vector<std::uint32_t> pinned;
    std::int64_t azoth{};
    std::map<int,TradeProgress> standing;
    std::vector<int> autopin;
    bool operator==(QuestState const&) const = default;
};

struct Character {
    std::int64_t id{};
    std::string uuid, owner;
    std::int64_t xp{}, currency{};
    std::array<int, 5> spent{};
    bool reset{};
    Inventory inventory;
    std::int64_t rested{};
    std::string accountRef{};
    std::map<std::uint32_t, MasteryState> mastery{};
    std::map<std::uint32_t, TradeProgress> trades{};
    std::set<std::uint32_t> firstCrafts{};
    std::map<std::uint32_t,std::pair<int,std::int64_t>> craftCooldowns{};
    std::map<std::string,std::map<int,Item>> storage{};
    QuestState quests{};
    // Runtime only. Checkpoints strip these and clamp HP to the unbuffed cap.
    std::array<int,5> foodBonus{};
    double foodManaRate{};
    // Versioned server documents share the character checkpoint transaction.
    std::map<std::string,std::string> extensions{};
    bool persistConsumables{}; // runtime capability, never part of a document
    bool operator==(Character const&) const = default;
};

[[nodiscard]] std::string newUuid();
[[nodiscard]] bool validUuid(std::string const& value);
void validateCharacter(Character const& character);

} // namespace everward
