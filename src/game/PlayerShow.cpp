#include "game/PlayerShow.hpp"

#include "game/PlayerClips.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace everward {
namespace {
using Motion=PlayerSim::Motion;
constexpr double slack=1e-3;
constexpr double startClip=1.34;     // then the clip of the run follows
constexpr float stopClip=1.3f;       // shorter than the simulation needs to rest: .05 takes 27 records, 1/30 39
constexpr double standClip=1.75;
constexpr double jumpLands=.1333;
// A fall that shows a landing of its own, and one that costs the player a while.
constexpr double deepFall=.45,hardFall=4.5;    // s and m, recorded: .37 and .5 s, 4.0 and 4.8 m
constexpr double deepLands=.1,hardLands=.67,standLands=.17;

using Clips=PlayerClips;
constexpr std::uint16_t climbLow=2902,climbHigh=2265; // the same with every weapon recorded

std::size_t wayOf(PlayerSimInput const& in) {
    constexpr std::size_t ways[3][3]{{5,4,3},{6,8,2},{7,0,1}}; // [forward+1][right+1]
    return ways[std::clamp(in.forward,-1,1)+1][std::clamp(in.right,-1,1)+1];
}
std::uint16_t climbClip(PlayerClimb const* clip,Clips const& c) {
    if (clip==&climbs::climbHigh) return climbHigh;
    if (clip==&climbs::climbLow) return climbLow;
    if (clip==&climbs::stepLow) return c.stepLow;
    if (clip==&climbs::stepHigh) return c.stepHigh;
    if (clip==&climbs::vaultHigh) return c.vaultHigh;
    if (clip==&climbs::vaultThin) return c.vaultThin;
    return c.vaultLow;
}
std::size_t loadOf(PlayerDodge::Kind kind) {
    using Kind=PlayerDodge::Kind;
    return kind==Kind::heavy ? 2 : kind==Kind::normal || kind==Kind::normalGreataxe ? 1 : 0;
}

// Writes big endian, as the game reads it.
struct Out {
    std::uint8_t* at;
    void byte(std::uint64_t v) { *at++=static_cast<std::uint8_t>(v); }
    void fixed(std::uint64_t v,int width) { while (width) byte(v>>(8*--width)); }
    void real(double v) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(v)),4); }
    void raw(std::span<std::uint8_t const> v) { for (auto b:v) byte(b); }
    void zeros(int n) { while (n--) byte(0); }
    void vlq(std::uint64_t n) {
        // Leading ones tell how many bytes follow, the low bits come first.
        int extra=0;
        while (extra<8 && n>=(1ULL<<(7+7*extra))) ++extra;
        int bits=extra<7 ? 7-extra : 0;
        byte((0xff00u>>extra&0xff)|(n&((1u<<bits)-1)));
        for (n>>=bits;extra>0;--extra,n>>=8) byte(n);
    }
};

// A distance of up to 2 in one byte. The original cuts off, it does not round.
std::uint8_t nearby(double v) { return static_cast<std::uint8_t>(std::clamp((v+2)*63.75,0.,254.)); }
std::uint8_t part(double v) { return static_cast<std::uint8_t>(std::clamp((v*std::numbers::sqrt2+1)*127.5,0.,255.)); }

// Three parts of a quaternion, the largest left out and zeros only marked.
// The first byte holds the length.
std::array<std::uint8_t,4> packed(std::array<double,4> const& q) {
    std::size_t most=0;
    for (std::size_t i=1;i<4;++i) if (std::abs(q[i])>std::abs(q[most])) most=i;
    unsigned head=static_cast<unsigned>(most<<5)|(q[most]<0);
    std::array<std::uint8_t,4> out{};
    std::size_t n=1;
    for (std::size_t i=0;i<4;++i) {
        if (i==most) continue;
        if (std::abs(q[i])<slack) head|=2u<<i;
        else if (n<3) out[++n]=part(q[i]);
    }
    out[1]=static_cast<std::uint8_t>(head);
    out[0]=static_cast<std::uint8_t>(n);
    return out;
}
std::array<std::uint8_t,4> turned(double facing) {
    double half=std::remainder(facing,2*std::numbers::pi)/2;
    // Both parts are always written out, also a zero.
    double z=std::sin(half),w=std::cos(half);
    bool wMost=std::abs(w)>=std::abs(z);
    unsigned head=(wMost ? 0x66u : 0x46u)|((wMost ? w : z)<0);
    return {2,static_cast<std::uint8_t>(head),part(wMost ? z : w),0};
}
// A direction, written like a quaternion without a turn. Pitch is positive downwards.
std::array<std::uint8_t,4> looking(double yaw,double pitch) {
    return packed({-std::sin(yaw)*std::cos(pitch),std::cos(yaw)*std::cos(pitch),-std::sin(pitch),0});
}
std::span<std::uint8_t const> bytes(std::array<std::uint8_t,4> const& p) { return std::span(p).subspan(1,p[0]); }

