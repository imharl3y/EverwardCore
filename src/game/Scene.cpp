#include "game/Scene.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <list>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace everward {
namespace {

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Matrix = std::array<double, 12>;
using Bounds = std::array<double, 6>;
using Part = std::pair<sqlite3_int64, Bounds>;
using Projection = std::pair<sqlite3_int64, Matrix>;
using Cell = std::array<std::int64_t, 3>;
using Candidates = std::vector<std::pair<Projection, Bounds>>;
constexpr double edge = 8;
constexpr std::size_t maxCandidates = 8192;

Connection openScene(std::filesystem::path const& file) {
    auto path = std::filesystem::absolute(file).u8string();
    if (path.find(u8'\0') != path.npos || !std::filesystem::is_regular_file(file))
        throw std::runtime_error("Expected a local scene file");
    sqlite3* raw = nullptr;
    auto code = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
    Connection db(raw, sqlite3_close);
    if (code != SQLITE_OK || sqlite3_exec(raw, "PRAGMA trusted_schema=OFF; BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("Cannot open collision scene read-only");
    return db;
}

class Query {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, sqlite3_finalize};
public:
    Query(Connection const& db, char const* sql) {
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr) != SQLITE_OK)
            throw std::runtime_error("Invalid collision index schema or missing SQLite RTree support");
        stmt_.reset(raw);
    }

    void bind(sqlite3_int64 key) {
        sqlite3_reset(stmt_.get());
        if (sqlite3_bind_int64(stmt_.get(), 1, key) != SQLITE_OK)
            throw std::runtime_error("Cannot bind scene key");
    }

    void bind(Bounds const& box) {
        sqlite3_reset(stmt_.get());
        int i = 1;
        for (double value : box)
            if (sqlite3_bind_double(stmt_.get(), i++, value) != SQLITE_OK)
                throw std::runtime_error("Cannot bind scene bounds");
    }

    bool next() {
        int result = sqlite3_step(stmt_.get());
        if (result == SQLITE_ROW) return true;
        if (result == SQLITE_DONE) return false;
        throw std::runtime_error("Failed to read collision index");
    }

    sqlite3_int64 integer(int i) const {
        if (sqlite3_column_type(stmt_.get(), i) != SQLITE_INTEGER)
            throw std::runtime_error("Invalid scene identifier");
        return sqlite3_column_int64(stmt_.get(), i);
    }

    std::string uuid(int i) const {
        auto* s = stmt_.get();
        if (sqlite3_column_type(s, i) != SQLITE_TEXT || sqlite3_column_bytes(s, i) != 36)
            throw std::runtime_error("Expected a scene UUID");
        auto text = reinterpret_cast<char const*>(sqlite3_column_text(s, i));
        if (!text) throw std::bad_alloc();
        std::string value(text, 36);
        for (std::size_t j = 0; j < value.size(); ++j) {
            bool dash = j == 8 || j == 13 || j == 18 || j == 23;
            if (dash ? value[j] != '-' : std::string_view("0123456789abcdefABCDEF").find(value[j]) == value.npos)
                throw std::runtime_error("Invalid scene UUID");
        }
        return value;
    }

    template<std::size_t N>
    std::array<double, N> values(int i, std::size_t row = 0, std::size_t rows = 1) const {
        static_assert(sizeof(double) == 8);
        auto* s = stmt_.get();
        if (sqlite3_column_type(s, i) != SQLITE_BLOB || bytes(i) != N * sizeof(double) * rows || row >= rows)
            throw std::runtime_error("Invalid scene blob length");
        auto* data = static_cast<unsigned char const*>(sqlite3_column_blob(s, i));
        if (!data) throw std::bad_alloc();
        std::array<double, N> result;
        for (std::size_t j = 0; j < N; ++j) {
            std::uint64_t bits;
            std::memcpy(&bits, data + (row * N + j) * 8, 8);
            if constexpr (std::endian::native == std::endian::big) bits = std::byteswap(bits);
            result[j] = std::bit_cast<double>(bits);
            if (!std::isfinite(result[j])) throw std::runtime_error("Nonfinite collision geometry");
        }
        return result;
    }

