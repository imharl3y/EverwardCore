#pragma once

#include "game/PlayerAim.hpp"
#include "game/PlayerLead.hpp"
#include "game/PlayerLook.hpp"
#include "game/PlayerShow.hpp"

#include <cstdint>
#include <string_view>

namespace everward {

// Names, record by record, what one player's body does, for everybody around:
// walking, jumps, dodges, climbs, guards, rides, strikes and abilities.
// While the keys lead, their simulation tells. While the camera leads, a
// simulation of its own follows the same keys, only to choose the clip: the
// place others see never comes from it. Actions the client names itself pass
// on as they are.
class PlayerMirror {
public:
    struct Now {
        Vec3 body{};            // where the server has the player
        double speed{};         // m/s over the ground
        bool allowed{true};     // alive and in control
        PlayerLook::Fate fate{};
        std::string_view weapon{}; // WorldEntry::family(), empty for empty hands
        bool stowing{};         // the hand is putting it away
        std::uint16_t ability{};// clip of an ability used since the last record
        PlayerHand hand{};
        PlayerDodge dodge{};
        PhysicalMap const* map{};
        std::uint32_t gather{}; // clip of the work on a resource, while it goes on
    };
    ShownState const& observe(PlayerInputState const&,PlayerLead const*,Now const&);
    [[nodiscard]] ShownState const& state() const { return show_.state(); }
    void reset() { *this={}; }

    // Ours, not of the original server.
    static constexpr double apart=1;      // m the own simulation may be off the body
    static constexpr double actsLate=.3;  // s until the client says it acts
    static constexpr double gallops=9.2,slows=8.9; // m/s, read off three rides
private:
    enum class Ride : std::uint8_t { none,mounting,rides,leaves };
    void restart(PlayerInputState const&,Now const&);
    void walks(PlayerInputState const&,PlayerLead const*,Now const&);
    void rides(PlayerInputState const&,Now const&);
    void hands(PlayerInputState const&,Now const&);

    PlayerShow show_{};
    PlayerSim own_{};
    PlayerAim aim_{};
    PlayerAim::Shown aims_{};
    std::string_view weapon_{};
    double struck_{},handFor_{},mounts_{},rideFor_{};
    Ride ride_{};
    bool known_{};    // own_ goes on from the last record
    bool deep_{};     // wades to the chest
    bool led_{},acts_{},gathers_{},attack_{},stowing_{},mountKey_{},fast_{};
};

} // namespace everward
