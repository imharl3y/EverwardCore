#include "worldserver/Gateway.hpp"
#include "worldserver/PreviewTravel.hpp"
#include "worldserver/ClientInventory.hpp"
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
#include <charconv>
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
    ClientInventory inventory{};

    static int quantity(std::string_view s) {
        int n{};
        auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),n);
        accept(error==std::errc{} && end==s.data()+s.size() && n>0);
        return n;
    }

    std::string items(std::string const& command) {
        bool lookup=command.starts_with("lookup item ");
        auto arg=command.substr(lookup?12:command.find(' ')+1);
        accept(!arg.empty() && arg.size()<=128 && engine.auth.leased(lease,lookup?1:2));
        Row catalog(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_catalog'");
        if (!catalog.next()) return "Item catalog unavailable";
        if (lookup) {
            std::string key=arg;
            std::erase_if(key,[](char c){return c=='_' || c=='-' || c==' ';});
            accept(!key.empty());
            Row search(db,"SELECT definition,name FROM client_catalog WHERE definition=?1 OR name=?1 OR "
                          "instr(normalized,?2)>0 ORDER BY (definition=?1 OR name=?1) DESC,priority LIMIT 6");
            search.bind(1,arg);
            search.bind(2,key);
            std::string result;
            while (search.next()) {
                if (!result.empty()) result+=" | ";
                result+=std::to_string(search.number(0))+" "+search.text(1);
            }
            return result.empty()?"No matching items":result;
        }
        auto match=[&](std::string const& name) {
            Row row(db,"SELECT definition FROM client_catalog WHERE definition=?1 OR name=?1 ORDER BY definition=?1 DESC LIMIT 1");
            row.bind(1,name);
            return row.next()?static_cast<int>(row.number(0)):0;
        };
        int count=1,definition=match(arg);
        if (!definition && arg.contains(' ')) {
            auto space=arg.rfind(' ');
            count=quantity(arg.substr(space+1));
            definition=match(arg.substr(0,space));
        }
        if (!definition) return "Unknown item. Use .lookup item <name>";
        accept(count<=10000 && engine.state.battle.players.at(engine.id).health>0);
        auto& c=engine.state.profiles.at(engine.id);
        auto inv=c.inventory;
        auto const& equipment=engine.trades.storage().equipment();
        auto add=command.starts_with("additem ");
        if (add) equipment.grant(inv,definition,count);
        else {
            int left=count;
            for (auto it=inv.bag.begin(); it!=inv.bag.end() && left;) {
                auto& item=it->second;
                if (item.definition==definition && !(item.flags&2)) {
                    auto amount=std::min(left,item.count);
                    left-=amount;
                    item.count-=amount;
                }
                if (!item.count) it=inv.bag.erase(it);
                else ++it;
            }
            accept(!left);
        }
        equipment.validate(inv);
        c.inventory=std::move(inv);
        return std::string(add?"Added ":"Removed ")+std::to_string(count)+" x "+std::to_string(definition);
    }

    std::string edit(std::string const& command) {
        accept(engine.auth.leased(lease,2));
        auto& vitals=engine.state.battle.players.at(engine.id);
        auto old=engine.combat.maximum(engine.id);
        if (command=="heal") {
            accept(vitals.health>0);
            vitals.health=old;
            return "Health restored.";
        }
        if (command=="cooldowns reset") {
            vitals.cooldowns.clear();
            vitals.attackReady=0;
            return "Attack and ability cooldowns reset.";
        }
        auto& c=engine.state.profiles.at(engine.id);
        auto next=c;
        auto const& levels=engine.combat.levels();
        std::string message;
        if (command=="reset attributes") {
            next.spent={};
            next.reset=true;
        } else if (command.starts_with("level ")) levels.setLevel(next,quantity(command.substr(6)));
        else if (command.starts_with("xp ")) levels.award(next,quantity(command.substr(3)),false);
        else if (command.starts_with("gold ")) {
            auto amount=quantity(command.substr(5))*100LL;
            accept(next.currency<=2147483647-amount);
            next.currency+=amount;
            message="Balance in copper "+std::to_string(next.currency);
        } else throw Denied{};
        levels.validate(next);
        validateCharacter(next);
        c=std::move(next);
        engine.combat.resize(engine.id,old);
        return message.empty()?"Level "+std::to_string(levels.level(c))+", unspent points "+
            std::to_string(levels.unspent(c)):message;
    }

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
            if (engine.auth.leased(lease,1)) reply << ", .debug position, .debug collision, .debug combat, .lookup item";
            if (engine.auth.leased(lease,2)) reply << ", .teleport login, .teleport <settlement>, .additem, .removeitem, .level, .xp, .gold, .heal, .reset attributes, .cooldowns reset";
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
            } else if (command.starts_with("lookup item ") || command.starts_with("additem ") ||
                       command.starts_with("removeitem ")) reply << items(command);
            else reply << edit(command);
        }
        Row encoded(db,"SELECT json_object('message',?1)");
        encoded.bind(1,reply.str());
        check(encoded.next());
        return encoded.text(0);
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
        display.craft.cancel();
        display.live.stop();
        ++display.warps;
        std::cerr << "GM teleport character " << engine.id << " at tick " << engine.world.tick() << '\n';
        return R"({"message":"Teleported to supported ground."})";
    }

    std::string placeHome(bool camp, Field const& request) {
        auto id=engine.id;
        auto tick=engine.world.tick();
        auto prior=previewTravel(db,id,tick,"home","null","");
        accept(prior && request.type=="object" && engine.state.battle.players.at(id).health>0);
        auto data=decode(db,request.text);
        accept(data.size()==2 && data.at("ref").type=="text");
        auto const& ref=data.at("ref").text;
        accept(ref.size()==32 && ref.find_first_not_of("0123456789abcdefABCDEF")==ref.npos);
        auto here=engine.world.body(id).feet;
        // The return point always comes from simulation. A client's camp
        // marker is used only to place the structure beside the character.
        if (camp) {
            auto const& point=data.at("position");
            auto cmd=coordinates(db,point);
            std::istringstream numbers(cmd.substr(6));
            numbers.imbue(std::locale::classic());
            Vec3 at;
            accept((numbers>>at.x>>at.y>>at.z) && std::hypot(at.x-here.x,at.y-here.y)<=12 &&
                   std::abs(at.z-here.z)<=12);
        } else {
            accept(data.at("name").type=="text");
        }
        std::ostringstream coords;
        coords.imbue(std::locale::classic());
        coords<<std::setprecision(17)<<'['<<here.x<<','<<here.y<<','<<here.z<<']';
        Row build(db,R"sql(
            SELECT json_set(json_remove(?1,'$.now','$.recall_every'),?2,
                json_set(json_remove(?3,'$.position'),'$.ref',lower(json_extract(?3,'$.ref')),
                    '$.position',json(?4),'$.tick',?5))
            WHERE ?2='$.camp' OR length(json_extract(?3,'$.name'))<=64
        )sql");
        build.bind(1,*prior);
        build.bind(2,camp ? "$.camp" : "$.inn");
        build.bind(3,request.text);
        build.bind(4,coords.str());
        build.integer(5,tick);
        accept(build.next());
        std::string doc=build.text(0);
        if (camp) {
            Row marker(db,"SELECT json_set(?1,'$.camp.at',json(?2))");
            marker.bind(1,doc);
            marker.bind(2,data.at("position").text);
            check(marker.next());
            doc=marker.text(0);
        }
        Row save(db,R"sql(
            INSERT INTO character_state(character_id,system,data,updated_at) VALUES(?1,'home',?2,CURRENT_TIMESTAMP)
            ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at
        )sql");
        save.integer(1,id);
        save.bind(2,doc);
        check(!save.next());
        auto answer=previewTravel(db,id,tick,"home","null","");
        if (!answer) throw PreviewConstraint{};
        return *answer;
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
        if (!enter && kind!="link-leave") display.craft.refresh(engine);
        if (enter || kind=="link-leave") {
            accept(data.size()==(enter ? 4u : 5u));
            accept(engine.apply(enter ? "enter" : "leave"));
            saved = false;
            std::string status = enter ? (activation.empty()?"entered":"active") : "left";
            if (activation.empty()) {
                display.live=ClientCombat{};
                display.live.bind(db,engine,display);
                display.clientWorld.reset();
                display.craft=ClientCraft{};
                display.journal=ClientQuests{};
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
            inventory.refresh(db,engine,display);
            display.journal.refresh(engine);
            display.live.refresh(engine,display);
            auto view = engine.view(display);
            result << R"({"kind":"snapshot","data":)" << view << '}';
            ++views;
        } else {
            accept(kind=="exchange" && data.size()==7 && data.at("action").type=="text");
            auto& action = data.at("action").text;
            auto& value = data.at("value");
            if (action=="gm") {
                try { result << gm(value); }
                catch (std::invalid_argument const&) { throw Denied{}; }
            } else if (action=="home" || action=="discover") {
                auto readOrWrite = [&]{ return previewTravel(db,id,engine.world.tick(),action,value.type,value.text); };
                auto reply = action=="home" ? readOrWrite() : profileChange(db,readOrWrite);
                accept(reply.has_value());
                result << *reply;
            } else if (action=="camp" || action=="check-in") {
                result<<profileChange(db,[&]{return placeHome(action=="camp",value);});
            } else if (action=="mount") {
                accept(engine.riding && engine.apply("view"));
                if (value.type=="null") {
                    result<<R"({"mounted":false,"was":)"<<(*engine.riding>0 ? "true" : "false")<<'}';
                    *engine.riding=0;
                } else {
                    accept((value.integer() || value.type=="real") && engine.state.battle.players.at(id).health>0);
                    double speed{};
                    auto end=value.text.data()+value.text.size();
                    auto [last,err]=std::from_chars(value.text.data(),end,speed);
                    accept(err==std::errc{} && last==end && speed>0 && speed<=17);
                    *engine.riding=speed;
                    result<<R"({"mounted":true,"speed":)"<<speed<<'}';
                }
            } else if (action=="objective") {
                auto reply=display.journal.order(db,engine,value.type,value.text);
                accept(reply.has_value());
                result<<*reply;
            } else if (action=="craft" || action=="cancel-craft") {
                auto reply=display.craft.order(db,engine,display,action,value.type,value.text);
                accept(reply.has_value());
                result << *reply;
            } else if (ClientCombat::handles(action)) {
                accept(engine.apply("view"));
                auto reply=display.live.order(db,engine,display,action,value.type,value.text);
                if (!reply && !display.live.retry().empty()) {
                    validateLease(key.text);
                    return R"({"error":")"+display.live.retry()+R"("})";
                }
                accept(reply.has_value());
                if (action=="attack" || action=="engage" || action=="strike" || action=="swing" || action=="ability")
                    display.craft.cancel();
                result << *reply;
            } else if (inventory.supports(action)) {
                auto reply=inventory.order(db,engine,display,action,value.type,value.text);
                accept(reply.has_value());
                result << *reply;
            } else if (ClientWorld::handles(action)) {
                if (action=="gather") accept(!display.craft.busy());
                auto reply=display.clientWorld.act(engine,action,value.type,value.number,db,value.text);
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
    combat.observe([&](CombatNotice const& notice){ link.display.live.event(notice,world.tick(),id); });
    link.display.clientWorld.init(*this,raw);
    link.login=world.body(id).feet;
    Row pending(raw,R"sql(
        SELECT EXISTS(SELECT 1 FROM local_collision_requests WHERE result IS NULL AND expires>=?1)
            OR EXISTS(SELECT 1 FROM local_profile_requests WHERE result IS NULL AND expires>=?1)
    )sql");
    auth.recheck();
    link.inventory.refresh(raw,*this,link.display);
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
            link.display.craft.refresh(*this);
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
