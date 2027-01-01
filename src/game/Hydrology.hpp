#pragma once
#include "game/Movement.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <stdexcept>

namespace everward {
// Read the existing offline export once. Preserve river heights per vertex,
// bounded submerged cavities and waterfall sheets as separate contact types.
class Hydrology {
    struct Shape {
        std::vector<Vec3> points;
        Vec3 flow{};
        double depth{}, low{};
        std::optional<double> height(double x,double y) const {
            if (points.size()==3) {
                auto a=points[0],b=points[1],c=points[2];
                auto det=(b.y-c.y)*(a.x-c.x)+(c.x-b.x)*(a.y-c.y);
                if (std::abs(det)<1e-12) return {};
                auto u=((b.y-c.y)*(x-c.x)+(c.x-b.x)*(y-c.y))/det;
                auto v=((c.y-a.y)*(x-c.x)+(a.x-c.x)*(y-c.y))/det;
                auto w=1-u-v;
                if (std::min({u,v,w}) < -1e-9) return {};
                return u*a.z+v*b.z+w*c.z;
            }
            bool inside=false;
            auto a=points.back();
            for (auto b:points) {
                if (x>=std::min(a.x,b.x) && x<=std::max(a.x,b.x) &&
                    y>=std::min(a.y,b.y) && y<=std::max(a.y,b.y) &&
                    std::abs((b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x))<1e-9) return a.z;
                if ((a.y>y)!=(b.y>y) && x<(b.x-a.x)*(y-a.y)/(b.y-a.y)+a.x) inside=!inside;
                a=b;
            }
            if (inside) return a.z;
            return {};
        }
    };
    std::vector<Shape> shapes_,volumes_;
    std::map<std::pair<int,int>,std::vector<std::size_t>> cells_;
    static int cell(double n) {return static_cast<int>(std::floor(n/32));}
    static void require(bool ok) {if (!ok) throw std::runtime_error("Invalid hydrology export");}
public:
    explicit Hydrology(std::filesystem::path const& path) {
        auto size=std::filesystem::file_size(path);
        require(size && size<=64*1024*1024);
        std::string data(static_cast<std::size_t>(size),'\0');
        std::ifstream input(path,std::ios::binary);
        require(bool(input.read(data.data(),static_cast<std::streamsize>(size))));
        sqlite3* raw=nullptr;
        int rc=sqlite3_open(":memory:",&raw);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        require(rc==SQLITE_OK);
        auto rows=[&](char const* sql,auto visit) {
            sqlite3_stmt* s=nullptr;
            require(sqlite3_prepare_v2(raw,sql,-1,&s,nullptr)==SQLITE_OK);
            std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(s,sqlite3_finalize);
            require(sqlite3_bind_text(s,1,data.data(),static_cast<int>(size),SQLITE_STATIC)==SQLITE_OK);
            auto number=[&](int i) {
                auto kind=sqlite3_column_type(s,i);
                double n=sqlite3_column_double(s,i);
                require((kind==SQLITE_INTEGER || kind==SQLITE_FLOAT) && std::isfinite(n) && std::abs(n)<=1e6);
                return n;
            };
            auto index=[&](int i) {
                double n=number(i);
                require(n>=0 && std::floor(n)==n);
                return static_cast<std::size_t>(n);
            };
            while ((rc=sqlite3_step(s))==SQLITE_ROW) visit(number,index);
            require(rc==SQLITE_DONE);
        };
        std::size_t expected{},volumes{};
        rows(R"sql(SELECT json_extract(?1,'$.version'),json_array_length(?1,'$.surfaces'),
                          json_array_length(?1,'$.volumes') WHERE json_valid(?1))sql",
            [&](auto,auto i){require(i(0)==1);expected=i(1);volumes=i(2);});
        require(expected && expected<=200000 && volumes<=1024);
        shapes_.reserve(expected);
        auto append=[](auto& list,auto n,auto i) {
            if (i(0)==list.size()) list.emplace_back();
            require(i(0)+1==list.size() && i(1)==list.back().points.size() && i(1)<8192);
            list.back().points.push_back({n(2),n(3),n(4)});
        };
        rows(R"sql(SELECT s.key,p.key,json_extract(p.value,'$[0]'),json_extract(p.value,'$[1]'),
                   coalesce(json_extract(s.value,'$[2]'),json_extract(p.value,'$[2]')),
                   json_array_length(s.value,'$[1]'),json_type(s.value,'$[2]')='null',json_array_length(p.value)
                   FROM json_each(?1,'$.surfaces') s,json_each(s.value,'$[1]') p)sql",
            [&](auto n,auto i){
                require(i(5)>=3 && (!i(6) || i(5)==3) && i(7)==2+i(6));
                append(shapes_,n,i);
            });
        require(shapes_.size()==expected);
        rows(R"sql(SELECT s.key,p.key,json_extract(p.value,'$[0]'),json_extract(p.value,'$[1]'),
                       json_extract(s.value,'$[3]'),json_extract(s.value,'$[2]')
                   FROM json_each(?1,'$.volumes') s,json_each(s.value,'$[1]') p)sql",
            [&](auto n,auto i){
                append(volumes_,n,i);
                require(n(5)<n(4));
                volumes_.back().low=n(5);
            });
        require(volumes_.size()==volumes);
        for (auto const& volume:volumes_) require(volume.points.size()>=3);
        std::size_t flows=0;
        rows("SELECT key,json_extract(value,'$[0]'),json_extract(value,'$[1]') FROM json_each(?1,'$.flow')",
             [&](auto n,auto i){
                require(i(0)==flows && flows<expected && std::hypot(n(1),n(2))<=30);
                shapes_[flows++].flow={n(1),n(2),0};
             });
        require(flows==expected);
        std::vector<std::size_t> falls;
        rows("SELECT value FROM json_each(?1,'$.waterfalls')",[&](auto,auto i){
            require(i(0)<expected); falls.push_back(i(0));
        });
        std::size_t depths=0;
        rows("SELECT value FROM json_each(?1,'$.fall_depth')",[&](auto n,auto){
            require(depths<falls.size() && n(0)>0);
            auto& shape=shapes_[falls[depths++]];
            require(shape.depth==0);
            shape.depth=n(0);
        });
        require(depths==falls.size());
        std::size_t entries{};
        for (std::size_t i=0;i<expected;++i) {
            auto const& points=shapes_[i].points;
            auto [l,r]=std::ranges::minmax_element(points,{},&Vec3::x);
            auto [b,t]=std::ranges::minmax_element(points,{},&Vec3::y);
            for (int x=cell(l->x);x<=cell(r->x);++x) for (int y=cell(b->y);y<=cell(t->y);++y) {
                require(++entries<=2000000);
                cells_[{x,y}].push_back(i);
            }
        }
    }

    std::optional<WaterContact> volume(Vec3 p) const {
        std::optional<WaterContact> result;
        for (auto const& shape:volumes_) {
            auto z=shape.points[0].z;
            if (p.z<shape.low || p.z>z || (result && result->level<=z) || !shape.height(p.x,p.y)) continue;
            WaterContact contact;
            contact.level=z;
            contact.bottom=shape.low;
            contact.volume=true;
            result=contact;
        }
        return result;
    }

    WaterContact surface(Vec3 p,double ground,double ocean) const {
        WaterContact result;
        result.level=ocean;
        auto it=cells_.find({cell(p.x),cell(p.y)});
        if (it==cells_.end()) return result;
        for (auto id:it->second) {
            auto const& shape=shapes_[id];
            auto level=shape.height(p.x,p.y);
            if (!level) continue;
            if (shape.depth>0) {
                if (*level-shape.depth<p.z+1.8 && p.z<=*level) result.waterfall=true;
            } else if (*level>result.level && *level>ground) {
                result.level=*level;
                result.flow=shape.flow;
            }
        }
        return result;
    }
};
} // namespace everward
