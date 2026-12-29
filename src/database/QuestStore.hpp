#pragma once

#include "database/Driver.hpp"

namespace everward::db {
void verifyQuestSchema(Driver&);
void readQuests(Driver&, Checkpoint&);
void checkQuests(Checkpoint const&, Profiles const&, std::string const& previousCatalog);
void writeQuests(Driver&, Profiles const&, std::string const& previousCatalog, Checkpoint const&);
}
