#pragma once

#include "game/Geometry.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace everward {
class PhysicalMap;
// Where a game client's camera was in one input frame, in metres and radians.
struct ClientView {
    Vec3 camera{};
    double yaw{}, pitch{};
    bool walking{}; // a movement key is held
    int forward{}, right{}; // signed keyboard axes, pre-normalization
    // True only for a decoded input with no movement action. Older
    // position-only reports have no means of distinguishing a look.
    bool lookOnly{};
    // Set by the player runtime. Without it the camera gives the estimate.
    std::optional<Vec3> feet{};
};

// Wait for a fresh camera at the destination after reliable delivery.
class ClientArrival {
    enum class Stage { idle,queued,sent,loading };
    Stage stage_{};
    Vec3 target_{};
    using Clock=std::chrono::steady_clock;
    Clock::time_point delivered_{};
    bool notice_{};
public:
    void begin(Vec3 target) { target_=target; stage_=Stage::queued; notice_=true; }
    bool takeNotice() {
        if (!notice_) return false;
        notice_=false;
        return true;
    }
    bool pending() const { return stage_!=Stage::idle; }
    bool queued() const { return stage_==Stage::queued; }
    Vec3 destination() const { return target_; }
    void sent() { if (queued()) stage_=Stage::sent; }
    bool acknowledge(Clock::time_point now);
    bool confirm(std::span<ClientView const> views,Clock::time_point now);
    bool expire(Clock::time_point now);
};

// Lets the simulated character follow a game client. The client reports its
// camera, so its feet are an estimate and only ever a destination. Speed,
// ground and collision stay with the simulation. A blocked body can
// recover only after the map validates a supported destination.
class ClientMotion {
public:
    using Clock=std::chrono::steady_clock;
    struct Order {
        enum Kind { none, track, stop, correct } kind{};
        Vec3 position{};
        bool animated{};
    };
    // Cumulative forward displacement over a looping locomotion clip.
    // One period includes both contact feet; the final sample ends the loop.
    struct Clip {
        int forward{},right{};
        double period{};
        std::vector<double> distance;
        std::string family{"unarmed"};
        bool sprintOnly{};
        [[nodiscard]] double at(double phase) const;
    };
    void addClip(Clip clip);
    void selectFamily(std::string_view family);
    enum class Mode { ground, jumping, falling, climbing, swimming, riding };
    void locomotion(Mode mode,double ridingSpeed=0);
    [[nodiscard]] Mode mode() const { return mode_; }
    struct Correction {
        Vec3 target{};
        double gap{};
        std::int64_t durationMs{};
        char const* reason{"none"};
    };
    [[nodiscard]] Correction lastCorrection() const { return correction_; }
    struct StopSample { std::int64_t ageMs; double xy,dz,gap; };
    std::optional<StopSample> takeStop() { auto result=sample_; sample_.reset(); return result; }
    void report(std::span<ClientView const> views,Vec3 player,Clock::time_point now);
    void relocated(Clock::time_point now);
    void landed();
    [[nodiscard]] std::optional<Correction> walkingRecovery(Vec3 player,Clock::time_point now,bool obstructed);
    [[nodiscard]] std::optional<Correction> stoppedRecovery(Vec3 player,Clock::time_point now);
    void recoveredStop();
    // Once per world step. A correction is final. The client's reports are
    // ignored while it is still on its way to the simulation's position.
    // Supply ground only for a grounded body with no active vertical sweep.
    [[nodiscard]] Order follow(Vec3 player,bool alive,Clock::time_point now,bool blocked=false,bool gathering=false,
                               bool driveInput=false,bool wedged=false,PhysicalMap const* ground=nullptr);
    [[nodiscard]] double cameraDistance() const { return distance_.value_or(4.); }
    [[nodiscard]] bool accepting(Clock::time_point) const { return !awaiting_ && !dead_; }
    void acknowledge() { awaiting_=false; }
    // Alive again in the same place, so there is nowhere to put the client.
    void helpedUp() { dead_=false; }
    [[nodiscard]] static Vec3 feet(ClientView const&,double distance);
    [[nodiscard]] Vec3 place(ClientView const& v) const { return v.feet.value_or(feet(v,cameraDistance())); }

private:
    std::vector<Clip> clips_{};
    std::string family_{"unarmed"};
    Mode mode_{Mode::ground};
    double ridingSpeed_{};
    Vec3 heading_{};
    int forward_{},right_{};
    double phase_{},speed_{};
    std::optional<Vec3> lastFoot_{};
    Clock::time_point measuredAt_{};
    std::optional<Vec3> stride(Vec3 player);
    // The view distance follows from turns around the same point. A walk or a
    // small step looks different, so movement keys restart the measurement.
    void turn(ClientView const&);
    struct Sample { Vec3 origin, direction; };
    struct Arc {
        std::uint64_t frame;
        double distance, weight;
        Vec3 axis;
        std::uint64_t began;
    };
    std::optional<double> distance_{};
    std::deque<Sample> samples_{};
    std::optional<Arc> pending_{};
    std::uint64_t frame_{};

    std::optional<Vec3> target_{}, sent_{}, high_{};
    std::optional<Vec3> approachingCrest_{};
    Clock::time_point crestAt_{}, reportAt_{};
    std::optional<Clock::time_point> apart_{}, beyondReach_{};
    Correction correction_{};
    Vec3 movedFrom_{};
    struct Release { Clock::time_point at; double yaw,pitch; };
    std::optional<Release> release_{};
    std::optional<Clock::time_point> stopAt_{},wedgedAt_{};
    Clock::time_point nextStopProbe_{};
    struct Sliding {
        Clock::time_point began,last,next;
        double initialGap;
        Vec3 goal;
    };
    std::optional<Sliding> sliding_{};
    std::optional<StopSample> sample_{};
    Vec3 estimate_{},wedgeOrigin_{};
    double lastYaw_{},lastPitch_{};
    Clock::time_point movedAt_{};
    bool awaiting_{};
    bool dead_{}, walking_{}, lookOnly_{};
    bool placed_{}; // the player runtime supplies the feet, gait included
};
} // namespace everward
