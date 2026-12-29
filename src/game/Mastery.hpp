#pragma once

#include "game/Character.hpp"

#include <filesystem>
#include <span>
#include <utility>

namespace everward {
class TradeSkills;

// One point per weapon rank. IDs are unsigned local table keys. A zero
// weapon pool means the definition has no mastery, a zero slot is empty.
class Mastery {
public:
    explicit Mastery(std::filesystem::path const& directory);
    void read(Character&, std::string const& skillsJson, std::string const& abilitiesJson,
              TradeSkills const* trades = nullptr) const;
    void validate(Character const&) const;
    [[nodiscard]] std::uint32_t poolFor(Item const&) const;
    [[nodiscard]] int unspent(Character const&, std::uint32_t pool) const;
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::string>>
        available(Character const&, std::uint32_t pool) const;
    void buy(Character&, std::uint32_t pool, std::uint32_t node) const;
    int refund(Character&, std::uint32_t pool) const;
    void assign(Character&, std::uint32_t pool, int slot, std::uint32_t node) const;
    void award(Character&, std::uint32_t pool, int amount) const;
    [[nodiscard]] std::string ability(Character const&, std::uint32_t pool, int slot) const;
    [[nodiscard]] std::vector<std::string> upgrades(Character const&, std::uint32_t pool) const;

private:
    struct Node {
        std::string name;
        int side{}, row{};
        std::uint32_t prerequisite{};
        bool active{}, enabled{};
    };
    struct Pool {
        int cap{};
        std::array<int, 2> lastRow{};
        std::map<std::uint32_t, Node> nodes;
        bool buyable(std::span<std::uint32_t const> owned, std::uint32_t key) const;
    };
    std::map<int, std::uint32_t> weapons_;
    std::map<int, int> costs_;
    std::map<int, int> refunds_;
    std::map<std::uint32_t, Pool> pools_;
    MasteryState const& state(Character const&, std::uint32_t pool) const;
};

} // namespace everward
