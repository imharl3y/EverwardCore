#pragma once
#include <set>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace everward {

// Season 10 includes Rise of the Angry Earth in the base game. This is a
// realm rule for every local player, independent of account age or GM rank.
// Keep ordinary achievements and storefront purchases out of this policy.
struct BundledContent {
    static constexpr int expansionIndex=1484; // javelindata_entitlements
    static constexpr int lastIndex=3539;
    static constexpr auto bundled=[] {
        std::array<std::uint8_t,lastIndex/8+1> bits{};
        bits[expansionIndex/8]=1u<<(expansionIndex%8);
        return bits;
    }();
    static constexpr int achievementIndex=11979;
    static constexpr std::string_view achievement="expansion_2023_unlock";

    static bool unlocked(std::set<std::string> const& earned,std::string const& normalized) {
        return normalized==achievement || earned.contains(normalized);
    }
};

} // namespace everward
