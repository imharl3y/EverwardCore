#pragma once

#include "game/Dialogue.hpp"
#include "game/Trades.hpp"
#include "worldserver/Characters.hpp"

namespace everward {

bool questAction(std::string_view action, int count);

class QuestCommands {
public:
    QuestCommands(std::filesystem::path const&, World const&, Combat&, Trades&, Checkpoint&);
    void sync();
    Dialogue& dialogue() { return dialogue_; }
    Quests& journal() { return quests_; }
    bool execute(Characters&, std::string_view action, std::span<char* const>);
    void report() const;
private:
    World const& world_;
    Combat& combat_;
    Trades& trades_;
    Checkpoint& state_;
    Quests quests_;
    Dialogue dialogue_;
    std::vector<std::pair<std::string,std::string>> messages_;
};

} // namespace everward
