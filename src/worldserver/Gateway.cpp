#include "worldserver/Gateway.hpp"
#include "worldserver/PreviewTravel.hpp"
#include "game/Trades.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace everward {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Id = CombatId;
using Connection = std::unique_ptr<sqlite3,decltype(&sqlite3_close)>;

double now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// The launcher's write end is the lifetime of the preview. An interrupted
// launcher cannot leave an orphan world servicing a stale queue.
bool closed() {
#ifdef _WIN32
    DWORD available{};
    return !PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,&available,nullptr) || available;
#else
    pollfd pipe{STDIN_FILENO,POLLIN,0};
    return poll(&pipe,1,0)!=0;
#endif
}

void check(bool ok) {
    if (!ok) throw std::runtime_error("Local world queue unavailable");
}
struct Denied {};
void accept(bool ok) {
    if (!ok) throw Denied{};
}

void execute(sqlite3* db, char const* text) {
    check(sqlite3_exec(db,text,nullptr,nullptr,nullptr)==SQLITE_OK);
}

struct Row {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt{nullptr,sqlite3_finalize};
    Row(sqlite3* db, char const* sql) {
        sqlite3_stmt* raw{};
        int result = sqlite3_prepare_v2(db,sql,-1,&raw,nullptr);
        stmt.reset(raw);
        check(result==SQLITE_OK);
    }
    void bind(int i, std::string_view value) {
        check(sqlite3_bind_text(stmt.get(),i,value.data(),static_cast<int>(value.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    }
    void integer(int i, Id value) { check(sqlite3_bind_int64(stmt.get(),i,value)==SQLITE_OK); }
    void timestamp(int i) { check(sqlite3_bind_double(stmt.get(),i,now())==SQLITE_OK); }
    bool next() {
        int rc = sqlite3_step(stmt.get());
        if (rc==SQLITE_CONSTRAINT) throw PreviewConstraint{};
        check(rc==SQLITE_ROW || rc==SQLITE_DONE);
        return rc==SQLITE_ROW;
    }
    int type(int i) const { return sqlite3_column_type(stmt.get(),i); }
    Id number(int i) const { return sqlite3_column_int64(stmt.get(),i); }
    double real(int i) const { return sqlite3_column_double(stmt.get(),i); }
    std::string text(int i) const {
        auto* str = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(),i));
        return str ? std::string(str,static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(),i))) : "";
    }
};

// Read the private display handles and loadout references once. They are
// presentation identifiers and are never accepted as native item ownership.
constexpr auto equipmentSql = R"sql(
WITH docs AS (
    SELECT i.data AS inv,l.data AS sets,s.data AS skills
    FROM character_state i, character_state l, character_state s
    WHERE i.character_id=?1 AND i.system='inventory'
      AND l.character_id=?1 AND l.system='loadouts'
      AND s.character_id=?1 AND s.system='tradeskill'
), raw AS (
    SELECT 0 AS worn,CAST(j.key AS INTEGER) AS handle,j.value AS it FROM docs,json_each(inv,'$.bag') j
    UNION ALL
    SELECT 1,CAST(j.key AS INTEGER),j.value FROM docs,json_each(inv,'$.owned') j
), items AS (
    SELECT worn,handle,json_object(
        CASE WHEN worn THEN 'handle' ELSE 'slot' END,handle,
        'item_index',json_extract(it,'$.f20'),'count',json_extract(it,'$.top'),
        'instance',json_extract(it,'$.instance'),'state',json((
            SELECT json_group_object(a.key,json(a.value)) FROM json_each(it) a
            WHERE a.key IN ('e8001','v','b','tail','x32','xb') AND
            CASE WHEN a.type='array' THEN EXISTS(SELECT 1 FROM json_each(a.value) WHERE value<>0)
            ELSE a.value<>0 END
        ))) AS summary
    FROM raw WHERE json_extract(it,'$.top')>0 AND trim(json_extract(it,'$.instance'),'0-')<>''
), sets AS (
    SELECT CAST(j.key AS INTEGER) AS idx,json_extract(j.value,'$[0]') AS name,
           json_extract(j.value,'$[1].a') AS refs FROM docs,json_each(docs.sets,'$.loadouts') j
), slots AS (
    SELECT s.idx,j.value AS ref,i.summary AS summary FROM sets s,json_each(s.refs) j
    JOIN items i ON i.worn=1 AND i.handle=json_extract(j.value,'$[1]')
)
SELECT json_object('currency',json_extract(inv,'$.currency'),
        'bag',json((SELECT json_group_array(json(summary)) FROM
                       (SELECT summary FROM items WHERE worn=0 ORDER BY handle))),
        'owned',json((SELECT json_group_array(json(summary)) FROM
                       (SELECT summary FROM items WHERE worn=1 ORDER BY handle)))),
    (SELECT json_group_array(json_object('index',idx,'name',name,'slots',json((
        SELECT json_group_array(json_set(summary,'$.slot',json_extract(ref,'$[0]'))) FROM
          (SELECT ref,summary FROM slots WHERE slots.idx=s.idx ORDER BY json_extract(ref,'$[0]'))
    )))) FROM (SELECT * FROM sets ORDER BY idx) s),
    (SELECT json_group_array(json_object('id',skill,'rank',json_extract(points,'$[0]'),
          'points',json_extract(points,'$[1]'))) FROM
          (SELECT CAST(j.key AS INTEGER) skill,j.value points FROM json_each(skills,'$.progress') j ORDER BY skill)),
    (SELECT min(json_extract(ref,'$[0]')) FROM slots WHERE idx=0 AND json_extract(ref,'$[0]') IN (24,25)),
    json_extract(inv,'$.currency'),coalesce(json_extract(skills,'$.xp.experiencePoints'),0)
