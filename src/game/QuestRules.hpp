#pragma once

#include "game/Character.hpp"

#include <filesystem>

namespace everward {

struct QuestTask {
    std::string id, type, name, target, topic, tag;
    int quantity{1}, definition{}, chance{};
    bool stay{};
    // Child indices into the objective's post-order vector.
    std::vector<int> children;
    double x{}, y{}, radius{};
};

struct QuestReward {
    int xp{}, copper{}, standing{}, azoth{}, azothChance{}, tokens{}, reputation{};
    std::map<int,int> items;
};

struct QuestRule {
    std::string id, type, destination, achievement, requiresAchievement;
    int level{};
    bool repeatable{}, abandonable{}, unsupportedReward{};
    std::set<std::string> offers;
    std::vector<QuestTask> tasks;
    QuestReward reward;
};

struct QuestRules {
    explicit QuestRules(std::filesystem::path const& directory);
    std::string identity;
    std::map<std::uint32_t,QuestRule> quests;
    std::map<std::string,std::set<std::string>> families;
    std::vector<int> standing;
    std::map<int,std::string> achievements;
    std::set<int> standingTerritories;
    int azothCap{};
    std::set<int> missionItems;
};

} // namespace everward
