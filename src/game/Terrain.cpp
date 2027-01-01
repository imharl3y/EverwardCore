#include "game/Terrain.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace everward {
namespace {

constexpr std::size_t headerSize = 4096;
constexpr std::size_t byteBudget = 256 * 1024 * 1024;
// A tile of the real map has 2048 rows, 8 MB. Reading all of it took half a
// step, and with characters at rest in more tiles than fit, every step read
// them all again.
constexpr std::uint32_t stripRows = 64;
constexpr std::uint32_t maxSide = 4096;

std::string uuid(std::string id) {
    if (id.size() != 36)
        throw std::runtime_error("Invalid terrain UUID");
    for (std::size_t i = 0; i < id.size(); ++i) {
        auto& c = id[i];
        if (c >= 'A' && c <= 'F')
            c = static_cast<char>(c - 'A' + 'a');
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            throw std::runtime_error("Invalid terrain UUID");
    }
    return id;
}

// Parse the padded JSON with the same JSON1 dependency as snapshot import.
// Reject repeated keys, JSON booleans and dimensions coerced from reals.
struct Header {
    std::string id;
    std::uint32_t side, columns, rows;
    double spacing, scale, x, y, ocean;
};

Header readHeader(std::ifstream& file) {
    std::array<char, headerSize> raw;
    if (!file.read(raw.data(), headerSize) || std::ranges::find(raw, '\0') != raw.end())
        throw std::runtime_error("Invalid terrain header");

    sqlite3* db = nullptr;
    int rc = sqlite3_open(":memory:", &db);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> owner(db, sqlite3_close);
    if (rc != SQLITE_OK)
        throw std::runtime_error("Cannot start terrain parser");

    constexpr auto query = R"sql(
        SELECT json_extract(?1,'$.id'), json_extract(?1,'$.size'),
               json_extract(?1,'$.columns'), json_extract(?1,'$.rows'),
               json_extract(?1,'$.spacing'), json_extract(?1,'$.scale'),
               json_extract(?1,'$.offset_x'), json_extract(?1,'$.offset_y'),
               json_extract(?1,'$.ocean')
        WHERE json_valid(?1) AND json_type(?1) = 'object'
          AND json_type(?1,'$.version') = 'integer' AND json_extract(?1,'$.version') = 1
          AND json_type(?1,'$.id') = 'text'
          AND NOT EXISTS (SELECT key FROM json_each(?1) GROUP BY key HAVING COUNT(*) > 1)
          AND NOT EXISTS (SELECT 1 FROM json_each(?1)
              WHERE key IN ('size','columns','rows','spacing','scale','offset_x','offset_y','ocean')
                AND type NOT IN ('integer','real'))
    )sql";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, query, -1, &stmt, nullptr) != SQLITE_OK)
        throw std::runtime_error("Terrain parsing requires SQLite JSON functions");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> cleanup(stmt, sqlite3_finalize);
    if (sqlite3_bind_text(stmt, 1, raw.data(), static_cast<int>(raw.size()), SQLITE_STATIC) != SQLITE_OK ||
        sqlite3_step(stmt) != SQLITE_ROW)
        throw std::runtime_error("Invalid or unsupported terrain header");

    auto dimension = [stmt](int column) {
        auto n = sqlite3_column_int64(stmt, column);
        if (sqlite3_column_type(stmt, column) != SQLITE_INTEGER || n <= 0 || n > INT32_MAX)
            throw std::runtime_error("Invalid terrain dimensions");
        return static_cast<std::uint32_t>(n);
    };
    auto numeric = [stmt](int column) {
        int type = sqlite3_column_type(stmt, column);
        auto value = sqlite3_column_double(stmt, column);
        if ((type != SQLITE_INTEGER && type != SQLITE_FLOAT) || !std::isfinite(value))
            throw std::runtime_error("Invalid terrain numeric field");
        return value;
    };
    auto text = reinterpret_cast<char const*>(sqlite3_column_text(stmt, 0));
    if (!text)
        throw std::runtime_error("Missing terrain UUID");
    return {uuid({text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 0))}),
            dimension(1), dimension(2), dimension(3), numeric(4), numeric(5), numeric(6), numeric(7), numeric(8)};
}

} // namespace

