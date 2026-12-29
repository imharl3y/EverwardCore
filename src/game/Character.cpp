#include "game/Character.hpp"
#include "game/Inventory.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace everward {
constexpr std::string_view hex = "0123456789abcdef";

bool validUuid(std::string const& s) {
    if (s.size() != 36 || s == "00000000-0000-0000-0000-000000000000") return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? s[i] != '-' : hex.find(s[i]) == hex.npos) return false;
    }
    return true;
}
// Instance identifiers convey no authority. Ownership is checked independently.
std::string newUuid() {
    unsigned char bytes[16]{};
    sqlite3_randomness(16, bytes);
    bytes[6] = (bytes[6] & 15) | 0x40;
    bytes[8] = (bytes[8] & 63) | 0x80;
    std::string out;
    out.reserve(36);
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
        out += hex[bytes[i] >> 4];
        out += hex[bytes[i] & 15];
    }
    return out;
}

void validateCharacter(Character const& c) {
    if (c.id <= 0 || !validUuid(c.uuid) || c.owner.empty() || c.owner.size() > 32 ||
        c.owner.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") != c.owner.npos)
        throw std::invalid_argument("Invalid character identity");
    if (c.accountRef.empty() || c.accountRef.size() > 40 ||
        c.accountRef.find_first_not_of("0123456789:") != c.accountRef.npos)
        throw std::invalid_argument("Invalid account binding");
    if (c.xp < 0 || c.rested < 0 || c.currency < 0 ||
        std::ranges::any_of(c.spent, [](int n) { return n < 0 || n > 495; }))
        throw std::invalid_argument("Invalid saved character progress");
    validateInventory(c.inventory);
}
} // namespace everward
