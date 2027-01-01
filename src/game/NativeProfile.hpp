#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;
namespace everward {
struct Character;
class Levels;
class World;
using NativeProfile=std::unique_ptr<sqlite3,int(*)(sqlite3*)>;

// The names character selection draws a portrait from, in the order gender,
// race, skin, hair, facial hair, both hair colours, eyes, face mark, scar,
// tattoo, tattoo colour and backstory. The default archetype stands in for a
// character saved without a look.
struct NativeLook {
    std::array<std::string,13> names{"Male","face25","skin05","hairstyle40m","none","haircolor20","haircolor20",
        "eyecolor5","facemark03","scar1","none","tattoocolor1","Archetype_Swordsman"};
    std::array<int,8> icon{0,26,4,40,19,0,19,0};
    bool operator==(NativeLook const&) const = default;
};

struct NativeCharacter {
    std::int64_t id{};
    std::string uuid, name;
    int level{};
    std::string worldId;
    NativeLook look{};
    bool operator==(NativeCharacter const&) const = default;
};

// Intersect the authenticated owner's simulation characters with the active
// display identities. The private file cannot claim a simulation character.
[[nodiscard]] std::vector<NativeCharacter> readNativeRoster(
    std::filesystem::path const& profile,World const& world,
    std::map<std::int64_t,Character> const& profiles,Levels const& levels,
    std::string_view owner,std::string_view binding);

// Serialize the public menu fields of an already authenticated roster.
[[nodiscard]] std::string nativeLoginInfo(std::vector<NativeCharacter> const& roster);

// The caller authenticates the player against
// the simulation before matching these private display documents.
[[nodiscard]] NativeProfile stageNativeProfile(std::filesystem::path const& profile,
                                                Character const& player,std::string_view name);

// Own the same writer lock as the existing launcher from before world
// load through publication. Unpublished scratch data never becomes active.
class ProfilePublisher {
public:
    explicit ProfilePublisher(std::filesystem::path const& directory);
    std::filesystem::path const& source() const { return source_; }
    using Write=std::function<void(std::int64_t,std::uint64_t)>;
    [[nodiscard]] Write prepareSave(sqlite3* staged,Character const&,std::string_view name) const;
    // The same for several players, who all belong to one world revision.
    struct Documents {
        std::string world;
        std::int64_t id{};
        std::string uuid,owner,text;
    };
    [[nodiscard]] Documents read(sqlite3* staged,Character const&,std::string_view name) const;
    [[nodiscard]] Write write(std::vector<Documents>) const;
    // Restore only the exact committed world version, never the newest
    // attempted save. Call while the simulation writer is quiescent.
    bool restore(std::int64_t revision,std::uint64_t tick,
                 std::map<std::int64_t,Character> const& profiles,World const&);
    void finish();
private:
    NativeProfile index_;
    std::filesystem::path source_,destination_;
    int slot_{};
    bool ready_{};
};
} // namespace everward
