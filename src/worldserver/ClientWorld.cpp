#include "worldserver/ClientWorld.hpp"
#include "worldserver/ClientInventory.hpp"
#include "worldserver/Gateway.hpp"
#include "game/Trades.hpp"
#include "game/StorageMessage.hpp"
#include "game/ShedReplication.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <climits>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <ranges>
#include <stdexcept>

namespace everward {
namespace {
using Id = CombatId;
constexpr Id wild = Id{1}<<40, placed = wild+(Id{1}<<39), carcass = Id{1}<<41;
constexpr Id hz = World::ticksPerSecond;

void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid client-world metadata");
}
void vector(std::ostream& out, Vec3 p) {
    out << '[' << p.x << ',' << p.y << ',' << p.z << ']';
}
double distance(Vec3 a, Vec3 b) {
    return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);
}
bool reachable(Trades const& trades,Vec3 point,std::string const& key) {
    return std::ranges::any_of(trades.storage().nearby(point),[&](Shed const& s){return s.key==key;});
}
using Stacks=std::map<int,Item>;
Stacks const& stacks(Character const& c,std::string const& town) {
    static Stacks const empty;
    auto it=c.storage.find(town);
    return it==c.storage.end() ? empty : it->second;
}
void rows(std::ostream& out,Stacks const& items,EquipmentRules const& rules,bool remoteView=false) {
    out << R"(,"items":[)";
    char const* sep="";
    // Remote inventories are read-only. Their displayed rows must be
    // consecutive even when the saved town still has gaps from a transfer.
    // Keep authoritative local slots stable for in-flight item requests.
    int index=0;
    for (auto& [slot,item]:items) {
        out << sep << ClientInventory::summary(remoteView ? index++ : slot,item,rules);
        sep=",";
    }
    out << ']';
}

// The bridge always includes the stack instance. Reject stale slots, duplicate
// properties, coerced numbers and additional fields before mutating anything.
struct ShedOrder {
    std::string key,instance,category;
    int slot{-1},count{};
    bool parse(sqlite3* db,std::string_view payload,bool moving,bool group,bool legacy) {
        if (!db || payload.empty() || payload.size()>1024) return false;
        sqlite3_stmt* s{};
        int rc=sqlite3_prepare_v2(db,"SELECT key,type,value FROM json_each(?1)",-1,&s,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(s,sqlite3_finalize);
        check(rc==SQLITE_OK);
        check(sqlite3_bind_text(s,1,payload.data(),static_cast<int>(payload.size()),SQLITE_TRANSIENT)==SQLITE_OK);
        auto text=[&](int i) {
            auto value=reinterpret_cast<char const*>(sqlite3_column_text(s,i));
            return value ? std::string(value,static_cast<std::size_t>(sqlite3_column_bytes(s,i))) : "";
        };
        int n=0;
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            ++n;
            auto field=text(0);
            if (text(1)=="text") {
                if (field=="settlement") key=text(2);
                else if (field=="class") {
                    auto name=text(2);
                    category=legacy ? legacyStorageCategory(name) : std::string_view(name);
                }
                else if (field=="instance") instance=text(2);
                else return false;
            } else if (text(1)=="integer" && sqlite3_column_type(s,2)==SQLITE_INTEGER) {
                auto v=sqlite3_column_int64(s,2);
                if (field=="slot" && v>=0 && v<=500) slot=static_cast<int>(v);
                else if (field=="count" && v>0 && v<=INT_MAX) count=static_cast<int>(v);
                else if (group && field=="class_id" && v>0) category=storageCategory(static_cast<std::uint64_t>(v));
                else return false;
            } else return false;
        }
        if (rc!=SQLITE_DONE) return false;
        if (group) return n==1 && !category.empty() && category.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")==category.npos;
        if (moving) return n==3 && slot>=0 && count>0 && !instance.empty();
        return n==1 && !key.empty();
    }
};

