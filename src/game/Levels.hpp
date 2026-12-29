#pragma once

#include "game/Character.hpp"

#include <filesystem>
#include <optional>
#include <vector>

namespace everward {

// Parse the two legacy character_state documents together. Missing systems
// use empty strings. The displayed level always comes from current XP rules.
void readProgress(Character&, std::string const& tradeskillJson, std::string const& attributesJson);

class Levels {
public:
    explicit Levels(std::filesystem::path const& file);

    void validate(Character const&) const;
    [[nodiscard]] int level(Character const&) const; // one-based
    void setLevel(Character&, int displayed) const;
    [[nodiscard]] int unspent(Character const&) const;
    [[nodiscard]] std::optional<std::int64_t> nextExperience(Character const& c) const {
        auto next = static_cast<std::size_t>(level(c));
        if (next == ranks_.size()) return std::nullopt;
        return ranks_.at(next).xp;
    }
    [[nodiscard]] std::int64_t respecCost(Character const&) const;
    // Attribute order: constitution, focus, strength, dexterity, intelligence.
    [[nodiscard]] std::array<int, 5> effective(Character const&) const;
    std::int64_t award(Character&, std::int64_t amount, bool useRested = true) const;
    void spend(Character&, int attribute, int count) const;
    void respec(Character&) const;
    void require(Character const&, Item const&, int slot) const;

private:
    struct Rank {
        std::int64_t xp, resetCost;
        int totalPoints, score;
    };

    std::vector<Rank> ranks_;
    std::map<int, int> slots_, required_, defaultScores_;
    std::map<std::pair<int, int>, std::array<int, 5>> bonuses_;
};

} // namespace everward