Terrain::Terrain(std::filesystem::path const& path, std::size_t capacity) {
    if (capacity == 0)
        throw std::invalid_argument("Terrain cache capacity must be positive");
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("Expected a terrain file");
    file_.open(path, std::ios::binary);
    auto h = readHeader(file_);
    // Both sample counts fit signed 32-bit, so the byte extent fits signed 64-bit.
    if (h.side > maxSide || h.columns > INT32_MAX / h.side || h.rows > INT32_MAX / h.side)
        throw std::runtime_error("Terrain dimensions exceed supported range");
    id_ = std::move(h.id);
    side_ = h.side;
    columns_ = h.columns;
    width_ = side_ * columns_;
    height_ = side_ * h.rows;
    auto bytes = static_cast<std::int64_t>(headerSize) + 2LL * width_ * height_;
    file_.seekg(0, std::ios::end);
    if (file_.tellg() != std::streampos(bytes))
        throw std::runtime_error("Terrain file length does not match dimensions");

    spacing_ = h.spacing;
    ocean_ = h.ocean;
    scale_ = h.scale;
    x0_ = h.x;
    y0_ = h.y;
    x1_ = x0_ + (width_ - 1) * spacing_;
    y1_ = y0_ + (height_ - 1) * spacing_;
    if (spacing_ <= 0 || scale_ <= 0 || !std::isfinite(scale_ * UINT16_MAX) ||
        !std::isfinite(x1_) || !std::isfinite(y1_) ||
        (width_ > 1 && x1_ <= x0_) || (height_ > 1 && y1_ <= y0_))
        throw std::runtime_error("Invalid terrain scale or bounds");

    // `capacity` counts whole tiles. The same memory holds more strips.
    strip_ = side_ % stripRows == 0 ? stripRows : side_;
    auto strips = std::size_t{side_ / strip_};
    capacity_ = std::min({capacity * strips, byteBudget / (2 * side_ * strip_), std::size_t{1024}});
}

bool Terrain::contains(double x, double y) const noexcept {
    return x >= x0_ && y >= y0_ && x <= x1_ && y <= y1_;
}

Vec3 Terrain::clampXY(Vec3 p) const {
    if (!std::isfinite(p.x) || !std::isfinite(p.y))
        throw std::invalid_argument("Nonfinite terrain coordinates");
    return {std::clamp(p.x, x0_, x1_), std::clamp(p.y, y0_, y1_), p.z};
}

Terrain::Tile const& Terrain::fetch(std::uint64_t index) const {
    auto hit = std::ranges::find(tiles_, index, &Tile::index);
    if (hit != tiles_.end()) {
        tiles_.splice(tiles_.begin(), tiles_, hit);
        return tiles_.front();
    }

    // Reuse the oldest buffer so even a miss at capacity stays within budget.
    auto count = 2 * side_ * strip_;
    Tile tile{index, {}};
    if (tiles_.size() == capacity_) {
        tile.bytes = std::move(tiles_.back().bytes);
        tiles_.pop_back();
    }
    tile.bytes.resize(count);
    file_.seekg(static_cast<std::streamoff>(headerSize + index * count));
    if (!file_.read(reinterpret_cast<char*>(tile.bytes.data()), count))
        throw std::runtime_error("Could not read terrain tile");
    tiles_.push_front(std::move(tile));
    ++loads_;
    return tiles_.front();
}

double Terrain::sample(std::uint32_t x, std::uint32_t y) const {
    auto index = (std::uint64_t{y / side_} * columns_ + x / side_) * (side_ / strip_) + y % side_ / strip_;
    auto offset = 2 * (y % strip_ * side_ + x % side_);
    auto const& bytes = fetch(index).bytes;
    return (bytes[offset] | (bytes[offset + 1] << 8)) * scale_;
}

double Terrain::height(double x, double y) const {
    if (!contains(x, y))
        throw std::out_of_range("Position outside terrain");

    // At a rounded outer bound, address the last sample directly. Skip neighbours
    // with zero weight to avoid reading extra tiles on an exact lattice point.
    auto fx = x == x1_ ? width_ - 1.0 : std::min((x - x0_) / spacing_, width_ - 1.0);
    auto fy = y == y1_ ? height_ - 1.0 : std::min((y - y0_) / spacing_, height_ - 1.0);
    auto i = static_cast<std::uint32_t>(fx), j = static_cast<std::uint32_t>(fy);
    auto row = [&](std::uint32_t r) {
        double left = sample(i, r);
        double u = fx - i;
        return u == 0 ? left : (1 - u) * left + u * sample(i + 1, r);
    };
    double south = row(j);
    double v = fy - j;
    return v == 0 ? south : (1 - v) * south + v * row(j + 1);
}

} // namespace everward
