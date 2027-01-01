#pragma once

#include "game/Geometry.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace everward {

// One-metre column samples select a connected underground passage. The
// original scene's swept triangles still resolve the exact supporting face.
class CaveLayers {
public:
    struct Layer {
        int x,y;
        double floor,ceiling;
        // Same guard interval as the offline cave index's reference runtime.
        double lower() const { return floor-.8; }
        double upper() const { return ceiling-.9; }
    };

    CaveLayers(std::filesystem::path const& file,std::string const& scene,std::string const& terrain) {
        auto path=file.u8string();
        sqlite3* raw=nullptr;
        int status=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        if (status!=SQLITE_OK || sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr)!=SQLITE_OK)
            throw std::runtime_error("Cannot open underground geometry");
        auto query=[&](char const* sql) {
            sqlite3_stmt* p=nullptr;
            if (sqlite3_prepare_v2(raw,sql,-1,&p,nullptr)!=SQLITE_OK)
                throw std::runtime_error("Invalid underground geometry schema");
            return std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>(p,sqlite3_finalize);
        };
        auto header=query(R"sql(
            SELECT format=1 AND scene_id=? AND terrain_id=? AND json_extract(info,'$.cell_size')=1
                AND json_extract(info,'$.clearance')=1.8, json_extract(info,'$.layers')
            FROM metadata LIMIT 2
        )sql");
        auto h=header.get();
        if (sqlite3_bind_text(h,1,scene.c_str(),-1,SQLITE_TRANSIENT)!=SQLITE_OK ||
            sqlite3_bind_text(h,2,terrain.c_str(),-1,SQLITE_TRANSIENT)!=SQLITE_OK ||
            sqlite3_step(h)!=SQLITE_ROW || !sqlite3_column_int(h,0))
            throw std::runtime_error("Underground geometry does not match scene and terrain");
        auto count=sqlite3_column_int64(h,1);
        if (count<=0 || count>4'000'000 || sqlite3_step(h)!=SQLITE_DONE)
            throw std::runtime_error("Invalid underground layer count");
        // Keep the small, immutable index in memory. Walking and navigation
        // must not do SQL reads for every substep under a mountain.
        layers_.reserve(static_cast<std::size_t>(count));
        auto rows=query("SELECT x,y,floor_z,ceiling_z FROM caves");
        auto r=rows.get();
        while ((status=sqlite3_step(r))==SQLITE_ROW) {
            auto x=sqlite3_column_int64(r,0),y=sqlite3_column_int64(r,1);
            auto floor=sqlite3_column_double(r,2),ceiling=sqlite3_column_double(r,3);
            if (sqlite3_column_type(r,0)!=SQLITE_INTEGER || sqlite3_column_type(r,1)!=SQLITE_INTEGER ||
                sqlite3_column_type(r,2)!=SQLITE_FLOAT || sqlite3_column_type(r,3)!=SQLITE_FLOAT ||
                x<0 || x>=14336 || y<0 || y>=14336 || !std::isfinite(floor) || !std::isfinite(ceiling) ||
                ceiling-floor<1.8 || layers_.size()>=static_cast<std::size_t>(count))
                throw std::runtime_error("Invalid underground cell");
            layers_.push_back({static_cast<int>(x),static_cast<int>(y),floor,ceiling});
        }
        if (status!=SQLITE_DONE || layers_.size()!=static_cast<std::size_t>(count))
            throw std::runtime_error("Incomplete underground geometry");
        std::ranges::sort(layers_,[](Layer const& a,Layer const& b) {
            if (a.x!=b.x) return a.x<b.x;
            if (a.y!=b.y) return a.y<b.y;
            return a.floor>b.floor;
        });
    }

    std::size_t size() const { return layers_.size(); }

    Layer const* at(Vec3 p,double terrain) const {
        if (!(p.z<terrain-.5 && p.x>=0 && p.x<14336 && p.y>=0 && p.y<14336)) return nullptr;
        int x=static_cast<int>(p.x),y=static_cast<int>(p.y);
        auto it=std::lower_bound(layers_.begin(),layers_.end(),std::pair{x,y},[](Layer const& l,auto key) {
            return std::pair{l.x,l.y}<key;
        });
        for (;it!=layers_.end() && it->x==x && it->y==y;++it)
            if (it->lower()-1e-7<=p.z && p.z<=it->upper()) return &*it;
        return nullptr;
    }
private:
    std::vector<Layer> layers_;
};

} // namespace everward
