#include "game/PlayerViews.hpp"

#include <algorithm>
#include <cmath>

namespace everward {
namespace {
double apart(Vec3 a,Vec3 b) { return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z); }
constexpr std::uint8_t slot=16,type=11; // of the movement fragment
} // namespace

std::uint16_t PlayerViews::interest(std::int64_t id) const {
    auto it=std::ranges::find(seen_,id,&Seen::id);
    return it==seen_.end() ? 0 : it->interest;
}

// From the top down: NativeActors numbers creatures from 3 up.
std::uint16_t PlayerViews::next(ShedStream const& stream) const {
    for (std::uint16_t i=32767;i>16384;--i)
        if (std::ranges::find(seen_,i,&Seen::interest)==seen_.end() && !stream.retiring(i)) return i;
    return 0;
}

void PlayerViews::update(ShedStream& stream,std::int64_t self,Vec3 eye,ShownPlayers const& others) {
    for (auto& s:seen_) s.here=false;
    for (auto const& [id,other]:others) {
        if (id==self) continue;
        double away=apart(eye,other.now.place);
        auto it=std::ranges::find(seen_,id,&Seen::id);
        if (!(away<=(it==seen_.end() ? sees : loses))) continue;
        if (it==seen_.end()) {
            auto interest=next(stream);
            if (!interest) continue;
            seen_.push_back({id,interest,true,{},{}});
            it=std::prev(seen_.end());
            it->look.birth(other.look,other.now.clock*1000,interest,stream.updates);
        } else {
            it->here=true;
            // Every change counts from the last one sent, so none may replace another.
            if (stream.updates.contains(it->interest)) continue;
            it->look.changes(other.look,it->interest,stream.updates);
        }
        PlayerTrace::Buffer buffer;
        auto body=it->trace.write(other.now,buffer);
        if (body.empty()) continue;
        WorldUpdates::Bytes out;
        out.reserve(body.size()+2);
        out.push_back(slot); out.push_back(type);
        out.insert(out.end(),body.begin(),body.end());
        stream.updates.set(it->interest,slot,std::move(out));
    }
    std::erase_if(seen_,[&](Seen const& s) {
        if (!s.here) stream.remove(s.interest);
        return !s.here;
    });
}

} // namespace everward
