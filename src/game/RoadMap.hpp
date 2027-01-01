#pragma once

#include "game/Geometry.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <vector>

namespace everward {

// Where the game's own ground map says 'roads'. A mount is faster there.
// Written by tools/export_roads.py, read once and never changed.
class RoadMap {
public:
    enum class Ground : std::uint8_t { unknown,open,road };
    // INFERRED, m round the middle of a settlement. In Windsward a mount keeps
    // another speed up to the gate, 103 m out. Where the others end is not known.
    static constexpr double town=150;

    struct Header {
        std::array<char,8> magic{};
        std::int32_t x{},y{},width{},height{}; // first corner in m, size in cells
        float cell{};
        std::int32_t towns{};
    };
    static constexpr std::array<char,8> magic{'E','V','R','O','A','D','S','1'};

    RoadMap(Header head,std::vector<std::array<float,2>> towns,std::vector<std::uint8_t> bits)
        : head_(head),towns_(std::move(towns)),bits_(std::move(bits)) {}

    // Nothing when the file is missing or not what it should be.
    [[nodiscard]] static std::shared_ptr<RoadMap const> load(std::filesystem::path const& path) {
        std::ifstream in(path,std::ios::binary);
        Header h;
        if (!in.read(reinterpret_cast<char*>(&h),sizeof h) || h.magic!=magic || !(h.cell>0) ||
            h.width<=0 || h.height<=0 || h.width>1<<15 || h.height>1<<15 || h.width%8 || h.towns<0 || h.towns>4096) return {};
        std::vector<std::array<float,2>> towns(static_cast<std::size_t>(h.towns));
        std::vector<std::uint8_t> bits(static_cast<std::size_t>(h.width/8)*static_cast<std::size_t>(h.height));
        if (!in.read(reinterpret_cast<char*>(towns.data()),static_cast<std::streamsize>(towns.size()*sizeof towns[0])) ||
            !in.read(reinterpret_cast<char*>(bits.data()),static_cast<std::streamsize>(bits.size()))) return {};
        return std::make_shared<RoadMap const>(h,std::move(towns),std::move(bits));
    }

    [[nodiscard]] Ground at(Vec3 p) const {
        double x=std::floor((p.x-head_.x)/head_.cell),y=std::floor((p.y-head_.y)/head_.cell);
        if (!(x>=0 && y>=0 && x<head_.width && y<head_.height)) return Ground::unknown;
        for (auto const& t:towns_) if (std::hypot(p.x-t[0],p.y-t[1])<town) return Ground::unknown;
        auto col=static_cast<std::size_t>(x),row=static_cast<std::size_t>(y);
        return bits_[row*static_cast<std::size_t>(head_.width/8)+col/8]>>(col%8)&1 ? Ground::road : Ground::open;
    }

private:
    Header head_;
    std::vector<std::array<float,2>> towns_;
    std::vector<std::uint8_t> bits_;
};
static_assert(sizeof(RoadMap::Header)==32);

} // namespace everward
