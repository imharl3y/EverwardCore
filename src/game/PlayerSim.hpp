#pragma once

#include "game/Movement.hpp"
#include "game/PlayerClimb.hpp"
#include "game/PlayerDodge.hpp"
#include "game/PlayerStrike.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace everward {

// One client record as the walker needs it. forward and right are the keys, -1 to 1.
struct PlayerSimInput {
    std::uint16_t record{};
    double seconds{}; // the record's own frame time
    double yaw{};
    int forward{},right{};
    bool aim{},jump{},dodge{}; // the last two as long as the key is down
    bool block{},attack{};     // the press of a guard, and the attack button while it is down
    // Input byte b08: bit 0 may run, bit 3 full run speed.
    std::uint8_t stance{15};
    // What the server itself knows and the keys do not say.
    double haste{1};       // speed effects on the run
    double pace{};         // forced walking speed in m/s, 0 for none
    bool faceMotion{};     // the setting where the body faces the way it runs
    PlayerDodge offer{};   // the dodge a press would start now
    PlayerHand hand{};     // what block and attack do with the weapon in hand
    std::array<PlayerNear,8> around{}; // who stands around a player who strikes
    std::size_t arounds{};
    std::optional<PlayerLedge> ledge{}; // the obstacle a step, vault or climb starts at in this record
};

// Walks one player from the keys, the view and the frame time of each record,
// as the original server did. Speeds and curves come from recordings of that
// server (docs/MOVEMENT-REWORK.md). One instance per player, a plain value:
// no allocation of its own, no files, no knowledge of the network. Of the
// attacks only some strikes are in here, see takes().
class PlayerSim {
public:
    // Along the ground, m/s. All but the last equal a clip in the game files.
    static constexpr double run=5.5,back=4.,aimed=1.65,mayNotRun=3.25;
    // Steady speed in water to the knees and deeper, 155 records. The file says 2.5.
    static constexpr double wade=2.75;
    static constexpr double swim=3;
    static constexpr double guarded=2.; // the same in every direction, four weapons

    struct Result {
        std::uint16_t record{};
        Vec3 place,velocity;
        bool grounded{true};
        bool applied{};  // false: a repeated or older record changed nothing
        bool blocked{};  // something solid held or turned this step
        bool mapped{true}; // false: no usable ground here, the keys alone moved the body on a level
        int skipped{};   // records missing before this one, not made up for
    };
    struct Stamp { std::uint16_t record{}; Vec3 place; };

    // Stands still at a place. The first record after this may have any number,
    // so call it for every new session, level and teleport. Lower numbers are
    // refused otherwise.
    void begin(Vec3 place);
    // Takes over a body already moving, for example after an action. Off the
    // ground it goes on falling at velocity.z.
    void begin(Vec3 place,Vec3 velocity,double yaw,bool grounded);
    // A correction or push by the server. The motion goes on, and so does a
    // fall with its landing. For a teleport use begin().
    void moveTo(Vec3 place);
    // The map must be the one of the player's level. Without a map there is no
    // jump. When a result is not mapped, the caller should not rely on it.
    Result apply(PlayerSimInput const&,PhysicalMap const* map=nullptr);

