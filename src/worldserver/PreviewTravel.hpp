#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

struct sqlite3;

namespace everward {

struct PreviewConstraint : std::runtime_error {
    PreviewConstraint() : std::runtime_error("Preview profile constraint failed") {}
};

// Called in the gateway's private transaction after owner and lease checks.
// A refused request returns no value. Database failures abort the transaction.
std::optional<std::string> previewTravel(sqlite3* queue, std::int64_t character, std::int64_t tick,
                                        std::string_view action, std::string_view type, std::string_view value);

} // namespace everward
