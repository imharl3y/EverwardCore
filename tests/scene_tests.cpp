#include "game/Scene.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <bit>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>

namespace {
using namespace everward;
namespace fs = std::filesystem;

void check(bool ok, std::source_location location = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Scene test failed at line " + std::to_string(location.line()));
}

void rejects(auto action, std::source_location location = std::source_location::current()) {
    try {
        action();
    } catch (std::runtime_error const&) {
        return;
    } catch (std::invalid_argument const&) {
        return;
    }
    check(false, location);
}

std::string blob(std::initializer_list<double> values) {
    std::string hex = "X'";
    constexpr char digits[] = "0123456789abcdef";
    for (auto value : values) {
        auto n = std::bit_cast<std::uint64_t>(value);
        for (int i = 0; i < 8; ++i) {
            hex += digits[(n >> 4) & 15];
            hex += digits[n & 15];
            n >>= 8;
        }
    }
    return hex + "'";
}

struct TempScene {
    fs::path file = fs::temp_directory_path() /
        ("ew-scene-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".sqlite");
    ~TempScene() {
        std::error_code ignored;
        fs::remove(file, ignored);
    }
    void sql(std::string const& query) const {
        sqlite3* raw = nullptr;
        auto path = file.u8string();
        int code = sqlite3_open(reinterpret_cast<char const*>(path.c_str()), &raw);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        check(code == SQLITE_OK);
        if (sqlite3_exec(raw, query.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(raw));
    }
};

void run() {
    TempScene fixture;
    rejects([&] { Scene s(fixture.file); });
    check(!fs::exists(fixture.file));
    fixture.sql(R"sql(
        CREATE TABLE scene(format INTEGER,id TEXT,info TEXT);
        INSERT INTO scene VALUES(2,'01234567-89ab-cdef-0123-456789abcdef','{}');
        CREATE TABLE parts(id INTEGER PRIMARY KEY,model INTEGER,extent BLOB,data BLOB);
        CREATE INDEX by_model ON parts(model);
        CREATE TABLE instances(id INTEGER PRIMARY KEY,model INTEGER,matrix BLOB);
        CREATE VIRTUAL TABLE bounds USING rtree(id,x0,x1,y0,y1,z0,z1);
        INSERT INTO bounds VALUES(1,-1,1,7,11,3,6),(2,-1,1,7,11,3,6),(3,50,52,50,52,3,6);
    )sql");
    // One mesh with two horizontal faces. Rotate, stretch and translate it
    // across the negative X boundary and the Y=8 cell boundary.
    auto matrix = blob({0,2,0,-1,0,0,0,0,1,1,7,3});
    auto other = blob({1,0,0,0,1,0,0,0,1,50,50,3});
    fixture.sql("INSERT INTO instances VALUES (1,9," + matrix + "),(2,9," + matrix + "),(3,9," + other + ")");
    auto part = blob({1,1,1,1,1.5,1.5});
    auto faces = blob({0,0,0, 2,0,0, 0,2,0, 0,0,3, 2,0,3, 0,2,3});
    fixture.sql("INSERT INTO parts VALUES (42,9," + part + "," + faces + ")");
    {
        Scene s(fixture.file);
        check(s.id() == "01234567-89ab-cdef-0123-456789abcdef");
        check(!s.cachedCells() && !s.loads());
        auto nearby = s.nearby({-1,7,2},{1,11,4});
        check(nearby.size() == 1 && s.cachedCells() == 4 && s.loads() == 4);
        check(nearby[0].a == Vec3{1,7,3} && nearby[0].b == Vec3{1,11,3} && nearby[0].c == Vec3{-1,7,3});
        check(s.nearby({0,8,3},{0,8,3}).size() == 1);
        check(s.nearby({0,8,4},{0,8,5}).empty());
        check(s.nearby({-1,7,3},{1,11,6}).size() == 2 && s.loads() == 4);
        check(s.nearby({-100,0,3},{100,100,3}).size() == 2 && s.cachedCells() == 4);
        check(s.nearby({50,50,6},{50,50,6}).at(0).a == Vec3{50,50,6});
        rejects([&] { (void)s.nearby({0,1,2},{}); });
        rejects([&] { (void)s.nearby({},{0,0,std::numeric_limits<double>::infinity()}); });
        for (int i = 1; i <= 128; ++i) {
            Vec3 point{1000.0 + i*8,0,0};
            check(s.nearby(point,point).empty());
        }
        check(s.cachedCells() == 128);
        auto loads = s.loads();
        check(s.nearby({0,8,3},{0,8,3}).size() == 1 && s.loads() == loads + 1);
    }

    auto query = [&] { Scene s(fixture.file); (void)s.nearby({0,8,3},{0,8,3}); };
    fixture.sql("UPDATE parts SET data=zeroblob(73)");
    rejects(query);
    fixture.sql("UPDATE parts SET data=zeroblob(72*33)");
    rejects(query);
    fixture.sql("UPDATE parts SET data=" + faces + ", extent=" + blob({1,-1,0,0,0,0}));
    rejects(query);
    fixture.sql("UPDATE parts SET extent=" + part + "; UPDATE instances SET matrix=zeroblob(95)");
    rejects(query);
    fixture.sql("UPDATE instances SET matrix=" + blob({1,0,0,0,1,0,0,0,1,0,0,std::numeric_limits<double>::quiet_NaN()}));
    rejects(query);
    fixture.sql("UPDATE scene SET format=1");
    rejects([&] { Scene s(fixture.file); });
    fixture.sql("UPDATE scene SET format=2,id='wrong'");
    rejects([&] { Scene s(fixture.file); });
}
} // namespace

int main() {
    try {
        run();
        std::cout << "Scene projection, RTree, eviction and validation passed\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