FROM docs
)sql";

Presentation presentation(sqlite3* db, Gateway& engine) {
    Row row(db,R"sql(
        SELECT w.id,c.name,c.uuid,c.owner,p.version,json(p.company),(SELECT count(*) FROM everward_preview)
        FROM everward_preview p JOIN characters c ON p.cid=c.id JOIN local_world w ON p.world_id=w.id
        WHERE c.id=?1 AND c.source IS NULL AND c.deleted_at IS NULL AND w.format=1
    )sql");
    row.integer(1,engine.id);
    auto const& c = engine.state.profiles.at(engine.id);
    check(row.next() && validUuid(row.text(0)) && row.text(1)==engine.world.entity(engine.id).name &&
          row.text(2)==c.uuid && row.text(3)==c.owner && row.number(4)==6 && row.number(6)==1);
    Presentation result{row.text(0),{},row.text(5),"null",engine.combat.damage().reach()};
    check(!result.company.empty() && !row.next());

    Row gear(db,equipmentSql);
    gear.integer(1,engine.id);
    check(gear.next() && gear.number(5)==c.xp && gear.number(4)==c.currency);
    if (gear.type(3)!=SQLITE_NULL) result.hand=gear.text(3);
    check(result.hand=="null" || result.hand=="24" || result.hand=="25");
    auto& levels = engine.combat.levels();
    auto next = levels.nextExperience(c);
    auto rank = levels.level(c);
    auto points = levels.effective(c);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << std::boolalpha << R"("inventory":)" << gear.text(0)
        << R"(,"loadouts":)" << gear.text(1) << R"(,"tradeskills":)" << gear.text(2)
        << R"(,"coins":)" << (gear.type(4)==SQLITE_NULL ? "null" : std::to_string(c.currency))
        << R"(,"progress":{"level":)" << rank-1 << R"(,"xp":)" << c.xp << R"(,"rested":)" << c.rested
        << R"(,"next":)" << (next ? std::to_string(*next) : "null") << R"(,"house_milestones":)"
        << ((rank>=15)+(rank>=35)+(rank>=55)) << R"(,"unspent":)" << levels.unspent(c)
        << R"(,"reset":)" << c.reset << R"(,"reset_cost":)" << (gear.type(4)==SQLITE_NULL?0:levels.respecCost(c))
        << R"(,"base_health":)" << engine.combat.damage().baseHealth(rank,points[0]) << R"(,"attributes":[)";
    for (std::size_t i=0; i<points.size(); ++i) out << (i?",":"") << c.spent[i]+5;
    out << R"(],"attribute_bonuses":[)";
    bool first = true;
    for (std::size_t i=0; i<points.size(); ++i) {
        auto bonus = points[i]-c.spent[i]-5;
        if (!bonus) continue;
        out << (first?"":",") << '[' << i << ',' << bonus << ']';
        first = false;
    }
    out << "]}";
    result.fields = out.str();
    check(!gear.next());
    return result;
}

