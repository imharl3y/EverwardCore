#include "game/NativeProfile.hpp"
#include "game/Character.hpp"
#include "game/Levels.hpp"
#include "game/World.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>

namespace everward {
namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("Invalid native display profile");
}

NativeProfile openProfile(char const* path,int flags) {
    sqlite3* raw{};
    auto rc=sqlite3_open_v2(path,&raw,flags,nullptr);
    NativeProfile db(raw,sqlite3_close);
    require(rc==SQLITE_OK && sqlite3_busy_timeout(raw,1500)==SQLITE_OK);
    require(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; PRAGMA temp_store=MEMORY",nullptr,nullptr,nullptr)==SQLITE_OK);
    return db;
}

using Statement=std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>;
Statement prepare(sqlite3* db,char const* sql) {
    sqlite3_stmt* raw{};
    auto rc=sqlite3_prepare_v2(db,sql,-1,&raw,nullptr);
    Statement query(raw,sqlite3_finalize);
    require(rc==SQLITE_OK);
    return query;
}

int scalar(sqlite3* db,char const* sql) {
    auto query=prepare(db,sql);
    require(sqlite3_step(query.get())==SQLITE_ROW && sqlite3_column_type(query.get(),0)==SQLITE_INTEGER);
    return sqlite3_column_int(query.get(),0);
}

NativeProfile readOnly(std::filesystem::path const& path) {
    require(std::filesystem::is_regular_file(path));
    auto file=path.u8string();
    auto source=openProfile(reinterpret_cast<char const*>(file.c_str()),SQLITE_OPEN_READONLY);
    require(sqlite3_db_readonly(source.get(),"main")==1);
    return source;
}

NativeProfile snapshot(std::filesystem::path const& path) {
    auto source=readOnly(path);
    auto db=openProfile(":memory:",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    // The backup API takes a consistent view (including committed WAL pages).
    // An in-memory destination must already use the source database page size.
    auto pageSize="PRAGMA page_size="+std::to_string(scalar(source.get(),"PRAGMA page_size"));
    require(sqlite3_exec(db.get(),pageSize.c_str(),nullptr,nullptr,nullptr)==SQLITE_OK);
    auto copy=sqlite3_backup_init(db.get(),"main",source.get(),"main");
    require(copy!=nullptr);
    auto result=sqlite3_backup_step(copy,-1);
    auto status=sqlite3_backup_finish(copy);
    require(result==SQLITE_DONE && status==SQLITE_OK);
    return db;
}

bool matches(sqlite3* db,Character const& player,std::string_view name) {
    require(player.id>0 && validUuid(player.uuid) && !player.owner.empty() && !name.empty());
    // Do not substitute a different character with the same display name,
    // or silently pick one of several rows claiming a single identity.
    auto query=prepare(db,R"sql(
        SELECT id=?1 AND typeof(id)='integer' AND uuid COLLATE BINARY=?2
               AND owner COLLATE BINARY=?3 AND name COLLATE BINARY=?4
               AND source IS NULL AND deleted_at IS NULL
        FROM characters WHERE id=?1 OR uuid=?2
    )sql");
    auto row=query.get();
    require(sqlite3_bind_int64(row,1,player.id)==SQLITE_OK);
    auto bind=[&](int index,std::string_view value) {
        require(sqlite3_bind_text64(row,index,value.data(),value.size(),SQLITE_TRANSIENT,SQLITE_UTF8)==SQLITE_OK);
    };
    bind(2,player.uuid);
    bind(3,player.owner);
    bind(4,name);
    auto rc=sqlite3_step(row);
    if (rc==SQLITE_DONE) return false;
    require(rc==SQLITE_ROW);
    auto match=sqlite3_column_int(row,0)==1;
    rc=sqlite3_step(row);
    require(rc==SQLITE_ROW || rc==SQLITE_DONE);
    return match && rc==SQLITE_DONE;
}

struct ProfileInfo {
    std::string worldId;
    std::int64_t staged{};
};

ProfileInfo profileInfo(sqlite3* db) {
    require(scalar(db,R"sql(
        SELECT count(*) FROM sqlite_master WHERE type='table'
        AND name IN ('local_world','characters','character_state')
    )sql")==3);
    auto world=prepare(db,"SELECT id,format FROM local_world");
    require(sqlite3_step(world.get())==SQLITE_ROW && sqlite3_column_type(world.get(),0)==SQLITE_TEXT &&
            sqlite3_column_bytes(world.get(),0)==36 && sqlite3_column_type(world.get(),1)==SQLITE_INTEGER &&
            sqlite3_column_int64(world.get(),1)==1);
    auto id=reinterpret_cast<char const*>(sqlite3_column_text(world.get(),0));
    require(id!=nullptr);
    ProfileInfo info{std::string(id,36)};
    require(validUuid(info.worldId) && sqlite3_step(world.get())==SQLITE_DONE);

    if (scalar(db,"SELECT count(*) FROM sqlite_master WHERE name='everward_preview' COLLATE NOCASE")) {
        // A staged profile is restricted to the one character it names.
        require(scalar(db,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name='everward_preview'")==1);
        auto binding=prepare(db,R"sql(
            SELECT cid, version=6 AND typeof(version)='integer' AND typeof(cid)='integer'
                   AND world_id COLLATE BINARY=(SELECT id FROM local_world)
                   AND json_type(company) IN ('object','null')
            FROM everward_preview
        )sql");
        auto row=binding.get();
        require(sqlite3_step(row)==SQLITE_ROW && sqlite3_column_int(row,1)==1);
        info.staged=sqlite3_column_int64(row,0);
        require(info.staged>0 && sqlite3_step(row)==SQLITE_DONE);
    }
    return info;
}

// The look chosen at the client's creation screen (local_world.new_look).
// Keep the default for anything missing or malformed.
NativeLook savedLook(sqlite3* db,std::int64_t id) {
    constexpr char const* fields[]={"gender","race","skintone","hairstyle","facialhair","haircolor",
        "facialhaircolor","eyecolor","facemark","scar","tattoo","tattoocolor"};
    NativeLook look;
    auto query=prepare(db,R"sql(
        SELECT CASE WHEN json_valid(data) THEN data END FROM character_state WHERE character_id=?1 AND system='look'
    )sql");
    require(sqlite3_bind_int64(query.get(),1,id)==SQLITE_OK);
    if (sqlite3_step(query.get())!=SQLITE_ROW || sqlite3_column_type(query.get(),0)!=SQLITE_TEXT) return look;
    auto value=prepare(db,"SELECT json_extract(?1,?2)");
    require(sqlite3_bind_value(value.get(),1,sqlite3_column_value(query.get(),0))==SQLITE_OK);
    auto read=[&](std::string const& path,auto use) {
        require(sqlite3_reset(value.get())==SQLITE_OK &&
                sqlite3_bind_text(value.get(),2,path.c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK &&
                sqlite3_step(value.get())==SQLITE_ROW);
        use(value.get());
    };
    auto text=[&](std::string const& path,std::string& out) {
        read(path,[&](sqlite3_stmt* row) {
            if (sqlite3_column_type(row,0)!=SQLITE_TEXT) return;
            std::string name(reinterpret_cast<char const*>(sqlite3_column_text(row,0)),
                             static_cast<std::size_t>(sqlite3_column_bytes(row,0)));
            auto plain=[](unsigned char c){ return c=='_' || c=='-' || std::isalnum(c); };
            if (!name.empty() && name.size()<=64 && std::ranges::all_of(name,plain)) out=std::move(name);
        });
    };
    for (std::size_t i=0;i<std::size(fields);++i) text(std::string("$.visuals.")+fields[i],look.names[i]);
    text("$.visuals.backstory",look.names.back());
    text("$.backstory",look.names.back());
    auto icon=look.icon;
    bool complete=true;
    for (std::size_t i=0;i<icon.size();++i)
        read("$.appearance.iconData["+std::to_string(i)+"]",[&](sqlite3_stmt* row) {
            complete=complete && sqlite3_column_type(row,0)==SQLITE_INTEGER;
            icon[i]=sqlite3_column_int(row,0);
        });
    if (complete) look.icon=icon;
    return look;
}
} // namespace

std::vector<NativeCharacter> readNativeRoster(std::filesystem::path const& profile,World const& world,
    std::map<std::int64_t,Character> const& profiles,Levels const& levels,
    std::string_view owner,std::string_view binding) {
    require(!owner.empty() && !binding.empty());
    auto source=readOnly(profile);
    auto db=source.get();
    // One consistent read across all slots. Do not copy the entire profile
    // database or stage unrelated characters while listing.
    require(sqlite3_exec(db,"BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK);
    auto info=profileInfo(db);
    std::set<std::string_view> identities;
    std::vector<NativeCharacter> roster;
    for (auto const& [id,c] : profiles) {
        require(id==c.id && identities.insert(c.uuid).second);
        if (c.owner!=owner || c.accountRef!=binding || (info.staged && info.staged!=id)) continue;
        auto const& name=world.entity(id).name;
        if (matches(db,c,name)) roster.push_back({id,c.uuid,name,levels.level(c),info.worldId,savedLook(db,id)});
    }
    require(sqlite3_exec(db,"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK);
    return roster;
}

std::string nativeLoginInfo(std::vector<NativeCharacter> const& roster) {
    std::ostringstream json;
    json << R"({"LoginInfoList":{"Worlds":[)";
    if (roster.empty()) {
        json << R"(],"RecommendedWorlds":[])";
    } else {
        auto const& id=roster.front().worldId;
        require(validUuid(id));
        auto realm=R"({"WorldId":")" + id +
            R"(","PublicName":"Wayfarer","WorldName":"standalone","WorldType":"OpenWorld",)"
            R"("WorldStatus":"ACTIVE","IsSelectable":true,"IsRecommended":true,"MaxAccountCharacters":6})";
        json << realm << R"(],"RecommendedWorlds":[{"RecommendationType":"default","World":)" << realm << "}]";
    }
    json << R"(,"Characters":[)";
    std::set<std::string_view> identities;
    std::set<std::int64_t> ids;
    for (auto const& c : roster) {
        require(validUuid(c.uuid) && c.worldId==roster.front().worldId && c.level>0 &&
                identities.insert(c.uuid).second && ids.insert(c.id).second);
        // World names are UTF-8 without control characters. Quoting then
        // needs only the JSON escapes for the backslash and double quote.
        World::validate({c.id,c.name});
        std::string normalized=c.name;
        for (auto& ch : normalized)
            if (ch>='A' && ch<='Z') ch=static_cast<char>(ch+('a'-'A'));
        if (ids.size()>1) json << ',';
        json << R"({"CharacterId":)" << std::quoted(c.uuid) << R"(,"WorldId":)" << std::quoted(c.worldId)
             << R"(,"Name":)" << std::quoted(c.name) << R"(,"NormalizedName":)" << std::quoted(normalized)
             << R"(,"Status":"ACTIVE","SocialData":)"
             << std::quoted(R"({"playerLevel":)" + std::to_string(c.level) + "}") << '}';
    }
    json << R"(],"NameReservations":[],"MaxChannelCharacters":6,"PendingWorldMerges":[]}})";
    return json.str();
}

NativeProfile stageNativeProfile(std::filesystem::path const& profile,Character const& player,
                                 std::string_view name) {
    auto copy=snapshot(profile);
    auto db=copy.get();
    auto info=profileInfo(db);
    require(matches(db,player,name) && (!info.staged || info.staged==player.id));
    if (!info.staged) {
        // No staged social snapshot exists in a saved profile. Use the
        // gateway's explicit absent-company response, without inventing one.
        require(sqlite3_exec(db,"CREATE TABLE everward_preview(version INTEGER,world_id TEXT,cid INTEGER,company TEXT)",
                             nullptr,nullptr,nullptr)==SQLITE_OK);
        auto insert=prepare(db,"INSERT INTO everward_preview SELECT 6,id,?1,'null' FROM local_world");
        require(sqlite3_bind_int64(insert.get(),1,player.id)==SQLITE_OK &&
                sqlite3_step(insert.get())==SQLITE_DONE && sqlite3_changes(db)==1);
    }
    return copy;
}
ProfilePublisher::ProfilePublisher(std::filesystem::path const& directory)
    : index_(nullptr,sqlite3_close) {
    namespace fs=std::filesystem;
    auto path=directory/"index.sqlite";
    require(fs::is_regular_file(path) && !fs::is_symlink(path));
    auto file=path.u8string();
    index_=openProfile(reinterpret_cast<char const*>(file.c_str()),SQLITE_OPEN_READWRITE);
    if (sqlite3_exec(index_.get(),"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)!=SQLITE_OK)
        throw std::runtime_error("World already in use or index unavailable");
    slot_=scalar(index_.get(),"SELECT slot FROM active WHERE id=1 AND slot IN (0,1)");
    source_=directory/(slot_ ? "profile-1.sqlite":"profile-0.sqlite");
    destination_=directory/(slot_ ? "profile-0.sqlite":"profile-1.sqlite");
    require(fs::is_regular_file(source_) && !fs::is_symlink(source_) && !fs::is_symlink(destination_) &&
        (!fs::exists(destination_) || (fs::is_regular_file(destination_) && fs::hard_link_count(destination_)==1 &&
         !fs::equivalent(destination_,source_) && !fs::equivalent(destination_,path))));
    require(!profileInfo(readOnly(source_).get()).staged);
}

namespace {
NativeProfile recoveryFile(std::filesystem::path const& root) {
    auto path=root/"native-checkpoints.sqlite";
    require(!std::filesystem::is_symlink(path) && (!std::filesystem::exists(path) ||
            (std::filesystem::is_regular_file(path) && std::filesystem::hard_link_count(path)==1)));
    auto file=path.u8string();
    auto db=openProfile(reinterpret_cast<char const*>(file.c_str()),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    require(sqlite3_exec(db.get(),R"sql(
        PRAGMA synchronous=FULL;
        CREATE TABLE IF NOT EXISTS pending(
            revision INTEGER NOT NULL, tick INTEGER NOT NULL, slot INTEGER NOT NULL,
            world TEXT NOT NULL, cid INTEGER NOT NULL, uuid TEXT NOT NULL,
            owner TEXT NOT NULL, documents TEXT NOT NULL, PRIMARY KEY(revision,cid)
        )
    )sql",nullptr,nullptr,nullptr)==SQLITE_OK);
    // Files made for one player have room for one row per revision. The
    // columns stay the same, so an older server can still use the new table.
    if (scalar(db.get(),"SELECT count(*) FROM pragma_table_info('pending') WHERE pk>0")==1)
        require(sqlite3_exec(db.get(),R"sql(
            BEGIN IMMEDIATE;
            ALTER TABLE pending RENAME TO pending_single;
            CREATE TABLE pending(
                revision INTEGER NOT NULL, tick INTEGER NOT NULL, slot INTEGER NOT NULL,
                world TEXT NOT NULL, cid INTEGER NOT NULL, uuid TEXT NOT NULL,
                owner TEXT NOT NULL, documents TEXT NOT NULL, PRIMARY KEY(revision,cid)
            );
            INSERT INTO pending SELECT revision,tick,slot,world,cid,uuid,owner,documents FROM pending_single;
            DROP TABLE pending_single;
            COMMIT;
        )sql",nullptr,nullptr,nullptr)==SQLITE_OK);
    return db;
}
std::string columnText(sqlite3_stmt* row,int n) {
    require(sqlite3_column_type(row,n)==SQLITE_TEXT);
    auto value=sqlite3_column_text(row,n);
    require(value!=nullptr);
    return {reinterpret_cast<char const*>(value),static_cast<std::size_t>(sqlite3_column_bytes(row,n))};
}
}

ProfilePublisher::Write ProfilePublisher::prepareSave(sqlite3* staged,Character const& player,
                                                       std::string_view name) const {
    return write({read(staged,player,name)});
}

ProfilePublisher::Documents ProfilePublisher::read(sqlite3* staged,Character const& player,
                                                   std::string_view name) const {
    require(index_ && staged && sqlite3_get_autocommit(staged));
    auto info=profileInfo(staged);
    require(info.staged==player.id && matches(staged,player,name));
    // Only the game thread reads the staging connection. Neither the
    // connection nor references into the live character cross threads.
    auto rows=prepare(staged,R"sql(
        SELECT json_group_object(system,json_object('data',data,'updated',updated_at)),
               count(*)=coalesce(sum(json_valid(data) AND typeof(data)='text'
                    AND typeof(updated_at)='text'),0)
        FROM character_state WHERE character_id=?1 AND system IN
        ('preferences','territories','home','lore','native_tool_import','loadouts')
    )sql");
    require(sqlite3_bind_int64(rows.get(),1,player.id)==SQLITE_OK &&
            sqlite3_step(rows.get())==SQLITE_ROW && sqlite3_column_int(rows.get(),1)==1);
    return {info.worldId,player.id,player.uuid,player.owner,columnText(rows.get(),0)};
}

ProfilePublisher::Write ProfilePublisher::write(std::vector<Documents> players) const {
    require(!players.empty());
    return [root=source_.parent_path(),slot=slot_,players=std::move(players)](std::int64_t revision,std::uint64_t tick) {
        require(revision>0 && tick<=World::maxTick);
        auto journal=recoveryFile(root);
        auto db=journal.get();
        require(sqlite3_exec(db,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
        // Keep the previous committed candidate until MySQL has accepted
        // the next one. A crash on either side of COMMIT can be resolved.
        auto prune=prepare(db,"DELETE FROM pending WHERE revision<>?1");
        require(sqlite3_bind_int64(prune.get(),1,revision-1)==SQLITE_OK && sqlite3_step(prune.get())==SQLITE_DONE);
        auto save=prepare(db,"INSERT INTO pending VALUES(?1,?2,?3,?4,?5,?6,?7,?8)");
        auto row=save.get();
        for (auto const& p:players) {
            require(sqlite3_bind_int64(row,1,revision)==SQLITE_OK &&
                    sqlite3_bind_int64(row,2,static_cast<sqlite3_int64>(tick))==SQLITE_OK &&
                    sqlite3_bind_int(row,3,slot)==SQLITE_OK && sqlite3_bind_int64(row,5,p.id)==SQLITE_OK);
            auto bind=[&](int n,std::string const& value) {
                require(sqlite3_bind_text64(row,n,value.data(),value.size(),SQLITE_TRANSIENT,SQLITE_UTF8)==SQLITE_OK);
            };
            bind(4,p.world); bind(6,p.uuid); bind(7,p.owner); bind(8,p.text);
            require(sqlite3_step(row)==SQLITE_DONE && sqlite3_reset(row)==SQLITE_OK);
        }
        require(sqlite3_exec(db,"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK);
    };
}

bool ProfilePublisher::restore(std::int64_t revision,std::uint64_t tick,
                               std::map<std::int64_t,Character> const& profiles,World const& world) {
    require(index_ && !ready_ && revision>=0 && tick<=World::maxTick);
    auto journal=recoveryFile(source_.parent_path());
    auto match=prepare(journal.get(),R"sql(
        SELECT world,cid,uuid,owner,documents FROM pending WHERE revision=?1 AND tick=?2 AND slot=?3 ORDER BY cid
    )sql");
    auto row=match.get();
    require(sqlite3_bind_int64(row,1,revision)==SQLITE_OK &&
            sqlite3_bind_int64(row,2,static_cast<sqlite3_int64>(tick))==SQLITE_OK &&
            sqlite3_bind_int(row,3,slot_)==SQLITE_OK);
    auto resultRow=sqlite3_step(row);
    if (resultRow==SQLITE_DONE) {
        // No matching MySQL commit, or a previous launch already published.
        require(sqlite3_exec(journal.get(),"DELETE FROM pending",nullptr,nullptr,nullptr)==SQLITE_OK);
        return false;
    }
    auto fresh=snapshot(source_);
    auto db=fresh.get();
    std::vector<std::int64_t> players;
    for (;resultRow==SQLITE_ROW;resultRow=sqlite3_step(row)) {
        auto const& player=profiles.at(sqlite3_column_int64(row,1));
        auto const& name=world.entity(player.id).name;
        require(player.uuid==columnText(row,2) && player.owner==columnText(row,3) &&
                profileInfo(db).worldId==columnText(row,0) && matches(db,player,name));
        // Rebuild the inactive slot once, after close or on recovery. Never
        // import the session, an inventory projection, or another character.
        auto docs=columnText(row,4);
        auto upsert=prepare(db,R"sql(
            INSERT INTO character_state(character_id,system,data,updated_at)
            SELECT ?1,key,json_extract(value,'$.data'),json_extract(value,'$.updated')
            FROM json_each(?2) WHERE key IN
            ('preferences','territories','home','lore','native_tool_import','loadouts')
              AND json_valid(json_extract(value,'$.data')) AND json_type(value,'$.updated')='text'
            ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at
        )sql");
        require(sqlite3_bind_int64(upsert.get(),1,player.id)==SQLITE_OK &&
                sqlite3_bind_text64(upsert.get(),2,docs.data(),docs.size(),SQLITE_TRANSIENT,SQLITE_UTF8)==SQLITE_OK &&
                sqlite3_step(upsert.get())==SQLITE_DONE);
        auto count=prepare(db,"SELECT count(*) FROM json_each(?1)");
        require(sqlite3_bind_text64(count.get(),1,docs.data(),docs.size(),SQLITE_TRANSIENT,SQLITE_UTF8)==SQLITE_OK &&
                sqlite3_step(count.get())==SQLITE_ROW && sqlite3_column_int(count.get(),0)==sqlite3_changes(db));
        count.reset();
        auto update=prepare(db,"UPDATE characters SET updated_at=CURRENT_TIMESTAMP WHERE id=?1");
        require(sqlite3_bind_int64(update.get(),1,player.id)==SQLITE_OK &&
            sqlite3_step(update.get())==SQLITE_DONE && sqlite3_changes(db)==1);
        players.push_back(player.id);
    }
    require(resultRow==SQLITE_DONE);
    auto file=destination_.u8string();
    auto dest=openProfile(reinterpret_cast<char const*>(file.c_str()),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    auto backup=sqlite3_backup_init(dest.get(),"main",db,"main");
    require(backup!=nullptr);
    auto result=sqlite3_backup_step(backup,-1);
    auto status=sqlite3_backup_finish(backup);
    require(result==SQLITE_DONE && status==SQLITE_OK);
    for (auto id:players) require(matches(dest.get(),profiles.at(id),world.entity(id).name));
    ready_=true;
    return true;
}

void ProfilePublisher::finish() {
    require(index_!=nullptr);
    if (ready_) {
        auto change=prepare(index_.get(),"UPDATE active SET slot=1-slot WHERE id=1 AND slot=?1");
        require(sqlite3_bind_int(change.get(),1,slot_)==SQLITE_OK &&
                sqlite3_step(change.get())==SQLITE_DONE && sqlite3_changes(index_.get())==1);
    }
    require(sqlite3_exec(index_.get(),"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK);
    index_.reset();
}
} // namespace everward
