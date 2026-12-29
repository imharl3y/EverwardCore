#pragma once
#include "database/Database.hpp"

namespace everward {
Checkpoint readSnapshot(std::filesystem::path const& source);
}
