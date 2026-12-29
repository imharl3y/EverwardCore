#pragma once

#include "game/Character.hpp"
#include "game/Geometry.hpp"

#include <filesystem>
#include <memory>
#include <random>

namespace everward {

struct Station {
    std::string id, type, settlement;
    int tier{};
    Vec3 position;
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
    [[nodiscard]] std::vector<Station> nearby(Vec3 origin, double radius) const;
    [[nodiscard]] std::vector<std::uint32_t> recipes(std::string const& station) const;
    [[nodiscard]] Recipe const& recipe(std::uint32_t id) const;
    [[nodiscard]] bool inReach(Vec3 origin, std::string const& station) const;
    [[nodiscard]] std::string const& itemName(int definition) const;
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
};

} // namespace everward
