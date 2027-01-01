#pragma once

#include "game/PlayerLook.hpp"
#include "game/PlayerShow.hpp"
#include "game/ShedStream.hpp"

#include <map>
#include <vector>

namespace everward {

// Everybody in the world whom others may see. Each connection keeps its own
// player up to date here and takes it out when it leaves.
struct ShownOne { ShownPlayer now{}; PlayerLook look{}; };
using ShownPlayers=std::map<std::int64_t,ShownOne>;

// The other players one connection sees. One instance per connection, so each
// client gets its own numbers and its own last sent values.
class PlayerViews {
public:
    // Recorded players came into sight and left it at up to 100 m.
    // The wider way out is ours, so nobody flickers at the border.
    static constexpr double sees=100,loses=105;

    // self is the connection's own player and is never shown to itself. Anyone
    // no longer in the list leaves. Call it once per tick.
    void update(ShedStream&,std::int64_t self,Vec3 eye,ShownPlayers const&);
    [[nodiscard]] std::uint16_t interest(std::int64_t id) const; // 0: not in sight
    [[nodiscard]] std::size_t count() const { return seen_.size(); }
private:
    struct Seen { std::int64_t id{}; std::uint16_t interest{}; bool here{}; LookTrace look; PlayerTrace trace; };
    [[nodiscard]] std::uint16_t next(ShedStream const&) const;
    std::vector<Seen> seen_;
};

} // namespace everward