    std::size_t bytes(int i) const {
        return static_cast<std::size_t>(sqlite3_column_bytes(stmt_.get(), i));
    }
};

template<typename Key, typename Value, std::size_t Capacity>
class Lru {
    std::list<Key> order_;
    std::map<Key, std::pair<Value, typename std::list<Key>::iterator>> entries_;
public:
    std::size_t size() const { return entries_.size(); }
    Value const& get(Key const& key, auto load) {
        if (auto found = entries_.find(key); found != entries_.end()) {
            order_.splice(order_.begin(), order_, found->second.second);
            return found->second.first;
        }
        auto value = load();
        order_.push_front(key);
        try {
            auto inserted = entries_.try_emplace(key, std::move(value), order_.begin()).first;
            if (size() > Capacity) {
                entries_.erase(order_.back());
                order_.pop_back();
            }
            return inserted->second.first;
        } catch (...) {
            order_.pop_front();
            throw;
        }
    }
};

bool overlaps(Bounds const& a, Bounds const& b) {
    for (unsigned i : {0u, 2u, 4u})
        if (a[i] > b[i+1] || a[i+1] < b[i]) return false;
    return true;
}

// Each part stores alternating local center and half-extent along X, Y, Z.
// Instance matrices use three basis columns followed by a translation.
Bounds project(Bounds const& part, Matrix const& m) {
    Bounds box{};
    for (std::size_t i = 0; i < 3; ++i) {
        double center = m[i]*part[0] + m[i+3]*part[2] + m[i+6]*part[4] + m[i+9];
        double radius = std::abs(m[i])*part[1] + std::abs(m[i+3])*part[3] + std::abs(m[i+6])*part[5];
        box[2*i] = center - radius;
        box[2*i+1] = center + radius;
        if (!std::isfinite(box[2*i]) || !std::isfinite(box[2*i+1]))
            throw std::runtime_error("Projected collision bounds overflow");
    }
    return box;
}

Vec3 transform(double const* p, Matrix const& m) {
    auto axis = [&](std::size_t i) {
        double value = m[i+9] + p[0]*m[i] + p[1]*m[i+3] + p[2]*m[i+6];
        if (!std::isfinite(value)) throw std::runtime_error("Projected vertex overflow");
        return value;
    };
    return {axis(0), axis(1), axis(2)};
}

Bounds bounds(Triangle const& t) {
    auto const& [a,b,c] = t;
    return {std::min({a.x,b.x,c.x}), std::max({a.x,b.x,c.x}),
            std::min({a.y,b.y,c.y}), std::max({a.y,b.y,c.y}),
            std::min({a.z,b.z,c.z}), std::max({a.z,b.z,c.z})};
}

} // namespace

struct Scene::Impl {
    Connection db;
    std::string id;
    Query instances, parts, faces;
    Lru<Cell, Candidates, 128> cells;
    Lru<sqlite3_int64, std::vector<Part>, 128> models;
    Lru<Projection, std::vector<Triangle>, 512> projections;
    std::size_t loads{};

    explicit Impl(std::filesystem::path const& file)
        : db(openScene(file)),
          instances(db, "SELECT i.model,i.matrix FROM bounds b JOIN instances i ON i.id=b.id "
                        "WHERE b.x1>=? AND b.x0<=? AND b.y1>=? AND b.y0<=? AND b.z1>=? AND b.z0<=?"),
          parts(db, "SELECT id,extent FROM parts WHERE model=?"),
          faces(db, "SELECT data FROM parts WHERE id=?") {
        Query header(db, "SELECT format,id,json_valid(info) FROM scene LIMIT 2");
        if (!header.next() || header.integer(0) != 2 || header.integer(2) != 1)
            throw std::runtime_error("Expected format 2 collision scene");
        id = header.uuid(1);
        if (header.next()) throw std::runtime_error("Ambiguous collision scene");
    }