struct Field {
    std::string type, text;
    Id number{};
    bool integer() const { return type=="integer"; }
};
using Fields = std::map<std::string,Field>;
Fields decode(sqlite3* db, std::string const& payload) {
    accept(payload.size()<=8192 && payload.find('\0')==std::string::npos &&
           payload.find("\\u0000")==std::string::npos);
    Row valid(db,"SELECT json_valid(?1)");
    valid.bind(1,payload);
    accept(valid.next() && valid.number(0)==1);
    Row data(db,"SELECT key,type,value FROM json_each(?1)");
    data.bind(1,payload);
    Fields fields;
    while (data.next()) {
        accept(data.type(0)==SQLITE_TEXT && fields.size()<7);
        Field field{data.text(1),{},0};
        if (field.integer()) {
            accept(data.type(2)==SQLITE_INTEGER);
            field.number = data.number(2);
        }
        field.text = data.text(2);
        accept(fields.emplace(data.text(0),std::move(field)).second);
    }
    return fields;
}

std::string coordinates(sqlite3* db, Field const& field) {
    accept(field.type=="array");
    Row parts(db,"SELECT type,value FROM json_each(?1)");
    parts.bind(1,field.text);
    std::ostringstream cmd;
    cmd.imbue(std::locale::classic());
    cmd << "track" << std::setprecision(std::numeric_limits<double>::max_digits10);
    for (int i=0; i<3; ++i) {
        accept(parts.next() && (parts.text(0)=="real" || parts.text(0)=="integer") && std::isfinite(parts.real(1)));
        cmd << ' ' << parts.real(1);
    }
    accept(!parts.next());
    return cmd.str();
}

std::string preference(sqlite3* db, Id id, Fields const& fields) {
    auto& key = fields.at("name");
    auto& value = fields.at("value");
    auto& character = fields.at("character");
    accept(fields.size()==4 && key.type=="text" && character.integer() && character.number==id);
    auto& name = key.text;
    Id limit = name=="settings" ? 4294967295LL : name=="chatLanguage" ? 22 : name=="cullLimitPct" ? 100 : -1;
    if (limit>=0) accept(value.integer() && value.number>=0 && value.number<=limit);
    else {
        accept(name=="isPublic" || name=="autoTraversal" || name=="mountDash" || name=="mountSlowWalk" ||
               name=="profanityFilter" || name=="telemetryEnabled");
        accept(value.type=="true" || value.type=="false");
    }
    Row update(db,R"sql(
        UPDATE character_state SET data=json_set(data,?1,json(?2),'$.updated_at',CURRENT_TIMESTAMP),
          updated_at=CURRENT_TIMESTAMP WHERE system='preferences' AND character_id=?3 AND
          (json_type(data,?1) IS NOT json_type(?2) OR json_extract(data,?1) IS NOT json_extract(?2,'$'))
    )sql");
    update.bind(1,"$."+name);
    update.bind(2,value.integer()?value.text:value.type);
    update.integer(3,id);
    check(!update.next());
    if (!sqlite3_changes(db)) return R"({"changed":false})";
    Row touch(db,"UPDATE characters SET updated_at=CURRENT_TIMESTAMP WHERE id=?1");
    touch.integer(1,id);
    check(!touch.next() && sqlite3_changes(db)==1);
    return R"({"changed":true})";
}

std::string normalized(std::string name) {
    for (char& ch : name) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
    if (name.starts_with('@')) name.erase(0,1);
    constexpr std::string_view suffix="_settlement_01";
    if (name.ends_with(suffix)) name.resize(name.size()-suffix.size());
    std::erase_if(name,[](char c){return c==' ' || c=='_' || c=='-' || c=='\'';});
    return name;
}