    [[nodiscard]] Result const& latest() const { return latest_; }
    [[nodiscard]] double facing() const { return facing_; }
    [[nodiscard]] bool dodging() const { return dodge_.on; }
    [[nodiscard]] bool climbing() const { return climb_.clip; }
    // What the body does after the last record, for showing it to others.
    enum class Motion : std::uint8_t { idle,run,walk,longStop,shortStop,jump,fall,landing,dodge,climb };
    [[nodiscard]] Motion motion() const;
    // Counts jumps, dodges and climbs, so two in a row can be told apart.
    [[nodiscard]] std::uint8_t acts() const { return acts_; }
    [[nodiscard]] int dodgeSide() const { return dodge_.side; } // ahead, back, left, right
    [[nodiscard]] PlayerDodge::Kind dodgeKind() const { return dodge_.offer.kind; }
    [[nodiscard]] PlayerClimb const* climbClip() const { return climb_.clip; }
    [[nodiscard]] bool wading() const { return wading_; }
    // Deep water by the client's rules for swimming. Off: the body floats as others do.
    void swims(bool on) { swims_=on; }
    [[nodiscard]] bool swimming() const { return swims_ && swimming_; }
    // Getting out of the water, before the run starts again.
    static constexpr double surfaces=.5333; // s, 16 records and the game file
    static constexpr double surfaceSpeed=2.35; // m/s, one recorded
    [[nodiscard]] bool guarding() const { return guard_.on; }
    // From the attack key to the end of the strike.
    [[nodiscard]] bool striking() const { return strike_.move!=PlayerStrike::Move::none; }
    // The strike that plays, or that a release of the button would start.
    [[nodiscard]] PlayerStrike::Move strikeMove() const { return strike_.move; }
    // Is what the keys of this record do known in here? Otherwise it must not
    // be applied: some heavy strikes, and most ways out of one, are not.
    [[nodiscard]] bool takes(PlayerSimInput const&) const;
    // The body to hand the world with the place, so both rest on the same edges.
    [[nodiscard]] Stature stature() const;
    // Is the named obstacle one the body can be at? Otherwise the record must
    // not be applied: where the body goes is not known then.
    [[nodiscard]] bool reaches(PlayerLedge const&) const;
    // Place after one of the last records, as many as the client keeps itself.
    static constexpr std::size_t kept=60;
    [[nodiscard]] std::optional<Vec3> at(std::uint16_t record) const;

private:
    enum class Mode : std::uint8_t { idle,run,walk,stop,restart,about };
    struct Want { double forward{},right{},speed{}; bool any{},walk{}; };
    [[nodiscard]] Want want(PlayerSimInput const&) const;
    void steer(PlayerSimInput const&,double seconds);
    void running(PlayerSimInput const&,Want const&,double seconds);
    void turnAbout(PlayerSimInput const&,double seconds);
    bool wades(PlayerSimInput const&,Want const&,double seconds);
    void paddle(PlayerSimInput const&,double seconds);
    void surface(PlayerSimInput const&,double seconds);
    void sound(PhysicalMap const&);
    void toward(double forward,double right,double most);
    void turn(double yaw,double seconds);
    void land(PlayerSimInput const&,double height,double seconds);
    void step(PlayerSimInput const&,PhysicalMap const*,double seconds);
    void move(PlayerSimInput const&,PhysicalMap const&,double seconds);
    void ground(PhysicalMap const&,double seconds);
    void slip(PhysicalMap const&,double seconds);
    void drift(PlayerSimInput const&,double seconds,double most);
    void launch(PlayerSimInput const&);
    void fly(PlayerSimInput const&,double seconds);
    void settle(PlayerSimInput const&);
    void touchDown(PlayerSimInput const&);
    void setWay(double x,double y);
    void dodges(PlayerSimInput const&,bool pressed,double seconds);
    void roll(PlayerSimInput const&,PhysicalMap const*,double seconds);
    void rollOut(PlayerSimInput const&,double seconds);
    void guard(PlayerSimInput const&,bool fresh,double seconds);
    void startStrike(PlayerSimInput const&);
    void strike(PlayerSimInput const&,double seconds);
    [[nodiscard]] bool footed() const;
    // Who a strike is drawn to. Empty with known set: nobody. Not known: not clear.
    struct Drawn { PlayerNear const* to{}; bool known{true}; };
    [[nodiscard]] Drawn drawn(PlayerSimInput const&,PlayerStrike::Move,double facing,double spare) const;
    bool pulls(PlayerSimInput const&,PlayerPull const&,double before,double seconds);
    [[nodiscard]] bool touches(PlayerSimInput const&,double x,double y) const;
    void startClimb(PlayerLedge const&,double seconds);
    void climb(PhysicalMap const*,double seconds);
    void climbOut(PlayerSimInput const&,double seconds);
    [[nodiscard]] bool high(PhysicalMap const&,double seconds,double drop) const;
    bool free(PhysicalMap const&);
    [[nodiscard]] Vec3 heading() const;

