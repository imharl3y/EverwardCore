#include "game/ShedTransport.hpp"
#include "game/Storage.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <climits>
#include <iomanip>
#include <memory>
#include <ostream>
#include <utility>

namespace everward {
namespace {
// Keep gaps stable while the panel is displaying the same town. A new
// local layout needs consecutive slots even after an interrupted session.
// Rekey the existing validated nodes in slot order, preserving every item.
void compact(Character& character,std::string const& actor) {
    auto found=character.storage.find(actor);
    if (found==character.storage.end()) return;
    auto& items=found->second;
    int slot=0;
    for (auto it=items.begin();it!=items.end();++slot) {
        auto current=it++;
        if (current->first==slot) continue;
        // Valid stored slots are nonnegative. The new key is strictly
        // below the old key and above every previously packed slot.
        auto node=items.extract(current);
        node.key()=slot;
        items.insert(it,std::move(node));
    }
}

void appendLocation(std::ostream& out, std::string const& name) {
    // Older station exports can have free-form names. The interaction
    // accepts only a localization key from the physical marker.
    if (name.size()>1 && name.size()<=128 && name.front()=='@' &&
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_",1)==name.npos)
        out << R"(,"location":)" << std::quoted(name);
}

void appendDestination(std::ostream& out, Storage::Destination const& entry) {
    out << R"(,"territory":)" << entry.territory << R"(,"destination":)" << std::quoted(entry.label);
}
} // namespace

std::size_t ShedTransport::appendHousingStock(StockRules& rules,std::filesystem::path const& sheets) {
    // The export ends at the last MasterItemDefinitions row. Do not
    // append to sparse catalogs or to a newer export that includes housing.
    if (rules.empty() || rules.size()>=static_cast<std::size_t>(INT_MAX) || rules.begin()->first!=1 ||
        rules.rbegin()->first!=static_cast<int>(rules.size())) return 0;
    auto path=sheets.u8string();
    sqlite3* raw{};
    auto rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (rc!=SQLITE_OK || sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr)!=SQLITE_OK)
        return 0;
    auto prepare=[&](char const* sql) {
        sqlite3_stmt* stmt{};
        if (sqlite3_prepare_v2(raw,sql,-1,&stmt,nullptr)!=SQLITE_OK) stmt=nullptr;
        return std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>(stmt,sqlite3_finalize);
    };
    // Check the index boundary against this installation, including the
    // nested Isle of Night and MTX sheets. Never guess an index offset.
    auto tables=prepare(R"sql(
        SELECT name FROM sqlite_master WHERE type='table' AND
            (name GLOB '*/javelindata_itemdefinitions_master_*'
             OR name GLOB '*/javelindata_itemdefinitions_mtx_*')
    )sql");
    if (!tables) return 0;
    int remaining=static_cast<int>(rules.size());
    while ((rc=sqlite3_step(tables.get()))==SQLITE_ROW) {
        auto name=reinterpret_cast<char const*>(sqlite3_column_text(tables.get(),0));
        if (!name || std::string_view(name).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_/-")!=std::string_view::npos)
            return 0;
        auto count=prepare((std::string("SELECT count(*) FROM \"")+name+"\"").c_str());
        if (!count || sqlite3_step(count.get())!=SQLITE_ROW || sqlite3_column_int64(count.get(),0)>remaining)
            return 0;
        remaining-=sqlite3_column_int(count.get(),0);
    }
    if (rc!=SQLITE_DONE || remaining) return 0;

    // Only included housing rows consume IDs. In the current sheets the
    // two DEFAULTS and one excluded furnishing would shift the weights.
    auto rows=prepare(R"sql(
        SELECT ExcludeFromGame,Weight,lower(UiItemClass),HouseItemID,0 AS sheet,rowid AS ordinal
        FROM "sharedassets/springboardentitites/datatables/javelindata_housingitems"
        UNION ALL
        SELECT ExcludeFromGame,Weight,lower(UiItemClass),HouseItemID,1,rowid
        FROM "sharedassets/springboardentitites/datatables/mtx/javelindata_housingitems_mtx"
        ORDER BY sheet,ordinal
    )sql");
    if (!rows) return 0;
    StockRules extra;
    int index=rules.rbegin()->first;
    while ((rc=sqlite3_step(rows.get()))==SQLITE_ROW) {
        auto number=[&](int col) {
            auto type=sqlite3_column_type(rows.get(),col);
            return type==SQLITE_INTEGER || type==SQLITE_FLOAT;
        };
        if (!number(0)) return 0;
        auto excluded=sqlite3_column_double(rows.get(),0);
        if (excluded==1) continue;
        if (excluded!=0 || !number(1)) return 0;
        auto weight=sqlite3_column_double(rows.get(),1);
        auto category=reinterpret_cast<char const*>(sqlite3_column_text(rows.get(),2));
        if (!(weight>=0 && weight<=1000000) ||
            weight!=static_cast<int>(weight) || !category || std::string_view(category)!="ui_furniture" ||
            !sqlite3_column_bytes(rows.get(),3) || index==INT_MAX) return 0;
        extra.emplace(++index,std::pair{static_cast<int>(weight),std::string(category)});
    }
    if (rc!=SQLITE_DONE) return 0;
    auto added=extra.size();
    rules.merge(extra);
    return added;
}

std::string ShedTransport::prompt(std::string const& location,std::string_view requested) {
    // The client identifies the physical interaction by its prompt. The
    // selector obtains the destination name from the territory, separately.
    // Never echo arbitrary client text as a localization key.
    if (requested=="@ui_global_storage" || requested=="@StorageT2_OutpostName")
        return std::string(requested);
    if (location.size()>1 && location.size()<=128 && location.front()=='@' &&
        location.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_",1)==location.npos)
        return location;
    return "@ui_global_storage";
}

StorageReadiness ShedTransport::readiness(Storage const& storage, Character const& character) {
    // Storage verified the actor keys, site coverage, unique territories
    // and localization tokens during import. Old profiles can still hold
    // stock at a station that no longer has a physical shed. The selector
    // must be able to resolve every entry in the player's summary.
    auto const& directory=storage.destinations();
    if (directory.empty()) return {};
    for (auto const& stock:character.storage)
        if (!directory.contains(stock.first)) return {true,false};
    return {true,true};
}

void ShedTransport::appendDirectory(std::ostream& out, Storage const& storage) {
    auto const& directory=storage.destinations();
    if (directory.empty()) return;
    out << R"(,"destinations":[)";
    char const* sep="";
    for (auto const& [key,entry]:directory) {
        out << sep << R"({"key":)" << std::quoted(key)
            << R"(,"territory":)" << entry.territory
            << R"(,"name":)" << std::quoted(entry.label) << '}';
        sep=",";
    }
    out << ']';
}

void ShedTransport::appendSummary(std::ostream& out,Storage const& storage,Character const& character,
                                  StockRules const& rules,Bonuses const& bonuses,bool native,bool allowDirectory) {
    // A native world view is a complete snapshot, including on reconnect
    // and after the last stack leaves a town. Never materialize empty rows
    // in the character's persistent inventory. The queue uses sparse maps.
    bool complete=native && allowDirectory && readiness(storage,character).enabled();
    if (native) {
        out << R"(,"selector_ready":)" << (complete ? "true" : "false");
        if (complete) appendDirectory(out,storage);
        else out << R"(,"destinations":[])";
    }
    auto append=[&](char const* field,auto const& sparse,auto value) {
        out << ",\"" << field << "\":{";
        char const* sep="";
        auto entry=[&](auto const& actor,auto n) {
            out << sep << std::quoted(actor) << ':' << n;
            sep=",";
        };
        if (complete) {
            for (auto const& [actor,destination]:storage.destinations()) {
                auto found=sparse.find(actor);
                entry(actor,found==sparse.end() ? 0 : value(found->second));
            }
        } else {
            for (auto const& [actor,data]:sparse) entry(actor,value(data));
        }
        out << '}';
    };
    append("counts",character.storage,[](auto const& items){return items.size();});
    append("weights",character.storage,[&](auto const& items) {
        std::int64_t weight=0;
        for (auto const& [slot,item]:items) {
            auto rule=rules.find(item.definition);
            if (rule!=rules.end()) weight+=std::int64_t(rule->second.first)*item.count;
        }
        return weight;
    });
    append("bonus",bonuses,[](auto n){return n;});
}

bool ShedTransport::belongsTo(Character const& c) const {
    return c.uuid==character_ && c.owner==owner_;
}

std::set<std::uint32_t> ShedTransport::visitPois(Storage const& storage) const {
    std::set<std::uint32_t> result;
    for (auto const& actor:visited_) {
        auto it=storage.destinations().find(actor);
        if (it!=storage.destinations().end() && it->second.physical && it->second.visitPoi)
            result.insert(it->second.visitPoi);
    }
    return result;
}

void ShedTransport::visit(Storage const& storage,SettlementPhases const& phases,
                          std::set<std::uint32_t> const& discovered) {
    // RFI transfer tooltip and deposit restrictions refer to settlement
    // visits. Discovering the surrounding claim alone is insufficient.
    for (auto const& [actor,place]:storage.destinations()) {
        if (!place.physical) continue;
        auto poi=place.visitPoi;
        if (!poi) {
            auto marker=storage.markers().find(actor);
            if (marker!=storage.markers().end()) poi=phases.at(marker->second);
        }
        if (poi && discovered.contains(poi)) visited_.insert(actor);
    }
}

bool ShedTransport::select(std::ostream& out, Storage const& storage, Character& character,
                           std::string const& actor, bool opening,bool native,bool allowDirectory) {
    if (!opening && (physical_.empty() || !belongsTo(character))) return false;
    // A native open must agree with the selector advertised at login.
    // Preserve the physical shed even when remote selection is unavailable.
    bool directoryEnabled=!native || (allowDirectory && readiness(storage,character).enabled());
    if (!opening && actor!=physical_ && !directoryEnabled) return false;
    auto const& directory=storage.destinations();
    auto selected=directory.find(actor);
    if (!directory.empty() && selected==directory.end()) return false;
    if (opening && selected!=directory.end() && !selected->second.physical) return false;
    auto const& location=storage.name(actor);
    if (opening) appendLocation(out,location);
    if (selected!=directory.end()) {
        appendDestination(out,selected->second);
        if (opening && directoryEnabled) appendDirectory(out,storage);
    }
    out << R"(,"limit":)" << Storage::limit;
    if (!out) return false;
    if (writable_ && shown_!=actor && belongsTo(character)) compact(character,shown_);
    if (opening) {
        if ((!character_.empty() || !owner_.empty()) && !belongsTo(character)) visited_.clear();
        character_=character.uuid;
        owner_=character.owner;
        physical_=actor;
        // Only a server-approved, in-range physical open counts as a
        // visit. Browsing the dropdown cannot unlock a destination.
        if (native && selected!=directory.end()) visited_.insert(actor);
    }
    writable_=physical_==actor || (native && directoryEnabled && selected!=directory.end() &&
                                  selected->second.physical && visited_.contains(actor));
    if (writable_ && (opening || shown_!=actor)) compact(character,actor);
    shown_=actor;
    awaitingView_=false;
    return true;
}

void ShedTransport::appendSelection(std::ostream& out, Storage const& storage) const {
    if (physical_.empty()) return;
    // A view may arrive after several selector requests. Pair the displayed
    // inventory with its own territory, independent of the last order reply.
    appendLocation(out,storage.name(physical_));
    auto const& directory=storage.destinations();
    if (auto selected=directory.find(shown_); selected!=directory.end())
        appendDestination(out,selected->second);
    out << R"(,"can_transfer":)" << (canTransfer() ? "true" : "false");
}

bool ShedTransport::close(Character& character) {
    if (physical_.empty()) return false;
    if (writable_ && belongsTo(character)) compact(character,shown_);
    reset();
    return true;
}

void ShedTransport::reset() {
    physical_.clear();
    shown_.clear();
    awaitingView_=false;
    writable_=false;
}
} // namespace everward
