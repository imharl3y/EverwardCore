#pragma once
#include "game/NativeProfile.hpp"
#include "worldserver/NativeGear.hpp"
#include <filesystem>
#include <string>
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

namespace everward {
// The client indexes sheets in ordinal order of their unique IDs. MTX
// month names, for example, do not follow the file names' numeric order.
// Build the operator lookup only on the private, in-memory login profile.
inline bool stageNativeCatalog(sqlite3* stage,std::filesystem::path const& source,std::size_t count,
                               NativeGear* gear=nullptr) {
    if (!stage || !count || !sqlite3_get_autocommit(stage)) return false;
    struct Sheet {char const* table; bool preferred;};
    constexpr Sheet sheets[]={
        {"javelindata_itemdefinitions_master_ai",false},
        {"isleofnight_tables/javelindata_itemdefinitions_master_ai_isleofnight",false},
        {"javelindata_itemdefinitions_master_artifacts",false},
        {"javelindata_itemdefinitions_master_battleroyale",false},
        {"javelindata_itemdefinitions_master_common",true},
        {"javelindata_itemdefinitions_master_conquerorsitems",false},
        {"javelindata_itemdefinitions_master_crafting",true},
        {"javelindata_itemdefinitions_master_faction",false},
        {"javelindata_itemdefinitions_master_loot",true},
        {"mtx/javelindata_itemdefinitions_mtx_2023-04",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-08",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-12",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-02",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-01",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-07",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-06",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-03",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-05",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-11",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-10",false},
        {"mtx/javelindata_itemdefinitions_mtx_2023-09",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-4",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-2",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-3",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-5",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-season6",false},
        {"mtx/javelindata_itemdefinitions_mtx_2025-01",false},
        {"mtx/javelindata_itemdefinitions_mtx_2024-12",false},
        {"mtx/javelindata_itemdefinitions_mtx_2025-02",false},
        {"mtx/javelindata_itemdefinitions_mtx_generic",false},
        {"mtx/javelindata_itemdefinitions_mtx_2025-03",false},
        {"javelindata_itemdefinitions_master_makegoods",false},
        {"javelindata_itemdefinitions_master_named",false},
        {"javelindata_itemdefinitions_master_named_depricated",false},
        {"javelindata_itemdefinitions_master_omega",false},
        {"javelindata_itemdefinitions_master_pvp",false},
        {"javelindata_itemdefinitions_master_playtest",false},
        {"javelindata_itemdefinitions_master_quest",false},
        {"javelindata_itemdefinitions_master_seasonalserver",false},
        {"javelindata_itemdefinitions_master_seasons",false},
        {"javelindata_itemdefinitions_master_setitems",false},
        {"javelindata_itemdefinitions_master_skins",false},
        {"javelindata_itemdefinitions_master_store",false},
    };
    sqlite3* raw{};
    auto path=source.u8string();
    auto rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    NativeProfile data(raw,sqlite3_close);
    if (rc!=SQLITE_OK || sqlite3_exec(raw,"PRAGMA trusted_schema=OFF;BEGIN",nullptr,nullptr,nullptr)!=SQLITE_OK)
        return false;
    auto execute=[&](char const* sql) {return sqlite3_exec(stage,sql,nullptr,nullptr,nullptr)==SQLITE_OK;};
    if (!execute("SAVEPOINT gm_index")) return false;
    NativeGear definitions;
    auto populate=[&] {
        if (!execute("CREATE TABLE client_catalog(definition INTEGER PRIMARY KEY,name TEXT COLLATE NOCASE,"
                     "normalized TEXT,priority INTEGER)")) return false;
        auto prepare=[](sqlite3* db,char const* sql) {
            sqlite3_stmt* stmt{};
            if (sqlite3_prepare_v2(db,sql,-1,&stmt,nullptr)!=SQLITE_OK) stmt=nullptr;
            return std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>(stmt,sqlite3_finalize);
        };
        auto write=prepare(stage,"INSERT INTO client_catalog SELECT ?1,?2,k,?3+length(k) FROM "
                                "(SELECT lower(replace(replace(replace(?2,'_',''),'-',''),' ','')) AS k)");
        if (!write) return false;
        std::size_t index=0;
        for (auto const& sheet:sheets) {
            auto extras=std::string_view(sheet.table).starts_with("mtx/") ? ",NULL,NULL" :
                                                                         ",EquipmentSetId,NoBindOnPickupChance";
            auto sql=std::string("SELECT ")+(gear ? NativeGear::columns : "ItemID")+(gear ? extras : "")+
                     " FROM \"sharedassets/springboardentitites/datatables/"+
                     sheet.table+"\" ORDER BY rowid";
            auto rows=prepare(raw,sql.c_str());
            if (!rows) return false;
            while ((rc=sqlite3_step(rows.get()))==SQLITE_ROW) {
                if (++index>count) return false;
                auto id=sqlite3_column_text(rows.get(),0);
                auto len=sqlite3_column_bytes(rows.get(),0);
                if (!id || !len) continue;
                if (gear) definitions.add(static_cast<int>(index),rows.get(),sheet.table);
                if (len>1024 || sqlite3_reset(write.get())!=SQLITE_OK ||
                    sqlite3_bind_int64(write.get(),1,static_cast<sqlite3_int64>(index))!=SQLITE_OK ||
                    sqlite3_bind_text(write.get(),2,reinterpret_cast<char const*>(id),len,SQLITE_TRANSIENT)!=SQLITE_OK ||
                    sqlite3_bind_int(write.get(),3,sheet.preferred?0:2048)!=SQLITE_OK ||
                    sqlite3_step(write.get())!=SQLITE_DONE) return false;
            }
            if (rc!=SQLITE_DONE) return false;
        }
        return index==count && (!gear || definitions.load(raw)) &&
               execute("CREATE INDEX gm_item_name ON client_catalog(name)");
    };
    auto ok=populate();
    if (!ok) execute("ROLLBACK TO gm_index");
    if (!execute("RELEASE gm_index") || !ok) return false;
    if (gear) *gear=std::move(definitions);
    return true;
}
} // namespace everward
