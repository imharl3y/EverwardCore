#pragma once

#include "game/ShedStream.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace everward {

// What others see of a player besides the movement.
struct PlayerLook {
    using Id=std::array<std::uint8_t,16>;
    enum class Fate : std::uint8_t { alive,dead,down }; // as the game counts them
    struct Piece {
        int slot{};
        std::int64_t definition{}; // 0: nothing worn there
        std::uint32_t x32{};
        bool operator==(Piece const&) const=default;
    };
    // These stay as they are for a whole stay in the world.
    Id body{},character{},world{};
    std::string name{};
    std::uint64_t account{};
    std::array<std::uint8_t,12> appearance{};
    // These change.
    unsigned level{}; // counted from 0
    std::uint32_t mount{};
    bool riding{};
    double health{},baseHealth{},maxHealth{};
    Fate fate{};
    bool spared{};            // just went down or getting up, nobody can hurt them
    std::uint64_t since{};    // when this life, or the end of it, began, on the game's clock. 0: with the first look
    bool blocking{};
    std::vector<std::pair<std::uint16_t,std::uint8_t>> effects{}; // number and stacks, in order
    std::vector<Piece> worn{}; // always the same slots in the same order
    std::uint64_t sheathed{},attached{},active{}; // a bit per slot
};

// Writes the look of one player for one observer: everything once, then what
// changed. The groups and fields are those of recorded births of other players.
class LookTrace {
public:
    // time: nanoseconds of the game's clock.
    void birth(PlayerLook const&,std::uint64_t time,std::uint16_t interest,WorldUpdates&);
    // Only while nothing for this player waits in the updates.
    void changes(PlayerLook const&,std::uint16_t interest,WorldUpdates&);
private:
    PlayerLook sent_{};
    bool hurt_{}; // told that the last change of health was a hurt
    unsigned sequence_{3};
};

} // namespace everward
