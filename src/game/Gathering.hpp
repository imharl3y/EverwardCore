#pragma once

#include "game/Battle.hpp"
#include "game/World.hpp"

#include <filesystem>
#include <memory>
#include <random>

namespace everward {

struct Resource {
    std::int64_t id{};
    std::string name;
    Vec3 position;
    std::uint32_t skill{};
    int rank{}, slot{};
};

struct GatherPlan {
    int ticks{};
    std::string tool; // Equipped instance UUID, empty for hand gathering.
    double seconds{}, efficiency{};
};

struct GatherResult {
    std::uint32_t skill{};
    int xp{};
    std::int64_t regrowTick{};
    std::string event, source;
    std::map<int,int> items;
};

// The durable source of truth is WorkState. Restore its physical view
// before placing bodies, including when opening an offline checkpoint.
struct HarvestCollision {
    static void restore(PhysicalMap const*, WorkState const&);
    static void checkDepletion(World const&, CombatId node);
    static void deplete(World const&, WorkState&, CombatId node, CombatId ready);
    static void regrow(World const&, WorkState&);
};

// The world thread owns reservations and depletion. Completion rechecks
// physical eligibility and stages tool wear and drops in a single inventory.
class Gathering {
public:
    Gathering(std::filesystem::path const& directory, World const&, Battle const&);
    [[nodiscard]] std::string identity() const;
    [[nodiscard]] std::vector<Resource> nearby(Vec3 position, double radius) const;
    [[nodiscard]] Resource get(std::int64_t id) const;
    [[nodiscard]] GatherPlan plan(Character const&, std::int64_t id) const;
    [[nodiscard]] GatherResult finish(Character&, std::int64_t id, std::string const& expectedTool,
                                      std::mt19937&) const;

private:
    struct Catalog;
    std::shared_ptr<Catalog const> catalog_;
};

} // namespace everward