// Optional profile changes never mutate the in-memory simulation. Roll back
// both writes on a constraint violation. Lease and I/O failures remain fatal.
auto profileChange(sqlite3* db, auto write) {
    execute(db,"SAVEPOINT profile_change");
    try {
        auto reply=write();
        execute(db,"RELEASE profile_change");
        return reply;
    } catch (PreviewConstraint const&) {
        execute(db,"ROLLBACK TO profile_change; RELEASE profile_change");
        std::cerr << "Profile update refused by database constraint\n";
        throw Denied{};
    }
}

struct Link {
    Gateway& engine;
    sqlite3* db;
    Presentation display;
    std::string activation{}, lease{};
    Id moves{}, views{};
    bool saved{};
    Vec3 login{};

    std::string gm(Field const& input) {
        accept(input.type=="text" && input.text.size()>=2 && input.text.size()<=256 &&
               (input.text.front()=='.' || input.text.front()=='/'));
        auto command = input.text.substr(1);
        for (char& ch : command) if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
        auto const& body = engine.world.body(engine.id);
        auto p = body.feet;
        std::ostringstream reply;
        reply.imbue(std::locale::classic());
        reply << std::fixed << std::setprecision(2) << std::boolalpha;
        if (command=="help" || command=="commands") {
            reply << ".gps, .server info";
            if (engine.auth.leased(lease,1)) reply << ", .debug position, .debug collision, .debug combat";
            if (engine.auth.leased(lease,2)) reply << ", .teleport login, .teleport <settlement>";
        } else if (command=="gps") reply << "XYZ " << p.x << ' ' << p.y << ' ' << p.z;
        else if (command=="server info") {
            reply << "EverwardCore tick " << engine.world.tick() << " target " << World::ticksPerSecond
                  << " Hz active NPCs " << engine.state.battle.population.active.size();
        } else if (command.starts_with("teleport ")) return teleport(command.substr(9));
        else {
            accept(engine.auth.leased(lease,1));
            if (command=="debug position") {
                reply << "Tick " << engine.world.tick() << " XYZ " << p.x << ' ' << p.y << ' ' << p.z
                      << " velocity " << body.velocity.x << ' ' << body.velocity.y << ' ' << body.velocity.z
                      << " grounded " << body.grounded;
            } else if (command=="debug collision") {
                reply << "XYZ " << p.x << ' ' << p.y << ' ' << p.z << " floor "
                      << engine.world.map()->terrain().height(p.x,p.y) << " grounded " << body.grounded
                      << " blocked " << body.blocked;
            } else if (command=="debug combat") {
                auto& player = engine.state.battle.players.at(engine.id);
                reply << "HP " << player.health << '/' << engine.combat.maximum(engine.id)
                      << " reach " << display.reach << " m";
            } else throw Denied{};
        }
        return R"({"message":")"+reply.str()+R"("})";
    }

    std::string teleport(std::string const& place) {
        // The host's GM rank is 2. Never take a rank, player or coordinates
        // from the command. Resolve the current account again on every use.
        accept(engine.auth.leased(lease,2));
        auto destination = normalized(place);
        accept(!destination.empty() && engine.state.battle.players.at(engine.id).health>0);
        auto map = engine.world.map();
        Navigation nav(map);
        std::optional<Vec3> point;
        if (destination=="login") {
            point=nav.stand(login);
        } else {
            auto& storage = engine.trades.storage();
            std::optional<Vec3> marker;
            for (auto const& [key,site] : storage.markers()) {
                if (normalized(storage.name(key))!=destination) continue;
                accept(!marker);
                marker=site;
            }
            accept(marker.has_value());
            for (double d : {0.,2.,4.,8.}) {
                for (auto offset : {Vec3{d,0,0},Vec3{-d,0,0},Vec3{0,d,0},Vec3{0,-d,0}}) {
                    double x=marker->x+offset.x,y=marker->y+offset.y;
                    if (!map->terrain().contains(x,y)) continue;
                    point=nav.stand({x,y,map->terrain().height(x,y)});
                    if (point) break;
                }
                if (point) break;
            }
        }
        accept(point.has_value() && engine.apply("stop"));
        engine.world.move(engine.id,point->x,point->y,point->z);
        engine.trades.cancel(engine.id);
        engine.combat.encounters().clearTarget(engine.id);
        engine.combat.encounters().refresh();
        ++display.warps;
        std::cerr << "GM teleport character " << engine.id << " at tick " << engine.world.tick() << '\n';
        return R"({"message":"Teleported to supported ground."})";
    }

