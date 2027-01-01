#pragma once

#include "database/Driver.hpp"
#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace everward::backup {
namespace detail {
namespace fs = std::filesystem;
using Path = fs::path;
using Id = std::int64_t;
inline void require(bool valid, char const* message) {
    if (!valid) throw std::invalid_argument(message);
}

// A SQLite recovery artifact is a single *closed* file. Do not silently
// omit uncheckpointed WAL pages or pick up a stale sidecar at publication.
inline void checkPath(Path const& path) {
    require(!path.empty() && path.has_filename() && path.native().find(Path::value_type{}) == Path::string_type::npos,
            "Expected a backup filename");
#ifdef _WIN32
    require(path.relative_path().native().find(L':') == std::wstring::npos, "Backup may not be an alternate stream");
#endif
    for (auto suffix : {"-wal","-shm","-journal"})
        require(!fs::exists(fs::symlink_status(Path(path) += suffix)), "Backup has SQLite sidecars");
}

// Keep partial files out of the destination. Only remove paths in the
// scratch directory this instance successfully created.
class Scratch {
    Path directory_;
public:
    Path const file;
    explicit Scratch(Path const& parent)
        : directory_(parent/(".ew-backup-"+newUuid())), file(directory_/"snapshot.sqlite") {
        require(fs::create_directory(directory_), "Cannot create private backup workspace");
#ifndef _WIN32
        std::error_code error;
        fs::permissions(directory_,fs::perms::owner_all,error);
        if (error) {
            fs::remove(directory_,error);
            throw std::runtime_error("Cannot protect backup workspace");
        }
#endif
    }
    Scratch(Scratch const&) = delete;
    Scratch& operator=(Scratch const&) = delete;
    ~Scratch() {
        std::error_code error;
        for (auto suffix : {"-wal","-shm","-journal",""}) fs::remove(Path(file) += suffix,error);
        fs::remove(directory_,error);
    }
};

// EWCB identifies the file format. It is not an authenticity check. Only
// an operator's trusted backups should ever be used for recovery.
inline Checkpoint verify(Path const& path, Path const& sql, std::string const& mapId) {
    checkPath(path);
    {
        auto connection = db::sqlite(path);
        auto tag = connection->query("PRAGMA application_id");
        require(tag == db::Rows{{Id{0x45574342}}}, "Expected an EverwardCore backup");
        require(connection->query("PRAGMA integrity_check") == db::Rows{{std::string{"ok"}}} &&
                connection->query("PRAGMA foreign_key_check").empty(), "Damaged SQLite backup");
        auto map = connection->query("SELECT asset_ids FROM everward_map");
        require(mapId.empty() ? map.empty() : map == db::Rows{{mapId}}, "Backup map does not match");
    }
    Database db(path,sql);
    db.migrate(false);
    auto loaded = db.load(mapId);
    require(db.hasExtensions() && db.revision() == 1, "Expected a complete, unmodified snapshot");
    return loaded;
}

// Normalize only metadata which the regular database writer does not
// persist. In particular, never discard the remaining effect documents.
inline void normalize(Checkpoint& copy) {
    std::ranges::sort(copy.entities,{},&Entity::id);
    auto clean = [](auto& items) {
        for (auto& [slot,item] : items) item.unsetCondition=false;
    };
    for (auto& [id,c] : copy.profiles) {
        c.persistConsumables=false;
        clean(c.inventory.worn);
        clean(c.inventory.bag);
        clean(c.inventory.reserve);
        for (auto& [town,items] : c.storage) clean(items);
    }
}

inline void checkOffline(Checkpoint const& state, Id id) {
    auto const& b=state.battle;
    auto v=b.players.find(id);
    require(b.population.participants.empty() && !b.work.jobs.contains(id) &&
            (v == b.players.end() || (v->second.health > 0 && !v->second.respawn)) &&
            std::ranges::none_of(b.enemies,[&](auto const& row){return row.second.target==id;}) &&
            std::ranges::none_of(b.pending,[&](auto const& hit){return hit.source==id || hit.target==id;}),
            "Character recovery requires an offline, living character outside combat or work");
}
} // namespace detail

inline void write(std::filesystem::path const& destination, std::filesystem::path const& sql,
                  std::string const& mapId, Checkpoint const& snapshot) {
    namespace fs = std::filesystem;
    detail::checkPath(destination);
    detail::require(!fs::exists(fs::symlink_status(destination)), "Backup destination already exists");
    detail::Scratch scratch(destination.parent_path());
    auto expected=snapshot;
    detail::normalize(expected);
    {
        Database staged(scratch.file,sql);
        staged.migrate();
        (void)staged.load(mapId);
        staged.save(expected);
    }
#ifndef _WIN32
    fs::permissions(scratch.file,fs::perms::owner_read | fs::perms::owner_write);
#endif
    db::sqlite(scratch.file)->exec("PRAGMA application_id=0x45574342");
    auto reloaded=detail::verify(scratch.file,sql,mapId);
    detail::normalize(reloaded);
    detail::require(expected == reloaded, "Backup failed checkpoint verification");
    // A hard link is atomic and fails if another writer won the name. An
    // unsupported filesystem fails closed rather than overwriting by rename.
    detail::checkPath(destination);
    fs::create_hard_link(scratch.file,destination);
}

inline Checkpoint read(std::filesystem::path const& source, std::filesystem::path const& sql,
                       std::string const& mapId) {
    namespace fs=std::filesystem;
    detail::checkPath(source);
    detail::require(fs::is_regular_file(fs::symlink_status(source)), "Expected a regular backup file");
    // Database uses a write-capable connection. Never open the original
    // that way, even when an operator supplies the wrong database file.
    detail::Scratch scratch(fs::temp_directory_path());
    fs::copy_file(source,scratch.file);
    fs::permissions(scratch.file,fs::perms::owner_read | fs::perms::owner_write);
    return detail::verify(scratch.file,sql,mapId);
}

// Partial rollbacks must never remint traded assets, reverse a quest
// payout, reassign identity, rewind the world clock, or bypass cooldowns.
// The caller validates the candidate against current map and rule catalogs.
inline void restoreCharacter(Checkpoint& live, Checkpoint const& from, std::int64_t id) {
    detail::checkOffline(live,id);
    detail::checkOffline(from,id);
    auto target=live.profiles.find(id);
    auto original=from.profiles.find(id);
    detail::require(target!=live.profiles.end() && original!=from.profiles.end(),"Character missing from recovery");
    auto next=target->second;
    auto const& old=original->second;
    validateCharacter(old);
    detail::require(id==next.id && id==old.id && next.uuid==old.uuid &&
                    next.owner==old.owner && next.accountRef==old.accountRef, "Backup character identity changed");
    auto at=std::ranges::find(live.entities,id,&Entity::id);
    auto previous=std::ranges::find(from.entities,id,&Entity::id);
    detail::require(at!=live.entities.end() && previous!=from.entities.end(),"Missing recovery position");
    World::validate(*previous);
    detail::require(old.xp<=next.xp, "Saved attributes require newer character progress");
    next.spent=old.spent;
    for (auto const& [pool,m] : old.mastery) {
        auto current=next.mastery.find(pool);
        detail::require(current!=next.mastery.end() && current->second.rank>=m.rank,
                        "Saved build requires unavailable mastery");
        current->second.bought=m.bought;
        current->second.slots=m.slots;
    }
    validateCharacter(next);
    target->second=std::move(next);
    at->x=previous->x;
    at->y=previous->y;
    at->z=previous->z;
}
} // namespace everward::backup
