#pragma once

#include "game/Character.hpp"
#include "game/Geometry.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string_view>

namespace everward {

struct Station {
    struct Building {
        std::array<std::uint8_t,16> asset;
        std::uint32_t subId;
        Vec3 position;
    };
    std::string id, type, settlement;
    int tier{};
    Vec3 position;
    // Optional presentation fields. Older rule exports are simulation-only.
    std::string label{}, tag{};
    std::array<std::uint8_t,16> asset{};
    std::uint32_t subId{};
    double yaw{};
    std::array<std::uint16_t,4> fragments{};
    std::vector<std::uint16_t> bounds{};
    // Fixed map placements use the game's local model and interaction ID.
    bool clientPlaced{};
    std::optional<Building> building{};
};

struct CraftOrder {
    std::uint32_t recipe{};
    int quantity{};
    std::vector<int> choices;
};

struct Ingredient {
    int count{};
    std::vector<int> choices;
    std::string category;
};

struct Recipe {
    std::string name;
    int output{}, quantity{}, level{}, fee{};
    std::uint32_t skill{};
    bool refining{}, gear{};
    std::vector<Ingredient> ingredients;
    int achievement{-1};
};

struct CraftResult {
    int definition{}, count{};
    std::int64_t fee{};
    std::uint32_t skill{};
    std::int64_t xp{};
    bool first{};
    int unlock{};
};

// The caller authenticates the owner and applies the returned trade award
// in the same world checkpoint as the inventory and recipe history.
class Crafting {
public:
    explicit Crafting(std::filesystem::path const& directory);
    // A camp is a station of the type "camp" in no town, so without a shed.
    // Returns its name as a station.
    std::string campStands(std::uint64_t id,int tier,Vec3 at);
    void campGone(std::uint64_t id) { camps_.erase(campName(id)); }
    [[nodiscard]] Station const* camp(std::uint64_t id) const;
    [[nodiscard]] std::vector<Station> nearby(Vec3 origin, double radius) const;
    [[nodiscard]] std::vector<Station> stationView(Vec3 origin,std::set<std::string> const& active) const;
    [[nodiscard]] Station const* placedStation(Vec3 origin,std::string_view label) const;
    [[nodiscard]] std::vector<std::uint32_t> recipes(std::string const& station) const;
    [[nodiscard]] Recipe const& recipe(std::uint32_t id) const;
    [[nodiscard]] bool inReach(Vec3 origin, std::string const& station) const;
    [[nodiscard]] std::string const& itemName(int definition) const;
    [[nodiscard]] CraftOrder decodeOrder(std::span<std::uint8_t const> args) const;
    using Stock=std::vector<std::pair<std::uint32_t,std::uint32_t>>;
    [[nodiscard]] Stock stock(Character const&,std::string const& town,std::uint32_t stationType) const;
    void read(Character& c, std::string const& json) const;
    [[nodiscard]] CraftResult craft(Character& c, Vec3 origin, std::string const& station,
        std::uint32_t id, int quantity, std::vector<int> const& choices,
        std::int64_t epochSeconds, std::mt19937& rng) const {
        return plan(c,origin,station,id,quantity,choices,epochSeconds,&rng);
    }
    // Validate on the current inventory without issuing items, consuming
    // randomness or reserving a fee. Completion runs the same checks again.
    void preflight(Character& c, Vec3 origin, std::string const& station,
        std::uint32_t id, int quantity, std::vector<int> const& choices, std::int64_t epochSeconds) const {
        plan(c,origin,station,id,quantity,choices,epochSeconds,nullptr);
    }

private:
    CraftResult plan(Character&, Vec3, std::string const&, std::uint32_t, int,
        std::vector<int> const&, std::int64_t, std::mt19937*) const;
    struct Book;
    std::shared_ptr<Book const> book_;
    std::map<std::string,Station> camps_;
    static std::string campName(std::uint64_t id) { return "camp/"+std::to_string(id); }
    [[nodiscard]] Station const& place(std::string const& station) const;
};

} // namespace everward
