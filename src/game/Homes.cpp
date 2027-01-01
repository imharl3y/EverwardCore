#include "game/Homes.hpp"

#include "game/StateWriter.hpp"
#include "game/WorldEntry.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace everward {
namespace {
std::uint64_t little(std::span<std::uint8_t const> bytes) {
    std::uint64_t n{};
    for (int i=7;i>=0;--i) n=(n<<8)|bytes[static_cast<std::size_t>(i)];
    return n;
}
double flat(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y); }

// The ordinary camps, tier 1 to 5: the model in the game's catalogue.
constexpr std::string_view models[]={"1b66134908d75b12963ab8e320c3342a","8b6773bac82b515886467df6dfda5f24",
    "6558efb43f80567d8baef56a679aa513","d70aba17684052e79993e3b13bc1fa11","be7e7f37d6d950659324940d1be5894a"};
} // namespace

#ifdef EVERWARD_NATIVE_TRANSPORT
bool innkeeper(NativeInteraction const& a,Vec3 feet) {
    if (!a.label.starts_with('@') || a.label.find("_Innkeep")==std::string::npos) return false;
    auto ref=little(a.key);
    if ((ref&7)!=7) return true; // names no place
    Vec3 at{((ref>>3)&0x3ffff)/8.,((ref>>21)&0x3ffff)/8.,0};
    return flat(at,feet)<=12;
}
#endif

std::string innName(Storage const& storage,Vec3 place,std::string_view label) {
    // From the recordings. The game's tables do not hold these names, and
    // the last number follows no rule. Any other inn is called after its town.
    struct Known { std::string_view name; double x,y; };
    static constexpr Known known[]={
        {"@16_InnName_2",7729,7216},{"@16_InnName_1",6359,8349},{"@04_InnName",8911,4207},{"@02_InnName",9586,6313},
        {"@07_InnName_1",9222,9048},{"@14_InnName_1",10896,7875},{"@15_InnName",12968,4393},{"@06_InnName",9320,2668}};
    for (auto const& k:known) if (std::hypot(place.x-k.x,place.y-k.y)<=60) return std::string(k.name);
    if (auto near=storage.nearby(place,400); !near.empty()) return near.front().name;
    return std::string(label.substr(0,64));
}

std::uint64_t Camp::id() const { return little(ref); }

namespace {
// Cut off, not rounded: the recorded request and its camp show it twice.
std::uint16_t unit(double f) { return static_cast<std::uint16_t>(std::clamp(f,0.,1.)*65535); }
} // namespace
Vec3 Camp::stands() const { return {at.x,at.y,unit((at.z+100)/2100)/65535.*2100-100}; }

#ifdef EVERWARD_NATIVE_TRANSPORT
Camp const* campOf(Camps const& camps,NativeInteraction const& a) {
    for (auto const& [owner,camp]:camps)
        if (std::ranges::equal(camp.ref,std::span(a.key).first<16>())) return &camp;
    return nullptr;
}
#endif

bool restsAt(Camps const& camps,Vec3 feet) {
    return std::ranges::any_of(camps,[&](auto const& row) {
        auto at=row.second.stands();
        return std::hypot(feet.x-at.x,feet.y-at.y,feet.z-(at.z-.8))<=3.5;
    });
}

int CampOrder::tier() const {
    for (int n=1;n<=5;++n) {
        auto name="CampT"+std::to_string(n);
        if (blueprint==tradeKey(name) || blueprint==tradeKey(name+"_PVP")) return n;
    }
    return 0;
}

// From 16384 down: other players are numbered above, creatures from 3 up.
std::uint16_t CampViews::next(ShedStream const& stream) const {
    for (std::uint16_t i=16384;i>16000;--i)
        if (std::ranges::find(seen_,i,&Seen::interest)==seen_.end() && !stream.retiring(i)) return i;
    return 0;
}

namespace {
// A finished camp, as somebody else's tier 5 camp was recorded three times.
// The five ordinary camps have the same parts in the same order.
void show(WorldUpdates& updates,std::uint16_t interest,Camp const& camp) {
    StateWriter out;
    auto add=[&](std::uint16_t slot) { updates.set(interest,slot,std::exchange(out.data,{})); };
    auto tier=std::to_string(camp.tier);
    out.fragment(0,10,1,3);
    out.hex(models[static_cast<std::size_t>(camp.tier-1)]); out.fixed(2,4); out.raw(camp.ref);
    add(0);
    // Finished, with the five wood and one flint of its blueprint in it.
    auto now=std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    bool fresh=static_cast<std::uint64_t>(now)<camp.made+2'000'000'000ULL;
    out.fragment(1,1594,1,0xc7); // the last bit: one more group follows
    out.byte(5); out.byte(!fresh);
    out.full(2,2);
    for (auto [name,count]:{std::pair{"WoodT1",5},{"FlintT1",1}}) {
        out.text(name); out.fixed(tradeKey(name),4);
        out.fixed(0,4); out.fixed(static_cast<unsigned>(count),2); out.byte(0);
        out.fixed(0xffffffff,4); out.fixed(51,4); out.zeros(6);
    }
    out.fixed(tradeKey("Camp"+tier),4); out.byte(1); out.fixed(tradeKey("CampT"+tier),4);
    add(1);
    out.fragment(2,13,1,3);
    out.real(camp.at.x); out.real(camp.at.y); out.fixed(unit((camp.at.z+100)/2100),2);
    out.byte(std::cos(camp.turn/2)<0 ? 67 : 3); out.fixed(unit((std::sin(camp.turn/2)+1)/2),2);
    add(2);
    out.fragment(3,1746,1,2); out.byte(1); add(3);
    out.fragment(4,3139,1,3); out.zeros(3); add(4);
    out.fragment(5,2187,1,1); out.byte(0); add(5);
    out.fragment(6,2930,1,3); out.zeros(5); add(6);
    out.fragment(7,3217,1,0xfb); // whose it is. No company, no crest
    out.zeros(17); out.text(camp.owner); out.text(camp.name); out.byte(2);
    out.byte(1); out.text({}); out.zeros(8);
    out.fields({15,0,0,0,3});
    add(7);
    out.fragment(9,2930,1,2); out.zeros(4); add(9);
}
} // namespace

void CampViews::update(ShedStream& stream,Vec3 eye,Camps const& camps) {
    std::erase_if(seen_,[&](Seen const& s) {
        auto it=camps.find(s.owner);
        bool here=it!=camps.end() && it->second.ref==s.ref && flat(eye,it->second.at)<=loses;
        if (!here) stream.remove(s.interest);
        return !here;
    });
    for (auto const& [owner,camp]:camps) {
        if (flat(eye,camp.at)>sees || std::ranges::contains(seen_,owner,&Seen::owner)) continue;
        auto interest=next(stream);
        if (!interest) continue;
        seen_.push_back({owner,camp.ref,interest});
        show(stream.updates,interest,camp);
    }
}

} // namespace everward
