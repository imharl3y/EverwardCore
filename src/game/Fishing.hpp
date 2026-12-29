#pragma once

#include "game/Inventory.hpp"
#include "game/World.hpp"

#include <optional>
#include <random>

namespace everward {

struct FishPlan {
    int ticks{};
    std::string tool;
    int definition{}, xp{};
};

// The world schedules and persists a single roll per cast. A zero definition
// means the chosen bucket has no supported catch. It still costs cast time.
class Fishing {
public:
    Fishing(std::filesystem::path const& dir, World const&);
    [[nodiscard]] std::vector<Vec3> nearby(Character const&) const;
    [[nodiscard]] FishPlan plan(Character const&, double x, double y, std::mt19937&) const;
    void validate(Character const&, double x, double y, FishPlan const&) const;
    void finish(Character&, double x, double y, FishPlan const&) const;

private:
    struct Pole { double minimum, maximum; int reel; };
    struct Cast { std::string instance; Pole pole; };
    struct Drop { bool salt; int low, high, small, large, definition, xp; };
    struct Water { double z; bool salt; };
    [[nodiscard]] Cast rod(Character const&) const;
    [[nodiscard]] std::optional<Water> water(Entity const&, Pole const&, double, double) const;

    World const& world_;
    EquipmentRules equipment_;
    double ocean_{};
    int first_{}, last_{};
    std::map<int,Pole> poles_;
    std::map<int,double> bonus_;
    std::vector<Drop> drops_;
    std::vector<std::vector<Vec3>> surfaces_;
    std::map<Region,std::vector<std::size_t>> cells_;
};

} // namespace everward
