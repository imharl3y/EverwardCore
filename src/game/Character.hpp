#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace everward {

struct Item {
    std::string instance;
    int definition{}, count{}, durability{}, score{}, flags{};
    std::array<int, 5> perks{};
    std::int64_t x32{};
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
    bool operator==(Character const&) const = default;
};

[[nodiscard]] std::string newUuid();
[[nodiscard]] bool validUuid(std::string const& value);
void validateCharacter(Character const& character);

} // namespace everward