    void validateLease(std::string const& token) const {
        engine.auth.recheck();
        check(engine.auth.leased(token));
    }

    std::string answer(std::string const& kind, Fields const& data, bool profile) {
        auto id = engine.id;
        auto const& player = engine.world.entity(id);
        auto const& owner = engine.state.profiles.at(id).owner;
        auto const& key = data.at("lease");
        accept(key.type=="text" && (lease.empty() || lease==key.text) && engine.auth.leased(key.text));
        if (profile) {
            accept(kind=="preference");
            std::string reply = profileChange(db,[&]{ return preference(db,id,data); });
            validateLease(key.text);
            return reply;
        }
        auto const& version = data.at("version");
        accept(data.at("owner").type=="text" && data.at("owner").text==owner &&
               data.at("world_id").type=="text" && data.at("world_id").text==display.worldId &&
               version.integer() && version.number==6);
        bool enter = kind=="link-enter";
        if (!enter) accept(!activation.empty() && data.at("activation_id").type=="text" &&
                           data.at("activation_id").text==activation);
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result << std::setprecision(std::numeric_limits<double>::max_digits10);
        auto position = [&] { result << '[' << player.x << ',' << player.y << ',' << player.z << ']'; };
        if (enter || kind=="link-leave") {
            accept(data.size()==(enter ? 4u : 5u));
            accept(engine.apply(enter ? "enter" : "leave"));
            saved = false;
            std::string status = enter ? (activation.empty()?"entered":"active") : "left";
            if (activation.empty()) {
                activation = newUuid();
                lease = key.text;
            }
            auto& vitals = engine.state.battle.players.at(id);
            result << R"({"id":)" << id << R"(,"name":)" << std::quoted(player.name)
                   << R"(,"world_id":)" << std::quoted(display.worldId)
                   << R"(,"activation_id":)" << std::quoted(activation)
                   << R"(,"state":)" << std::quoted(status)
                   << R"(,"health":)" << vitals.health << R"(,"respawn_tick":)" << vitals.respawn
                   << R"(,"company":)" << (enter ? display.company : "null") << R"(,"position":)";
            position();
            result << '}';
            if (!enter) {
                validateLease(key.text);
                saved = engine.checkpoint();
                activation.clear();
                lease.clear();
            }
            std::cerr << "EverwardCore " << status << " at tick " << engine.world.tick()
                      << " with " << engine.state.battle.population.active.size() << " nearby actors.\n";
        } else if (kind=="view") {
            auto& tick = data.at("from_tick");
            accept(data.size()==6 && (tick.type=="null" || (tick.integer() && tick.number>=0)));
            accept(engine.apply("view"));
            auto view = engine.view(display);
            result << R"({"kind":"snapshot","data":)" << view << '}';
            ++views;
        } else {
            accept(kind=="exchange" && data.size()==7 && data.at("action").type=="text");
            auto& action = data.at("action").text;
            auto& value = data.at("value");
            if (action=="gm") {
                result << gm(value);
            } else if (action=="home" || action=="discover") {
                auto readOrWrite = [&]{ return previewTravel(db,id,engine.world.tick(),action,value.type,value.text); };
                auto reply = action=="home" ? readOrWrite() : profileChange(db,readOrWrite);
                accept(reply.has_value());
                result << *reply;
            } else if (action=="track" || action=="walk") {
                accept(engine.apply(coordinates(db,value)));
                ++moves;
                result << R"({"position":)";
                position();
                result << '}';
            } else {
                accept(value.type=="null" && (action=="stop" || action=="jump"));
                accept(engine.apply(action));
                result << (action=="jump" ? R"({"jumped":true})" : R"({"stopped":true})");
            }
        }
        validateLease(key.text);
        return R"({"action":")"+kind+R"(","instance":)"+std::to_string(id)+
               R"(,"tick":)"+std::to_string(engine.world.tick())+R"(,"result":)"+result.str()+"}";
    }

