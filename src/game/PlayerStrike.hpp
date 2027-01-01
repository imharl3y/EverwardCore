#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace everward {

// What the weapon in hand does with the block and attack keys. Damage and
// stamina belong to combat, the movement only asks.
struct PlayerHand {
    // The weapons whose strikes are known.
    enum class Strike : std::uint8_t { none,spear,greataxe,sword,greatsword };
    bool guards{}; // a melee weapon: the block key guards
    bool aims{};   // a ranged one: the same key aims
    Strike strike{};
};

// Somebody near a player who strikes.
struct PlayerNear {
    double x{},y{},z{};
    // A living enemy as large as a human. Larger ones stop the body further
    // off, by how much is not known.
    bool target{};
};

// Where a strike looks for a target, and where it takes the body: from the
// Where a strike looks for a target, and where it takes the body: from the
// game's files. Seen with spear 1, 2, great axe 1, 2, charged, and sword 1, 2.
struct PlayerPull {
    double from,until; // s, a target found at the first holds the body until the second
    double radius,angle; // m and degrees, how far from the body and the way it faces
    double stops;      // m, between body and target
};

// The body in one strike.
struct PlayerStrike {
    enum class Move : std::uint8_t {
        none,spear1,spear2,greataxe1,greataxe2,sword1,sword2,sword3,
        spearHeavy,spearHeavy2,spearCharged,greataxeHeavy,greataxeCharged,
        greatsword1,greatsword2,greatsword3
    };
    std::array<double,74> way; // metres ahead after each 1/30 s, root motion of the clip with the factors of its action
    double lasts;              // s, without keys: the clip
    double keys;               // s, from here on keys move the body again: two frames after CanTransition, seven cases
    double turned;             // s, the body faces the view until then and not after
    double dodgeUntil,dodgeFrom; // a dodge may cut it short before the first and after the second
    double charge;             // share of the turn to the view left that goes in 1/30 s before the strike
    double buffers,next;       // s, a press from the first on waits for the second and then starts the next strike
    Move follows;              // which one that is, when the button comes up in time for a light one
    Move heavy,charged;        // what this light one becomes with the button down longer, none: not known
};

