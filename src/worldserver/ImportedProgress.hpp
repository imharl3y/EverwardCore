#pragma once

#include "game/NativeProfile.hpp"
#include "game/Quests.hpp"
#include "game/World.hpp"
#include "worldserver/QuestImport.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <algorithm>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace everward::importedProgress {
// Read only normalized data from the operator's offline import. An imported
// selection is not an unlock. The riding profile also checks earned awards.
inline std::map<std::string,std::uint32_t> selections;
inline std::uint32_t mountId(Character const& c) {
    auto it=selections.find(c.uuid);
    return it==selections.end()?0:it->second;
}

inline void check(bool valid) {
    if (!valid) throw std::runtime_error("Invalid normalized quest import");
}
inline std::string text(sqlite3_stmt* row,int i) {
    check(sqlite3_column_type(row,i)==SQLITE_TEXT);
    auto value=reinterpret_cast<char const*>(sqlite3_column_text(row,i));
    check(value && sqlite3_column_bytes(row,i)>0 && sqlite3_column_bytes(row,i)<=1024*1024);
    return {value,static_cast<std::size_t>(sqlite3_column_bytes(row,i))};
}
inline NativeProfile readOnly(std::filesystem::path const& file) {
    sqlite3* raw{};
    auto path=file.u8string();
    int rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    NativeProfile db(raw,sqlite3_close);
    check(rc==SQLITE_OK && sqlite3_exec(raw,"PRAGMA trusted_schema=OFF;BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK);
    return db;
}
using Statement=std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>;
inline Statement prepare(sqlite3* db,char const* sql) {
    sqlite3_stmt* raw{};
    check(sqlite3_prepare_v2(db,sql,-1,&raw,nullptr)==SQLITE_OK);
    return Statement(raw,sqlite3_finalize);
}

// Preview startup only. Never merge an old journal into newer native progress
// or resurrect a flag after a quest has revoked it.
inline void restore(std::filesystem::path const& profile,World const& world,Levels const& levels,
                    std::map<std::int64_t,Character>& profiles,Quests const& journal,std::int64_t selectedId) {
    // Others may be playing. Forget only what this character had.
    if (auto it=profiles.find(selectedId);it!=profiles.end()) selections.erase(it->second.uuid);
    auto file=profile.parent_path()/"imported-progress.sqlite";
    if (!std::filesystem::is_regular_file(file)) return;
    auto db=readOnly(file);
    auto stmt=prepare(db.get(),"SELECT entity,uuid,owner,name,world,catalog,mount,objectives "
                               "FROM progress WHERE format=1 AND entity=?1");
    auto row=stmt.get();
    check(sqlite3_bind_int64(row,1,selectedId)==SQLITE_OK);
    int rc;
    while ((rc=sqlite3_step(row))==SQLITE_ROW) {
        auto id=sqlite3_column_int64(row,0);
        if (id!=selectedId || !profiles.contains(id)) continue;
        auto& c=profiles.at(id);
        if (c.uuid!=text(row,1) || c.owner!=text(row,2) || world.entity(id).name!=text(row,3) ||
            journal.rules().identity!=text(row,5)) continue;
        auto roster=readNativeRoster(profile,world,profiles,levels,c.owner,c.accountRef);
        auto registered=std::ranges::find(roster,id,&NativeCharacter::id);
        if (registered==roster.end() || registered->worldId!=text(row,4)) continue;
        auto& q=c.quests;
        if (!q.active.empty() || !q.completed.empty() || !q.pinned.empty() || !q.achievements.empty()) continue;
        auto selected=sqlite3_column_int64(row,6);
        check(sqlite3_column_type(row,6)==SQLITE_INTEGER && std::in_range<std::uint32_t>(selected));
        auto candidate=c;
        readQuestProgress(candidate,text(row,7),&journal.rules());
        candidate.quests.autopin=q.autopin;
        journal.validate(candidate);
        q=std::move(candidate.quests);
        selections.emplace(c.uuid,static_cast<std::uint32_t>(selected));
        std::cerr<<"Native preview imported active="<<q.active.size()<<" completed="<<q.completed.size()
                 <<" achievements="<<q.achievements.size()<<" selected_mount="<<(selected!=0)<<'\n';
    }
    check(rc==SQLITE_DONE);
}
} // namespace everward::importedProgress
