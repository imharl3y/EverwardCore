#pragma once

#include "game/Geometry.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <list>
#include <string>
#include <vector>

namespace everward {

// Read-only v1 elevation grid. The simulation thread owns the input and LRU.
// Height queries use metres, with the last sample on each axis included.
class Terrain {
public:
    explicit Terrain(std::filesystem::path const& path, std::size_t capacity = 16);

    [[nodiscard]] double height(double x, double y) const;
    [[nodiscard]] bool contains(double x, double y) const noexcept;
    [[nodiscard]] Vec3 clampXY(Vec3 p) const;
    [[nodiscard]] double spacing() const noexcept { return spacing_; }
    [[nodiscard]] double ocean() const noexcept { return ocean_; }
    [[nodiscard]] std::size_t cachedTiles() const noexcept { return tiles_.size(); }
    [[nodiscard]] std::size_t loads() const noexcept { return loads_; }
    [[nodiscard]] std::string const& id() const noexcept { return id_; }

private:
    struct Tile {
        std::uint64_t index;
        std::vector<unsigned char> bytes;
    };

    [[nodiscard]] double sample(std::uint32_t x, std::uint32_t y) const;
    [[nodiscard]] Tile const& fetch(std::uint64_t index) const;

    std::string id_;
    std::uint32_t side_, columns_, width_, height_;
    std::uint32_t strip_; // rows read at once
    double x0_, y0_, x1_, y1_, spacing_, scale_, ocean_;
    std::size_t capacity_;
    mutable std::ifstream file_;
    mutable std::list<Tile> tiles_;
    mutable std::size_t loads_{};
};

} // namespace everward
