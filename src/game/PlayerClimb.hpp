#pragma once

#include "game/Geometry.hpp"

#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>

namespace everward {

// The obstacle a client names in the record where it starts a step, a vault or
// a climb. It does so once and sends nothing more about it.
struct PlayerLedge {
    static constexpr unsigned step=0,vault=1,climb=2;
    unsigned kind{},move{};
    Vec3 point{};    // on its near edge, at the top
    double length{}; // metres across, for a vault
    double turn{};   // its direction from the body's own, 0 is straight ahead
    double rise{};   // INFERRED: added to the height of a vault, one case of four had it
};

// How the game moves a body over an obstacle: the root motion of its own clip
// (player.adb and the .caf files), fitted to the obstacle as
// playeractions_traversal.actionlist says. Thirty recorded ones of the original
// server follow this to 1 or 2 cm while nothing else touches the body.
struct PlayerClimb {
    struct Key { double frame,ahead,up; };
    std::span<Key const> way;  // at 1/30 s
    double begins{};           // the clip starts here, seconds
    double ends{};             // and gives way to the keys here
    double falls{};            // from here a body high over the ground falls
    double before{},base{};    // the clip's own distance to the edge and its height
    double pull{};             // seconds to get from the real ones to those
    double from{},to{},across{}; // vaults: this part is stretched to the length