// binary16, for times from 0 to 65504.
std::uint16_t half(double v) {
    if (!(v>0)) return 0;
    v=std::min(v,65504.);
    int e=std::max(std::ilogb(v),-14);
    return static_cast<std::uint16_t>(((e+14)<<10)+std::lrint(std::scalbn(v,10-e)));
}
double whole(std::uint16_t h) {
    int e=h>>10;
    return e ? std::scalbn(1024+(h&1023),e-25) : std::scalbn(static_cast<double>(h),-24);
}
constexpr double lowest=-100,heights=1100;
std::uint16_t height(double z) {
    return static_cast<std::uint16_t>(std::nearbyint(std::clamp((z-lowest)/heights,0.,1.)*65535));
}
constexpr std::uint64_t bit(int n) { return 1ULL<<n; }
} // namespace

std::uint16_t halfFloat(double seconds) { return half(seconds); }

void PlayerShow::enter(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip,bool again) {
    if (!again && state_.number==number && state_.clip==clip) { state_.seconds+=static_cast<float>(seconds); return; }
    // Another clip of the same state starts its own clock and keeps the record.
    if (again || state_.number!=number) state_.started=record;
    state_.number=number;
    state_.clip=clip;
    state_.seconds=static_cast<float>(seconds);
}

ShownState const& PlayerShow::falls(std::uint16_t record,double seconds,bool lies) {
    named(record,seconds,fallen,lies ? 1509 : falling);
    state_.upper={};
    state_.upper.number=0;
    state_.upper.started=0;
    state_.pose={};
    return state_;
}

ShownState const& PlayerShow::rises(std::uint16_t record,double seconds) {
    falls(record,seconds,false);
    enter(record,seconds,fallen,rising);
    return state_;
}

ShownState const& PlayerShow::named(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip,bool again) {
    running_=true;
    landing_=0;
    frees(record);
    enter(record,seconds,number,clip,again);
    return state_;
}

void PlayerShow::wades(double seconds,bool deep,bool moving) {
    auto& u=state_.upper;
    if (u.number!=handRest) return;
    // The first record stands, also in a walk: 7 of 7.
    std::uint32_t clip=!deep ? 0 : moving && u.clip ? 1139 : 1416;
    if (u.clip==clip) { if (clip) handLasts(seconds); return; }
    u.clip=clip; u.seconds=clip ? static_cast<float>(seconds) : 0;
}

void PlayerShow::hand(std::uint16_t record,double seconds,std::uint16_t number,std::uint32_t clip) {
    auto& u=state_.upper;
    if (u.number==number && u.clip==clip) { handLasts(seconds); return; }
    if (u.number!=number) u.started=record;
    u.number=number; u.clip=clip; u.seconds=static_cast<float>(seconds);
}

void PlayerShow::poses(std::uint16_t record,double seconds,std::uint32_t clip) {
    auto& p=state_.pose;
    if (!clip) { if (p.number) p={0,record,0,0}; return; }
    if (p.number && p.clip==clip) { p.seconds+=static_cast<float>(seconds); return; }
    if (!p.number) p.started=record;
    p.number=46; p.clip=clip; p.seconds=static_cast<float>(seconds);
}

ShownState const& PlayerShow::guards(std::uint16_t record,double seconds,std::string_view weapon,bool moving) {
    auto const& c=playerClips(weapon);
    auto const& g=c.guard;
    running_=true;
    landing_=0;
    if (moving) enter(record,seconds,27,g.walk ? g.walk : c.walk);
    else enter(record,seconds,31,g.legs ? g.legs : c.idle);
    if (auto clip=moving ? g.walkUpper : g.upper) hand(record,seconds,guardState,clip);
    else frees(record);
    return state_;
}

