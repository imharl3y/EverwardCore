#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace everward {

// What the server knows about a dodge before it starts. Stamina and gear
// belong to combat, the movement only asks.
struct PlayerDodge {
    // Which clips the equipped weight and the weapon in hand choose.
    enum class Kind : std::uint8_t { light,lightGreatsword,normal,normalGreataxe,heavy };
    bool ready{};  // stamina and weight allow one
    bool empties{}; // it takes the last stamina, which slows the rest of it
    Kind kind{};
};

// Metres gone after each 1/30 s, forward, back, left and right: the root motion
// of the game's own clips with the factor of the equip load. The light ones
// match 178 dodges of the original server. Normal forward and back match four.
// Normal to the sides, all heavy ones and the greatsword's other three
// directions come from the game files alone.
inline constexpr std::array<std::array<std::array<double,18>,4>,5> dodgeWays{{
    {{ // light
        {0,.298,.597,.893,1.190,1.487,1.784,2.081,2.378,2.675,2.974,3.272,3.573,3.873,4.175,4.479,4.785,4.785},
        {0,.276,.552,.827,1.102,1.377,1.653,1.927,2.203,2.478,2.755,3.032,3.310,3.589,3.869,4.151,4.434,4.719},
        {0,.273,.547,.819,1.092,1.365,1.637,1.912,2.187,2.463,2.741,3.021,3.304,3.589,3.877,4.168,4.463,4.761},
        {0,.265,.531,.796,1.061,1.326,1.592,1.857,2.122,2.388,2.653,2.918,3.183,3.449,3.714,3.979,4.245,4.513},
    }},
    {{ // light, greatsword
        {0,.318,.636,.954,1.272,1.589,1.906,2.224,2.541,2.859,3.177,3.495,3.815,4.135,4.456,4.778,5.101,5.101},
        {0,.278,.553,.827,1.101,1.374,1.647,1.920,2.193,2.467,2.743,3.020,3.299,3.580,3.864,4.150,4.441,4.735},
        {0,.290,.582,.874,1.167,1.460,1.753,2.046,2.337,2.629,2.919,3.208,3.494,3.779,4.061,4.340,4.616,4.889},
        {0,.264,.527,.789,1.051,1.312,1.573,1.835,2.097,2.360,2.624,2.890,3.158,3.428,3.700,3.975,4.254,4.535},
    }},
    {{ // normal
        {0,.239,.478,.717,.956,1.195,1.434,1.673,1.911,2.150,2.389,2.628,2.867,3.106,3.345,3.584,3.584,3.586},
        {0,.239,.478,.717,.956,1.195,1.434,1.673,1.911,2.150,2.389,2.628,2.867,3.106,3.345,3.584,3.688,3.793},
        {0,.205,.411,.616,.821,1.027,1.232,1.437,1.643,1.848,2.053,2.259,2.464,2.669,2.875,3.080,3.135,3.190},
        {0,.205,.411,.616,.821,1.027,1.232,1.437,1.643,1.848,2.053,2.259,2.464,2.669,2.875,3.080,3.300,3.300},
    }},
    {{ // normal, great axe
        {0,.234,.475,.724,.977,1.233,1.490,1.748,2.003,2.254,2.500,2.738,2.968,3.186,3.392,3.584,3.745,3.864},
        {0,.241,.484,.730,.977,1.224,1.472,1.719,1.964,2.208,2.449,2.686,2.918,3.146,3.368,3.584,3.774,3.915},
        {0,.205,.411,.616,.821,1.027,1.232,1.437,1.643,1.848,2.053,2.259,2.464,2.669,2.875,3.080,3.135,3.190},
        {0,.205,.411,.616,.821,1.027,1.232,1.437,1.643,1.848,2.053,2.259,2.464,2.669,2.875,3.080,3.153,3.227},
    }},
    {{ // heavy
        {0,.231,.462,.693,.924,1.158,1.396,1.639,1.882,2.122,2.356,2.578,2.784,2.972,3.148,3.320,3.489,3.645},
        {0,.178,.523,.863,1.152,1.447,1.721,1.949,2.134,2.301,2.454,2.597,2.736,2.876,3.020,3.177,3.327,3.432},
        {0,.233,.472,.705,.962,1.183,1.401,1.618,1.817,2.001,2.182,2.358,2.529,2.692,2.845,3.002,3.170,3.336},
        {0,.235,.477,.712,.943,1.175,1.403,1.619,1.817,1.996,2.163,2.320,2.471,2.619,2.767,2.915,3.062,3.206},
    }},
}};

[[nodiscard]] inline double dodgeWay(PlayerDodge::Kind kind,int side,double seconds) {
    auto const& way=dodgeWays[static_cast<std::size_t>(kind)][static_cast<std::size_t>(side)];
    double at=std::clamp(seconds*30,0.,static_cast<double>(way.size()-1));
    auto i=std::min(static_cast<std::size_t>(at),way.size()-2);
    return way[i]+(way[i+1]-way[i])*(at-static_cast<double>(i));
}

} // namespace everward
