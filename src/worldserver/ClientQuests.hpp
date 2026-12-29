#pragma once

#include "game/Character.hpp"
#include <deque>
#include <optional>
#include <ostream>

struct sqlite3;

namespace everward {
struct Gateway;

// The native journal is keyed by objective CRC. Presentation ids are only
// valid for the lifetime of one activation of one objective.
class ClientQuests {
public:
    std::optional<std::string> order(sqlite3*, Gateway&, std::string_view type, std::string_view value);
    void refresh(Gateway&);
    void append(std::ostream& out) const { out << fields_; }

private:
    using Key = std::uint32_t;
    using Instance = std::int64_t;
    std::map<Key,Instance> instances_;
    Instance instance(Key);
    Key lookup(Instance) const;
    std::deque<std::string> turned_;
    std::optional<QuestState> previous_;
    std::string fields_;
    int bytes_{};
};
} // namespace everward
