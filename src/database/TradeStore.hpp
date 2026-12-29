#pragma once

#include "database/Driver.hpp"

namespace everward::db {
void verifyTradeSchema(Driver&);
void checkTrades(Checkpoint const&, WorkState const&);
void readTrades(Driver&, Checkpoint&);
void writeTrades(Driver&, Profiles const&, WorkState const&, Checkpoint const&);
}
