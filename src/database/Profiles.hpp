#pragma once
#include "database/Driver.hpp"

namespace everward::db {

void verifyProfileSchema(Driver& driver);
Profiles readProfiles(Driver& driver);
void checkProfiles(Checkpoint const& state, Profiles const& previous);
void writeProfiles(Driver& driver, Profiles const& previous, Profiles const& current);

} // namespace everward::db