ShownState const& PlayerShow::swims(std::uint16_t record,double seconds,bool moving) {
    // Fallen in: 47 records of one clip, with the keys already leading. The
    // clip of a swimmer without keys is taken by its name, INFERRED.
    constexpr std::uint32_t dropsIn=2144,ahead=2981,still=2166;
    bool fell=state_.number==13 || state_.number==14;
    bool drops=fell || (state_.number==swimming && state_.clip==dropsIn && state_.seconds<1.55);
    if (state_.upper.number) state_.upper={0,record,0,0};
    landing_=0;
    enter(record,seconds,swimming,drops ? dropsIn : moving ? ahead : still);
    return state_;
}

PlayerShow::HandClip PlayerShow::drawClip(std::string_view w) { auto h=playerClips(w).draw; return {h.clip,h.seconds}; }
PlayerShow::HandClip PlayerShow::stowClip(std::string_view w) { auto h=playerClips(w).stow; return {h.clip,h.seconds}; }
std::uint32_t PlayerShow::gatherClip(int tool) {
    return tool==33 ? 3825 : tool==34 ? 3812 : tool==35 ? 3811 : tool==36 ? 2161 : 3832; // axe, sickle, knife, pick, hands
}
std::uint32_t PlayerShow::strikeClip(std::string_view w) { return playerClips(w).strike; }

ShownState const& PlayerShow::stands(std::uint16_t record,double seconds,std::string_view weapon) {
    return named(record,seconds,31,playerClips(weapon).idle);
}

ShownState const& PlayerShow::observe(PlayerSim const& sim,PlayerSimInput const& in,std::string_view weapon) {
    auto c=playerClips(weapon);
    if (walk_) { c.idle=still_; c.walk=walk_; }
    if (sim.swimming()) { acts_=sim.acts(); down_=false; return swims(in.record,in.seconds,in.forward || in.right); }
    frees(in.record);
    auto motion=sim.motion();
    bool anew=sim.acts()!=acts_;
    acts_=sim.acts();
    bool wasDown=down_;
    down_=sim.latest().grounded;
    auto was=state_.number;
    auto show=[&](std::uint16_t number,std::uint32_t clip,bool again=false)->ShownState const& {
        enter(in.record,in.seconds,number,clip,again);
        return state_;
    };
    double z=sim.latest().place.z;
    bool inAir=motion==Motion::jump || motion==Motion::fall;
    top_=inAir && (was==13 || was==14) ? std::max(top_,z) : inAir ? z : top_;
    auto way=wayOf(in);
    if (was==swimming) {
        // Ahead was recorded, the others are named alike in the game files.
        constexpr std::array<std::uint32_t,9> out{2995,2995,2986,2654,2654,2654,2908,2995,2998};
        return show(surfacing,out[way]);
    }
    if (was==surfacing && state_.seconds<PlayerSim::surfaces-slack && motion!=Motion::climb) return show(was,state_.clip);
    if (motion==Motion::climb) { running_=true; return show(11,climbClip(sim.climbClip(),c),anew); }
    if (motion==Motion::dodge) {
        running_=true;
        auto side=static_cast<std::size_t>(sim.dodgeSide());
        return show(7,c.dodge[loadOf(sim.dodgeKind())][side],anew);
    }
    if (motion==Motion::jump) {
        running_=true;
        // The keys of the take-off choose the clip, later ones do not change it.
        return was==14 && !anew ? show(14,state_.clip) : show(14,c.jump[way],true);
    }
    if (motion==Motion::fall) { running_=true; return show(13,c.fall); }
    // A jump from rest has its landing in the same clip, which ends with it or
    // at the first key. Two cases.
    bool stood=was==14 && state_.clip==c.jump[8];
    if (stood && ((way==8 && state_.seconds<standClip-slack) || motion==Motion::landing)) return show(14,state_.clip);
    if (!stood && (was==13 || was==14)) {
        // The record that touches the ground still shows the flight.
        if (!wasDown && down_) return show(was,state_.clip);
        bool hard=top_-z>hardFall,deep=was==13 && state_.seconds>=deepFall;
        auto clip=hard ? c.hardLand : way==8 || was==14 ? c.land[way] : deep ? c.deepLand[way] : c.fallLand;
        landing_=hard ? hardLands : way==8 ? standLands : was==14 ? jumpLands : deep ? deepLands : in.seconds;
        landing_-=in.seconds;
        return show(12,clip);
    }
    if (was==12 && landing_>slack) { landing_-=in.seconds; return show(12,state_.clip); }
    switch (motion) {
    case Motion::run:
        // New keys in a stop: the record that still slows down shows a walk.
        if (was==27 && (state_.clip==c.longStop || state_.clip==c.shortStop)) return show(27,c.walk);
        // A run out of a stand or a walk has a start of its own.
        if (was!=26) running_=was!=31 && was!=27 && was!=surfacing && !stood;
        else if (state_.seconds>=startClip) running_=true;
        return show(26,running_ ? c.run : c.start);
    case Motion::walk: return show(27,c.walk);
    case Motion::longStop:
        if (was==31 || (state_.clip==c.longStop && state_.seconds>=stopClip)) return show(31,c.idle);
        return show(27,c.longStop);
    case Motion::shortStop: return show(27,c.shortStop);
    default: return show(31,c.idle);
    }
}

