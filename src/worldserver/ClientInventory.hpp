#pragma once

#include "game/Character.hpp"
#include <optional>

struct sqlite3;
namespace everward {
struct Gateway;
struct Presentation;

// The private host retains item display metadata. A native character is
// the sole authority on instance IDs, ownership, progress and quantities.
class ClientInventory {
    std::optional<Character> cache_;
    struct Use { int item; std::int64_t start, until, deaths; };
    std::map<std::string, Use> waits_;
    std::string consume(sqlite3*,Gateway&,std::string const&);
public:
    void refresh(sqlite3*, Gateway&, Presentation&);
    [[nodiscard]] static std::string summary(int slot, Item const&);
    [[nodiscard]] static bool supports(std::string_view action);
    [[nodiscard]] std::optional<std::string> order(sqlite3*, Gateway&, Presentation&,
        std::string_view action, std::string_view type, std::string const& value);
};
} // namespace everward