    Result latest_;
    bool narrow_{};                  // the full width did not fit here
    std::array<Stamp,kept> history_{};
    std::size_t count_{};
    double forward_{},right_{};      // speed in the body's own directions
    double facing_{},age_{},slowing_{};
    double keyForward_{},keyRight_{};
    double aboutRight_{};             // side and share of the full speed of a turn about
    struct { double forward{},right{},seconds{},part{1}; } blend_;
    Mode mode_{Mode::idle};
    std::uint8_t acts_{};
    bool started_{},fresh_{true},takenOver_{},backing_{},fromBack_{},steered_{};
    double air_{},jump_{-1};         // seconds off the ground, seconds since the jump key
    double leapt_{},in_{};           // the same to the landing, and the record before
    bool brushed_{},sinks_{};        // the jump met a solid; it landed just above the ground
    // A jump: over the ground momentum_ and hand_ add up to the speed.
    struct { double x{},y{}; } momentum_,hand_;
    double wanted_{},handSize_{};    // heading of the keys at the last record, m/s
    double loose_{};                 // s without keys in this jump
    bool keyed_{};                   // a key down ever since the jump key
    bool standing_{},slow_{},free_{};// jumped from rest, from a slow run, feet have left
    double landing_{-1};             // seconds left of a jump's landing, below 0 for none
    bool settled_{};                 // the keys at the touch have been looked at
    double wait_{};                  // seconds until the next jump may start
    bool asked_{};                   // a jump key waits for that
    double held_{};                  // seconds a run has made no way
    double recover_{-1};             // seconds since the run after a jump began
    double airFrom_{};               // height the feet left
    double fallSpeed_{},sinking_{};  // m/s, up is positive in the first and down in the second
    double slide_{};                 // m/s, how fast a body past an edge goes down by now
    double nextKeep_{-1};  // share of the speed left in the record after a landing
    bool jumpHeld_{},dodgeHeld_{},attackHeld_{},swimming_{};
    // A guard: how long it is up, and whether the press for it was refused.
    struct { bool on{},released{},refused{}; double time{}; } guard_;
    // A strike: first the button is down, then the clip plays. x and y are
    // what is left of the run before it, m/s in the world.
    struct {
        PlayerHand::Strike kind{};
        PlayerStrike::Move move{};
        bool released{},queued{}; // queued: pressed again, the next one follows
        double time{},x{},y{};
        bool looked{},pulled{};   // for a target, once, and whether there was one
        double pulledAt{};        // since when
        double atX{},atY{};       // where that was last
    } strike_;
    // A dodge: which clip, how much of it has played, the keys of its start
    // and the last ones held in it.
    struct {
        bool on{},asked{},chained{};
        int side{},startForward{},startRight{},forward{},right{};
        double time{},clip{};
        PlayerDodge offer{};
    } dodge_;
    // A step, vault or climb: the clip, how long it has played, the way to go
    // before it fits and what makes its height that of the obstacle.
    struct {
        PlayerClimb const* clip{};
        bool step{};
        double time{},x{},y{},pullX{},pullY{},pullUp{},pull{};
        double edge{},stretch{1},scale{1};
    } climb_;
    bool rolled_{};                  // this run or walk came straight out of a dodge
    bool vaulted_{};                 // in the air after a vault that ended without a key
    bool dashed_{};                  // and so did the stop after it
    bool wading_{};                  // on the ground in water deep enough to slow a run
    bool swims_{};
    bool swam_{};                    // at the end of the last record
    double leaves_{};                // seconds left of getting out of the water
    double waded_{-1};               // seconds a run has been in it, below 0 for none
    double ashore_{-1};              // seconds the slow run goes on after that, below 0 for none
    double rested_{-1};            // seconds since a body at rest looked at the map
};

} // namespace everward