    std::vector<Part> modelParts(sqlite3_int64 model) {
        parts.bind(model);
        std::vector<Part> result;
        while (parts.next()) {
            auto extent = parts.values<6>(1);
            if (extent[1] < 0 || extent[3] < 0 || extent[5] < 0 || result.size() >= 4096)
                throw std::runtime_error("Invalid collision model");
            result.emplace_back(parts.integer(0), extent);
        }
        if (result.empty()) throw std::runtime_error("Unknown collision model");
        return result;
    }

    Candidates lookup(Bounds const& area) {
        instances.bind(area);
        Candidates result;
        std::size_t inspected = 0;
        while (instances.next()) {
            auto model = instances.integer(0);
            auto matrix = instances.values<12>(1);
            for (auto const& [key, extent] : models.get(model, [&] { return modelParts(model); })) {
                if (++inspected > 262144) throw std::length_error("Collision query covers too many parts");
                auto box = project(extent, matrix);
                if (!overlaps(area, box)) continue;
                if (result.size() >= maxCandidates) throw std::length_error("Too many collision candidates");
                result.emplace_back(Projection{key, matrix}, box);
            }
        }
        ++loads;
        return result;
    }

    std::vector<Triangle> read(Projection const& key) {
        faces.bind(key.first);
        if (!faces.next()) throw std::runtime_error("Missing mesh part");
        auto count = faces.bytes(0) / 72;
        if (!count || count > 32) throw std::runtime_error("Invalid triangle batch size");
        std::vector<Triangle> result;
        result.reserve(count);
        for (std::size_t j = 0; j < count; ++j) {
            auto f = faces.values<9>(0, j, count);
            result.push_back({transform(f.data(), key.second), transform(f.data()+3, key.second),
                              transform(f.data()+6, key.second)});
        }
        if (faces.next()) throw std::runtime_error("Ambiguous mesh part");
        return result;
    }

    std::vector<Triangle> query(Bounds const& area) {
        Cell low{}, high{};
        double volume = 1;
        for (std::size_t i = 0; i < 3; ++i) {
            double lo = area[2*i], hi = area[2*i+1];
            if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi)
                throw std::invalid_argument("Invalid collision query bounds");
            // Keep cell endpoints exactly representable in metres.
            if (lo < -0x1p52 || hi > 0x1p52)
                throw std::invalid_argument("Collision query outside the grid");
            low[i] = static_cast<std::int64_t>(std::floor(lo / edge));
            high[i] = static_cast<std::int64_t>(std::floor(hi / edge));
            volume *= static_cast<double>(high[i] - low[i] + 1);
        }

        // Sorting shared projections gives identical results across cache hits,
        // adjacent cells, duplicate placements and direct RTree lookups.
        std::set<Projection> unique;
        auto collect = [&](Candidates const& candidates) {
            for (auto const& [key, box] : candidates) {
                if (overlaps(area, box)) unique.insert(key);
                if (unique.size() > maxCandidates) throw std::length_error("Too many collision candidates");
            }
        };
        if (volume > 64) {
            collect(lookup(area));
        } else {
            for (auto i = low[0]; i <= high[0]; ++i)
                for (auto j = low[1]; j <= high[1]; ++j)
                    for (auto k = low[2]; k <= high[2]; ++k)
                        collect(cells.get({i,j,k}, [&] {
                            auto x = static_cast<double>(i)*edge, y = static_cast<double>(j)*edge;
                            auto z = static_cast<double>(k)*edge;
                            return lookup({x,x+edge,y,y+edge,z,z+edge});
                        }));
        }

        std::vector<Triangle> result;
        for (auto const& key : unique)
            for (auto const& face : projections.get(key, [&] { return read(key); }))
                if (overlaps(bounds(face), area)) result.push_back(face);
        return result;
    }
};

Scene::Scene(std::filesystem::path const& file) : impl_(std::make_unique<Impl>(file)) {}
Scene::~Scene() = default;
std::string const& Scene::id() const { return impl_->id; }
std::size_t Scene::cachedCells() const { return impl_->cells.size(); }
std::size_t Scene::loads() const { return impl_->loads; }
std::vector<Triangle> Scene::nearby(Vec3 min, Vec3 max) const {
    return impl_->query({min.x,max.x,min.y,max.y,min.z,max.z});
}

} // namespace everward