    // Under a single writer lock, take a bounded batch, recheck expiry and
    // publish in submission order. A failed commit ends this private world.
    void batch() {
        execute(db,"BEGIN IMMEDIATE");
        struct Request { Id row; std::string kind, payload; bool profile, matches; };
        std::vector<Request> jobs;
        {
            Row rows(db,R"sql(
              SELECT q.rowid,q.action,a.payload,0,q.instance=?2
              FROM local_collision_requests q LEFT JOIN local_actor_requests a ON a.id=q.id
              WHERE q.result IS NULL AND q.expires>=?1
              UNION ALL
              SELECT rowid,action,payload,1,owner=?3 FROM local_profile_requests
              WHERE result IS NULL AND expires>=?1 ORDER BY 4,1 LIMIT 12
            )sql");
            rows.timestamp(1);
            rows.integer(2,engine.id);
            rows.bind(3,engine.state.profiles.at(engine.id).owner);
            while (rows.next()) jobs.push_back({rows.number(0),rows.text(1),rows.text(2),
                                                 rows.number(3)==1,rows.number(4)==1});
        }
        for (auto& job : jobs) {
            std::string reply = R"({"error":"Invalid or unavailable native preview request"})";
            try {
                accept(job.matches);
                auto fields = decode(db,job.payload);
                reply = answer(job.kind,fields,job.profile);
            } catch (Denied const&) {
                // Refuse one request without reflecting any untrusted payload.
            } catch (std::out_of_range const&) {
                // Missing required payload field.
            }
            Row update(db,job.profile ?
                "UPDATE local_profile_requests SET result=?1 WHERE rowid=?2 AND result IS NULL AND expires>=?3" :
                "UPDATE local_collision_requests SET result=?1 WHERE rowid=?2 AND result IS NULL AND expires>=?3");
            update.bind(1,reply);
            update.integer(2,job.row);
            update.timestamp(3);
            check(!update.next() && sqlite3_changes(db)==1);
        }
        execute(db,"COMMIT");
    }
};
} // namespace

int Gateway::run(std::filesystem::path const& queue, std::string const& ready) {
    auto path = queue.u8string();
    sqlite3* raw{};
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READWRITE,nullptr);
    Connection db(raw,sqlite3_close);
    check(rc==SQLITE_OK && sqlite3_busy_timeout(raw,1500)==SQLITE_OK);
    execute(raw,"PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON");
    Link link{*this,raw,presentation(raw,*this)};
    link.login=world.body(id).feet;
    Row pending(raw,R"sql(
        SELECT EXISTS(SELECT 1 FROM local_collision_requests WHERE result IS NULL AND expires>=?1)
            OR EXISTS(SELECT 1 FROM local_profile_requests WHERE result IS NULL AND expires>=?1)
    )sql");
    auth.recheck();
    std::cout << ready << std::endl;
    auto nextAuth = Clock::now(), nextFrame = nextAuth;
    while (!closed()) {
        auto at = Clock::now();
        if (at>=nextAuth) {
            auth.recheck();
            if (!link.lease.empty()) check(auth.leased(link.lease));
            nextAuth = at+250ms;
        }
        if (!link.activation.empty() && at>=nextFrame) {
            check(apply("view"));
            nextFrame=at+std::chrono::nanoseconds(1'000'000'000/World::ticksPerSecond);
        }
        pending.timestamp(1);
        check(pending.next());
        bool work = pending.number(0)!=0;
        check(sqlite3_reset(pending.stmt.get())==SQLITE_OK);
        if (work) link.batch();
        std::this_thread::sleep_for(3ms);
    }
    std::cout << R"({"event":"closed","moves":)" << link.moves << R"(,"views":)" << link.views
              << R"(,"saved":)" << std::boolalpha << (link.saved && link.activation.empty()) << '}' << std::endl;
    return 0;
}

} // namespace everward
