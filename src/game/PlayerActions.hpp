#pragma once

#include "game/Geometry.hpp"
#include "game/PlayerClimb.hpp"

#include <cstdint>
#include <optional>
#include <string_view>

namespace everward {

// What one client input record asks for, without its wire format.
struct PlayerInputState {
    // A state change named by the client. The numbers equal the original
    // server's own-player animation state at the same input record.
    struct Named {
        std::uint16_t state{},upper{};
        std::uint32_t sequence{},upperSequence{};
    };
    std::uint16_t record{};
    double seconds{}; // length of the client frame, 0 if it was not given
    Vec3 camera{};
    double yaw{},pitch{};
    int forward{},right{};
    bool stick{};
    std::uint8_t stance{15}; // bit 0 may run, bit 3 full run speed
    bool sheathedView{},aimView{}; // camera cues held by the client
    bool menu{}; // opens a menu in this record, which lasts as long as sheathedView
    bool zoom{}; // the wheel moves the camera in or out
    bool dodge{},attack{},ability{},block{},jump{};
    bool traversal{},riding{};
    bool dash{},mount{}; // the keys that hurry a mount, and the one that gets on and off
    std::optional<PlayerLedge> ledge{}; // only in the record that starts a step, vault or climb
    bool onGround{true}; // the feet touch something in the client, also in a landing
    bool acting{}; // set in every record while the client is in an action
    std::optional<Named> named{};
    [[nodiscard]] bool moving() const { return forward || right || stick; }
};

enum class PlayerActionKind { none, dodge, attack, ability, traverse, other };
enum class PlayerActionPhase { none, active, startup, contact, recovery };
enum class PlayerActionEnd { none, completed, replaced, lost, cancelled };

[[nodiscard]] std::string_view nameOf(PlayerActionKind);
[[nodiscard]] std::string_view nameOf(PlayerActionPhase);
[[nodiscard]] std::string_view nameOf(PlayerActionEnd);

struct PlayerActionState {
    PlayerActionKind kind{};
    std::uint16_t state{},record{};
    std::uint32_t sequence{};
    std::uint64_t started{}; // world tick at which the server learned of it
    double yaw{};            // facing in the starting record
    bool named{};            // the client gave state and sequence itself
    [[nodiscard]] explicit operator bool() const { return kind!=PlayerActionKind::none; }
};

// Follows the client's own action from its input records. It never starts an
// attack or decides a hit. World ticks are the only clock.
class PlayerActionRuntime {
public:
    // Contact window owned by combat, in world ticks.
    struct Timeline { std::uint64_t contact{},contactEnd{},end{}; };

    void observe(PlayerInputState const&,std::uint64_t tick);
    // Length of a dodge: half a second in 48 of 68 recorded ones, and the
    // same as the stamina rules use.
    static constexpr std::uint64_t dodgeTicks=15;
    // Ends a finished dodge, and an action whose client stopped sending records.
    void step(std::uint64_t tick);
    void cancel(PlayerActionEnd why=PlayerActionEnd::cancelled);
    bool timeline(Timeline const&);

    [[nodiscard]] PlayerActionState const& current() const { return action_; }
    [[nodiscard]] PlayerActionPhase phase(std::uint64_t tick) const;
    [[nodiscard]] std::uint64_t elapsed(std::uint64_t tick) const {
        return action_ && tick>action_.started ? tick-action_.started : 0;
    }
    [[nodiscard]] PlayerActionEnd lastEnd() const { return end_; }
    // The clip moves the body, so held keys are not its direction.
    [[nodiscard]] bool drivesBody() const { return static_cast<bool>(action_); }
    [[nodiscard]] std::uint64_t count() const { return count_; }

private:
    void begin(PlayerActionKind,PlayerInputState const&,std::uint64_t tick);
    PlayerActionState action_{};
    std::optional<Timeline> timeline_{};
    PlayerActionEnd end_{};
    std::uint64_t heard_{},count_{};
    std::uint64_t dodgeAt_{},abilityAt_{},attackAt_{};
    bool acting_{},dodging_{};
};
} // namespace everward
