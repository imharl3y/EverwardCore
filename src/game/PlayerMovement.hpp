#pragma once

#include "game/CameraTrack.hpp"
#include "game/PlayerActions.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <optional>

namespace everward {

// The place a client's character should be at, led by its input. Movement keys
// and actions decide whether the body may move at all and how fast. The camera
// only bounds the drift. The result is a request: ClientMotion, Session and
// PhysicalMap still sweep, support and limit every step, and only their
// position is ever saved.
class PlayerMovement {
public:
    // Camera distances measured in the owner's recordings of the original
    // game. The client chooses them by weapon and stance.
    static constexpr double sheathed=4.,melee=3.,ranged=2.2,aiming=1.,mounted=4.8;
    // An open menu moves the camera back from where it was, and closing it
    // moves it forward again. Seen seven times with this client.
    static constexpr double menuBack=1.;

    // The simulated body supports the height only. Its place never leads.
    struct Context { bool grounded{true}; double riding{}; std::optional<Vec3> body{}; bool blocked{}; };
    // EVERWARD_PLAYER_RUNTIME=1 selects this implementation.
    [[nodiscard]] static bool enabled();

    void begin(Vec3 feet);
    void reset() { started_=false; }
    // Expected distance for the weapon in hand. Turns can still correct it.
    // A guard alone draws the weapon and leaves the camera where it was, seen
    // three times in the real game. The distance then changes with the next use.
    void weapon(double distance,bool drawn=true,bool guardOnly=false);
    // The keys lead and the body was at this place before the record just
    // observed, which its camera shows. That gives the distance of the camera.
    void led(PlayerInputState const&,Vec3 before);
    // The keys stop leading at this place: go on from there.
    void handOver(Vec3 feet);
    // The server moved the character itself, for example by a heavy hit.
    void push(double seconds) { pushed_=std::max(pushed_,seconds); }
    // Returns the feet for this record. An action drives the body by itself.
    Vec3 observe(PlayerInputState const&,bool acting,Context const&);

    [[nodiscard]] bool started() const { return started_; }
    [[nodiscard]] Vec3 feet() const { return feet_; }
    [[nodiscard]] Vec3 velocity() const { return velocity_; }
    // No key, action or fall for long enough. Looking around, menus and other
    // cameras can no longer move the body.
    [[nodiscard]] bool resting() const { return still_>=settle; }
    [[nodiscard]] double cameraDistance() const { return distance_; }
    // The camera distance is being worked out again, after the wheel or because
    // the old one no longer fits.
    [[nodiscard]] bool searching() const { return leading_; }
    [[nodiscard]] int wheelClicks() const { return clicks_; }
    // The camera swings faster than 4 rad/s.
    [[nodiscard]] bool turning() const { return turnRate_>4 || turnRate_<-4; }
    [[nodiscard]] bool distanceVerified() const { return turned_[static_cast<std::size_t>(view_)]; }
    [[nodiscard]] char const* viewName() const;
    // Camera height error found against solid ground, already removed.
    [[nodiscard]] double heightTrim() const { return trim_[riding_]; }
    // After a jump or fall the client may stand on another level than the
    // body. The height is not corrected until both agree again.
    [[nodiscard]] bool levelOpen() const { return levelOpen_; }
    // Last camera evidence and how far the result was from it.
    [[nodiscard]] Vec3 evidence() const { return evidence_; }
    [[nodiscard]] double discrepancy() const { return discrepancy_; }
    // Further than any camera of a menu or shop can be. The client really is
    // elsewhere, so ClientMotion must see it and start its usual correction.
    [[nodiscard]] bool adrift() const { return discrepancy_>beyond; }

    static constexpr double settle=.6;
    // The camera needs this long to change between mounted and on foot.
    static constexpr double settleCamera=1.5;
    // After a wheel click the camera glides for about this long.
    static constexpr double settleZoom=.9;
    static constexpr double beyond=16; // tracking range of ClientMotion

private:
    enum class View { sheathed, normal, aiming };
    void learn(PlayerInputState const&);
    void ground(Context const&,double dt);
    void track(PlayerInputState const&,bool acting,bool riding,bool falling,Context const&,double dt);
    void adopt();
    void settleByHeight(PlayerInputState const&,Context const&,double dt);
    void wide(double seen);
    [[nodiscard]] double expected() const;
    void measure(PlayerInputState const&);
    struct Sample { Vec3 pivot,ray; };

    std::optional<double> guarded_{}; // weapon drawn by a guard, camera not moved yet
    bool menu_{},hasView_{}; // in a menu, view_ is the one before it
    bool started_{},hasRecord_{},exact_{},levelOpen_{},provisional_{},drawn_{true};
    std::uint16_t record_{};
    View view_{View::normal};
    Vec3 feet_{},velocity_{},evidence_{};
    double weapon_{melee},distance_{melee};
    std::array<double,2> trim_{}; // on foot, riding
    // A client whose camera matches none of the recorded distances keeps its
    // own for every view on foot, until a turn says otherwise.
    std::optional<double> rig_{};
    // The wheel adds the same length to every distance, mounted or not.
    double zoom_{},zooming_{};
    bool wheel_{};
    // Runs beside the usual rules and leads while the distance is unknown.
    CameraTrack track_{};
    bool tracked_{},leading_{},wheeled_{}; // wheeled: the wheel was used at all
    double usual_{},odd_{},yaw_{},turnRate_{};
    int clicks_{};
    bool saddle_{};
    double level_{},levelled_{}; // distance shown by the height while standing
    double mountAge_{settleCamera};
    bool riding_{};
    std::array<std::optional<double>,3> known_{}; // seen, by view
    std::array<bool,3> turned_{}; // confirmed by turning the camera
    double still_{settle},airborne_{},pushed_{},age_{},discrepancy_{},pace_{};
    std::deque<Sample> turn_{};
    std::optional<double> vote_{};
    int votes_{};
    double ledSum_{},ledWeight_{}; // camera distance seen while the keys lead
};
} // namespace everward
