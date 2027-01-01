#pragma once

#include "game/Crafting.hpp"
#include <iosfwd>
#include <optional>
#include <string_view>

struct sqlite3;

namespace everward {
struct Gateway;
struct Presentation;

// Session-local intent only. Nothing is charged until the authoritative
// trade system validates and publishes the entire result.
class ClientCraft {
public:
    std::optional<std::string> order(sqlite3*, Gateway&, Presentation&, std::string_view action,
                                     std::string_view type, std::string_view value);
    bool busy() const { return state_==State::crafting; }
    bool completed() const { return state_==State::completed; }
    CraftResult const& result() const { return result_; }
    void begin(Gateway&,Presentation&,std::string station,CraftOrder intent);
    void cancel() { if (busy()) state_=State::cancelled; }
    void refresh(Gateway&);
    void append(std::ostream&, Character const&, Crafting const&) const;

private:
    enum class State { idle, crafting, completed, cancelled };
    State state_{State::idle};
    std::uint64_t id_{}, start_{}, end_{};
    std::uint32_t recipe_{};
    std::string station_, name_;
    int quantity_{};
    std::vector<int> choices_;
    CraftResult result_{};
    std::string status() const;
};
} // namespace everward
