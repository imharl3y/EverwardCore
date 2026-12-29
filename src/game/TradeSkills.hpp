#pragma once

#include "game/Character.hpp"

#include <filesystem>

namespace everward {

class TradeSkills {
public:
    explicit TradeSkills(std::filesystem::path const& directory);
    [[nodiscard]] bool known(std::uint32_t skill) const { return skills_.contains(skill); }
    [[nodiscard]] std::string name(std::uint32_t skill) const;
    void validate(Character const& c) const;
    // Consumes trade XP and returns only the character XP from completed ranks.
    std::int64_t award(Character& c, std::uint32_t skill, std::int64_t xp) const;
    [[nodiscard]] std::int64_t event(std::string const& name) const;

private:
    struct Step { int cost{}, reward{}; };
    struct Skill {
        std::string name;
        std::uint32_t post{};
        int cap{}, repeatCost{};
        std::vector<Step> steps;
    };
    std::map<std::uint32_t,Skill> skills_;
    std::map<std::string,std::int64_t> events_;
};

} // namespace everward