std::span<std::uint8_t const> PlayerTrace::write(ShownPlayer const& p,Buffer& buffer) {
    bool first=!begun_;
    if (!first && p.record==record_) return {};
    bool elsewhere=first || p.teleport!=teleport_;
    std::uint64_t mask=bit(0)|bit(1)|bit(2);
    // The time counts from an anchor, renewed each minute.
    bool anchor=first || p.clock<anchor_ || p.clock-anchor_>=60'000'000;
    if (anchor) { anchor_=p.clock; mask|=bit(40); }
    auto offset=static_cast<std::uint16_t>((p.clock-anchor_)/1000);
    if (first || (p.record>>8)!=(record_>>8)) mask|=bit(25);
    if (first || (offset>>8)!=(offset_>>8)) mask|=bit(26);

    bool far=elsewhere || std::abs(p.place.x-x_)>=2 || std::abs(p.place.y-y_)>=2 || std::abs(p.place.z-z_)>=2;
    std::array<std::uint8_t,3> near{255,255,255}; // none, the whole place is enough
    auto high=height(p.place.z);
    if (far) {
        x_=static_cast<float>(p.place.x); y_=static_cast<float>(p.place.y);
        z_=lowest+heights*high/65535.;
        mask|=bit(10)|bit(27);
    } else {
        near={nearby(p.place.x-x_),nearby(p.place.y-y_),nearby(p.place.z-z_)};
        // Right after a whole place the offset of nothing says the same.
        bool same=near_==std::array<std::uint8_t,3>{255,255,255} && near==std::array<std::uint8_t,3>{127,127,127};
        if (near!=near_ && !same) mask|=bit(10); else near=near_;
    }
    auto facing=turned(p.facing),look=looking(p.yaw,p.pitch);
    if (first || facing!=facing_) mask|=bit(11);
    if (first || look!=look_) mask|=bit(12);

    auto const& s=p.state;
    bool late=first || std::abs(s.seconds-since_)>=2;
    if (late) { since_=whole(half(s.seconds)); mask|=bit(3); }
    if (first || s.number!=state_.number) mask|=bit(13);
    if (first || s.started!=state_.started) mask|=bit(14);
    if (first || s.clip!=state_.clip) mask|=bit(15);

    auto const& u=s.upper;
    auto const& uWas=state_.upper;
    bool uLate=!first && std::abs(u.seconds-upperSince_)>=2;
    if (first) upperSince_=0;
    if (uLate) { upperSince_=whole(half(u.seconds)); mask|=bit(5); }
    if (!first && (uLate || u.seconds!=uWas.seconds)) mask|=bit(4);
    if (u.number!=uWas.number) mask|=bit(16);
    if (u.started!=uWas.started) mask|=bit(17);
    if (u.clip!=uWas.clip) mask|=bit(18);
    auto const& a=s.pose;
    auto const& aWas=state_.pose;
    bool aLate=!first && std::abs(a.seconds-poseSince_)>=2;
    if (first) poseSince_=0;
    if (aLate) { poseSince_=whole(half(a.seconds)); mask|=bit(7); }
    if (!first && (aLate || a.seconds!=aWas.seconds)) mask|=bit(6);
    if (a.number!=aWas.number) mask|=bit(19);
    if (a.started!=aWas.started) mask|=bit(20);
    if (a.clip!=aWas.clip) mask|=bit(21);
    auto const& h=s.hit;
    auto const& hWas=state_.hit;
    if (h.number || hWas.number) mask|=bit(8); // with every record while it plays, as recorded
    if (h.number!=hWas.number) mask|=bit(22);
    if (h.started!=hWas.started) mask|=bit(23);
    if (h.clip!=hWas.clip) mask|=bit(24);

    if (elsewhere) mask|=bit(31);
    auto bits=static_cast<std::uint8_t>(0x23|(p.onGround ? 0x10 : 0)|(p.stance&3)<<6);
    auto moreBits=static_cast<std::uint8_t>(p.stance>>2&3);
    if (first || bits!=bits_) mask|=bit(41);
    if (first || moreBits!=moreBits_) mask|=bit(42);
    // All fields but those of the layers for scopes, which a player has none of.
    if (first) mask=((1ULL<<54)-1)&~(bit(28)|bit(30)|bit(38)|bit(39)|(15ULL<<49));

    Out out{buffer.data()};
    out.byte(1); // the first of two groups of fields
    out.vlq(mask);
    auto has=[&](int n) { return (mask>>n&1)!=0; };
    out.byte(p.record&255);
    out.byte(offset&255);
    out.byte(nearby(s.seconds-since_));
    if (has(3)) out.fixed(half(since_),2);
    if (first) for (int i=0;i<3;++i) { out.byte(nearby(i==0 ? u.seconds : i==1 ? a.seconds : h.seconds)); out.fixed(0,2); } // other layers
    else {
        if (has(4)) out.byte(nearby(u.seconds-upperSince_));
        if (has(5)) out.fixed(half(upperSince_),2);
        if (has(6)) out.byte(nearby(a.seconds-poseSince_));
        if (has(7)) out.fixed(half(poseSince_),2);
        if (has(8)) out.byte(nearby(h.seconds));
    }
    if (has(10)) out.raw(near);
    if (has(11)) out.raw(bytes(facing));
    if (has(12)) out.raw(bytes(look));
    if (has(13)) out.vlq(s.number);
    if (has(14)) out.fixed(s.started,2);
    if (has(15)) out.vlq(s.clip);
    if (has(16)) out.vlq(u.number);
    if (has(17)) out.fixed(u.started,2);
    if (has(18)) out.vlq(u.clip);
    if (has(19)) out.vlq(a.number);
    if (has(20)) out.fixed(a.started,2);
    if (has(21)) out.vlq(a.clip);
    if (has(22)) out.vlq(h.number);
    if (has(23)) out.fixed(h.started,2);
    if (has(24)) out.vlq(h.clip);
    if (has(25)) out.byte(p.record>>8);
    if (has(26)) out.byte(offset>>8);
    if (has(27)) { out.real(p.place.x); out.real(p.place.y); out.fixed(high,2); }
    if (first) out.byte(0);
    if (has(31)) out.byte(p.teleport);
    if (first) {
        out.zeros(2+12);
        out.real(0);
        out.fixed(0x4a20,2); out.fixed(0,2); // accuracy of a weapon, 12.25 and 0
    }
    if (has(40)) out.fixed(anchor_,8);
    if (has(41)) out.byte(bits);
    if (has(42)) out.byte(moreBits);
    if (first) {
        out.byte(0); out.byte(20); out.byte(0); // full stamina
        out.vlq(0xefb636fb);
        out.byte(4); out.byte(0);
        out.real(2); // metres an offset can reach
    }
    begun_=true;
    record_=p.record; offset_=offset;
    near_=near; facing_=facing; look_=look;
    state_=s;
    teleport_=p.teleport; bits_=bits; moreBits_=moreBits;
    return std::span(buffer).first(static_cast<std::size_t>(out.at-buffer.data()));
}

} // namespace everward
