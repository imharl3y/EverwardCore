#pragma once

#include "game/Quests.hpp"

namespace everward {

struct Speaker {
    std::string npc, name;
    Vec3 position;
    int territory{};
    double reach{};
};

struct Topic {
    std::string id, prompt, response, unlock;
};

struct Conversation {
    std::vector<std::string> lines;
    std::vector<Topic> topics;
    std::set<std::uint32_t> offers;
};

// The character's current position and progress determine the available
// conversations on every interaction. No cached menu authorizes a choice.
class Dialogue {
public:
    explicit Dialogue(std::filesystem::path const& directory);
    [[nodiscard]] std::string const& population() const { return population_; }
    [[nodiscard]] std::vector<Speaker> nearby(Vec3, double radius) const;
    [[nodiscard]] Speaker const& require(Vec3, std::string const& npc) const;
    [[nodiscard]] bool placed(std::string const& npc) const { return placed_.contains(npc); }
    [[nodiscard]] bool definesTopic(std::string const& npc,std::uint32_t topic) const;
    [[nodiscard]] Conversation view(Character const&, int level, Quests const&, Vec3, std::string const& npc) const;
    Topic choose(Character&, int level, Quests const&, Vec3, std::string const& npc, std::string const& topic) const;

private:
    struct Option {
        Topic topic;
        int level;
        std::string achievement;
    };
    struct State {
        std::string npc, line, achievement, task;
        int level{};
        std::uint32_t completed{}, active{};
        std::vector<Option> options;
        std::set<std::uint32_t> offers;
    };
    std::string population_;
    std::set<std::string> placed_;
    std::map<int,Speaker> speakers_;
    std::map<int,State> states_;
};

} // namespace everward