    [[nodiscard]] Key at(double seconds) const {
        double f=(begins+seconds)*30;
        for (std::size_t i=1;i<way.size();++i) if (f<=way[i].frame) {
            auto const& a=way[i-1]; auto const& b=way[i];
            double part=(f-a.frame)/(b.frame-a.frame);
            return {f,std::lerp(a.ahead,b.ahead,part),std::lerp(a.up,b.up,part)};
        }
        return way.back();
    }
    [[nodiscard]] double top() const { double t=0; for (auto const& k:way) t=std::fmax(t,k.up); return t; }
};

namespace climbs {
inline constexpr PlayerClimb::Key stepLowWay[]{{0,0,0},{5,0,0},{6,.131,.111},{7,.263,.288},{8,.400,.490},{9,.537,.5},
    {10,.670,.5},{11,.796,.5},{12,.914,.5},{13,1.027,.5},{14,1.084,.5},{20,1.080,.5}};
inline constexpr PlayerClimb::Key stepWay[]{{0,0,0},{3,0,0},{4,-.003,.082},{5,.019,.178},{6,.050,.275},{7,.131,.505},{8,.218,.716},
    {9,.306,.879},{10,.408,.975},{11,.520,1},{12,.619,1},{15,.873,1},{16,.959,1},{24,.959,1}};
inline constexpr PlayerClimb::Key vaultLowWay[]{{0,0,0},{2,.369,.375},{3,.553,.562},{4,.733,.75},{8,1.443,.75},{11,1.973,.75},
    {15,2.679,0},{18,3.207,0}};
inline constexpr PlayerClimb::Key vaultWay[]{{0,0,0},{1,.144,.25},{3,.339,.75},{4,.483,1},{5,.634,1},{6,.743,1},{7,.845,1},
    {8,.975,1},{9,1.135,1},{10,1.309,1},{13,1.859,1},{16,2.409,0},{18,2.776,0}};
inline constexpr PlayerClimb::Key vaultThinWay[]{{0,0,0},{1,.004,0},{2,.015,0},{3,.030,0},{4,.046,0},{5,.064,0},{6,.084,0},
    {7,.105,0},{8,.128,.057},{9,.153,.207},{10,.180,.416},{11,.207,.651},{12,.236,.880},{13,.266,1.070},{14,.302,1.187},
    {15,.344,1.231},{16,.396,1.25},{18,.511,1.25},{19,.570,1.25},{20,.630,1.25},{21,.693,1.25},{22,.758,1.25},{23,.828,1.25},
    {24,.901,1.25},{25,.980,1.25},{26,1.077,1.120},{27,1.194,.810},{28,1.319,.440},{29,1.437,.130},{30,1.534,0},{31,1.605,0},
    {32,1.657,0},{33,1.693,0},{34,1.718,0},{36,1.755,0},{38,1.783,0},{40,1.803,0},{44,1.819,0},{60,1.819,0}};
inline constexpr PlayerClimb::Key climbLowWay[]{{0,0,0},{1,.002,.068},{2,.006,.143},{3,.014,.222},{4,.025,.305},{5,.039,.391},
    {6,.056,.478},{7,.076,.566},{8,.099,.653},{9,.124,.738},{10,.153,.820},{11,.185,.898},{12,.219,.972},{13,.256,1.039},
    {14,.296,1.099},{15,.338,1.150},{16,.383,1.192},{17,.428,1.223},{18,.472,1.243},{19,.513,1.25},{20,.552,1.25},
    {21,.590,1.25},{22,.626,1.25},{23,.660,1.25},{24,.693,1.25},{25,.724,1.25},{26,.754,1.25},{27,.782,1.25},{28,.810,1.25},
    {29,.836,1.25},{31,.885,1.25},{32,.908,1.25},{33,.927,1.25},{34,.944,1.25},{35,.958,1.25},{36,.970,1.25},{37,.980,1.25},
    {38,.987,1.25},{39,.993,1.25},{41,.999,1.25},{44,1,1.25},{50,1,1.25}};
inline constexpr PlayerClimb::Key climbHighWay[]{{0,0,0},{1,.009,.007},{2,.033,.027},{3,.065,.057},{4,.097,.093},{5,.125,.134},
    {6,.150,.175},{7,.178,.218},{8,.205,.265},{9,.228,.318},{10,.244,.381},{11,.250,.455},{12,.250,.539},{13,.250,.628},
    {14,.250,.722},{15,.250,.818},{16,.250,.917},{19,.250,1.217},{20,.250,1.315},{21,.250,1.411},{22,.253,1.503},{23,.261,1.590},
    {24,.273,1.672},{25,.290,1.753},{26,.310,1.837},{27,.332,1.924},{28,.357,2.010},{29,.383,2.095},{30,.412,2.176},
    {31,.444,2.252},{32,.478,2.321},{33,.514,2.382},{34,.551,2.432},{35,.589,2.470},{36,.626,2.494},{37,.663,2.502},
    {38,.698,2.502},{39,.730,2.502},{42,.818,2.502},{44,.878,2.502},{45,.905,2.502},{46,.931,2.502},{47,.954,2.502},
    {48,.973,2.502},{49,.987,2.502},{50,.997,2.502},{51,1,2.502},{70,1,2.502}};

inline constexpr PlayerClimb stepLow{stepLowWay,.1,1/3.,1/3.,0,.5,.1};
inline constexpr PlayerClimb stepHigh{stepWay,.05,14/30.,14/30.,0,1,.1};
inline constexpr PlayerClimb vaultLow{vaultLowWay,0,14/30.,13/30.,.5,.65,.1,4/30.,12/30.,1.25};
inline constexpr PlayerClimb climbLow{climbLowWay,0,1,1,.486,1.028,.1};
inline constexpr PlayerClimb climbHigh{climbHighWay,0,4/3.,4/3.,.435,2.443,.0834};
// INFERRED, from the game files alone: no recording has one of these two.
inline constexpr PlayerClimb vaultHigh{vaultWay,0,14/30.,14/30.,.485,.9,.1,4/30.,12/30.,.8};
inline constexpr PlayerClimb vaultThin{vaultThinWay,0,1,.8,.5,1.1,.1,11/30.,33/30.,.45};
} // namespace climbs

// Which one it is. The client's own number says so for the five that were
// recorded. Another number falls back on the heights in the action list.
[[nodiscard]] inline PlayerClimb const* climbFor(PlayerLedge const& ledge,double up) {
    switch (ledge.kind) {
    case PlayerLedge::step:
        return ledge.move==0 || (ledge.move!=1 && up>=.75) ? &climbs::stepHigh : &climbs::stepLow;
    case PlayerLedge::vault:
        if (ledge.move==5 || up+ledge.rise<1.05) return &climbs::vaultLow;
        return ledge.length<.5 ? &climbs::vaultThin : &climbs::vaultHigh;
    case PlayerLedge::climb:
        return ledge.move==6 || (ledge.move!=7 && up>=2.2) ? &climbs::climbHigh : &climbs::climbLow;
    default: return nullptr;
    }
}

} // namespace everward
