#include "game/Scene.hpp"
#include "game/Collision.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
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
struct Candidate {Projection key; Bounds box; sqlite3_int64 instance;};
using Candidates = std::vector<Candidate>;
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

    double number(int i) const {
        auto type=sqlite3_column_type(stmt_.get(),i);
        double v=sqlite3_column_double(stmt_.get(),i);
        if ((type!=SQLITE_FLOAT && type!=SQLITE_INTEGER) || !std::isfinite(v))
            throw std::runtime_error("Invalid collision coordinate");
        return v;
    }

    std::string text(int i, std::size_t limit=128) const {
        if (sqlite3_column_type(stmt_.get(),i)!=SQLITE_TEXT || bytes(i)>limit)
            throw std::runtime_error("Invalid collision label");
        auto value=reinterpret_cast<char const*>(sqlite3_column_text(stmt_.get(),i));
        if (!value) throw std::bad_alloc();
        return {value,bytes(i)};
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
    std::unique_ptr<Impl> supplement, depleted, barriers;
    std::set<sqlite3_int64> hidden;
    std::map<std::string,std::vector<sqlite3_int64>,std::less<>> stationInstances;
    struct Node {std::string name; Vec3 origin; Bounds intact,cut; bool passable;};
    std::map<sqlite3_int64,Node> harvestable;
    std::map<sqlite3_int64,Structure> structures;
    std::uint64_t revision{};
    std::unique_ptr<Query> brush;
    std::array<std::vector<Triangle>,5> campShapes; // in the camp's own space
    struct Standing { int tier{}; Bounds box{}; std::vector<Triangle> faces; };
    std::map<std::int64_t,Standing> camps;

    // Supplemental scenes are sparse. Mark every 32 m column touched by
    // an indexed extent, including both endpoints at cell boundaries.
    static constexpr int side=14336/32;
    using Footprint=std::bitset<side*side>;
    std::unique_ptr<Footprint> footprint;
    void indexColumns() {
        auto occupied=std::make_unique<Footprint>();
        Query extents(db,"SELECT x0,x1,y0,y1 FROM bounds");
        while (extents.next()) {
            double x0=extents.number(0),x1=extents.number(1),y0=extents.number(2),y1=extents.number(3);
            if (x0<0 || x1>=14336 || y0<0 || y1>=14336 || x1-x0>1024 || y1-y0>1024)
                return; // Unknown map dimensions. Use the ordinary RTree.
            for (int y=int(y0/32);y<=int(y1/32);++y)
                for (int x=int(x0/32);x<=int(x1/32);++x) occupied->set(y*side+x);
        }
        footprint=std::move(occupied);
    }
    bool emptyColumn(Bounds const& a) const {
        if (!footprint || a[0]<0 || a[2]<0 || a[1]>=14336 || a[3]>=14336 ||
            a[1]-a[0]>64 || a[3]-a[2]>64) return false;
        for (int y=int(a[2]/32);y<=int(a[3]/32);++y)
            for (int x=int(a[0]/32);x<=int(a[1]/32);++x)
                if ((*footprint)[y*side+x]) return false;
        return true;
    }

    explicit Impl(std::filesystem::path const& file)
        : db(openScene(file)),
          instances(db, "SELECT i.model,i.matrix,i.id FROM bounds b JOIN instances i ON i.id=b.id "
                        "WHERE b.x1>=? AND b.x0<=? AND b.y1>=? AND b.y0<=? AND b.z1>=? AND b.z0<=?"),
          parts(db, "SELECT id,extent FROM parts WHERE model=?"),
          faces(db, "SELECT data FROM parts WHERE id=?") {
        Query header(db, "SELECT format,id,json_valid(info) FROM scene LIMIT 2");
        if (!header.next() || header.integer(0) != 2 || header.integer(2) != 1)
            throw std::runtime_error("Expected format 2 collision scene");
        id = header.uuid(1);
        if (header.next()) throw std::runtime_error("Ambiguous collision scene");
    }

    void loadHarvestables(std::filesystem::path const& path) {
        depleted=std::make_unique<Impl>(path);
        Query metadata(depleted->db,R"sql(
            SELECT scene_id,id,json_extract(info,'$.objects')
            FROM metadata JOIN scene USING(id) WHERE metadata.format=1
             AND (SELECT count(*) FROM instances)+(SELECT count(*) FROM passable)=
                 (SELECT count(*) FROM destructibles)
        )sql");
        if (!metadata.next() || metadata.uuid(0)!=id || metadata.uuid(1)!=depleted->id)
            throw std::runtime_error("Harvestable collision index belongs to another world");
        auto count=metadata.integer(2);
        if (count<=0 || metadata.next()) throw std::runtime_error("Invalid harvestable metadata");
        Query nodes(depleted->db,R"sql(
            SELECT d.instance_id,d.gatherable,d.x,d.y,d.z,i.matrix,
                   i.id IS NOT NULL,p.instance_id IS NOT NULL,b.x0,b.x1,b.y0,b.y1,b.z0,b.z1
            FROM destructibles d LEFT JOIN instances i ON i.id=d.instance_id
            LEFT JOIN passable p USING(instance_id)
            LEFT JOIN bounds b ON i.id=b.id
            WHERE i.id IS NULL OR b.id IS NOT NULL
        )sql");
        Query original(db,"SELECT matrix,x0,x1,y0,y1,z0,z1 FROM instances JOIN bounds USING(id) WHERE id=?");
        while (nodes.next()) {
            auto key=nodes.integer(0);
            original.bind(key);
            if (key<=0 || !original.next() || nodes.integer(6)==nodes.integer(7))
                throw std::runtime_error("Missing or ambiguous harvested state");
            auto matrix=original.values<12>(0);
            Vec3 p{nodes.number(2),nodes.number(3),nodes.number(4)};
            Node node{nodes.text(1),p,{},{},nodes.integer(7)!=0};
            for (int i=0;i<6;++i) {
                node.intact[i]=original.number(1+i);
                if (!node.passable) node.cut[i]=nodes.number(8+i);
            }
            if (p!=Vec3{matrix[9],matrix[10],matrix[11]} ||
                (nodes.integer(6) && matrix!=nodes.values<12>(5)) ||
                !harvestable.emplace(key,std::move(node)).second)
                throw std::runtime_error("Mismatched harvestable placement");
        }
        if (std::cmp_not_equal(count,harvestable.size()))
            throw std::runtime_error("Incomplete harvestable index");
        depleted->indexColumns();
    }

    void loadStructures(std::filesystem::path const& path) {
        barriers=std::make_unique<Impl>(path);
        Query header(barriers->db,R"sql(
            SELECT json_extract(info,'$.source_world'),json_extract(info,'$.objects') FROM scene
            WHERE (SELECT count(*) FROM instances)=(SELECT count(*) FROM structures)
        )sql");
        if (!header.next() || header.uuid(0)!=id)
            throw std::runtime_error("Structure index belongs to another world");
        auto count=header.integer(1);
        Query records(barriers->db,R"sql(
            SELECT s.id,s.kind,s.active,b.x0,b.x1,b.y0,b.y1,b.z0,b.z1,
                   (s.kind='crate' AND s.name='gimmick_destructible_boxa' AND
                    s.source LIKE '%/universal/gimmicks/destructablebarrier/gimmick_destructible_boxa.dynamicslice')
                OR (s.kind='plank' AND s.name='gimmick_destructible_wood_a' AND
                    s.source LIKE '%/universal/gimmicks/destructablebarrier/gimmick_destructible_wood_a.dynamicslice')
            FROM structures s JOIN instances i ON s.id=i.id JOIN bounds b ON b.id=s.id
        )sql");
        Query primary(db,"SELECT 1 FROM instances WHERE id=?");
        while (records.next()) {
            auto key=records.integer(0);
            auto kind=records.text(1);
            primary.bind(key);
            Box box{{records.number(3),records.number(5),records.number(7)},
                    {records.number(4),records.number(6),records.number(8)}};
            if (key<=0 || primary.next() || records.integer(2)!=1 ||
                (kind!="bridge" && kind!="crate" && kind!="wall" && kind!="plank") ||
                !structures.emplace(key,Structure{key,kind,box,true,records.integer(9)==1}).second)
                throw std::runtime_error("Invalid dynamic structure");
        }
        if (count<=0 || std::cmp_not_equal(count,structures.size()))
            throw std::runtime_error("Incomplete structure index");
        barriers->indexColumns();
    }

    bool overlapsBody(sqlite3_int64 instance,Vec3 feet) {
        auto facesHere=query({feet.x-.35,feet.x+.35,feet.y-.35,feet.y+.35,feet.z,feet.z+1.8},nullptr,instance);
        try { (void)sweep(feet,{},facesHere,{}); }
        catch (std::invalid_argument const&) {return true;}
        return false;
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
                result.push_back({{key,matrix},box,instances.integer(2)});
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

    // Filter after lookup. An RTree cell may remain cached across many
    // harvest, respawn and barrier transitions.
    std::vector<Triangle> query(Bounds const& area,std::set<sqlite3_int64> const* only=nullptr,
                                sqlite3_int64 probe=0,
                                std::vector<std::pair<sqlite3_int64,sqlite3_int64>>* source=nullptr) {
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

        if (emptyColumn(area)) return {};
        // Sorting shared projections gives identical results across cache hits,
        // adjacent cells, duplicate placements and direct RTree lookups.
        std::set<Projection> unique;
        std::map<Projection,sqlite3_int64> owner;
        auto collect = [&](Candidates const& candidates) {
            for (auto const& [key, box, instance] : candidates) {
                if (probe ? instance!=probe :
                    (hidden.contains(instance) || (only && !only->contains(instance)))) continue;
                if (!overlaps(area, box)) continue;
                unique.insert(key);
                if (source) {
                    auto [it,inserted]=owner.try_emplace(key,instance);
                    if (!inserted) it->second=std::min(it->second,instance);
                }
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
                if (overlaps(bounds(face), area)) {
                    result.push_back(face);
                    if (source) source->emplace_back(owner.at(key),key.first);
                }
        return result;
    }
};

Scene::Scene(std::filesystem::path const& file) : impl_(std::make_unique<Impl>(file)) {
    if (file.filename()=="world-collision.sqlite") {
        auto nodes=file.parent_path()/"harvestables.sqlite";
        auto structures=file.parent_path()/"structures.sqlite";
        if (std::filesystem::exists(nodes)) impl_->loadHarvestables(nodes);
        if (std::filesystem::exists(structures)) impl_->loadStructures(structures);
    }
    // A supplemental index is derived from the same world, with a separate
    // namespace for part and model IDs. Do not change the save's world ID.
    auto extra=file;
    extra.replace_extension(".supplement.sqlite");
    if (!std::filesystem::exists(extra)) return;
    auto layer=std::make_unique<Impl>(extra);
    Query binding(layer->db,R"sql(
        SELECT json_extract(info,'$.base') FROM scene
        WHERE json_extract(info,'$.layer')='static-settlements-v1'
          AND json_extract(info,'$.objects')=(SELECT count(*) FROM instances)
          AND json_extract(info,'$.objects')>0
    )sql");
    if (layer->id!=impl_->id || !binding.next() || binding.uuid(0)!=impl_->id || binding.next())
        throw std::runtime_error("Supplemental collision index does not match the world scene");
    Query hasBrush(layer->db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='brush_bounds'");
    if (hasBrush.next()) impl_->brush=std::make_unique<Query>(layer->db,
        "SELECT count(*) FROM brush_bounds WHERE x1>=? AND x0<=? AND y1>=? AND y0<=? AND z1>=? AND z0<=?");
    layer->indexColumns();
    impl_->supplement=std::move(layer);
}
Scene::~Scene() = default;
std::string const& Scene::id() const { return impl_->id; }
bool Scene::hasSupplement() const { return bool(impl_->supplement); }
void Scene::loadSettlements(std::filesystem::path const& rules) const {
    auto layer=std::make_unique<Impl>(rules/"settlement-collision.sqlite");
    Query header(layer->db,R"sql(
        SELECT json_extract(info,'$.base') FROM scene
        WHERE json_extract(info,'$.layer')='native-settlements-v1'
          AND json_extract(info,'$.objects')=(SELECT count(*) FROM instances)
          AND json_extract(info,'$.objects')=(SELECT count(*) FROM bounds)
          AND json_extract(info,'$.solids')=(SELECT count(*) FROM solids)
          AND json_extract(info,'$.buildings')=(SELECT count(*) FROM buildings)
          AND json_extract(info,'$.native_models')>0
    )sql");
    if (layer->id!=id() || !header.next() || header.uuid(0)!=id() || header.next())
        throw std::runtime_error("Incorrect native settlement collision index");
    auto source=rules/"station-buildings.json";
    constexpr auto limit=1024*1024;
    if (std::filesystem::file_size(source)>limit) throw std::runtime_error("Oversized station manifest");
    std::ifstream file(source,std::ios::binary);
    std::string manifest{std::istreambuf_iterator<char>{file},{}};
    Query expected(layer->db,"SELECT data FROM source_manifest");
    if (manifest.empty() || !expected.next() || expected.text(0,limit)!=manifest || expected.next())
        throw std::runtime_error("Station buildings changed. Rebuild the native settlement index.");
    Query rows(layer->db,R"sql(
        SELECT b.station,i.id FROM solids s LEFT JOIN buildings b ON s.station=b.station
            LEFT JOIN instances i ON i.id=s.instance
    )sql");
    while (rows.next()) layer->stationInstances[rows.text(0)].push_back(rows.integer(1));
    if (layer->stationInstances.empty()) throw std::runtime_error("No station geometry");
    layer->indexColumns();
    auto brush=std::make_unique<Query>(layer->db,
        "SELECT count(*) FROM brush_bounds WHERE x1>=? AND x0<=? AND y1>=? AND y0<=? AND z1>=? AND z0<=?");
    // Replace the old proxy layer as a unit. Stacking both would retain
    // the very obstructions a changed physics asset is meant to remove.
    impl_->brush=std::move(brush);
    impl_->supplement=std::move(layer);
    ++impl_->revision;
}
std::size_t Scene::stationCount() const {
    return hasSupplement()?impl_->supplement->stationInstances.size():0;
}
bool Scene::setStationActive(std::string_view station,bool active) const {
    if (!hasSupplement()) return false;
    auto& layer=*impl_->supplement;
    auto found=layer.stationInstances.find(station);
    if (found==layer.stationInstances.end()) return false;
    bool changed=false;
    for (auto instance:found->second) {
        if (active) changed|=layer.hidden.erase(instance)!=0;
        else changed|=layer.hidden.insert(instance).second;
    }
    if (changed) ++impl_->revision;
    return true;
}
void Scene::loadCamps(std::filesystem::path const& file) const {
    auto db=openScene(file);
    Query header(db,"SELECT json_extract(info,'$.faces') FROM scene WHERE format=1 AND "
                    "json_extract(info,'$.layer')='camps-v1' AND json_extract(info,'$.faces')=(SELECT count(*) FROM faces)");
    if (!header.next()) throw std::runtime_error("Incorrect camp collision file");
    std::array<std::vector<Triangle>,5> shapes;
    Query rows(db,"SELECT tier,data FROM faces ORDER BY rowid");
    while (rows.next()) {
        auto tier=rows.integer(0);
        if (tier<1 || tier>5) throw std::runtime_error("Unknown camp tier");
        auto v=rows.values<9>(1);
        shapes[static_cast<std::size_t>(tier-1)].push_back({{v[0],v[1],v[2]},{v[3],v[4],v[5]},{v[6],v[7],v[8]}});
    }
    for (auto const& shape:shapes)
        if (shape.empty() || shape.size()>4096) throw std::runtime_error("Incomplete camp collision file");
    impl_->campShapes=std::move(shapes);
}
bool Scene::setCamp(std::int64_t owner,int tier,Vec3 at,double turn) const {
    if (tier<1 || tier>5 || !std::isfinite(at.x+at.y+at.z+turn)) return false;
    auto const& shape=impl_->campShapes[static_cast<std::size_t>(tier-1)];
    if (shape.empty()) return false;
    double c=std::cos(turn),s=std::sin(turn);
    Matrix m{c,s,0,-s,c,0,0,0,1,at.x,at.y,at.z};
    auto corner=[&](Vec3 p) { double v[]{p.x,p.y,p.z}; return transform(v,m); };
    Impl::Standing camp{tier,{},{}};
    for (auto const& t:shape) {
        camp.faces.push_back({corner(t.a),corner(t.b),corner(t.c)});
        auto b=bounds(camp.faces.back());
        if (camp.faces.size()==1) camp.box=b;
        for (unsigned i:{0u,2u,4u}) {
            camp.box[i]=std::min(camp.box[i],b[i]);
            camp.box[i+1]=std::max(camp.box[i+1],b[i+1]);
        }
    }
    impl_->camps.insert_or_assign(owner,std::move(camp));
    ++impl_->revision;
    return true;
}
void Scene::dropCamp(std::int64_t owner) const { if (impl_->camps.erase(owner)) ++impl_->revision; }
std::uint64_t Scene::revision() const {return impl_->revision;}
std::size_t Scene::harvestableCount() const {return impl_->harvestable.size();}
bool Scene::hasHarvestable(std::int64_t instance) const {return impl_->harvestable.contains(instance);}
bool Scene::matchesHarvestable(std::int64_t instance,std::string_view gatherable,Vec3 position) const {
    auto found=impl_->harvestable.find(instance);
    if (found==impl_->harvestable.end() || found->second.name!=gatherable) return false;
    auto p=found->second.origin;
    return std::hypot(p.x-position.x,p.y-position.y,p.z-position.z)<=.001;
}
bool Scene::harvestableOverlaps(std::int64_t instance,Vec3 feet,bool depleted) const {
    auto it=impl_->harvestable.find(instance);
    if (it==impl_->harvestable.end() || (depleted && it->second.passable)) return false;
    if (!overlaps(depleted?it->second.cut:it->second.intact,
                  {feet.x-.35,feet.x+.35,feet.y-.35,feet.y+.35,feet.z,feet.z+1.8})) return false;
    return (depleted?*impl_->depleted:*impl_).overlapsBody(instance,feet);
}
bool Scene::setHarvested(std::int64_t instance,bool depleted) const {
    if (!hasHarvestable(instance)) return false;
    if (depleted ? impl_->hidden.insert(instance).second : impl_->hidden.erase(instance)!=0)
        ++impl_->revision;
    return true;
}
void Scene::resetHarvested() const {
    if (!impl_->hidden.empty()) {impl_->hidden.clear(); ++impl_->revision;}
}
std::vector<Scene::Structure> Scene::structures() const {
    std::vector<Structure> out;
    for (auto const& entry:impl_->structures) out.push_back(entry.second);
    return out;
}
bool Scene::setStructureActive(std::int64_t instance,bool active) const {
    auto it=impl_->structures.find(instance);
    if (it==impl_->structures.end()) return false;
    if (it->second.active==active) return true;
    if (active) impl_->barriers->hidden.erase(instance);
    else impl_->barriers->hidden.insert(instance);
    it->second.active=active;
    it->second.damage=0;
    ++impl_->revision;
    return true;
}
bool Scene::structureOverlaps(std::int64_t instance,Vec3 feet) const {
    return impl_->structures.contains(instance) && impl_->barriers->overlapsBody(instance,feet);
}

// Only the two authored Damageable_ByAll_NotTraversable variants accept
// regular swings. Glyph bridges and barrel-triggered walls are separate.
std::optional<Scene::Contact> Scene::meleeStructure(Vec3 feet,double yaw,double reach) const {
    if (!impl_->barriers || !(reach>0 && reach<=16) || !std::isfinite(yaw)) return {};
    Vec3 start{feet.x,feet.y,feet.z+1};
    Vec3 delta{-std::sin(yaw)*reach,std::cos(yaw)*reach,0};
    constexpr double pad=.01;
    auto x=std::minmax({0.,delta.x});
    auto y=std::minmax({0.,delta.y});
    Bounds area{start.x+x.first-pad,start.x+x.second+pad,start.y+y.first-pad,start.y+y.second+pad,
                start.z-pad,start.z+pad};
    if (impl_->barriers->emptyColumn(area)) return {};
    std::optional<Contact> hit;
    double nearest=reach;
    for (auto const& [id,s]:impl_->structures) {
        if (!s.active || !s.melee) continue;
        auto [a,b]=s.bounds;
        if (!overlaps(area,{a.x,b.x,a.y,b.y,a.z,b.z})) continue;
        auto faces=impl_->barriers->query(area,nullptr,id);
        auto probe=sweep(start,delta,faces,{},pad,pad,SweepMode::firstContact);
        if (probe.normals.empty()) continue;
        auto q=probe.position;
        auto distance=std::hypot(start.x-q.x,start.y-q.y);
        if (distance<nearest) {
            nearest=distance;
            // End the line-of-sight check just on the player's side of
            // the contact so the struck face cannot occlude itself.
            double f=std::min(.00001,distance)/reach;
            hit=Contact{id,{q.x-delta.x*f,q.y-delta.y*f,feet.z},s.damage};
        }
    }
    return hit;
}
bool Scene::damageStructure(std::int64_t instance,int amount,int maximum) const {
    auto it=impl_->structures.find(instance);
    if (it==impl_->structures.end() || !it->second.active || !it->second.melee ||
        amount<=0 || maximum<=0) return false;
    if (amount>=maximum-it->second.damage) return setStructureActive(instance,false);
    it->second.damage+=amount;
    return true;
}
std::size_t Scene::passableBounds(Vec3 min,Vec3 max) const {
    if (!impl_->brush) return 0;
    impl_->brush->bind({min.x,max.x,min.y,max.y,min.z,max.z});
    if (!impl_->brush->next()) throw std::runtime_error("Cannot read passable geometry");
    return static_cast<std::size_t>(impl_->brush->integer(0));
}
std::size_t Scene::cachedCells() const {
    auto n=impl_->cells.size();
    for (auto layer:{impl_->supplement.get(),impl_->depleted.get(),impl_->barriers.get()})
        if (layer) n+=layer->cells.size();
    return n;
}
std::size_t Scene::loads() const {
    auto n=impl_->loads;
    for (auto layer:{impl_->supplement.get(),impl_->depleted.get(),impl_->barriers.get()})
        if (layer) n+=layer->loads;
    return n;
}
std::vector<Triangle> Scene::nearby(Vec3 min, Vec3 max) const {
    Bounds area{min.x,max.x,min.y,max.y,min.z,max.z};
    auto faces=impl_->query(area);
    if (!impl_->hidden.empty()) {
        auto replacement=impl_->depleted->query(area,&impl_->hidden);
        faces.insert(faces.end(),replacement.begin(),replacement.end());
    }
    if (impl_->barriers) {
        auto active=impl_->barriers->query(area);
        faces.insert(faces.end(),active.begin(),active.end());
    }
    if (hasSupplement()) {
        auto extra=impl_->supplement->query(area);
        faces.insert(faces.end(),extra.begin(),extra.end());
    }
    for (auto const& [owner,camp]:impl_->camps)
        if (overlaps(camp.box,area))
            for (auto const& face:camp.faces) if (overlaps(bounds(face),area)) faces.push_back(face);
    return faces;
}

std::vector<Scene::Mask> Scene::inactive() const {
    std::vector<Mask> result;
    auto append=[&](Impl const* source,Layer layer) {
        if (source) for (auto id:source->hidden) result.push_back({layer,id});
    };
    append(impl_.get(),baseGeometry);
    append(impl_->barriers.get(),structureGeometry);
    append(impl_->supplement.get(),settlement);
    return result;
}

std::vector<Scene::Mesh> Scene::inspect(Vec3 min,Vec3 max,std::vector<Mask> const& disabled) const {
    Bounds area{min.x,max.x,min.y,max.y,min.z,max.z};
    std::vector<Mesh> result;
    std::set<sqlite3_int64> removed[3];
    for (auto const& m:disabled) {
        if (m.layer==baseGeometry) removed[0].insert(m.instance);
        if (m.layer==structureGeometry) removed[1].insert(m.instance);
        if (m.layer==settlement) removed[2].insert(m.instance);
    }
    auto add=[&](Impl* layer,Layer tag,int index) {
        if (!layer) return;
        std::vector<std::pair<sqlite3_int64,sqlite3_int64>> ids;
        auto triangles=layer->query(area,tag==harvested ? &removed[0] : nullptr,0,&ids);
        std::set<sqlite3_int64> buildings;
        for (auto const& [_,instances]:layer->stationInstances)
            buildings.insert(instances.begin(),instances.end());
        Query labels(layer->db,"SELECT 1 FROM pragma_table_info('models') WHERE name='member'");
        bool names=labels.next();
        std::unique_ptr<Query> name;
        if (names) name=std::make_unique<Query>(layer->db,
            "SELECT substr(m.member,-256) FROM models m JOIN parts p ON p.model=m.id WHERE p.id=?");
        std::map<sqlite3_int64,std::size_t> objects;
        for (std::size_t i=0;i<ids.size();++i) {
            auto [instance,part]=ids[i];
            if (tag!=harvested && removed[index].contains(instance)) continue;
            auto [it,created]=objects.try_emplace(instance,result.size());
            if (created) {
                Mesh m;
                m.layer=buildings.contains(instance) ? station :
                    (tag==baseGeometry && hasHarvestable(instance) ? vegetation : tag);
                m.instance=instance;
                if (name) {
                    name->bind(part);
                    if (name->next()) m.model=name->text(0,1024);
                }
                result.push_back(std::move(m));
            }
            result[it->second].faces.push_back(triangles[i]);
        }
    };
    add(impl_.get(),baseGeometry,0);
    if (!removed[0].empty()) add(impl_->depleted.get(),harvested,0);
    add(impl_->barriers.get(),structureGeometry,1);
    add(impl_->supplement.get(),settlement,2);
    return result;
}

std::optional<Scene::Surface> Scene::firstSurface(Vec3 feet,Vec3 delta,bool walkableOnly) const {
    double length=std::hypot(delta.x,delta.y,delta.z);
    if (!(length>0 && length<=2)) return {};
    constexpr double side=.35+1e-7;
    Bounds area{feet.x+std::min(0.,delta.x)-side,feet.x+std::max(0.,delta.x)+side,
                feet.y+std::min(0.,delta.y)-side,feet.y+std::max(0.,delta.y)+side,
                feet.z+std::min(0.,delta.z)-1e-7,feet.z+std::max(0.,delta.z)+1.8000001};
    std::optional<Surface> closest;
    double distance=length+1.;
    Impl* selected=nullptr;
    auto test=[&](Impl* layer,std::string_view tag,std::set<sqlite3_int64> const* only=nullptr) {
        if (!layer) return;
        std::vector<std::pair<sqlite3_int64,sqlite3_int64>> source;
        auto faces=layer->query(area,only,0,&source);
        for (std::size_t i=0;i<faces.size();++i) {
            auto hit=sweep(feet,delta,std::span{faces}.subspan(i,1),{},.35,1.8,SweepMode::firstContact,BodyShape::capsule);
            auto normal=std::ranges::find_if(hit.normals,[&](Vec3 n){return !walkableOnly || n.z>=.707;});
            if (normal==hit.normals.end()) continue;
            auto p=hit.position;
            auto d=std::hypot(p.x-feet.x,p.y-feet.y,p.z-feet.z);
            if (d>=distance) continue;
            selected=layer;
            distance=d;
            auto [instance,part]=source[i];
            closest=Surface{tag,instance,part,{},*normal,p};
        }
    };
    test(impl_.get(),"base");
    if (!impl_->hidden.empty()) test(impl_->depleted.get(),"depleted",&impl_->hidden);
    test(impl_->barriers.get(),"structure");
    test(impl_->supplement.get(),"supplement");
    for (auto const& [owner,camp]:impl_->camps) {
        if (!overlaps(camp.box,area)) continue;
        for (auto const& face:camp.faces) {
            if (!overlaps(bounds(face),area)) continue;
            auto hit=sweep(feet,delta,std::span{&face,1},{},.35,1.8,SweepMode::firstContact,BodyShape::capsule);
            auto normal=std::ranges::find_if(hit.normals,[&](Vec3 n){return !walkableOnly || n.z>=.707;});
            if (normal==hit.normals.end()) continue;
            auto p=hit.position;
            auto d=std::hypot(p.x-feet.x,p.y-feet.y,p.z-feet.z);
            if (d>=distance) continue;
            selected=nullptr;
            distance=d;
            closest=Surface{"camp",owner,camp.tier,"CampT"+std::to_string(camp.tier),*normal,p};
        }
    }
    if (closest && selected) {
        if (selected==impl_.get() && hasHarvestable(closest->instance)) closest->layer="harvestable";
        Query labels(selected->db,"SELECT 1 FROM pragma_table_info('models') WHERE name='member'");
        if (labels.next()) {
            Query name(selected->db,"SELECT substr(m.member,-256) FROM models m JOIN parts p ON p.model=m.id WHERE p.id=?");
            name.bind(closest->part);
            if (name.next()) {
                closest->model=name.text(0,1024);
                for (char& c:closest->model) if (static_cast<unsigned char>(c)<32) c='_';
            }
        }
    }
    return closest;
}

} // namespace everward
