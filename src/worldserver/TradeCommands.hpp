#pragma once
#include "worldserver/Characters.hpp"
#include "game/Trades.hpp"

namespace everward {
bool tradeAction(std::string_view action, int count);
bool tradeCommand(Trades&, Characters&, Checkpoint&, World const&, std::string_view action, std::span<char* const>);
}