struct LoreRow {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt{nullptr,sqlite3_finalize};
    explicit LoreRow(sqlite3* db,char const* sql) {
        sqlite3_stmt* raw{};
        auto rc=sqlite3_prepare_v2(db,sql,-1,&raw,nullptr);
        stmt.reset(raw);
        check(rc==SQLITE_OK);
    }
    void bind(int i,Id n) { check(sqlite3_bind_int64(stmt.get(),i,n)==SQLITE_OK); }
    void bind(int i,std::string_view s) {
        check(sqlite3_bind_text(stmt.get(),i,s.data(),static_cast<int>(s.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    }
    bool next() {
        int rc=sqlite3_step(stmt.get());
        check(rc==SQLITE_ROW || rc==SQLITE_DONE);
        return rc==SQLITE_ROW;
    }
    std::string text(int i) const {
        auto p=reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(),i));
        return p ? std::string(p,static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(),i))) : "";
    }
};

std::optional<std::string> journal(sqlite3* db,Id id,std::string_view action,
                                   std::string_view type,std::string_view payload) {
    if (action=="chests") {
        if (type!="null") return {};
        // Reproduce only the character's still-active cooldowns. This path
        // never rolls, unlocks or consumes a chest.
        LoreRow view(db,R"(
            WITH clock(now) AS (SELECT CAST(strftime('%s','now') AS INTEGER)),
            active AS (
                SELECT c.id,c.x,c.y,c.z,json_extract(v.value,'$[0]') AS opened,
                       json_extract(v.value,'$[1]') AS deadline
                FROM character_state d, json_each(d.data,'$.opened') v
                JOIN client_chests c ON v.key=c.id
                WHERE d.character_id=?1 AND d.system='chests' AND json_extract(d.data,'$.version')=1
                      AND v.type='array' AND json_array_length(v.value)=2
                      AND json_type(v.value,'$[0]')='integer' AND json_type(v.value,'$[1]')='integer'
                      AND opened>=0 AND deadline>(SELECT now FROM clock) AND deadline<=1099511627776
                ORDER BY c.id
            )
            SELECT json_object('now',(SELECT now FROM clock),'opened',json_group_array(
                json_object('chest',id,'at',opened,'until',deadline,'position',json_array(x,y,z))))
            FROM active
        )");
        view.bind(1,id);
        check(view.next());
        return view.text(0);
    }
    if (action=="lore") {
        if (type!="null") return {};
        LoreRow view(db,R"(
            SELECT json_object('achievements',json_group_array(n)) FROM (
                SELECT DISTINCT p.achievement AS n
                FROM character_state d, json_each(d.data,'$.read') r JOIN client_lore p ON p.page=r.value
                WHERE d.character_id=?1 AND d.system='lore' AND json_extract(d.data,'$.version')=1
                      AND json_type(d.data,'$.read')='array' AND r.type='text'
                ORDER BY n
            )
        )");
        view.bind(1,id);
        check(view.next());
        return view.text(0);
    }
    if (type!="object") return {};
    // Use a single owner-validated profile row inside the gateway transaction.
    // Preserve unknown historical pages. Never accept an achievement from the caller.
    LoreRow page(db,R"(
        WITH doc(data) AS (
            SELECT COALESCE((SELECT data FROM character_state WHERE character_id=?1 AND system='lore'),
                            '{"version":1,"read":[]}')
        ), candidate AS (
            SELECT p.page,p.achievement,d.data,
                   NOT EXISTS(SELECT 1 FROM json_each(d.data,'$.read') r WHERE r.value=p.page) AS fresh
            FROM doc d, json_each(?2) v JOIN client_lore p ON p.page=v.value
            WHERE v.key='lore' AND v.type='text' AND (SELECT count(*) FROM json_each(?2))=1
                  AND json_extract(d.data,'$.version')=1 AND json_type(d.data,'$.read')='array'
                  AND NOT EXISTS(SELECT 1 FROM json_each(d.data,'$.read') WHERE type<>'text')
        )
        SELECT json_object('lore',page,'achievement',achievement,
                    'new',json(CASE WHEN fresh THEN 'true' ELSE 'false' END),
                    'read',json_array_length(data,'$.read')+fresh),
               CASE WHEN fresh THEN json_insert(data,'$.read[#]',page) END
        FROM candidate
    )");
    page.bind(1,id);
    page.bind(2,payload);
    if (!page.next()) return {};
    auto out=page.text(0), updated=page.text(1);
    check(!page.next());
    if (!updated.empty()) {
        LoreRow write(db,R"(
            INSERT INTO character_state(character_id,system,data,updated_at) VALUES(?1,'lore',?2,CURRENT_TIMESTAMP)
            ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at
        )");
        write.bind(1,id);
        write.bind(2,updated);
        check(!write.next() && sqlite3_changes(db)==1);
    }
    return out;
}
void drops(std::ostream& out, Bag const& bag) {
    out << R"(,"items":[)";
    char const* sep="";
    for (auto& item : bag.items) {
        out << sep << R"({"index":)" << item.definition << R"(,"count":)" << item.count;
        if (item.score) out << R"(,"score":)" << item.score;
        out << '}';
        sep=",";
    }
    out << ']';
}
} // namespace

