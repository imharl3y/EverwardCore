#pragma once

#include "game/ShedStream.hpp"
#include "game/Storage.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace everward {

using HomeRef=std::array<std::uint8_t,16>; // the actor's id, little-endian, then the rest of its reference

struct NativeInteraction;

// An innkeeper the client placed from its own map. The server has no list of
// them, so the label decides, and the place where the reference names one.
[[nodiscard]] bool innkeeper(NativeInteraction const&,Vec3 feet);
// What the map calls the inn at this place.
[[nodiscard]] std::string innName(Storage const&,Vec3 place,std::string_view label);

// A camp somebody made. It stays when its owner leaves, until the world ends
// or the owner makes another.
struct Camp {
    HomeRef ref{};
    Vec3 at;          // where it stands
    double turn{};    // about the vertical axis
    int tier{1};
    std::string owner,name; // the character
    std::uint64_t made{};   // ns since 1970
    [[nodiscard]] std::uint64_t id() const;
    // Where the clients draw it: the height travels in steps of 3 cm.
    [[nodiscard]] Vec3 stands() const;
};
using Camps=std::map<std::int64_t,Camp>;

// The camp an interaction names, whoever it belongs to.
[[nodiscard]] Camp const* campOf(Camps const&,NativeInteraction const&);
// Near enough to the fire of any camp to rest. The game's five camps have one
// volume for crafting and resting, a sphere of 3.5 m, 0.8 m below the middle.
[[nodiscard]] bool restsAt(Camps const&,Vec3 feet);

// What the client asks for when the player puts a camp down.
struct CampOrder {
    std::uint64_t component{};
    std::uint32_t blueprint{};
    Vec3 at;
    double turn{};
    // 1 to 5 for an ordinary camp, 0 for one with a skin.
    [[nodiscard]] int tier() const;
};

// The camps one connection sees, its own among them.
class CampViews {
public:
    static constexpr double sees=120,loses=130;
    void update(ShedStream&,Vec3 eye,Camps const&);
    [[nodiscard]] std::size_t count() const { return seen_.size(); }
private:
    struct Seen { std::int64_t owner{}; HomeRef ref{}; std::uint16_t interest{}; };
    [[nodiscard]] std::uint16_t next(ShedStream const&) const;
    std::vector<Seen> seen_;
};

} // namespace everward
