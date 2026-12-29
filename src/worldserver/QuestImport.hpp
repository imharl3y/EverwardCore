#pragma once

#include "game/QuestRules.hpp"

namespace everward {

void readQuestProgress(Character&, std::string const& objectives, QuestRules const* rules = nullptr);
void readQuestCurrencies(Character&, std::string const& tradeskill);

} // namespace everward