// From the game's own files: clips, factors and times. Checked on recordings of
// the original server that were not drawn to a target:
//   spear 1: two, great axe 1: three, great axe 2: one, sword 1: three, sword 2: one.
// Spear 2: one, sword 3: one.
//   spearCharged: two, greataxeCharged: one. The step back of the first is
//   measured there, .47 of its clip. The uncharged ones play the same clips (INFERRED).
//   greatsword 1: two, 2: two, 3: one
// The order of the strikes: 25 recorded pairs.
inline constexpr std::array<PlayerStrike,15> playerStrikes{{
    // spear1
    {{0,0,0,0,0,0,0,0,0,.382,.844,1.161,1.347,1.347,1.347,1.347,1.347,1.347,1.347,1.347,1.347,1.352,1.388,1.440,1.498,1.552,
      1.591,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,
      1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,
      1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600,1.600},
      1.111,.833,.133,.233,.496,.25,.267,.533,PlayerStrike::Move::spear2,PlayerStrike::Move::spearHeavy,PlayerStrike::Move::spearCharged},
    // spear2
    {{0,0,0,0,0,0,0,0,.204,.636,1.033,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,
      1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,
      1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,
      1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274,1.274},
      1.111,.967,.133,.3,.667,.25,.333,.867,PlayerStrike::Move::spear1,PlayerStrike::Move::spearHeavy2,PlayerStrike::Move::spearCharged},
    // greataxe1
    {{0,0,0,.027,.124,.287,.477,.659,.814,.955,1.069,1.173,1.238,1.253,1.253,1.253,1.254,1.254,1.254,1.254,1.254,1.254,1.254,
      1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.255,1.223,1.156,1.085,
      1.011,.936,.882,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,.865,
      .865,.865,.865,.865,.865,.865,.865,.865,.865},
      1.617,1.233,.1,.167,.533,.25,.188,.567,PlayerStrike::Move::greataxe2,PlayerStrike::Move::greataxeHeavy,PlayerStrike::Move::greataxeCharged},
    // greataxe2
    {{0,0,0,0,0,0,-.025,-.041,-.047,.102,.451,.848,1.223,1.402,1.565,1.704,1.807,1.807,1.807,1.807,1.807,1.807,1.807,1.807,
      1.807,1.807,1.807,1.807,1.807,1.807,1.805,1.806,1.809,1.815,1.823,1.834,1.848,1.866,1.887,1.907,1.924,1.938,1.950,
      1.960,1.967,1.973,1.978,1.982,1.985,1.988,1.991,1.994,1.997,2.001,2.007,2.011,2.011,2.009,2.008,2.008,2.008,2.008,
      2.008,2.008,2.008,2.008,2.008,2.008,2.008,2.008,2.008,2.008,2.008,2.008},
      1.933,1.267,.133,.3,.7,.25,.367,1.133,PlayerStrike::Move::greataxe1,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // sword1
    {{0,.081,.196,.337,.5,.678,.863,1.049,1.249,1.486,1.736,1.941,2.064,2.118,2.134,2.134,2.134,2.134,2.134,2.134,2.134,
      2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,
      2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,
      2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134,2.134},
      1.42,.9,.067,.2,.5,.4,.333,.533,PlayerStrike::Move::sword2,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // sword2
    {{0,.036,.129,.234,.399,.654,.896,.996,.996,.995,.995,.995,.995,.994,.994,.994,.994,.994,.994,.994,.995,.995,.995,.995,
      .995,.996,.996,.996,.997,.997,.997,.998,.998,.998,.998,.999,.999,.999,1.000,1.000,1.000,1.001,1.001,1.001,1.001,1.001,
      1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,
      1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001,1.001},
      1.587,1.167,.067,.1,.4,.4,.167,.433,PlayerStrike::Move::sword3,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // sword3
    {{0,.002,.008,.039,.123,.248,.389,.522,.623,.697,.767,.883,1.049,1.222,1.395,1.559,1.697,1.782,1.811,1.820,1.826,1.832,
      1.837,1.843,1.849,1.856,1.863,1.870,1.877,1.884,1.891,1.899,1.908,1.918,1.932,1.951,1.973,1.993,2.009,2.018,2.023,
      2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,
      2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025,2.025},
      1.75,1,.067,.1,.6,.4,.167,.9,PlayerStrike::Move::sword1,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // spearHeavy
    {{0,.001,.002,.005,.01,.015,.02,.025,.043,.098,.243,.75,1.312,1.578,1.746,1.746,1.746,1.746,1.746,1.746,1.746,1.746,
      1.746,1.746,1.746,1.731,1.671,1.609,1.547,1.485,1.423,1.361,1.300,1.239,1.179,1.122,1.071,1.042,1.042,1.042,1.042,
      1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,
      1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042},
      1.767,1.433,.133,.367,.933,.25,.1,1.167,PlayerStrike::Move::spear1,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // spearHeavy2
    {{0,.001,.002,.005,.01,.015,.02,.025,.043,.098,.243,.75,1.312,1.578,1.746,1.746,1.746,1.746,1.746,1.746,1.746,1.746,
      1.746,1.746,1.746,1.731,1.671,1.609,1.547,1.485,1.423,1.361,1.300,1.239,1.179,1.122,1.071,1.042,1.042,1.042,1.042,
      1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,
      1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042,1.042},
      1.767,1.433,.133,.367,.9,.25,.1,1.3,PlayerStrike::Move::spear1,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // spearCharged
    {{0,.001,.002,.005,.01,.015,.02,.025,.043,.098,.243,.75,1.312,1.578,1.746,1.746,1.746,1.746,1.746,1.746,1.746,1.746,
      1.746,1.746,1.746,1.739,1.711,1.681,1.652,1.623,1.594,1.565,1.536,1.508,1.480,1.453,1.429,1.415,1.415,1.415,1.415,
      1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,
      1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415,1.415},
      1.767,1.433,.133,.3,.933,.25,.1,1.167,PlayerStrike::Move::spear1,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // greataxeHeavy
    {{0,-.001,-.002,-.002,-.003,-.003,-.004,-.004,-.004,-.005,.012,.036,.11,.203,.304,.412,.52,.625,.722,.859,.931,.939,.939,
      .939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,.939,
      .939,.939,.939,.939,.939,.939,.939,.942,.961,.996,1.042,1.095,1.150,1.204,1.252,1.290,1.306,1.316,1.319,1.320,1.320,
      1.320,1.320,1.320,1.320,1.320,1.320,1.320},
      2.437,1.067,.167,.367,.933,.25,.1,.9,PlayerStrike::Move::greataxe2,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // greataxeCharged
    {{0,0,-.001,-.001,-.001,.018,.042,.122,.216,.318,.426,.534,.639,.735,.877,.941,.942,.942,.942,.942,.942,.942,.942,.942,
      .942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,.942,
      .942,.946,.967,1.003,1.050,1.103,1.159,1.213,1.261,1.297,1.311,1.320,1.323,1.323,1.323,1.323,1.323,1.323,1.323,1.323,
      1.323,1.323,1.323,1.323,1.323,1.323,1.323},
      2.267,1.067,.133,.133,.867,.25,.1,.733,PlayerStrike::Move::greataxe2,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // greatsword1
    {{0,0,0,0,0,0,0,0,0,0,.001,.013,.053,.135,.321,.701,1.096,1.284,1.306,1.306,1.306,1.306,1.306,1.306,1.306,1.306,1.306,
      1.306,1.306,1.306,1.313,1.339,1.385,1.446,1.517,1.595,1.676,1.756,1.832,1.899,1.953,1.992,2.011,2.014,2.014,2.014,
      2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,
      2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014,2.014},
      1.99,1.3,.2,.3,.833,.25,.433,.7,PlayerStrike::Move::greatsword2,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // greatsword2
    {{0,0,0,0,0,0,0,0,0,0,.005,.097,.286,.5,.71,.949,1.188,1.354,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,
      1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,
      1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407,
      1.407,1.407,1.407,1.407,1.407,1.407,1.407,1.407},
      2.011,1.233,.2,.35,.833,.25,.433,.7,PlayerStrike::Move::greatsword3,PlayerStrike::Move::none,PlayerStrike::Move::none},
    // greatsword3
    {{0,0,.101,.377,.682,.922,1.121,1.316,1.504,1.687,1.862,2.034,2.416,2.706,2.841,2.856,2.856,2.856,2.856,2.856,2.863,
      2.892,2.943,3.014,3.100,3.195,3.297,3.401,3.505,3.603,3.691,3.769,3.840,3.897,3.925,3.928,3.928,3.928,3.928,3.928,
      3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,
      3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928,3.928},
      1.747,1.133,.067,.3,.933,.25,.366,.767,PlayerStrike::Move::greatsword1,PlayerStrike::Move::none,PlayerStrike::Move::none},
}};

[[nodiscard]] inline PlayerStrike const& playerStrike(PlayerStrike::Move move) {
    return playerStrikes[static_cast<std::size_t>(move)-1];
}
// The first strike of a weapon.
[[nodiscard]] inline PlayerStrike::Move firstStrike(PlayerHand::Strike weapon) {
    using Move=PlayerStrike::Move;
    constexpr std::array<Move,5> first{Move::none,Move::spear1,Move::greataxe1,Move::sword1,Move::greatsword1};
    return first[static_cast<std::size_t>(weapon)];
}
// Empty for a strike whose pull did not fit the recordings or has none.
[[nodiscard]] inline PlayerPull const* strikePull(PlayerStrike::Move move) {
    using Move=PlayerStrike::Move;
    static constexpr PlayerPull spear1{.133,.433,4.5,45,2},spear2{.133,.4,4.5,45,2},heavy{.133,.467,6,45,2},
        heavy2{.133,.467,6,45,3.1},charged{.133,.5,6,45,2},
        sword1{.133,.4,3.75,60,1},sword2{.033,.3,3.75,60,1},sword3{.1,.367,3.75,60,1},
        axe1{.1,.4,4.5,60,1.2},axe2{.2,.433,4.5,60,1.2},axeHeavy{.3,.567,3.5,45,1.2},axeCharged{.133,.333,4.5,45,1.2};
    switch (move) {
        case Move::spear1: return &spear1;
        case Move::spear2: return &spear2;
        case Move::spearHeavy: return &heavy;
        case Move::spearHeavy2: return &heavy2;
        case Move::spearCharged: return &charged;
        case Move::sword1: return &sword1;
        case Move::sword2: return &sword2;
        case Move::sword3: return &sword3;
        case Move::greataxe1: return &axe1;
        case Move::greataxe2: return &axe2;
        case Move::greataxeHeavy: return &axeHeavy;
        case Move::greataxeCharged: return &axeCharged;
        default: return nullptr;
    }
}
[[nodiscard]] inline double strikeWay(PlayerStrike const& strike,double seconds) {
    double at=std::clamp(seconds*30,0.,static_cast<double>(strike.way.size()-1));
    auto i=std::min(static_cast<std::size_t>(at),strike.way.size()-2);
    return strike.way[i]+(strike.way[i+1]-strike.way[i])*(at-static_cast<double>(i));
}

} // namespace everward
