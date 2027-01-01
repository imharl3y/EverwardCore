#pragma once

#include "game/PlayerActions.hpp"

#include <array>
#include <cmath>
#include <optional>
#include <string_view>

namespace everward {

// The place after one input record, sent with that record's own number. The
// game compares it with the place it stored under the same number.
struct PlaceReply {
    std::uint16_t record{};
    Vec3 place{};
};

// A short test with the real client, off unless EVERWARD_REPLY_PROBE is set.
// The player stands still while the server names places beside them. The
// camera follows the body, so it shows whether the game moved it. Places are
// fixed at the start: one read from the camera would run ahead of the player.
class ReplyProbe {
public:
    enum class Phase { waiting, anchor, settling, before, held, right, back, left, home, done };
    static constexpr double shift=.6;      // under the 1 m the game would apply at once
    static constexpr double still=3,length=4; // seconds
    static constexpr double jump=.5;       // no step should be this long, so give up

    [[nodiscard]] Phase phase() const { return phase_; }
    [[nodiscard]] bool running() const { return phase_>=Phase::before && phase_<Phase::done; }
    [[nodiscard]] bool finished() const { return phase_==Phase::done; }
    // The server should put the player on its own body now.
    [[nodiscard]] bool wantsAnchor() const { return phase_==Phase::anchor; }
    [[nodiscard]] std::optional<PlaceReply> const& reply() const { return reply_; }
    [[nodiscard]] char const* interruption() const { return interruption_; }
    // Camera movement since the first shift began: across the view, along it and up.
    [[nodiscard]] Vec3 moved() const { return moved_; }
    [[nodiscard]] std::array<double,10> const& ends() const { return ends_; }

    // The client has arrived at this place. Both sides now agree on it.
    void anchored(Vec3 place,Vec3 across) {
        place_=place; across_=across;
        enter(Phase::settling);
    }
    void restart(char const* why) { interruption_=why; reply_.reset(); enter(Phase::waiting); }
    void refuse(char const* why) { interruption_=why; reply_.reset(); phase_=Phase::done; }

    // One input record, oldest first. True when the phase changed.
    bool observe(PlayerInputState const& in) {
        interruption_="";
        if (finished()) return false;
        auto from=phase_;
        bool same=seen_ && std::abs(in.yaw-yaw_)<.002 && std::abs(in.pitch-pitch_)<.002;
        bool busy=in.moving() || in.jump || in.dodge || in.attack || in.ability || in.zoom || in.riding || in.acting;
        double step=seen_ ? std::hypot(in.camera.x-camera_.x,in.camera.y-camera_.y) : 0.;
        seen_=true; yaw_=in.yaw; pitch_=in.pitch; camera_=in.camera;
        if (phase_==Phase::anchor) return false;
        if (busy || !same) {
            // Settling starts with a fall of a metre. Only the keys count there.
            if (running() || busy) restart(busy ? "key" : "view");
            else elapsed_=0;
            return phase_!=from;
        }
        if (running() && step>jump) { refuse("jump"); return true; }
        elapsed_+=in.seconds>0 ? in.seconds : 1./30;
        if (phase_>=Phase::right) {
            Vec3 d{camera_.x-origin_.x,camera_.y-origin_.y,camera_.z-origin_.z};
            moved_={d.x*across_.x+d.y*across_.y,-d.x*across_.y+d.y*across_.x,d.z};
        }
        if (elapsed_>=(running() ? length : still)) {
            if (phase_==Phase::before) origin_=camera_;
            else if (phase_==Phase::held) {
                ends_[static_cast<std::size_t>(phase_)]=std::hypot(camera_.x-origin_.x,camera_.y-origin_.y);
                origin_=camera_;
            } else ends_[static_cast<std::size_t>(phase_)]=moved_.x;
            enter(static_cast<Phase>(static_cast<int>(phase_)+1));
        }
        // A number that was already answered keeps its place, so a new place
        // always comes with a new record.
        if (running() && phase_!=Phase::before) {
            double side=phase_==Phase::right ? shift : phase_==Phase::left ? -shift : 0.;
            reply_=PlaceReply{in.record,{place_.x+side*across_.x,place_.y+side*across_.y,place_.z}};
        } else reply_.reset();
        return phase_!=from;
    }

    // The game leaves up to .3 m while the player stands, so both ends
    // together lie between .6 and 1.2 m apart if it follows.
    [[nodiscard]] double span() const { return ends_[static_cast<std::size_t>(Phase::right)]-ends_[static_cast<std::size_t>(Phase::left)]; }
    [[nodiscard]] std::string_view verdict() const {
        if (!finished() || *interruption_) return "none";
        if (span()>.5 && span()<1.35) return "follows";
        return std::abs(span())<.1 ? "ignored" : "unclear";
    }
    [[nodiscard]] static std::string_view name(Phase p) {
        constexpr std::array<std::string_view,10> names{"waiting","anchor","settling","before","held","right","back","left","home","done"};
        return names[static_cast<std::size_t>(p)];
    }

private:
    void enter(Phase next) {
        phase_=next; elapsed_=0;
        if (next==Phase::waiting) { ends_={}; moved_={}; seen_=false; }
    }
    Phase phase_{Phase::waiting};
    double elapsed_{},yaw_{},pitch_{};
    bool seen_{};
    char const* interruption_="";
    Vec3 place_{},across_{},camera_{},origin_{},moved_{};
    std::array<double,10> ends_{};
    std::optional<PlaceReply> reply_{};
};
} // namespace everward
