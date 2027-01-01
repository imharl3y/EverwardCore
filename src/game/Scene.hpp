#pragma once

#include "game/Geometry.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace everward {

// Read-only format 2 instance index. One simulation thread owns the caches.
class Scene {
public:
    explicit Scene(std::filesystem::path const& file);
    ~Scene();
    [[nodiscard]] std::string const& id() const;
    [[nodiscard]] bool hasSupplement() const;
    // Install on the world thread before any character or AI spawn queries.
    void loadSettlements(std::filesystem::path const& rules) const;
    [[nodiscard]] std::size_t stationCount() const;
    // Camps the players put down. One per owner, a new one replaces it. False
    // without the shapes or for an unknown tier.
    void loadCamps(std::filesystem::path const& file) const;
    bool setCamp(std::int64_t owner,int tier,Vec3 at,double turn) const;
    void dropCamp(std::int64_t owner) const;
    bool setStationActive(std::string_view station,bool active) const;
    struct Structure {
        std::int64_t id;
        std::string kind;
        Box bounds;
        bool active;
        bool melee{};
        int damage{};
    };
    struct Contact { std::int64_t id; Vec3 point; int damage; };
    [[nodiscard]] std::optional<Contact> meleeStructure(Vec3 feet,double yaw,double reach) const;
    bool damageStructure(std::int64_t instance,int amount,int maximum) const;
    // The world thread owns these transient masks. Geometry files remain read-only.
    [[nodiscard]] std::uint64_t revision() const;
    [[nodiscard]] std::size_t harvestableCount() const;
    [[nodiscard]] bool hasHarvestable(std::int64_t instance) const;
    [[nodiscard]] bool matchesHarvestable(std::int64_t instance,std::string_view gatherable,Vec3 position) const;
    [[nodiscard]] bool harvestableOverlaps(std::int64_t instance,Vec3 feet,bool depleted=false) const;
    bool setHarvested(std::int64_t instance,bool depleted) const;
    void resetHarvested() const;
    [[nodiscard]] std::vector<Structure> structures() const;
    bool setStructureActive(std::int64_t instance,bool active) const;
    [[nodiscard]] bool structureOverlaps(std::int64_t instance,Vec3 feet) const;
    [[nodiscard]] std::size_t passableBounds(Vec3 min,Vec3 max) const;
    // Inclusive world-space AABB. The caller performs narrow-phase collision.
    [[nodiscard]] std::vector<Triangle> nearby(Vec3 min, Vec3 max) const;
    // Diagnostics run on a separate Scene reader. Only the changing masks
    // travel from the simulation to that reader.
    enum Layer { baseGeometry, harvested, structureGeometry, settlement, vegetation, station };
    struct Mask { Layer layer; std::int64_t instance; };
    struct Mesh {
        Layer layer{};
        std::int64_t instance{};
        std::string model;
        std::vector<Triangle> faces;
    };
    [[nodiscard]] std::vector<Mask> inactive() const;
    [[nodiscard]] std::vector<Mesh> inspect(Vec3 min, Vec3 max, std::vector<Mask> const& disabled) const;
    struct Surface {
        std::string_view layer;
        std::int64_t instance{}, part{};
        std::string model;
        Vec3 normal{}, point{};
    };
    // Diagnostic short sweep of the same body and live placements as movement.
    // An empty result never grants permission to move.
    [[nodiscard]] std::optional<Surface> firstSurface(Vec3 feet, Vec3 delta, bool walkableOnly=false) const;
    [[nodiscard]] std::size_t cachedCells() const;
    [[nodiscard]] std::size_t loads() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace everward
