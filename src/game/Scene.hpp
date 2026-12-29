#pragma once

#include "game/Geometry.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace everward {

// Read-only format 2 instance index. One simulation thread owns the caches.
class Scene {
public:
    explicit Scene(std::filesystem::path const& file);
    ~Scene();
    [[nodiscard]] std::string const& id() const;
    // Inclusive world-space AABB. The caller performs narrow-phase collision.
    [[nodiscard]] std::vector<Triangle> nearby(Vec3 min, Vec3 max) const;
    [[nodiscard]] std::size_t cachedCells() const;
    [[nodiscard]] std::size_t loads() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace everward