void ClientWorld::init(Gateway& engine,sqlite3* queue) {
    LoreRow staged(queue,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_lore_catalog'");
    if (staged.next()) {
        LoreRow identity(queue,"SELECT population FROM client_lore_catalog");
        lore_=identity.next() && identity.text(0)==engine.state.battle.population.catalog && !identity.next();
    }
    // Capacity upgrades are read-only in this preview. Use only the selected
    // character's original document. The live stacks still come from C++.
    {
        sqlite3_stmt* s{};
        int rc=sqlite3_prepare_v2(queue,R"(
            SELECT b.key,b.value FROM character_state d
            JOIN characters c ON c.id=d.character_id
            JOIN json_each(d.data,'$.bonus') b
            WHERE d.character_id=?1 AND d.system='storage'
              AND c.uuid=?2 AND c.owner=?3 AND c.deleted_at IS NULL AND c.source IS NULL
              AND json_type(d.data,'$.bonus')='object' AND b.type='integer'
              AND typeof(b.value)='integer' AND b.value>0
        )",-1,&s,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(s,sqlite3_finalize);
        auto const& profile=engine.state.profiles.at(engine.id);
        check(rc==SQLITE_OK && sqlite3_bind_int64(s,1,engine.id)==SQLITE_OK &&
              sqlite3_bind_text(s,2,profile.uuid.c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK &&
              sqlite3_bind_text(s,3,profile.owner.c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK);
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            if (sqlite3_column_bytes(s,0)!=32) continue;
            std::string town(reinterpret_cast<char const*>(sqlite3_column_text(s,0)),32);
            if (town.find_first_not_of("0123456789abcdef")!=town.npos) continue;
            check(storageBonus_.emplace(town,sqlite3_column_int64(s,1)).second);
        }
        check(rc==SQLITE_DONE);
    }
    if (!prepared_) loadCatalog(engine.trades,engine.state,false);
}

// Before selection advertise only the world's directory capability. The
// selected character must separately pass summary validation in Gateway.
StorageReadiness ClientWorld::preflight(Trades const& trades,Checkpoint const& state,Character const* selected,
                                        ShedTransport::StockRules* loaded, std::size_t* masterCount) {
    if (masterCount) *masterCount=0;
    if (trades.storage().destinations().empty()) return {};
    ClientWorld probe;
    probe.loadCatalog(trades,state,true);
    if (masterCount) *masterCount=probe.masterItems();
    if (probe.stockRules_.empty()) return {true,false};
    auto ready=!selected || !ShedReplication::summary(trades.storage(),*selected,probe.stockRules_,3).empty();
    if (loaded) *loaded=std::move(probe.stockRules_);
    return {true,ready};
}

void ClientWorld::loadCatalog(Trades const& trades,Checkpoint const& state,bool stockOnly) {
    auto path = trades.directory()/"client-world.sqlite";
    if (!std::filesystem::exists(path)) return; // Old exports lack names and placement refs.
    auto file = path.u8string();
    sqlite3* raw{};
    int status=sqlite3_open_v2(reinterpret_cast<char const*>(file.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    check(status==SQLITE_OK);
    check(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK);
    auto read = [&](char const* sql, auto action) {
        sqlite3_stmt* s{};
        int rc=sqlite3_prepare_v2(raw,sql,-1,&s,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(s,sqlite3_finalize);
        check(rc==SQLITE_OK);
        while ((rc=sqlite3_step(s))==SQLITE_ROW) {
            auto text=reinterpret_cast<char const*>(sqlite3_column_text(s,1));
            check(text && sqlite3_column_bytes(s,1)<=2048);
            action(sqlite3_column_int64(s,0),std::string(text));
        }
        check(rc==SQLITE_DONE);
    };
    int seen=0;
    bool stock=false;
    read("SELECT version,population||':'||gathering FROM catalog", [&](Id v,std::string key) {
        check((v==1 || v==2) && key==state.battle.population.catalog+":"+trades.gathering().identity());
        stock=(v==2);
        ++seen;
    });
    check(seen==1);
    if (!stockOnly) read("SELECT id,json_object('archetype',archetype,'name',name,'type',kind,'damage',"
         "CASE WHEN kind<>'' THEN damage END) FROM actors", [&](Id id,std::string json) {
        // Discard the outer braces to splice the escaped, static fields.
        actors_.emplace(id,json.substr(1,json.size()-2));
    });
    if (!stockOnly) read("SELECT id,ref FROM places", [&](Id id,std::string ref) {
        check(id>=placed && id<carcass && ref.size()==16 && ref.find_first_not_of("0123456789abcdef")==ref.npos);
        places_.emplace(id,std::move(ref));
    });
    if (!stockOnly) read("SELECT id,json_quote(name) FROM items", [&](Id id,std::string json) {
        items_.emplace(id,std::move(json));
    });
    if (stock) read("SELECT id,weight||':'||category FROM stock", [&](Id id,std::string spec) {
        auto colon=spec.find(':');
        check(id>0 && id<=INT_MAX && colon!=spec.npos);
        auto weight=std::stoi(spec.substr(0,colon));
        check(weight>=0 && weight<=1000000);
        stockRules_.emplace(static_cast<int>(id),std::pair{weight,spec.substr(colon+1)});
    });
    if (stock) {
        masterItems_=stockRules_.size();
        auto dir=std::filesystem::absolute(trades.directory());
        ShedTransport::appendHousingStock(stockRules_,(dir/"../../../data/nw.sqlite").lexically_normal());
    }
}

std::string ClientWorld::itemName(int definition) const {
    auto it=items_.find(definition);
    return it!=items_.end() ? it->second : '"'+std::to_string(definition)+'"';
}

std::optional<std::string> ClientWorld::act(Gateway& engine, std::string_view action,
                                             std::string_view type, Id number,sqlite3* db,std::string_view payload) {
    refusal_={};
    auto refuse=[this](std::string_view reason)->std::optional<std::string>{
        refusal_=reason;
        return {};
    };
    if (!handles(action) || !engine.apply("view")) return {};
    auto& trades=engine.trades;
    auto& battle=engine.state.battle;
    auto id=engine.id;
    if (action=="lore-read" || action=="lore" || action=="chests") {
        if (!lore_ || !db) return {};
        return journal(db,id,action,type,payload);
    }
    if (action.starts_with("storage-") || action.starts_with("deposit") || action.starts_with("withdraw")) {
        try { return shed(engine,action,type,db,payload); }
        catch (std::invalid_argument const&) { return {}; }
    }
    if (!battle.population.participants.contains(id)) return {};
    if (action=="cancel-gather") {
        if (type!="null") return {};
        auto job=battle.work.jobs.find(id);
        bool cancel=job!=battle.work.jobs.end() && !job->second.fishing && trades.cancel(id);
        return cancel ? R"({"cancelled":true})" : R"({"cancelled":false})";
    }
    if (number<=0 || type!="integer") return {};
    auto const& inv=engine.state.profiles.at(id).inventory;
    auto now=static_cast<Id>(engine.world.tick());
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17);
    try {
        engine.combat.requireAlive(id);
        if (action=="gather") {
            auto const& body=engine.world.body(id);
            if (!body.grounded) return refuse("Gathering requires ground contact");
            if (body.velocity.x || body.velocity.y || (walking && walking())) return refuse("Finish walking first");
            auto node=trades.gathering().get(number);
            auto plan=trades.gather(id,number);
            job_=number;
            result_.clear();
            out << R"({"cid":)" << id << R"(,"instance":)" << number << R"(,"gatherable":)" << std::quoted(node.name)
                << R"(,"start_tick":)" << now << R"(,"end_tick":)" << now+plan.ticks
                << R"(,"seconds":)" << plan.seconds << R"(,"efficiency":)" << plan.efficiency;
            if (node.slot) {
                auto tool=inv.worn.at(node.slot).definition;
                out << R"(,"tool_index":)" << tool << R"(,"tool":)" << itemName(tool);
            } else out << R"(,"tool_index":null,"tool":null)";
            start_=out.str();
            return start_+R"(,"state":"gathering"})";
        }
        auto const& bag=battle.population.bags.at(number);
        if (bag.owner!=id || bag.expires<=now) return {};
        out << R"({"id":)" << number << R"(,"expires":)" << bag.expires;
        if (action=="pickup") {
            drops(out,bag);
            auto before=inv.bag;
            engine.combat.encounters().pickup(id,number);
            out << R"(,"slots":[)";
            char const* sep="";
            for (auto& [slot,item] : inv.bag) {
                if (before.contains(slot) && before.at(slot)==item) continue;
                out << sep << slot;
                sep=",";
            }
            out << ']';
        }
        out << '}';
        return out.str();
    } catch (std::invalid_argument const& e) {
        // Only expose fixed gameplay refusals to the authenticated host.
        if (action=="gather") {
            for (std::string_view reason : {"Required gathering tool is not equipped", "Wrong gathering tool",
                     "Broken gathering tool", "Gathering skill too low", "Resource is depleted",
                     "Resource already in use", "No active carcass", "Finish or cancel the active job first"})
                if (reason==e.what()) return refuse(reason);
            if (std::string_view(e.what())=="Resource out of reach") return refuse("Resource out of range");
        }
        return {};
    } catch (std::out_of_range const&) {
        return {};
    }
}

std::optional<std::string> ClientWorld::shed(Gateway& engine,std::string_view action,std::string_view type,
                                              sqlite3* db,std::string_view payload) {
    if (action=="storage-close") {
        if (type!="null") return {};
        bool closed=shedTransport_.close(engine.state.profiles.at(engine.id));
        return closed ? R"({"closed":true})" : R"({"closed":false})";
    }
    bool moving=!action.starts_with("storage-"), group=action.ends_with("-class");
    ShedOrder arg;
    if (type!="object" || !arg.parse(db,payload,moving,group,engine.legacyShedClasses)) return {};
    auto id=engine.id;
    auto& t=engine.trades;
    auto& c=engine.state.profiles.at(id);
    auto const& town=moving ? shedTransport_.shown() : arg.key;
    if (town.empty()) return {};
    // Validate even reads that do not require an open window.
    (void)t.storage().name(town);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << R"({"settlement":")" << town << '"';
    if (action=="storage-list") {
        rows(out,stacks(c,town),t.storage().equipment());
        return out.str()+"}";
    }
    if (action=="storage-stock") {
        std::map<int,Id> totals;
        for (auto& [slot,item]:stacks(c,town)) totals[item.definition]+=item.count;
        char const* sep="";
        out << R"(,"items":[)";
        for (auto [item,total]:totals) {
            out << sep << '[' << item << ',' << total << ']';
            sep=",";
        }
        return out.str()+"]}";
    }
    auto point=engine.world.body(id).feet;
    if (engine.state.battle.players.at(id).health<=0) return {};
    if (!reachable(t,point,action=="storage-open" ? town : shedTransport_.physical())) {
        if (action=="storage-open") refusal_="Storage out of reach";
        return {};
    }
    if (!moving) {
        if (!shedTransport_.select(out,t.storage(),c,town,action=="storage-open",nativeStorage_,selectorEnabled_)) return {};
    } else {
        if (!shedTransport_.canTransfer()) return {};
        bool deposit=action.starts_with("deposit");
        auto const& source=deposit ? c.inventory.bag : stacks(c,town);
        if (group) {
            Stacks selected;
            for (auto& [slot,item]:source) {
                auto rule=stockRules_.find(item.definition);
                if (rule!=stockRules_.end() && rule->second.second==arg.category) selected.emplace(slot,item);
            }
            if (selected.empty()) return {};
            Id count=0;
            std::size_t moved=0;
            for (auto& [slot,item]:selected) {
                try { t.transfer(id,deposit,town,slot,item.count,item.instance,&shedTransport_); }
                catch (std::invalid_argument const&) { continue; } // Quest-bound, full or otherwise ineligible.
                ++moved;
                count+=item.count;
            }
            if (!moved) return {};
            out << R"(,"class":")" << arg.category << R"(","stacks":)" << moved
                << R"(,"count":)" << count << R"(,"left":)" << selected.size()-moved;
        } else {
            if (!source.contains(arg.slot)) return {};
            auto def=source.at(arg.slot).definition;
            t.transfer(id,deposit,town,arg.slot,arg.count,arg.instance,&shedTransport_);
            out << R"(,"item":)" << def << R"(,"count":)" << arg.count;
        }
    }
    out << R"(,"slots":)" << stacks(c,town).size() << '}';
    return out.str();
}

void ClientWorld::saveShedVisits(sqlite3* db,Storage const& storage,Character const& c) const {
    // Stage only POIs from the validated world catalog. Keep the original
    // discoveries and their references intact. A visit awards no XP.
    auto visits=shedTransport_.visitPois(storage);
    if (visits.empty()) return;
    std::string ids="[";
    for (auto poi:visits) {
        if (ids.size()>1) ids+=',';
        ids+=std::to_string(poi);
    }
    ids+=']';
    LoreRow write(db,R"sql(
        INSERT INTO character_state(character_id,system,data,updated_at)
        SELECT id,'territories',json_object('version',1,'discovered',json_array(),
                                           'nativeShedVisits',json(?4)),CURRENT_TIMESTAMP
        FROM characters WHERE id=?1 AND uuid=?2 AND owner=?3 AND deleted_at IS NULL AND source IS NULL
        ON CONFLICT(character_id,system) DO UPDATE SET
            data=json_set(character_state.data,'$.nativeShedVisits',json(?4)),updated_at=CURRENT_TIMESTAMP
        WHERE json_type(character_state.data)='object'
    )sql");
    write.bind(1,c.id); write.bind(2,c.uuid); write.bind(3,c.owner); write.bind(4,ids);
    check(!write.next() && sqlite3_changes(db)==1);
}

void ClientWorld::saveShrines(sqlite3* db,Character const& c) const {
    if (shrines_.empty()) return;
    std::string ids;
    for (auto id:shrines_) ids+=(ids.empty() ? "[" : ",")+std::to_string(id);
    ids+=']';
    LoreRow write(db,R"sql(
        INSERT INTO character_state(character_id,system,data,updated_at)
        SELECT id,'territories',json_object('version',1,'discovered',json_array(),
                                           'nativeShrines',json(?4)),CURRENT_TIMESTAMP
        FROM characters WHERE id=?1 AND uuid=?2 AND owner=?3 AND deleted_at IS NULL AND source IS NULL
        ON CONFLICT(character_id,system) DO UPDATE SET
            data=json_set(character_state.data,'$.nativeShrines',json(?4)),updated_at=CURRENT_TIMESTAMP
        WHERE json_type(character_state.data)='object'
    )sql");
    write.bind(1,c.id); write.bind(2,c.uuid); write.bind(3,c.owner); write.bind(4,ids);
    check(!write.next() && sqlite3_changes(db)==1);
}

void ClientWorld::validateShed(World const& world,Trades const& trades,Checkpoint const& state,Id id) {
    auto const& physical=shedTransport_.physical();
    if (!physical.empty() && (state.battle.players.at(id).health<=0 ||
            !reachable(trades,world.body(id).feet,physical))) shedTransport_.reset();
}

void ClientWorld::storage(std::ostream& out,World const& world,Trades const& trades,Checkpoint const& state,Id id) {
    validateShed(world,trades,state,id);
    auto const& c=state.profiles.at(id);
    auto const& physical=shedTransport_.physical();
    out << R"(,"storage":{"limit":)" << Storage::limit;
    ShedTransport::appendSummary(out,trades.storage(),c,stockRules_,storageBonus_,nativeStorage_,selectorEnabled_);
    out << R"(,"open":)";
    if (physical.empty()) {
        out << "null";
        if (nativeStorage_) out << R"(,"shown":null,"can_transfer":false,"items":[])";
    } else {
        out << '"' << physical << R"(","shown":")" << shedTransport_.shown() << '"';
        shedTransport_.appendSelection(out,trades.storage());
        rows(out,stacks(c,shedTransport_.shown()),trades.storage().equipment(),!shedTransport_.canTransfer());
    }
    out << '}';
}

void ClientWorld::gathering(std::ostream& out, World const& world, Trades const& trades,
                            Checkpoint const& state, Id id) {
    out << R"(,"gathering":)";
    if (!job_) {
        out << "null";
        return;
    }
    auto const& work=state.battle.work;
    if (work.jobs.contains(id) && work.jobs.at(id).node==job_) {
        out << start_ << R"(,"state":"gathering"})";
        return;
    }
    // Keep the terminal state stable until the next job. The host can miss
    // the exact tick of a one-tick harvest or cancellation.
    if (result_.empty()) {
        std::ostringstream end;
        end << start_ << R"(,"tick":)" << world.tick();
        if (auto result=trades.lastGather(id)) {
            end << R"(,"state":"completed","regrow_tick":)" << result->regrowTick
                << R"(,"xp":)" << result->xp << R"(,"items":[)";
            char const* sep="";
            for (auto [definition,n] : result->items) {
                end << sep << R"({"index":)" << definition << R"(,"count":)" << n
                    << R"(,"item":)" << itemName(definition) << '}';
                sep=",";
            }
            end << ']';
            auto const& skills=state.profiles.at(id).trades;
            if (trades.skills().known(result->skill) && skills.contains(result->skill)) {
                auto& progress=skills.at(result->skill);
                end << R"(,"skill":)" << std::quoted(trades.skills().name(result->skill))
                    << R"(,"rank":)" << progress.rank << R"(,"points":)" << progress.xp;
            }
        } else end << R"(,"state":"cancelled")";
        result_=end.str()+"}";
    }
    out << result_;
}

void ClientWorld::resources(std::ostream& out,Vec3 point,Trades const& trades,WorkState const& work) {
    // A cell cache avoids querying the spatial index on every queue poll.
    // The actor's exact position and depletion are evaluated on every view.
    if (!center_ || distance(*center_,point)>12 || std::abs(center_->z-point.z)>1) {
        nodes_=trades.gathering().nearby(point,192);
        center_=point;
    }
    using Candidate=std::pair<double,Resource const*>;
    std::vector<Candidate> solid;
    out << R"(,"gather_places":{)";
    char const* sep="";
    auto cell=[](double p) { return std::floor(p/16); };
    for (auto& node : nodes_) {
        auto q=node.position;
        if (node.id<wild) {
            solid.emplace_back(std::hypot(point.x-q.x,point.y-q.y),&node);
        } else if (node.id>=placed && node.id<carcass && places_.contains(node.id) &&
                   std::abs(cell(q.x)-cell(point.x))<=1 && std::abs(cell(q.y)-cell(point.y))<=1) {
            out << sep << std::quoted(places_.at(node.id)) << ":[" << node.id << ',' << std::quoted(node.name) << ']';
            sep=",";
        }
    }
    std::ranges::sort(solid,{},[](auto& c){return std::pair{c.first,c.second->id};});
    out << R"(},"resources":[)";
    sep="";
    for (auto& [range,node] : solid | std::views::take(80)) {
        auto q=node->position;
        out << sep << R"({"instance":)" << node->id << R"(,"gatherable":)" << std::quoted(node->name)
            << R"(,"distance":)" << range << R"(,"x":)" << q.x << R"(,"y":)" << q.y << R"(,"z":)" << q.z
            << R"(,"regrow_tick":)";
        if (auto d=work.depleted.find(node->id); d!=work.depleted.end()) out << d->second;
        else out << "null";
        out << '}';
        sep=",";
    }
    out << R"(],"harvested":[)";
    sep="";
    // Static node positions never change. Bound the cache to pending regrowth
    // and always ask the encounter state about transient corpses.
    std::erase_if(depleted_,[&](auto& entry){ return !work.depleted.contains(entry.first); });
    for (auto& [node,tick] : work.depleted) {
        if (node<wild) continue;
        Vec3 q;
        try {
            if (auto it=depleted_.find(node);it!=depleted_.end()) q=it->second;
            else {
                q=trades.gathering().get(node).position;
                if (node<carcass) depleted_.emplace(node,q);
            }
        } catch (std::invalid_argument const&) {
            continue; // A retired carcass has no current placement.
        }
        if (std::hypot(point.x-q.x,point.y-q.y)>200) continue;
        out << sep << R"({"instance":)" << node << R"(,"regrow_tick":)" << tick
            << R"(,"x":)" << q.x << R"(,"y":)" << q.y;
        if (places_.contains(node)) out << R"(,"capital":)" << std::quoted(places_.at(node));
        out << '}';
        sep=",";
    }
    out << ']';
}

void ClientWorld::actors(std::ostream& out, World const& world, Combat& combat,Battle const& battle) {
    auto& encounters=combat.encounters();
    auto now=static_cast<Id>(world.tick());
    std::erase_if(tracks_,[&](auto& row){return !battle.population.active.contains(row.first);});
    out << R"(,"mobs":[)";
    char const* sep="";
    for (auto& [actor,brain] : battle.population.active) {
        auto& entity=world.entity(actor);
        Vec3 p{entity.x,entity.y,entity.z};
        auto& source=encounters.source(actor);
        auto& sample=tracks_[actor];
        auto mob=actor-spawnBase;
        auto foe=source.civilian ? nullptr : &battle.enemies.at(actor);
        auto ready=foe ? foe->attackReady : 0;
        if (sample.tick>=0 && ready>sample.cooldown && brain.mode==Intent::attack) ++sample.attacks;
        sample.cooldown=ready;
        // Navigation uses explicit placements. Physics velocity alone is
        // zero for these bodies. Measure motion only across distinct ticks.
        if (sample.tick!=now) {
            auto dt=static_cast<double>(now-sample.tick)/hz;
            auto prev=sample.position;
            auto limit=std::max({source.walk,source.run,3.5});
            if (sample.tick>=0 && distance(prev,p)<=limit*dt+.25)
                sample.velocity={(p.x-prev.x)/dt,(p.y-prev.y)/dt,(p.z-prev.z)/dt};
            else sample.velocity={};
            sample.position=p;
            sample.tick=now;
        }
        out << sep << R"({"id":)" << mob << ',';
        if (actors_.contains(mob)) out << actors_.at(mob);
        else out << R"("archetype":)" << std::quoted(entity.name) << R"(,"name":)" << std::quoted(entity.name)
                 << R"(,"type":"","damage":null)";
        out << R"(,"behavior":)" << std::quoted(source.behavior) << R"(,"hostile":)" << source.hostile;
        if (foe) {
            out << R"(,"kind":"creature","level":)" << foe->level << R"(,"health":)" << foe->health
                << R"(,"max_health":)" << combat.damage().enemyHealth(foe->base,foe->level);
        } else out << R"(,"kind":"npc","level":null,"health":null,"max_health":null)";
        out << R"(,"stunned":)" << encounters.stunned(actor)
            << R"(,"attacks":)" << sample.attacks << R"(,"index":)" << brain.waypoint
            << R"(,"mode":")" << Encounters::modeName(brain.mode) << R"(","yaw":)" << brain.yaw
            << R"(,"cooldown":)" << ready << R"(,"respawn":)" << (foe ? foe->respawn : 0) << R"(,"target":)";
        if (foe && foe->target) out << foe->target;
        else out << "null";
        out << R"(,"position":)";
        vector(out,p);
        out << R"(,"home":)";
        vector(out,brain.home);
        out << R"(,"velocity":)";
        vector(out,sample.velocity);
        out << R"(,"blocked":)" << (world.map() && world.body(actor).blocked ? 1 : 0) << R"(,"route":[)";
        char const* step="";
        if (auto path=encounters.path(actor)) for (auto q : *path) {
            out << step;
            vector(out,q);
            step=",";
        }
        out << "]}";
        sep=",";
    }
    out << ']';
}

void ClientWorld::append(std::ostream& out, World const& world, Combat& combat, Trades const& trades,
                         Checkpoint const& state, Id id) {
    auto point=world.body(id).feet;
    actors(out,world,combat,state.battle);
    resources(out,point,trades,state.battle.work);
    gathering(out,world,trades,state,id);
    storage(out,world,trades,state,id);
    out << R"(,"drops":[)";
    char const* sep="";
    for (auto& [key,bag] : state.battle.population.bags) {
        if (bag.owner!=id || bag.expires<=static_cast<Id>(world.tick())) continue;
        out << sep << R"({"id":)" << key << R"(,"position":)";
        vector(out,bag.position);
        out << R"(,"distance":)" << distance(point,bag.position) << R"(,"expires":)" << bag.expires
            << R"(,"born":)" << std::max<Id>(0,bag.expires-180*hz);
        drops(out,bag);
        out << '}';
        sep=",";
    }
    out << ']';
}

} // namespace everward
