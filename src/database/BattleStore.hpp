#pragma once
#include "database/Driver.hpp"

namespace everward::db {
void verifyBattleSchema(Driver&);
void readBattle(Driver&, Checkpoint&);
void checkBattle(Checkpoint const&, Battle const& previous);
void writeBattle(Driver&, Profiles const&, Battle const&, Checkpoint const&);
} // namespace everward::db
