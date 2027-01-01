#pragma once

#include "game/Character.hpp"
#include <array>
#include <span>
#include <deque>
#include <optional>
#include <ostream>

struct sqlite3;

namespace everward {
struct Gateway;
struct NativeInteraction;
class WorldUpdates;
class WorldEntry;
class ShedStream;

// The native journal is keyed by objective CRC. Presentation ids are only
// valid for the lifetime of one activation of one objective.
class ClientQuests {
public:
    std::optional<std::string> order(sqlite3*, Gateway&, std::string_view type, std::string_view value);
    void refresh(Gateway&);
    void append(std::ostream& out) const { out << fields_; }
#ifdef EVERWARD_NATIVE_TRANSPORT
    using Commit=std::array<std::uint8_t,32>;
    bool npc(sqlite3*,Gateway&,NativeInteraction const&);
    bool held(std::optional<Commit> const&);
    bool cancel(std::span<std::uint8_t const>);
    bool receive(sqlite3*,Gateway&,unsigned,std::span<std::uint8_t const>,std::uint64_t,std::uint64_t,
                 bool& rejectedConversation);
    [[nodiscard]] bool changedTasks(QuestState const& q) const {
        return !q.active.empty() && (!sent_ || q.active!=sent_->active);
    }
    void publish(Gateway&,WorldUpdates&,WorldEntry&,ShedStream&);
#endif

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
#ifdef EVERWARD_NATIVE_TRANSPORT
    std::optional<Commit> speakerKey_;
    std::string speaker_;
    std::set<Key> topics_;
    bool pinRequest_{};
    std::uint32_t sequence_{3};
    std::uint64_t followUp_{};
    std::int64_t xp_{-1},rested_{-1};
    int level_{};
    std::optional<QuestState> sent_;
    std::vector<std::uint8_t> turnIn_;
#endif
};
} // namespace everward
