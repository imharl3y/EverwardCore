#pragma once

#include "game/PlayerSim.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace everward {

// What a player's body does, as the game numbers it: 26 run, 27 walk or stop,
// 31 idle, 14 jump, 13 fall, 12 landing, 7 dodge, 11 vault or climb, 6 swim,
// 5 out of the water.
struct ShownState {
    std::uint16_t number{31},started{}; // started: the record in which the state began
    std::uint32_t clip{1081};
    float seconds{};                    // of the clip, the record it began in included. The game adds floats too
    // The same for the upper body: 45 nothing, 44 drawing or putting away, 37 guard.
    struct Upper { std::uint16_t number{45},started{1}; std::uint32_t clip{}; float seconds{}; } upper{};
    // A flinch or the recoil of a guard, over both. 0: none.
    struct Hit { std::uint16_t number{},started{}; std::uint32_t clip{}; float seconds{}; } hit{};
    // The pose of an aim, between the upper body and a flinch: 46. 0: none.
    struct Pose { std::uint16_t number{},started{}; std::uint32_t clip{}; float seconds{}; } pose{};
};

// Follows the simulation of one player and names its state for everybody else.
// The numbers of the clips were read in recordings of the original server.
// binary16, as the game writes short times.
[[nodiscard]] std::uint16_t halfFloat(double seconds);

class PlayerShow {
public:
    // After PlayerSim::apply() with the same input. weapon is the answer of
    // WorldEntry::family(). Any other word moves like empty hands.
    ShownState const& observe(PlayerSim const&,PlayerSimInput const&,std::string_view weapon);
    // A state the client named itself, for what the keys do not lead.
    // again: it starts anew even when the last one was the same.
    ShownState const& named(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip,bool again=false);
    // The state goes on, whatever it is.
    ShownState const& lasts(double seconds) { state_.seconds+=static_cast<float>(seconds); return state_; }
    // Block held up, in both layers. Weapons without a guard only walk or stand.
    ShownState const& guards(std::uint16_t record,double seconds,std::string_view weapon,bool moving);
    // On the ground without health: falling over, then lying. Nothing plays in the upper body.
    ShownState const& falls(std::uint16_t record,double seconds,bool lies);
    ShownState const& rises(std::uint16_t record,double seconds); // helped up
    // Standing with this weapon in the hands.
    ShownState const& stands(std::uint16_t record,double seconds,std::string_view weapon);
    [[nodiscard]] ShownState const& state() const { return state_; }
    [[nodiscard]] bool grounded() const { return state_.number!=13 && state_.number!=14 && state_.number!=11 && state_.number!=7 && state_.number!=swimming; }
    [[nodiscard]] bool guarding() const { return state_.upper.number==guardState; }

    static constexpr std::uint16_t handState=44,guardState=37,handRest=45,fallen=1,swimming=6,surfacing=5;
    static constexpr std::uint32_t falling=2128,rising=1515; // clips of that state
    struct HandClip { std::uint32_t clip{}; double seconds{}; };
    // 0 where there is none.
    [[nodiscard]] static HandClip drawClip(std::string_view weapon);
    [[nodiscard]] static HandClip stowClip(std::string_view weapon);
    [[nodiscard]] static std::uint32_t strikeClip(std::string_view weapon); // the first light strike
    [[nodiscard]] static std::uint32_t gatherClip(int tool); // work with the tool of this slot, 0 without one
    void hand(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip);
    // Legs of an aim instead of those of the weapon. 0: the weapon's own.
    void legs(std::uint16_t still,std::uint16_t walk) { still_=still; walk_=walk; }
    void poses(std::uint16_t record,double seconds,std::uint32_t clip); // 0: no aim
    void handLasts(double seconds) { state_.upper.seconds+=static_cast<float>(seconds); }
    // To the chest in water the free upper body has clips of its own.
    void wades(double seconds,bool deep,bool moving);
    // In deep water. The upper body has no state of its own there.
    ShownState const& swims(std::uint16_t record,double seconds,bool moving);
    void handRests(std::uint16_t record) { if (state_.upper.number!=handRest) state_.upper={handRest,record,0,0}; }
    void reset() { *this={}; }
private:
    void frees(std::uint16_t record) { if (guarding() || !state_.upper.number) handRests(record); }
    void enter(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip,bool again=false);
    ShownState state_{};
    bool running_{};   // the start clip is over, or there was none
    double landing_{}; // seconds this landing still shows
    double top_{};     // highest place since the feet left the ground
    std::uint8_t acts_{};
    std::uint16_t still_{},walk_{};
    bool down_{true};  // the feet were on the ground after the last record
};

// One player after one record, for the players around.
struct ShownPlayer {
    std::uint16_t record{};
    std::uint64_t clock{}; // microseconds since the epoch of the game's clock, when the record was used
    Vec3 place{};
    double facing{},yaw{},pitch{};
    ShownState state{};
    std::uint8_t stance{15},teleport{1};
    bool onGround{true};
};

// Writes fragment 11 of one player for one observer. The first one is complete,
// each later one names what changed since the one before. The stream must be
// ordered and without loss, so skip a record while the last one still waits.
class PlayerTrace {
public:
    using Buffer=std::array<std::uint8_t,160>;
    // The fragment without its slot and type. Empty for a record already sent.
    [[nodiscard]] std::span<std::uint8_t const> write(ShownPlayer const&,Buffer&);
    void reset() { *this={}; }
private:
    bool begun_{};
    std::uint16_t record_{},offset_{};
    std::uint64_t anchor_{};
    double x_{},y_{},z_{};              // the whole place the offsets count from
    std::array<std::uint8_t,3> near_{};
    std::array<std::uint8_t,4> facing_{},look_{};
    double since_{},upperSince_{},poseSince_{}; // the same for the time of the state, the upper body and the pose
    ShownState state_{};
    std::uint8_t teleport_{},bits_{},moreBits_{};
};

} // namespace everward
