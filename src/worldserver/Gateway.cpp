#include "worldserver/Gateway.hpp"
#include "worldserver/WorldHost.hpp"
#include "worldserver/WorldSaveSchedule.hpp"
#include "database/Driver.hpp"
#include "worldserver/GmTools.hpp"
#include "worldserver/PreviewTravel.hpp"
#include "worldserver/ClientInventory.hpp"
#include "game/Trades.hpp"
#include "game/NativeTransport.hpp"
#include "game/Navigation.hpp"
#include "game/StorageMessage.hpp"
#include "game/StateWriter.hpp"
#include "game/Homes.hpp"
#include "game/ShedStream.hpp"
#include "game/NativeProfile.hpp"
#include "game/ShedTransport.hpp"
#include "game/GameplaySettings.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include "common/PasswordLogin.hpp"
#include "common/AccountWriter.hpp"
#include "game/ClientMotion.hpp"
#include "game/ClientTraversal.hpp"
#include "game/MovementRecovery.hpp"
#include "game/PlayerCatchUp.hpp"
#include "game/PlayerLead.hpp"
#include "game/PlayerMirror.hpp"
#include "game/Recall.hpp"
#include "game/Movement.hpp"
#include "game/ClientServices.hpp"
#include "game/WorldEntry.hpp"
#include "game/NativeActors.hpp"
#include "worldserver/NativeInteractions.hpp"
#include "worldserver/NativeCombat.hpp"
#include "worldserver/InspectorFeed.hpp"
#include "worldserver/NativeCommands.hpp"
#include "worldserver/NativeCatalog.hpp"
#include "worldserver/ImportedProgress.hpp"
#include "worldserver/RidingProfile.hpp"
#include "worldserver/QuestCommands.hpp"
#include "worldserver/Session.hpp"
#endif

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

#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>
#include <fstream>
#include <future>
#include <iterator>
#include <set>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace everward {
#ifdef EVERWARD_NATIVE_TRANSPORT
// MySQL keeps data for each thread that used it, and wants it given back. Not
// by the world's thread, on which the work of a single player runs.
struct AccountThread {
    std::optional<db::MySqlThread> mysql{};
    explicit AccountThread(std::thread::id world={}) {
        if (world==std::this_thread::get_id()) return;
        if (auto split=std::getenv("EVERWARD_MYSQL_SPLIT"); split && std::string_view(split)=="1") mysql.emplace();
    }
};

// One isolated world per invocation. Only the random, process-local session
// handle crosses HTTPS. The account token and game lease stay server-side.
struct NativeSession {
    Characters& auth;
    std::filesystem::path const& accounts;
    std::string token{},lease{},handle{};
    // Set for a login through the game's own menu. It has no session handle.
    std::unique_ptr<ClientServices> services{};
    std::function<bool()> finished{};
    std::unique_ptr<NativeTransport> network{}; // handed to the gateway once a character is selected
    unsigned short worldPort{};
    using Clock=std::chrono::steady_clock;
    Clock::time_point renew{}, prolong{}, expires=Clock::now()+std::chrono::minutes(5);
    bool ended{};
    bool playing{};
    Clock::time_point lastActivity{};
    bool replicated{};
    void active() {
        lastActivity=Clock::now();
        touch();
    }
    bool inWorld() const {
        return replicated && Clock::now()-lastActivity<std::chrono::seconds(10);
    }
    bool stopRequested() const {
        return ended || (finished ? finished() : Clock::now()>=expires);
    }
    void touch() { expires=Clock::now()+std::chrono::seconds(60); }
    // Each of these writes signs in to the account database anew and waits for
    // the disk, about 100 ms. So they run beside the world, one at a time.
    std::future<void> writing{};
    void heartbeat(bool inWorld) {
        if (lease.empty()) return;
        if (writing.valid()) {
            if (writing.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
            writing.get(); // a refused renewal ends this player, as before
        }
        if (playing==inWorld && Clock::now()<renew) {
            if (services && Clock::now()>=prolong) {
                // play may outlast the sign-in hour
                writing=std::async(std::launch::async,[path=accounts,held=token]{ AccountThread worker; auth::prolong(path,held); });
                prolong=Clock::now()+std::chrono::minutes(10);
            }
            return;
        }
        writing=std::async(std::launch::async,[&owner=auth,held=lease,inWorld]{ AccountThread worker; owner.heartbeat(held,inWorld); });
        playing=inWorld;
        renew=Clock::now()+std::chrono::seconds(5);
    }
    bool matches(std::string const& presented) const {
        return !handle.empty() && presented.size()==handle.size() &&
               CRYPTO_memcmp(presented.data(),handle.data(),handle.size())==0;
    }
    void end() {
        network.reset();
        // A renewal under way must not come after the release.
        try { if (writing.valid()) writing.get(); } catch (...) {}
        try { if (auto held=std::exchange(lease,{}); !held.empty()) auth.releaseLease(held); }
        catch (...) { std::cerr<<"Native lease release failed\n"; }
        try { if (auto held=std::exchange(token,{}); !held.empty()) auth::logout(accounts,held); }
        catch (...) { std::cerr<<"Native session cleanup failed\n"; }
    }
    ~NativeSession() { end(); }
};
#endif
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

#ifdef EVERWARD_NATIVE_TRANSPORT
// A local preview may start beside a real shed to exercise remote transfers.
// This changes only the selected body's spawn. The ordinary interaction still
// has to establish the physical shed, visit and remote destination in game.
void previewShedVisit(Gateway& engine,NativeSession& session) {
    auto& auth=engine.auth;
    check(engine.disposable && !engine.periodic && !engine.publishProfile &&
          session.services && &auth==&session.auth && engine.world.map());
    auth.requirePlayer(engine.id);
    auth.recheck();
    if (!auth.leased(session.lease,2)) throw std::runtime_error("Account authorization failed");
    auto const& storage=engine.trades.storage();
    Navigation nav(engine.world.map());
    for (auto const& [key,marker]:storage.markers()) {
        if (storage.name(key)!="@Everfall_Settlement_01") continue;
        auto destination=storage.destinations().find(key);
        if (destination==storage.destinations().end() || !destination->second.physical) continue;
        for (auto const& shed:storage.nearby(marker,256)) {
            if (shed.key!=key) continue;
            auto p=shed.position;
            // Try the town-facing side first. Check approach clearance to the
            // front of the shed, since its center may itself be solid.
            double facing=std::atan2(marker.y-p.y,marker.x-p.x);
            for (double radius:{1.5,1.8,1.2}) for (int i=0;i<16;++i) {
                double angle=facing+i*std::numbers::pi/8;
                double x=std::cos(angle),y=std::sin(angle);
                auto feet=nav.stand({p.x+radius*x,p.y+radius*y,p.z});
                if (!feet || std::hypot(radius,feet->z-p.z)>2 ||
                    !engine.world.map()->clear(*feet,{p.x+.85*x,p.y+.85*y,p.z})) continue;
                if (!auth.leased(session.lease,2)) throw std::runtime_error("Account authorization failed");
                engine.world.move(engine.id,feet->x,feet->y,feet->z);
                check(engine.world.body(engine.id).grounded);
                std::cerr<<"GM disposable shed visit Everfall character="<<engine.id
                         <<" territory="<<destination->second.territory
                         <<" distance="<<std::hypot(radius,feet->z-p.z)<<'\n';
                return;
            }
        }
    }
    throw std::runtime_error("No supported approach to an Everfall storage shed");
}
#endif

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
    Clock::time_point nextSave{};
    WorldSaveSchedule saves{};
    WorldSaveSchedule::Changes changes() const {
        auto const& b=engine.state.battle;
        auto const& accepted=engine.metrics.frame.accepted;
        return {engine.trades.completedChanges(),accepted[SessionMetrics::transfer],accepted[SessionMetrics::quest],
                b.players.at(engine.id).kills,b.population.nextBag,b.population.bags.size()};
    }
    bool saved{};
    bool pendingReport{};
    bool controlled{};
    Vec3 login{};
    ClientInventory inventory{};
#ifdef EVERWARD_NATIVE_TRANSPORT
    NativeSession* local{};
    std::string pendingTicket{};
    Clock::time_point ticketUntil{};
    std::uint64_t channelVersion{};
    std::uint8_t context{};
    // A connection from the game's own menu.
    std::string spentTicket{};
    Clock::time_point heard{};
    ClientMotion motion{};
    ClientTraversal traversal{};
    MovementRecovery recovery{};
    bool correctionInFlight{};
    // Opt-in player runtime. Off, the camera leads movement as before.
    bool const playerRuntime=[] {
        bool on=PlayerMovement::enabled();
        std::cerr<<"Native movement implementation="<<(on ? "player-runtime" : "camera-follow")
                 <<" standing-test="<<(std::getenv("EVERWARD_REPLY_PROBE") ? "on" : "off")
                 <<" keys="<<(on && !std::getenv("EVERWARD_REPLY_PROBE") && PlayerLead::enabled() ? "on" : "off")<<'\n';
        return on;
    }();
    PlayerMovement movement{};
    PlayerCatchUp catchUp{};
    bool steering{}; // the controller has a goal of its own
    std::uint64_t followedAt{},walkedAt{}; // last placement, and last one at 1.5 m/s or more
    bool lately(std::uint64_t tick) const { return tick && engine.world.tick()-tick<=2; }
    std::uint64_t placedAt{};
    // For tests: one line for every client report.
    // Every camera and key record of the test client, for a later replay.
    bool const traceInput=std::getenv("EVERWARD_TRACE_INPUT")!=nullptr;
    bool const tracePlaces=std::getenv("EVERWARD_TRACE_PLACES")!=nullptr;
    // Test with the real client: does it follow a place named by the server?
    std::optional<ReplyProbe> standing=std::getenv("EVERWARD_REPLY_PROBE") ? std::optional<ReplyProbe>{std::in_place} : std::nullopt;
    // Opt-in on top of the player runtime: the keys lead on foot.
    std::optional<PlayerLead> lead=playerRuntime && !standing && PlayerLead::enabled() ? std::optional<PlayerLead>{std::in_place} : std::nullopt;
    std::shared_ptr<RoadMap const> roads_{};
    bool roadsRead_{};
    // Read once, at the first record of a player the keys may lead.
    RoadMap const* roads() {
        if (!std::exchange(roadsRead_,true)) {
            auto path=(std::filesystem::absolute(engine.trades.directory())/"../../../data/local/geometry/roads.bin").lexically_normal();
            roads_=RoadMap::load(path);
            if (!roads_) std::cerr<<"Native riding has no road map, the camera leads rides\n";
        }
        return roads_.get();
    }
    void endLead(char const* why,bool falls=true) {
        if (!lead) return;
        bool was=lead->leading();
        lead->stop(why);
        if (was) { logLead("end"); handOver(); if (falls) dropLead(); }
    }
    // Left in the air: the body falls on as fast as it did. Not sideways, a
    // body on the ground would keep that speed for good.
    void dropLead() {
        if (auto up=lead->dropped(); up && engine.world.map() && !engine.world.body(engine.id).grounded)
            engine.world.setVelocity(engine.id,0,0,*up);
    }
    // The camera goes on from the place of the keys, unless the client was not there.
    void handOver() {
        std::string_view why=lead->ended();
        if (why!="client elsewhere" && why!="client on the ground") movement.handOver(lead->feet());
    }
    void logLead(char const* what) const {
        auto p=lead->feet(),seen=movement.feet();
        std::ostringstream log;
        log<<std::fixed<<std::setprecision(3)<<"Native keys "<<what<<" tick="<<engine.world.tick()<<" record="<<lead->latest().record
           <<" place="<<p.x<<","<<p.y<<","<<p.z<<" seen="<<seen.x<<","<<seen.y<<","<<seen.z
           <<" apart="<<std::hypot(seen.x-p.x,seen.y-p.y)<<" up="<<seen.z-p.z
           <<" ground="<<lead->latest().grounded<<" blocked="<<lead->latest().blocked;
        if (lead->dodging()) log<<" dodge=1";
        if (lead->climbing()) log<<" climb=1";
        if (lead->riding()) log<<" ride="<<lead->rideSpeed();
        if (lead->guarding()) log<<" guard=1";
        if (lead->striking()) log<<" strike=1";
        if (*lead->ended()) log<<" why="<<std::quoted(lead->ended());
        std::cerr<<log.str()<<'\n';
    }
    // Everybody a strike of the player could be drawn to or stopped by.
    void lookAround(Vec3 feet,PlayerLead::Now& now) const {
        // Of a human in the creature data: .4 to .5 m.
        constexpr double least=.35,most=.5;
        auto const& battle=engine.state.battle;
        for (auto const& other:engine.world.nearby(feet.x,feet.y,feet.z,PlayerLead::strikeRoom)) {
            if (other.id==engine.id) continue;
            auto enemy=battle.enemies.find(other.id);
            if (enemy!=battle.enemies.end() && enemy->second.health<=0) continue;
            if (now.arounds==now.around.size()) { now.crowded=true; return; }
            auto brain=battle.population.active.find(other.id);
            bool target=enemy!=battle.enemies.end() && brain!=battle.population.active.end() && brain->second.mode!=Intent::civilian;
            if (target) {
                auto radius=engine.combat.encounters().source(other.id).radius;
                target=radius>=least && radius<=most;
            }
            now.around[now.arounds++]={other.x,other.y,other.z,target};
        }
    }
    // The record just seen by the camera estimate.
    bool observeLead(PlayerInputState const& input,WorldEntry const& entry) {
        auto map=engine.world.map();
        auto const& ride=entry.ride;
        RideRow row;
        if (ride.mounted()) row={ride.rules().offRoad,ride.rules().speed,ride.rules().dash,ride.charms.offRoad,ride.charms.onRoad};
        auto const& body=engine.world.body(engine.id);
        bool was=lead->leading();
        auto before=lead->feet();
        auto const& profile=engine.state.profiles.at(engine.id);
        PlayerLead::Now now{body.feet,movement.feet(),movement.velocity(),body.grounded,map && PlayerLead::afloat(*map,body.feet),
            canTraverse() && entry.controlAcknowledged() && !entry.animating() && !correction && !correctionInFlight,map,
            NativeCombat::dodgeOffer(engine,display,entry.locomotion(profile)),entry.hand(profile),
            false,row,roads(),ride.mayDash()};
        if (was && (input.attack || lead->striking())) lookAround(before,now);
        bool leads=lead->observe(input,now);
        if (leads) {
            if (was) movement.led(input,before);
            logLead(was ? "step" : "start");
        } else if (was) { logLead("end"); handOver(); dropLead(); }
        return leads;
    }
    Vec3 probeAcross{};
    // Open, level ground for the shift to both sides, across the view or along it.
    std::optional<Vec3> probeRoom(Vec3 feet) const {
        auto map=engine.world.map();
        if (!map) return {};
        double c=std::cos(lastProbe.yaw),s=std::sin(lastProbe.yaw);
        for (Vec3 way:{Vec3{c,s,0},Vec3{-s,c,0}}) {
            bool open=true;
            for (double side:{-1.2,-.6,.6,1.2}) try {
                Vec3 there{feet.x+side*way.x,feet.y+side*way.y,feet.z+.1};
                auto body=map->place(there);
                // A few steps to fall the 10 cm. Still in the air means an edge.
                for (int i=0;i<8 && !body.grounded;++i) body=map->advance(body);
                open=open && body.grounded;
                open=open && map->clear(feet,there) && std::abs(body.feet.z-feet.z)<.12;
            } catch (std::exception const&) { open=false; }
            if (open) return way;
        }
        return {};
    }
    PlayerInputState lastProbe{};
    void probeInput(WorldEntry& entry) {
        for (auto const& raw:entry.inputs()) {
            lastProbe=raw.player();
            bool changed=standing->observe(lastProbe);
            if (!changed && !standing->running()) continue;
            auto m=standing->moved();
            std::ostringstream log;
            log<<std::fixed<<std::setprecision(3)<<"Native reply probe phase="<<ReplyProbe::name(standing->phase())
               <<" record="<<lastProbe.record<<" seconds="<<lastProbe.seconds
               <<" camera="<<lastProbe.camera.x<<","<<lastProbe.camera.y<<","<<lastProbe.camera.z
               <<" across="<<m.x<<" ahead="<<m.y<<" up="<<m.z;
            if (*standing->interruption()) log<<" stopped="<<standing->interruption();
            if (changed && standing->finished()) log<<" verdict="<<standing->verdict()<<" span="<<standing->span();
            std::cerr<<log.str()<<'\n';
        }
        auto const& body=engine.world.body(engine.id);
        if (standing->wantsAnchor() && !correction && !correctionInFlight && body.grounded && controlled && canTraverse()) {
            if (auto way=probeRoom(body.feet)) {
                probeAcross=*way;
                correction=body.feet;
                traversal={};
                playerAction.cancel();
                std::cerr<<"Native reply probe anchor tick="<<engine.world.tick()<<'\n';
            } else {
                standing->restart("no open level ground");
                std::cerr<<"Native reply probe needs open level ground\n";
            }
        }
        entry.answer(standing->reply());
    }
    PlayerActionRuntime playerAction{};
    std::vector<ClientView> placedViews{};
    std::vector<bool> ledViews{}; // records the keys led, same order
    std::uint64_t correctionCount{},correctedAt{};
    char const* correctedFor="";
    std::span<ClientView const> placeViews(WorldEntry& entry) {
        auto const& received=entry.views();
        auto const& inputs=entry.inputs();
        ledViews.assign(received.size(),false);
        if (!playerRuntime || received.size()!=inputs.size()) return received;
        auto const& body=engine.world.body(engine.id);
        auto map=engine.world.map();
        if (!motion.accepting(Clock::now())) { movement.reset(); return received; }
        if (!movement.started()) movement.begin(body.feet);
        bool guards=false,uses=false;
        for (auto const& input:inputs) { auto p=input.player(); guards=guards || p.block; uses=uses || p.attack || p.ability; }
        movement.weapon(entry.viewDistance(engine.state.profiles.at(engine.id)),entry.weaponDrawn(),guards && !uses);
        PlayerMovement::Context where{body.grounded || !map || map->water(body.feet).swimming,
                                        engine.riding ? *engine.riding : 0.,
                                        map ? std::optional(body.feet) : std::nullopt,body.blocked};
        placedViews.assign(received.begin(),received.end());
        for (std::size_t i=0;i<inputs.size();++i) {
            auto input=inputs[i].player();
            auto before=playerAction.count();
            playerAction.observe(input,engine.world.tick());
            if (playerAction.count()!=before) {
                auto const& a=playerAction.current();
                std::cerr<<"Native player action="<<nameOf(a.kind)<<" tick="<<a.started<<" record="<<a.record
                         <<" state="<<a.state<<" sequence="<<a.sequence<<" named="<<a.named<<'\n';
            }
            placedViews[i].feet=movement.observe(input,playerAction.drivesBody() || (lead && (lead->dodging() || lead->climbing() || lead->striking())),where);
            placedViews[i].lookOnly=movement.resting();
            if (lead && observeLead(input,entry)) { placedViews[i].feet=lead->feet(); ledViews[i]=true; }
            mirrorSelf(input,entry);
            if (traceInput) {
                auto const& raw=inputs[i];
                auto feet=movement.feet();
                std::ostringstream line;
                line<<std::setprecision(12)<<"Native input I "<<input.record<<' '<<input.seconds<<' '<<input.yaw<<' '<<input.pitch
                    <<' '<<input.camera.x<<' '<<input.camera.y<<' '<<input.camera.z<<' '<<raw.flags;
                for (unsigned key=0;key<650;++key) if (raw.held(key)) line<<' '<<key;
                line<<" | tick="<<engine.world.tick()<<" body="<<body.feet.x<<','<<body.feet.y<<','<<body.feet.z
                    <<" ground="<<body.grounded<<" blocked="<<body.blocked<<" ride="<<where.riding
                    <<" feet="<<feet.x<<','<<feet.y<<','<<feet.z<<" distance="<<movement.cameraDistance()
                    <<" searching="<<movement.searching()<<'\n';
                std::cerr<<line.str();
            }
        }
        if (!received.empty()) {
            lastView=received.back();
            placedAt=engine.world.tick();
            if (tracePlaces) {
                auto feet=movement.feet();
                std::ostringstream line;
                line<<std::fixed<<std::setprecision(3)<<"Native place record="<<inputs.back().player().record
                    <<" tick="<<placedAt<<" feet="<<feet.x<<","<<feet.y<<","<<feet.z
                    <<" body="<<body.feet.x<<","<<body.feet.y<<","<<body.feet.z<<" blocked="<<body.blocked
                    <<" grounded="<<body.grounded;
                std::cerr<<line.str()<<'\n';
            }
            if (engine.world.tick()>=nextCameraLog) logCamera("moving");
            else if (movement.turning() && engine.world.tick()>=nextTurnLog) logCamera("turn");
        }
        return placedViews;
    }
    PlayerMirror mirror{};
    std::uint16_t mirrored{}; // the last record it has seen
    double faces{};
    // The game leaves a fallen player down until they give up or two minutes
    // are over. Then they choose a place on the respawn screen.
    std::optional<std::uint64_t> fell{};
    bool died{},gaveUp{};
    bool raised{}; // helped up, where a return from death would move the player
    void mourn(WorldEntry& entry,NativeActors const& actors) {
        (void)fate(); // before the note about the help is taken
        bool gone=engine.state.battle.players.at(engine.id).health<=0;
        if (auto by=engine.clock->helped.find(engine.id); by!=engine.clock->helped.end()) {
            if (!gone) {
                entry.helpedUp();
                raised=true;
                std::cerr<<"Native helped up by="<<by->second<<" tick="<<engine.world.tick()<<'\n';
            }
            engine.clock->helped.erase(by);
        }
        auto& enemies=engine.combat.encounters();
        bool outright=gone && enemies.diedOutright(engine.id);
        if (std::exchange(died,gone)!=gone && gone) {
            if (outright) entry.killedOutright();
            display.live.awaitRespawn(engine);
            auto by=display.live.killer();
            entry.killedBy(actors.title(by));
            std::cerr<<"Native death tick="<<engine.world.tick()<<" by="<<by<<(outright ? " outright" : "")<<'\n';
        }
        bool over=gone && (outright || entry.dead());
        enemies.deathsDoor(engine.id,!over);
        if (enemies.finishedOff(engine.id) && gone && !over) {
            entry.finishedOff();
            std::cerr<<"Native finished off tick="<<engine.world.tick()<<'\n';
        }
        if (std::exchange(gaveUp,over)!=over && over) {
            display.live.awaitRespawn(engine); // as long again for the choice
            std::cerr<<"Native respawn screen tick="<<engine.world.tick()<<'\n';
        }
    }
    std::uint64_t lifeBegan{}; // on the game's clock
    PlayerLook::Fate fate() {
        using Fate=PlayerLook::Fate;
        bool gone=engine.state.battle.players.at(engine.id).health<=0;
        if (gone!=fell.has_value()) {
            if (gone) fell=engine.world.tick();
            else {
                fell.reset();
                // Helped up, the same life goes on.
                if (!engine.clock->helped.contains(engine.id)) lifeBegan=WorldEntry::gameTime();
            }
        }
        if (!lifeBegan) lifeBegan=WorldEntry::gameTime();
        return !fell ? Fate::alive : gaveUp ? Fate::dead : Fate::down;
    }
    void mirrorSelf(PlayerInputState const& input,WorldEntry& entry) {
        if (!engine.clock->shared()) return;
        auto const& profile=engine.state.profiles.at(engine.id);
        auto pace=movement.velocity();
        auto const& jobs=engine.state.battle.work.jobs;
        auto job=jobs.find(engine.id);
        bool gathers=job!=jobs.end() && !job->second.fishing;
        mirrored=input.record;
        mirror.observe(input,lead ? &*lead : nullptr,{engine.world.body(engine.id).feet,
            lead && lead->riding() ? lead->rideSpeed() : std::hypot(pace.x,pace.y),engine.state.battle.players.at(engine.id).health>0,fate(),
            entry.family(profile),entry.stowing(),entry.takeAbility(),entry.hand(profile),
            NativeCombat::dodgeOffer(engine,display,entry.locomotion(profile)),engine.world.map(),
            gathers ? PlayerShow::gatherClip(entry.tool()) : 0});
    }
    // Hands the newest record of this player on to everybody around.
    void showSelf(WorldEntry& entry) {
        auto const& inputs=entry.inputs();
        if (!engine.clock->shared() || inputs.empty() || !entry.controlAcknowledged()) return;
        bool seen=mirrored==inputs.back().player().record;
        for (auto const& input:inputs) {
            auto p=input.player();
            // The older movement follows the camera alone.
            if (!seen) mirrorSelf(p,entry);
            if (!lead && p.moving() && !p.acting) faces=p.yaw;
        }
        auto last=inputs.back().player();
        bool leads=lead && lead->leading();
        auto [it,first]=engine.clock->shown.try_emplace(engine.id);
        auto& now=it->second.now;
        now.record=last.record;
        now.clock=WorldEntry::gameTime()/1000;
        now.place=leads ? lead->feet() : engine.world.body(engine.id).feet;
        now.facing=lead ? lead->turnedTo() : faces;
        now.yaw=last.yaw; now.pitch=last.pitch;
        now.state=mirror.state();
        now.state.hit=entry.hitShown();
        now.stance=last.stance;
        now.teleport=entry.migration();
        now.onGround=leads ? lead->latest().grounded : engine.world.body(engine.id).grounded;
        if (first) showLook(entry);
    }
    void showLook(WorldEntry& entry) {
        auto it=engine.clock->shown.find(engine.id);
        if (it==engine.clock->shown.end()) return;
        auto& look=it->second.look;
        look=entry.look(engine.state.profiles.at(engine.id),engine.state.battle.players.at(engine.id).health);
        look.fate=fate();
        look.since=lifeBegan;
        look.spared=(fell && look.fate==PlayerLook::Fate::down && engine.world.tick()-*fell<World::ticksPerSecond) || // 1 s in all five falls recorded
                    engine.combat.unhurt(engine.id); // getting up
        // Set by the same input as the pose, so both go out in one message, as recorded.
        look.blocking=NativeCombat::blocks(display);
        auto now=static_cast<CombatId>(engine.world.tick());
        for (auto const& [id,effect]:display.live.statuses().active()) {
            if (!effect.activeAt(now) || !consumables.seenByOthers.contains(id.first)) continue;
            auto number=consumables.trayKeys.find(id.first);
            if (number==consumables.trayKeys.end()) continue;
            auto key=static_cast<std::uint16_t>(number->second);
            auto stacks=static_cast<std::uint8_t>(std::clamp(effect.stacks,1u,127u));
            auto at=std::ranges::lower_bound(look.effects,key,{},&std::pair<std::uint16_t,std::uint8_t>::first);
            if (at==look.effects.end() || at->first!=key) look.effects.insert(at,{key,stacks});
            else at->second=std::max(at->second,stacks);
        }
    }
    ClientView lastView{};
    std::uint64_t nextCameraLog{},nextTurnLog{};
    // Enough to work out afterwards where the client stood.
    void logCamera(char const* why) {
        if (!playerRuntime) return;
        nextCameraLog=engine.world.tick()+3*World::ticksPerSecond;
        nextTurnLog=engine.world.tick()+World::ticksPerSecond/6;
        auto const& body=engine.world.body(engine.id).feet;
        auto feet=movement.feet(),seen=movement.evidence();
        std::ostringstream log;
        log<<std::fixed<<std::setprecision(3)<<"Native camera why="<<why<<" tick="<<engine.world.tick()
           <<" at="<<lastView.camera.x<<","<<lastView.camera.y<<","<<lastView.camera.z
           <<" yaw="<<lastView.yaw<<" pitch="<<lastView.pitch<<" view="<<movement.viewName()
           <<" distance="<<movement.cameraDistance()<<" measured="<<movement.distanceVerified()
           <<" trim="<<movement.heightTrim()<<" clicks="<<movement.wheelClicks()<<" searching="<<movement.searching()<<" level_open="<<movement.levelOpen()<<" resting="<<movement.resting()
           <<" seen="<<seen.x<<","<<seen.y<<","<<seen.z<<" feet="<<feet.x<<","<<feet.y<<","<<feet.z
           <<" body="<<body.x<<","<<body.y<<","<<body.z;
        std::cerr<<log.str()<<'\n';
    }
    bool returning{}; // back from the dead, and the client still holds the player
    bool canTraverse() const {
        return controlled && !returning && engine.world.map() && motion.accepting(Clock::now()) &&
            engine.state.battle.players.at(engine.id).health>0 && !display.craft.busy() &&
            !engine.state.battle.work.jobs.contains(engine.id);
    }
#ifdef _WIN32
    inspector::Publisher inspectorFeed{};
    // The inspector has room for one player: the first.
    bool const inspected=PlayerTurn::place<=1;
    bool inspecting() { return inspected && inspectorFeed.enabled(); }
    ClientView inspectorView{};
    std::uint64_t inspectorViewTime{};
    std::uint64_t inspectorHeightTick{};
    double inspectorHeight{};
    Id inspectorTarget{};
    int inspectorSwing{};
    bool inspectorStarted{},inspectorWarned{};
    void inspectMovement(inspector::Frame& f) {
        auto& m=f.movement;
        constexpr std::string_view modes[]{"ground","jump","fall","climb","swim","ride"};
        inspector::store(m.mode,modes[static_cast<unsigned>(motion.mode())]);
        m.runtime=playerRuntime;
        m.velocity=movement.velocity();
        m.camera=playerRuntime ? movement.evidence() : f.estimate;
        m.drift=std::hypot(m.camera.x-f.feet.x,m.camera.y-f.feet.y);
        m.cameraDistance=playerRuntime ? movement.cameraDistance() : motion.cameraDistance();
        m.cameraKnown=movement.distanceVerified();
        m.resting=playerRuntime ? movement.resting() : f.lookOnly;
        auto const& a=playerAction.current();
        inspector::store(m.action,nameOf(a.kind));
        inspector::store(m.phase,nameOf(playerAction.phase(f.tick)));
        inspector::store(m.ended,nameOf(playerAction.lastEnd()));
        m.actionTicks=playerAction.elapsed(f.tick);
        m.state=a.state;
        m.sequence=a.sequence;
        m.clientNamed=a.named;
        m.hz=World::ticksPerSecond;
        m.corrections=correctionCount;
        m.corrected=correctedAt;
        inspector::store(m.lastReason,correctedFor);
        if (auto safe=recovery.safest()) { m.safe=*safe; m.hasSafe=1; }
        auto map=engine.world.map();
        if (!map) return;
        m.swimming=map->water(f.feet).swimming;
        if (!f.grounded) inspector::store(m.support,"none");
        else if (map->terrain().contains(f.feet.x,f.feet.y) &&
                 std::abs(map->terrain().height(f.feet.x,f.feet.y)-f.feet.z)<.02) inspector::store(m.support,"terrain");
        else if (auto scene=map->scene()) {
            auto hit=scene->firstSurface(f.feet,{0,0,-.05});
            std::string_view name=hit ? std::string_view(hit->model) : std::string_view("unknown");
            inspector::store(m.support,name.substr(name.find_last_of("/\\")+1));
        }
    }
    void inspectStep(ClientMotion::Order const& order) noexcept {
        if (!controlled || !inspecting()) return;
        inspector::Frame f{};
        try {
            auto const& body=engine.world.body(engine.id);
            f.tick=engine.world.tick();
            f.feet=body.feet;
            f.velocity=lately(followedAt) ? movement.velocity() : body.velocity;
            // Report observed vertical travel during a client-driven lift.
            // The physics controller has no persistent upward impulse.
            if (!body.grounded && body.velocity.z==0 && inspectorHeightTick &&
                f.tick>inspectorHeightTick && f.tick-inspectorHeightTick<=World::maxCatchUp)
                f.velocity.z=(body.feet.z-inspectorHeight)*World::ticksPerSecond/(f.tick-inspectorHeightTick);
            inspectorHeight=body.feet.z;
            inspectorHeightTick=f.tick;
            f.grounded=body.grounded;
            f.blocked=body.blocked;
            f.viewStamp=inspectorViewTime;
            f.eye=inspectorView.camera;
            f.yaw=inspectorView.yaw;
            f.pitch=inspectorView.pitch;
            f.lookOnly=inspectorView.lookOnly;
            f.estimate=motion.place(inspectorView);
            inspectMovement(f);
            f.reach=engine.combat.damage().reach();
            f.enemyReach=engine.combat.damage().enemyReach();
            f.mark=inspectorTarget;
            f.swing=inspectorSwing;
            inspector::store(f.name,engine.world.entity(engine.id).name);
            auto map=engine.world.map();
            auto scene=map ? map->scene() : nullptr;
            if (scene) {
                f.revision=scene->revision();
                auto masks=scene->inactive();
                for (auto m:masks) {
                    if (f.masks==std::size(f.inactive)) { f.truncated|=1; break; }
                    f.inactive[f.masks++]=m;
                }
            }
            if (order.kind==ClientMotion::Order::correct) {
                auto d=motion.lastCorrection();
                f.correction=d.target;
                f.gap=d.gap;
                inspector::store(f.reason,d.reason);
                auto x=d.target.x-f.feet.x,y=d.target.y-f.feet.y;
                auto length=std::hypot(x,y);
                if (scene && length>.001) {
                    auto scale=std::min(1.,.35/length);
                    if (auto hit=scene->firstSurface(f.feet,{x*scale,y*scale,0})) {
                        f.probe=hit->instance;
                        inspector::store(f.model,hit->model);
                    }
                }
            }
            auto const& battle=engine.state.battle;
            auto level=engine.combat.levels().level(engine.state.profiles.at(engine.id));
            for (auto const& [id,brain]:battle.population.active) try {
                auto const& p=engine.world.entity(id);
                if (std::hypot(p.x-f.feet.x,p.y-f.feet.y,p.z-f.feet.z)>40) continue;
                if (f.count==std::size(f.actors)) { f.truncated|=2; break; }
                auto const& ai=engine.combat.encounters();
                auto const& spawn=ai.source(id);
                auto a=inspector::describeActor(id,spawn,battle,engine.id,ai.sightAdjustment(spawn.level-level));
                if (!spawn.civilian && a.hp<0) f.truncated|=8;
                a.position={p.x,p.y,p.z};
                a.yaw=brain.yaw;
                a.attacking=brain.mode==Intent::attack;
                inspector::store(a.mode,Encounters::modeName(brain.mode));
                if (auto path=ai.path(id)) for (auto step:*path) {
                    if (a.count==std::size(a.path)) break;
                    a.path[a.count++]=step;
                }
                f.actors[f.count++]=a;
            } catch (...) {
                f.truncated|=8;
            }
            engine.combat.visitContacts(engine.id,[&](auto const& name,Vec3 aim,Id due,AbilityHit const& hit){
                for (auto const& shape:hit.contacts) {
                    if (f.shapes==std::size(f.contacts)) { f.truncated|=4; break; }
                    auto& v=f.contacts[f.shapes++];
                    v.shape=shape;
                    v.aim=aim;
                    v.due=due;
                    v.reach=hit.reach;
                    inspector::store(v.name,name);
                }
            });
            for (auto const& hit:battle.pending) if (hit.source==engine.id && f.shapes<std::size(f.contacts)) {
                auto& v=f.contacts[f.shapes++];
                v.reach=hit.reach;
                v.due=hit.due;
                inspector::store(v.name,"Delayed impact");
            }
        } catch (...) {
            f.truncated|=16;
        }
        if ((f.truncated&24) && !inspectorWarned) {
            inspectorWarned=true;
            std::fprintf(stderr,"Native inspector partial snapshot tick=%llu flags=%d\n",
                static_cast<unsigned long long>(f.tick),f.truncated);
        }
        if (f.name[0] && inspectorFeed.publish(f) && !inspectorStarted) {
            inspectorStarted=true;
            int civilians=0;
            for (int i=0;i<f.count;++i) if (std::string_view(f.actors[i].mode)=="civilian") ++civilians;
            std::fprintf(stderr,"Native inspector live tick=%llu actors=%d civilians=%d flags=%d\n",
                static_cast<unsigned long long>(f.tick),f.count,civilians,f.truncated);
        }
    }
#endif
    unsigned animatedSteps{};
    static void loadMotion(sqlite3* connection,ClientMotion& controller,std::filesystem::path const& file) {
        if (!std::filesystem::exists(file)) return;
        check(std::filesystem::file_size(file)<1024*1024);
        std::ifstream stream(file,std::ios::binary);
        std::string doc(std::istreambuf_iterator<char>{stream},{});
        Row sample(connection,R"sql(
            SELECT c.key,json_extract(c.value,'$.name'),json_extract(c.value,'$.direction'),
                json_extract(c.value,'$.period'),s.key,s.value,
                coalesce(json_extract(c.value,'$.family'),'unarmed')
            FROM json_each(?1,'$.clips') c,json_each(c.value,'$.distance') s
            WHERE json_extract(?1,'$.format')=1 ORDER BY c.key,s.key
        )sql");
        sample.bind(1,doc);
        std::set<std::pair<std::string,std::string>> seen;
        ClientMotion::Clip clip;
        Id index=-1;
        while (sample.next()) {
            if (sample.number(0)!=index) {
                if (index>=0) controller.addClip(std::move(clip));
                check(sample.number(0)==++index);
                auto name=sample.text(1),axis=sample.text(2),family=sample.text(6);
                check((name=="walk" || name=="run" || name=="sprint") &&
                      seen.emplace(family+"/"+name,axis).second);
                clip={int(axis=="forward")-int(axis=="back"),int(axis=="right")-int(axis=="left"),
                      sample.real(3),{},family,family!="unarmed" && name=="sprint"};
            }
            check(sample.number(4)==static_cast<Id>(clip.distance.size()) &&
                  (sample.type(5)==SQLITE_FLOAT || sample.type(5)==SQLITE_INTEGER));
            clip.distance.push_back(sample.real(5));
        }
        check(index>=0);
        controller.addClip(std::move(clip));
        std::cerr<<"Native locomotion clips="<<seen.size()<<'\n';
    }
    unsigned heldStrides{};
    std::uint64_t lastSurfaceReport{};
    NativeConsumables consumables{};
    std::shared_ptr<NativeGear> gmGear=std::make_shared<NativeGear>();
    std::optional<ClientCombat::Files> combatFiles; // read before entering
    NativeActors creatures; // keeps the shared creature catalogue for every registration
    std::mt19937 gmRolls{std::random_device{}()};
    std::optional<Vec3> correction{};
#endif

    static int quantity(std::string_view s) {
        int n{};
        auto [end,error]=std::from_chars(s.data(),s.data()+s.size(),n);
        accept(error==std::errc{} && end==s.data()+s.size() && n>0);
        return n;
    }

    std::string items(std::string const& command,gmtools::Attempt& attempt) {
        bool lookup=command.starts_with("lookup item ");
        bool info=command.starts_with("iteminfo ");
        bool list=command.starts_with("list item ");
        auto arg=command.substr(lookup?12:list?10:command.find(' ')+1);
        accept(!arg.empty() && arg.size()<=128 && attempt.command.rank>=(lookup || info || list ? 1 : 2));
        Row catalog(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_catalog'");
        if (!catalog.next()) {
            attempt.issue=gmtools::Issue::unavailable;
            return "Item catalog unavailable";
        }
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
        if (!definition && (info || list)) attempt.issue=gmtools::Issue::missing;
        if (list) return definition ? gmtools::itemCounts(engine.state.profiles.at(engine.id),definition)
                                    : "Use .list item <item ID or exact name>";
        if (info) {
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (definition) {
                auto text=std::to_string(definition)+" | "+gmGear->describe(definition,engine.state.profiles.at(engine.id).inventory);
                auto const& stock=display.clientWorld.stockRules();
                if (auto it=stock.find(definition);it!=stock.end()) {
                    std::ostringstream weight;
                    weight<<std::fixed<<std::setprecision(2)<<it->second.first/100.;
                    text+=" | weight "+weight.str()+" | "+it->second.second;
                }
                if (consumables.items.contains(definition)) text+=" | quick-slot rule";
                return text;
            }
#endif
            return "Use .iteminfo <item ID or exact name>";
        }
        if (!definition && arg.contains(' ')) {
            auto space=arg.rfind(' ');
            count=quantity(arg.substr(space+1));
            definition=match(arg.substr(0,space));
        }
        if (!definition) {
            attempt.issue=gmtools::Issue::missing;
            return "Unknown item. Use .lookup item <name>";
        }
        accept(count<=10000);
        if (engine.state.battle.players.at(engine.id).health<=0) {
            attempt.issue=gmtools::Issue::unavailable;
            throw Denied{};
        }
        auto& c=engine.state.profiles.at(engine.id);
        auto inv=c.inventory;
        auto const& equipment=engine.trades.storage().equipment();
        auto add=command.starts_with("additem ");
        if (add) {
#ifdef EVERWARD_NATIVE_TRANSPORT
            std::string reason;
            if (!gmGear->grant(equipment,inv,definition,count,gmRolls,&reason)) {
                if (reason.empty()) reason="Cannot resolve the gear definition";
                attempt.issue=gmtools::Issue::grant;
                return reason+". No items added.";
            }
#else
            equipment.grant(inv,definition,count);
#endif
        }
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
            if (left) {
                attempt.issue=gmtools::Issue::inventory;
                throw Denied{};
            }
        }
        equipment.validate(inv);
        c.inventory=std::move(inv);
        return std::string(add?"Added ":"Removed ")+std::to_string(count)+" x "+std::to_string(definition);
    }

    std::string edit(std::string const& command,gmtools::Attempt& attempt) {
        accept(attempt.command.rank>=2);
        auto& vitals=engine.state.battle.players.at(engine.id);
        auto old=engine.combat.maximum(engine.id);
        if ((command=="heal" || command.starts_with("additemset ")) && vitals.health<=0) {
            attempt.issue=gmtools::Issue::unavailable;
            throw Denied{};
        }
        if (command=="heal") {
            vitals.health=old;
            return "Health restored.";
        }
        if (command=="cooldowns reset") {
            vitals.cooldowns.clear();
            vitals.attackReady=0;
            return "Attack and ability cooldowns reset.";
        }
        auto& c=engine.state.profiles.at(engine.id);
        if (command=="repairitems") {
            auto n=gmtools::repair(engine.trades.storage().equipment(),c.inventory);
            return "Repaired "+std::to_string(n)+" items in your bag and equipment.";
        }
#ifdef EVERWARD_NATIVE_TRANSPORT
        if (command.starts_with("additemset ")) {
            auto split=command.find(' ',11);
            if (split==command.npos || command.find(' ',split+1)!=command.npos) {
                attempt.issue=gmtools::Issue::usage;
                return "Use .additemset <set> <light|medium|heavy>. No items added.";
            }
            try {
                auto count=c.inventory.bag.size();
                auto result=gmGear->grantSet(engine.trades.storage().equipment(),c.inventory,
                                            command.substr(11,split-11),command.substr(split+1),gmRolls);
                if (c.inventory.bag.size()==count) attempt.issue=gmtools::Issue::grant;
                return result;
            } catch (std::invalid_argument const&) {
                attempt.issue=gmtools::Issue::inventory;
                return "Check bag space and item rules. No items added.";
            }
        }
#endif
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

    void report(bool force=false) {
        auto const& directory=engine.trades.storage().destinations();
        auto current=directory.find(display.clientWorld.shedSelection().shown());
        auto territory=current==directory.end() || activation.empty() ? 0 : current->second.territory;
        engine.metrics.publish(engine.world.tick(),engine.state.battle.population.active.size(),
                               engine.world.regionCount(),territory,!activation.empty(),force);
    }

    std::string gm(Field const& input,gmtools::Attempt& attempt) {
        accept(input.type=="text" && input.text.size()>=2 && input.text.size()<=256 &&
               (input.text.front()=='.' || input.text.front()=='/'));
        auto command = gmtools::canonical(input.text.substr(1));
        // The enclosing request has already validated the lease. Check the
        // account's current rank again here for each privileged command.
        accept(attempt.authorize(command,[&](int rank){return rank==0 || engine.auth.leased(lease,rank);}));
        auto const& body = engine.world.body(engine.id);
        auto p = body.feet;
        std::ostringstream reply;
        reply.imbue(std::locale::classic());
        reply << std::fixed << std::setprecision(2) << std::boolalpha;
        if (command=="help" || command=="commands") {
            reply << ".gps, .server info";
#ifdef EVERWARD_NATIVE_TRANSPORT
            reply << ", .account addon";
#endif
            if (engine.auth.leased(lease,1)) {
                reply << ", .pinfo, .lookup tele [text], .lookup item, .iteminfo, .list item, .help debug, .help planned";
#ifdef EVERWARD_NATIVE_TRANSPORT
                reply << ", .lookup itemset [text], .list auras [text], .lookup quest <ID fragment>, .quest status <ID>";
#endif
            }
            if (engine.auth.leased(lease,2)) {
                reply << ", .teleport login|<town> (.tele), .additem, .removeitem, .repairitems, .level (.character level), .xp, .gold, .heal, .reset attributes (.reset stats), .cooldowns reset (.cooldown)";
#ifdef EVERWARD_NATIVE_TRANSPORT
                reply << ", .additemset <set> <light|medium|heavy>";
#endif
            }
#ifdef EVERWARD_NATIVE_TRANSPORT
        } else if (command=="account addon") {
            reply << "EverwardCore includes Rise of the Angry Earth for every local account.";
#endif
        } else if (command=="gps") reply << "XYZ " << p.x << ' ' << p.y << ' ' << p.z;
        else if (command=="server info") {
            reply << "EverwardCore tick " << engine.world.tick() << " target " << World::ticksPerSecond
                  << " Hz active NPCs " << engine.state.battle.population.active.size();
        } else if (command.starts_with("teleport ")) return teleport(command.substr(9),attempt);
        else {
            accept(attempt.command.rank>=1);
            auto const& character=engine.state.profiles.at(engine.id);
            if (command=="help debug") {
                reply<<".debug ai|position|collision|structures|combat|performance|timing|storage|saves|checks, .debug check <key> pass|fail|reset";
                if (engine.disposable && engine.auth.leased(lease,2))
                    reply<<", .structure <id> off|on (preview collision)";
            } else if (command=="help planned") {
                reply<<"Unavailable until supported: .quest add/complete/remove (journal and reward reconciliation), "
                     <<".npc add/move and .wp (persistent spawn and path editor), .summon/.appear/.kick (online session routing), "
                     <<".aura/.cast (validated effect targeting and removal), .reload (safe live catalog replacement).";
            } else if (command=="pinfo") {
                reply<<"Level "<<engine.combat.levels().level(character)<<" HP "
                     <<engine.state.battle.players.at(engine.id).health<<'/'<<engine.combat.maximum(engine.id)
                     <<" | bag slots "<<character.inventory.bag.size()<<" | quests "<<character.quests.active.size()
                     <<" active, "<<character.quests.completed.size()<<" completed";
            } else if (command=="lookup tele" || command.starts_with("lookup tele ")) {
                auto filter=command.size()>12?normalized(command.substr(12)):std::string{};
                auto const& storage=engine.trades.storage();
                gmtools::Matches matches;
                if (std::string_view("login").contains(filter)) matches.append("login");
                for (auto const& [site,marker]:storage.markers()) {
                    auto name=normalized(storage.name(site));
                    if (!name.empty() && name.contains(filter) && !matches.append(name)) break;
                }
                reply<<(matches.text.empty()?"No matching destinations":matches.text);
#ifdef EVERWARD_NATIVE_TRANSPORT
            } else if (command=="lookup itemset" || command.starts_with("lookup itemset ")) {
                reply<<gmGear->listSets(command.size()>15?command.substr(15):"");
            } else if (command=="list auras" || command.starts_with("list auras ")) {
                reply<<gmtools::auras(display.live.statuses(),consumables.statusNames,engine.world.tick(),
                                     command.size()>11?command.substr(11):"");
            } else if (command.starts_with("lookup quest ") || command.starts_with("quest status ")) {
                if (!engine.quests) {
                    attempt.issue=gmtools::Issue::unavailable;
                    reply<<"Quest catalog unavailable";
                }
                else reply<<gmtools::quests(engine.quests->journal().rules().quests,character.quests,
                                            command.substr(13),command.starts_with("quest status "));
#endif
            } else if (command.starts_with("debug check ")) {
                auto result=engine.metrics.mark(std::string_view(command).substr(12));
                accept(result.has_value());
                reply<<*result;
            } else if (command=="debug checks" || command=="debug performance" || command=="debug timing" ||
                       command=="debug storage" || command=="debug saves") {
                report(true);
                reply<<engine.metrics.frame.summary(std::string_view(command).substr(6));
                if (command=="debug timing") reply<<" | "<<engine.metrics.recentTicks();
                if (command=="debug performance" && engine.world.map() && engine.world.map()->scene()) {
                    auto scene=engine.world.map()->scene();
                    reply<<" | collision reads "<<scene->loads()<<" cached cells "<<scene->cachedCells();
                }
            } else if (command=="debug position") {
                reply << "Tick " << engine.world.tick() << " XYZ " << p.x << ' ' << p.y << ' ' << p.z
                      << " velocity " << body.velocity.x << ' ' << body.velocity.y << ' ' << body.velocity.z
                      << " grounded " << body.grounded;
            } else if (command=="debug collision") {
                auto map=engine.world.map();
                reply << "XYZ " << p.x << ' ' << p.y << ' ' << p.z << " terrain floor "
                      << map->terrain().height(p.x,p.y) << " underground " << map->underground(p) << " grounded " << body.grounded
                      << " blocked " << body.blocked;
                if (auto scene=map->scene())
                    reply<<" passable bounds "<<scene->passableBounds({p.x-.35,p.y-.35,p.z},{p.x+.35,p.y+.35,p.z+1.8});
                auto water=map->water(p);
                if (water.wet || water.waterfall)
                    reply<<" water "<<water.level<<" swimming "<<water.swimming<<" waterfall "<<water.waterfall
                         <<" flow "<<water.flow.x<<' '<<water.flow.y;
            } else if (command=="debug structures") {
                auto scene=engine.world.map()->scene();
                auto entries=scene?scene->structures():std::vector<Scene::Structure>{};
                if (entries.empty()) reply<<"No dynamic structures loaded.";
                auto distance=[p](Box const& b) {
                    return std::hypot(p.x-std::clamp(p.x,b.min.x,b.max.x),
                                      p.y-std::clamp(p.y,b.min.y,b.max.y),
                                      p.z-std::clamp(p.z,b.min.z,b.max.z));
                };
                std::ranges::sort(entries,{},[&](auto const& s){return distance(s.bounds);});
                for (std::size_t i=0;i<std::min<std::size_t>(3,entries.size());++i) {
                    auto const& s=entries[i];
                    reply<<(i?" | ":"")<<s.kind<<" "<<s.id<<(s.active?" on ":" off ")<<distance(s.bounds)<<" m";
                }
            } else if (command.starts_with("structure ")) {
                // Temporary operator test. Never leave a saved character in a
                // volume which becomes solid on the next startup.
                if (!engine.disposable || engine.periodic || engine.publishProfile)
                    reply<<"Collision switches require a no-save preview.";
                else {
                    auto args=std::string_view(command).substr(10);
                    auto split=args.find(' ');
                    if (split==args.npos || (args.substr(split+1)!="off" && args.substr(split+1)!="on")) {
                        attempt.issue=gmtools::Issue::usage;
                        throw Denied{};
                    }
                    auto key=quantity(args.substr(0,split));
                    bool active=args.substr(split+1)=="on";
                    if (engine.world.setStructureActive(key,active))
                        reply<<"Preview collision "<<key<<(active?" on":" off");
                    else reply<<"Unknown structure or occupied volume.";
                }
            } else if (command=="debug ai") {
                if (engine.state.battle.population.catalog.empty()) reply<<"Population is off.";
                else {
                    auto summary=engine.combat.encounters().diagnostics(engine.id);
                    reply<<summary;
                    std::cerr<<"Native "<<summary<<" tick="<<engine.world.tick()<<'\n';
                }
            } else if (command=="debug combat") {
                auto& player = engine.state.battle.players.at(engine.id);
                reply << "HP " << player.health << '/' << engine.combat.maximum(engine.id)
                      << " reach " << display.reach << " m";
            } else if (command.starts_with("lookup item ") || command.starts_with("iteminfo ") || command.starts_with("additem ") ||
                       command.starts_with("removeitem ") || command.starts_with("list item ")) reply << items(command,attempt);
            else reply << edit(command,attempt);
        }
        Row encoded(db,"SELECT json_object('message',?1)");
        encoded.bind(1,reply.str());
        check(encoded.next());
        return encoded.text(0);
    }

    std::string teleport(std::string const& place,gmtools::Attempt& attempt) {
        // The host's GM rank is 2. Never take a rank, player or coordinates
        // from the command. Resolve the current account again on every use.
        accept(attempt.command.rank>=2);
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
            if (!marker) {
                attempt.issue=gmtools::Issue::missing;
                throw Denied{};
            }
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
        if (!point || !engine.apply("stop")) {
            attempt.issue=gmtools::Issue::unavailable;
            throw Denied{};
        }
        engine.world.move(engine.id,point->x,point->y,point->z);
        engine.trades.cancel(engine.id);
        engine.combat.encounters().clearTarget(engine.id);
        engine.combat.encounters().refresh();
        display.craft.cancel();
        display.live.stop();
        engine.combat.cancelContacts(engine.id);
        ++display.warps;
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

#ifdef EVERWARD_NATIVE_TRANSPORT
    static std::uint64_t wallNs() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    }
    static std::string hexOf(HomeRef const& ref) {
        constexpr std::string_view digits="0123456789abcdef";
        std::string text;
        for (auto b:ref) { text+=digits[b>>4]; text+=digits[b&15]; }
        return text;
    }
    static std::optional<HomeRef> refOf(std::string const& text) {
        StateWriter out;
        if (text.size()!=32 || text.find_first_not_of("0123456789abcdef")!=text.npos) return {};
        out.hex(text);
        HomeRef ref;
        std::ranges::copy(out.data,ref.begin());
        return ref;
    }

    // The inn becomes the place where the player stands. Its name, or nothing
    // when it could not be kept.
    std::optional<std::string> checkIn(NativeInteraction const& action) {
        HomeRef ref;
        std::copy_n(action.key.begin(),ref.size(),ref.begin());
        auto name=innName(engine.trades.storage(),engine.world.body(engine.id).feet,action.label);
        Row request(db,"SELECT json_object('ref',?1,'name',?2)");
        request.bind(1,hexOf(ref)); request.bind(2,name);
        check(request.next());
        try { (void)profileChange(db,[&]{ return placeHome(false,Field{"object",request.text(0)}); }); }
        catch (Denied const&) { return {}; }
        return name;
    }

    // Keeps the camp for the character and shows it to everybody near.
    std::optional<Camp> makeCamp(CampOrder const& order) {
        auto const& c=engine.state.profiles.at(engine.id);
        Camp camp;
        if (RAND_bytes(camp.ref.data(),static_cast<int>(camp.ref.size()))!=1) throw std::runtime_error("Camp identity unavailable");
        camp.ref[0]&=0xf8; // names no place of the map
        camp.at=order.at;
        camp.turn=order.turn;
        camp.tier=order.tier() ? order.tier() : campTier(c);
        camp.owner=c.uuid;
        camp.name=engine.world.entity(engine.id).name;
        camp.made=wallNs();
        std::ostringstream request;
        request.imbue(std::locale::classic());
        request<<std::setprecision(17)<<R"({"ref":")"<<hexOf(camp.ref)<<R"(","position":[)"
               <<order.at.x<<','<<order.at.y<<','<<order.at.z<<"]}";
        try {
            (void)profileChange(db,[&] {
                auto reply=placeHome(true,Field{"object",request.str()});
                // The document of the home has no room for these two.
                Row more(db,R"sql(
                    INSERT INTO character_state(character_id,system,data,updated_at)
                    SELECT id,'territories',json_object('version',1,'discovered',json_array(),'nativeCamp',
                        json_object('ref',?2,'turn',json(?3),'tier',?4)),CURRENT_TIMESTAMP
                    FROM characters WHERE id=?1 AND deleted_at IS NULL AND source IS NULL
                    ON CONFLICT(character_id,system) DO UPDATE SET data=json_set(character_state.data,'$.nativeCamp',
                        json_object('ref',?2,'turn',json(?3),'tier',?4)),updated_at=CURRENT_TIMESTAMP
                    WHERE json_type(character_state.data)='object'
                )sql");
                std::ostringstream turn;
                turn.imbue(std::locale::classic());
                turn<<std::setprecision(17)<<camp.turn;
                more.integer(1,engine.id); more.bind(2,hexOf(camp.ref)); more.bind(3,turn.str()); more.integer(4,camp.tier);
                check(!more.next() && sqlite3_changes(db)==1);
                return reply;
            });
        } catch (Denied const&) { return {}; }
        stand(camp);
        engine.clock->camps[engine.id]=camp;
        return camp;
    }
    // Packed up, from wherever its owner is: the request names no place and the
    // texts of the game no distance. Older saves had a null for no camp too.
    bool packCamp() {
        auto camp=engine.clock->camps.find(engine.id);
        if (camp==engine.clock->camps.end() || engine.state.battle.players.at(engine.id).health<=0) return false;
        try {
            (void)profileChange(db,[&] {
                Row home(db,"UPDATE character_state SET data=json_set(data,'$.camp',NULL),updated_at=CURRENT_TIMESTAMP "
                            "WHERE character_id=?1 AND system='home' AND json_valid(data)");
                home.integer(1,engine.id);
                check(!home.next());
                Row more(db,"UPDATE character_state SET data=json_remove(data,'$.nativeCamp'),updated_at=CURRENT_TIMESTAMP "
                            "WHERE character_id=?1 AND system='territories' AND json_valid(data)");
                more.integer(1,engine.id);
                check(!more.next());
                return true;
            });
        } catch (Denied const&) { return false; }
        engine.world.dropCamp(engine.id);
        engine.trades.campGone(camp->second.id());
        engine.clock->camps.erase(camp); // the other players' views follow
        return true;
    }
    void stand(Camp const& camp) {
        if (auto old=engine.clock->camps.find(engine.id); old!=engine.clock->camps.end())
            engine.trades.campGone(old->second.id());
        engine.trades.campStands(camp.id(),camp.tier,camp.stands());
        if (!engine.world.setCamp(engine.id,camp.tier,camp.stands(),camp.turn))
            std::cerr<<"Native camp is not solid, no shapes for tier "<<camp.tier<<'\n';
    }
    static int campTier(Character const& c) {
        auto it=c.trades.find(tradeKey("Camping"));
        return std::clamp(it==c.trades.end() ? 1 : it->second.rank,1,5);
    }

    // The inn and the camp of earlier sessions.
    void keptHomes(SettlementHomes& homes) {
        auto now=engine.world.tick();
        // It reads only inside a transaction.
        auto doc=profileChange(db,[&]{ return previewTravel(db,engine.id,now,"home","null",""); });
        if (!doc) return;
        Row row(db,R"sql(
            SELECT p.key,json_extract(p.value,'$.ref'),json_extract(p.value,'$.position[0]'),
                json_extract(p.value,'$.position[1]'),json_extract(p.value,'$.position[2]'),
                json_extract(p.value,'$.tick'),coalesce(json_extract(p.value,'$.name'),''),
                json_extract(p.value,'$.at[0]'),json_extract(p.value,'$.at[1]'),json_extract(p.value,'$.at[2]'),
                json_extract(t.data,'$.nativeCamp.turn'),json_extract(t.data,'$.nativeCamp.tier'),
                json_extract(t.data,'$.nativeCamp.ref')
            FROM json_each(?1) p LEFT JOIN character_state t ON t.character_id=?2 AND t.system='territories'
            WHERE p.key IN ('inn','camp') AND p.type='object' ORDER BY p.key DESC
        )sql");
        row.bind(1,*doc); row.integer(2,engine.id);
        auto real=[&](int i) { return sqlite3_column_double(row.stmt.get(),i); };
        while (row.next()) {
            auto ref=refOf(row.text(1));
            if (!ref) continue;
            Vec3 place{real(2),real(3),real(4)};
            auto ago=std::clamp<Id>(static_cast<Id>(now)-row.number(5),0,Id{1}<<33);
            auto used=wallNs()-static_cast<std::uint64_t>(ago)*(1'000'000'000ULL/World::ticksPerSecond);
            if (row.text(0)=="inn") {
                homes.inn(*ref,place,row.text(6),used);
                continue;
            }
            auto const& c=engine.state.profiles.at(engine.id);
            bool known=row.text(12)==row.text(1);
            auto tier=known ? row.number(11) : 0;
            Camp camp{*ref,{real(7),real(8),real(9)},known ? real(10) : 0.,
                      tier>=1 && tier<=5 ? static_cast<int>(tier) : campTier(c),c.uuid,engine.world.entity(engine.id).name,used};
            homes.camp(camp,place);
            // It may have stood here since before this login.
            if (auto old=engine.clock->camps.find(engine.id);
                old==engine.clock->camps.end() || old->second.ref!=camp.ref) stand(camp);
            engine.clock->camps[engine.id]=std::move(camp);
        }
    }
#endif

    void validateLease(std::string const& token) const {
        engine.stage="response-authorization";
        engine.auth.recheck();
        check(engine.auth.leased(token));
    }

    bool save(bool active) {
        if (!engine.publishProfile) return engine.checkpoint(active,nullptr,0);
        // Never queue behind a slow write. A leave must drain it before
        // validating the final lease and capturing a newer checkpoint.
        if (!engine.pollSave(!active)) return false;
        int slot{};
        if (!stageProfile(slot)) return false;
        engine.stage=active ? "native-periodic-save" : "native-leave-save";
        return engine.checkpoint(active,db,slot);
    }

    // Brings the staged display profile up to date for a save.
    bool stageProfile(int& slot) {
        // A character selected in the menu or a partially loaded world must
        // never overwrite a playable checkpoint.
        if (!controlled || activation.empty() || lease.empty()) return false;
        validateLease(lease);
        auto const& c=engine.state.profiles.at(engine.id);
        inventory.refresh(db,engine,display);
        display.clientWorld.saveShedVisits(db,engine.trades.storage(),c);
        display.clientWorld.saveShrines(db,c);
        slot=display.hand=="24" ? 24 : display.hand=="25" ? 25 : 0;
        if (!c.inventory.worn.contains(slot)) slot=0;
        {
            Row hand(db,R"sql(
                UPDATE character_state SET data=json_set(data,'$.nativeWeaponSlot',?1)
                WHERE system='loadouts' AND character_id=?2 AND EXISTS(
                    SELECT 1 FROM characters WHERE id=?2 AND uuid=?3 AND owner=?4
                    AND deleted_at IS NULL AND source IS NULL)
            )sql");
            hand.integer(1,slot); hand.integer(2,engine.id);
            hand.bind(3,c.uuid); hand.bind(4,c.owner);
            check(!hand.next() && sqlite3_changes(db)==1 && sqlite3_get_autocommit(db));
        }
        validateLease(lease);
        return true;
    }

    std::string answer(std::string const& kind, Fields const& data, bool profile) {
        auto action=data.find("action");
        std::string_view name=kind;
        if (kind=="exchange" && action!=data.end()) name=action->second.text;
        try {
            auto result=dispatch(kind,data,profile);
            engine.metrics.note(name,!result.starts_with(R"({"error":)"));
            if (kind=="link-enter" || kind=="link-leave") pendingReport=true;
            return result;
        } catch (...) {
            engine.metrics.note(name,false);
            throw;
        }
    }

    std::string dispatch(std::string const& kind, Fields const& data, bool profile) {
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
            std::string_view way=enter ? "enter" : "leave";
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (enter && local && local->services) way="enter-dead";
#endif
            accept(engine.apply(way));
            saved = false;
            std::string status = enter ? (activation.empty()?"entered":"active") : "left";
            if (activation.empty()) {
                engine.metrics.start(engine.world.tick());
                display.live=ClientCombat{};
#ifdef EVERWARD_NATIVE_TRANSPORT
                display.live.bind(db,engine,display,combatFiles ? &*combatFiles : nullptr);
#else
                display.live.bind(db,engine,display);
#endif
#ifdef EVERWARD_NATIVE_TRANSPORT
                if (local && local->services) display.live.replicated=[](CombatId){return false;};
#endif
                display.clientWorld.reset();
                display.craft=ClientCraft{};
                display.journal=ClientQuests{};
                activation = newUuid();
                lease = key.text;
                controlled=false;
                nextSave = Clock::now()+30s;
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
                engine.stage="leave-save";
                auto start=Clock::now();
                saved = save(false);
                if (engine.publishProfile && controlled && !saved)
                    std::cerr<<"Native final save unsafe, retaining previous checkpoint\n";
                engine.metrics.observeTime(SessionMetrics::checkpoint,start);
                if (!engine.disposable) engine.metrics.saved(saved,engine.world.tick());
#ifdef EVERWARD_NATIVE_TRANSPORT
                pendingTicket.clear();
                ++channelVersion;
                engine.nativeCombatStep={};
#endif
                activation.clear();
                lease.clear();
                engine.clock->shown.erase(engine.id);
            }
            std::cerr << "EverwardCore " << status << " at tick " << engine.world.tick()
                      << " with " << engine.state.battle.population.active.size() << " nearby actors.\n";
        } else if (kind=="view") {
            auto& tick = data.at("from_tick");
            accept(data.size()==6 && (tick.type=="null" || (tick.integer() && tick.number>=0)));
            engine.stage="view-step";
            accept(engine.apply("view"));
            engine.stage="view-inventory";
            inventory.refresh(db,engine,display);
            engine.stage="view-journal";
            display.journal.refresh(engine);
            engine.stage="view-combat";
            display.live.refresh(engine,display);
            engine.stage="view-render";
            auto started=Clock::now();
            auto view = engine.view(display);
            engine.metrics.observeTime(SessionMetrics::render,started);
            result << R"({"kind":"snapshot","data":)" << view << '}';
            ++views;
        } else {
            accept(kind=="exchange" && data.size()==7 && data.at("action").type=="text");
            auto& action = data.at("action").text;
            auto& value = data.at("value");
            if (action=="gm") {
                gmtools::Attempt attempt;
                try { result << gm(value,attempt); }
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
                if (!reply && !display.clientWorld.refusal().empty()) {
                    validateLease(key.text);
                    return R"({"error":")"+std::string(display.clientWorld.refusal())+R"("})";
                }
                accept(reply.has_value());
                result << *reply;
            } else if (action=="track" || action=="walk") {
                engine.stage="movement";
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

#ifdef EVERWARD_NATIVE_TRANSPORT
    // A short-lived, single-use local credential pairs one DTLS association
    // with an already-authorized link. A character UUID alone is never proof.
    std::string issueTicket(Fields const& data) {
        accept(!activation.empty() && data.size()==5 && data.at("lease").text==lease &&
               data.at("activation_id").type=="text" && data.at("activation_id").text==activation &&
               data.at("world_id").type=="text" && data.at("world_id").text==display.worldId &&
               data.at("owner").type=="text" && data.at("owner").text==engine.state.profiles.at(engine.id).owner &&
               data.at("version").integer() && data.at("version").number==6);
        validateLease(lease);
        pendingTicket=localChannelTicket();
        ticketUntil=Clock::now()+std::chrono::seconds(20);
        context=static_cast<std::uint8_t>(context%250+1);
        return R"({"ticket":")"+pendingTicket+R"(","expires_in":20,"context":)"+std::to_string(context)+"}";
    }

    // The menu sends only its opaque handle. Construct the private RuntimeLink
    // request from the selected character and the original account lease.
    std::optional<std::string> menu(std::string_view path,std::string const& payload) {
        try {
            auto fields=decode(db,payload);
            accept(local && !local->stopRequested() && fields.size()==1 &&
                   fields.at("session").type=="text" && local->matches(fields.at("session").text));
            auto const& c=engine.state.profiles.at(engine.id);
            Fields args{{"lease",{"text",local->lease}},{"version",{"integer","6",6}},
                        {"owner",{"text",c.owner}},{"world_id",{"text",display.worldId}}};
            validateLease(local->lease);
            if (path=="enter") {
                if (activation.empty()) answer("link-enter",args,false);
                args.emplace("activation_id",Field{"text",activation});
                auto ticket=issueTicket(args);
                local->touch();
                return ticket;
            }
            if (path=="leave" && !activation.empty()) {
                args.emplace("activation_id",Field{"text",activation});
                auto result=answer("link-leave",args,false);
                local->heartbeat(false);
                local->expires=Clock::now()+1s;
                local->handle.clear();
                return result;
            }
        } catch (Denied const&) {
        } catch (std::out_of_range const&) {
        }
        return {};
    }

    // The game asks for its queue ticket to be honoured. The ticket admits one
    // connection, which must register as this character within a minute.
    using Entry=ClientServices::Player::Entry;
    Entry admit(std::string const& ticket,std::string const& uuid) {
        auto const& c=engine.state.profiles.at(engine.id);
        if (uuid!=c.uuid || ticket.empty() || ticket==spentTicket) return Entry::refused;
        try {
            validateLease(local->lease);
            if (activation.empty()) {
                Fields args{{"lease",{"text",local->lease}},{"version",{"integer","6",6}},
                            {"owner",{"text",c.owner}},{"world_id",{"text",display.worldId}}};
                answer("link-enter",args,false);
            }
        } catch (Denied const&) {
            std::cerr<<"Native world entry refused\n";
            return Entry::refused;
        }
        if (pendingTicket!=ticket) {
            pendingTicket=ticket;
            context=static_cast<std::uint8_t>(context%250+1);
        }
        heard=Clock::now();
        ticketUntil=heard+60s;
        return Entry::ready;
    }

    // Probe the current body on demand, never the far side of a correction.
    // A nearby RTree entry alone is not proof of a blocking contact.
    void reportSurface(Vec3 feet,Vec3 target) const {
        auto map=engine.world.map();
        if (!map || !map->scene()) return;
        try {
            auto tick=engine.world.tick();
            std::ostringstream line;
            line.imbue(std::locale::classic());
            line<<std::setprecision(10)<<"Native movement probe tick="<<tick
                <<" feet="<<feet.x<<','<<feet.y<<','<<feet.z
                <<" target="<<target.x<<','<<target.y<<','<<target.z
                <<" terrain="<<map->terrain().height(feet.x,feet.y);
            auto describe=[&](char const* name,Vec3 delta) {
                auto surface=map->scene()->firstSurface(feet,delta,delta.z<0);
                line<<' '<<name<<'=';
                if (!surface) { line<<"none"; return; }
                auto n=surface->normal;
                line<<surface->layer<<'/'<<surface->instance<<'/'<<surface->part
                    <<" model="<<std::quoted(surface->model)<<" normal="<<n.x<<','<<n.y<<','<<n.z;
            };
            double x=target.x-feet.x,y=target.y-feet.y,run=std::hypot(x,y);
            if (run>.001) {
                auto scale=std::min(1.,.35/run);
                describe("forward",{x*scale,y*scale,0});
            }
            describe("support",{0,0,-.05});
            std::cerr<<line.str()<<'\n';
        } catch (std::exception const&) {
            std::cerr<<"Native movement probe unavailable tick="<<engine.world.tick()<<'\n';
        }
    }

    // After each world step, try supported server recovery before asking
    // the game to move back to a known free point.
    void follow() {
        const double ride=engine.riding ? *engine.riding : 0.;
        playerAction.step(engine.world.tick());
        // The keys do their own jumps.
        if (!canTraverse() || (lead && lead->leading())) traversal={};
        else if (traversal.step(engine.world,engine.id,ride)==ClientTraversal::Result::landed) {
            engine.applyMotion("stop");
            motion.landed();
            engine.combat.encounters().refresh();
            auto p=engine.world.body(engine.id).feet;
            std::cerr<<"Native ledge landing tick="<<engine.world.tick()
                     <<" feet="<<p.x<<","<<p.y<<","<<p.z<<'\n';
        }
        auto const& body=engine.world.body(engine.id);
        auto const& jobs=engine.state.battle.work.jobs;
        auto job=jobs.find(engine.id);
        bool gathering=job!=jobs.end() && !job->second.fishing;
        // A led player wades where the camera's body floats.
        bool floats=!(lead && lead->leading()) && engine.world.map()->water(body.feet).swimming;
        auto mode=traversal.mode(body,floats,ride>0);
        if (lead && lead->leading() && !lead->riding() && !lead->latest().grounded)
            mode=lead->swimming() ? ClientMotion::Mode::swimming :
                 lead->latest().velocity.z>0 ? ClientMotion::Mode::jumping : ClientMotion::Mode::falling;
        if (mode!=motion.mode()) {
            constexpr std::string_view names[]{"ground","jump","fall","climb","swim","ride"};
            std::cerr<<"Native movement mode="<<names[static_cast<unsigned>(mode)]
                     <<" tick="<<engine.world.tick()<<" z="<<body.feet.z<<'\n';
        }
        motion.locomotion(mode,ride);
        const bool alive=engine.state.battle.players.at(engine.id).health>0;
        if (alive && !correction && !correctionInFlight) recovery.remember(body);
        auto now=Clock::now();
        auto resolve=[&](ClientMotion::Correction const& detail)->std::optional<Vec3> {
            if (gathering) return {};
            const double pace=ride>0 ? ride : 8.;
            return recovery.resolve(*engine.world.map(),body.feet,detail.target,detail.durationMs*.001,pace);
        };
        if (lead && lead->leading() && (!canTraverse() || correction || correctionInFlight)) endLead("not in control");
        // No news from a player in the air: let the body fall by itself.
        if (lead && lead->leading() && !lead->latest().grounded && engine.world.tick()-placedAt>PlayerCatchUp::stale) endLead("silent");
        bool keysLead=lead && lead->leading();
        bool obstructed=!keysLead && alive && body.blocked && body.grounded && !gathering && !correction && !correctionInFlight;
        auto sliding=motion.walkingRecovery(body.feet,now,obstructed && !body.ceiling && !body.followHeight &&
                                           !display.craft.busy() && ride<=0);
        if (obstructed) {
            if (auto probe=sliding ? sliding : motion.stoppedRecovery(body.feet,now)) {
                if (auto p=resolve(*probe); p && (!sliding || MovementRecovery::visibleWalk(*engine.world.map(),body.feet,*p))) {
                    traversal={};
                    engine.applyMotion("stop");
                    engine.world.move(engine.id,p->x,p->y,p->z);
                    engine.combat.encounters().refresh();
                    motion.recoveredStop();
                    std::cerr<<"Native server body recovered tick="<<engine.world.tick()
                             <<" reason="<<probe->reason<<" gap_m="<<probe->gap<<" feet="<<p->x<<","<<p->y<<","<<p->z<<'\n';
                }
            }
        }
        if (keysLead) {
            // The place the client is told is the place the world uses.
            auto from=body.feet,to=lead->feet();
            double way=std::hypot(to.x-from.x,to.y-from.y);
            if (std::hypot(way,to.z-from.z)>1e-4 || !(body.stature==lead->stature())) {
                traversal={};
                if (std::exchange(steering,false)) engine.applyMotion("stop");
                auto there=[&](Vec3 p) {
                    auto shape=lead->stature();
                    // Right at a solid the full width may not fit.
                    for (double radius:{shape.radius,std::min(shape.radius,Stature{}.radius)}) try {
                        engine.world.move(engine.id,p.x,p.y,p.z,{radius,shape.footing,shape.wades,shape.swims});
                        return true;
                    } catch (std::invalid_argument const&) {}
                    return false;
                };
                bool moved=there(to);
                // A climb takes the feet through the edge of the obstacle. The
                // world holds the body just in front of it until it is over.
                if (!moved && lead->climbing()) for (double back:{.2,.45}) {
                    double x=std::sin(lead->facing())*back,y=-std::cos(lead->facing())*back;
                    if ((moved=there({to.x+x,to.y+y,to.z}))) break;
                }
                if (moved) {
                    ++moves;
                    followedAt=engine.world.tick();
                    if (way>=.05) walkedAt=followedAt;
                } else if (!lead->climbing()) endLead("in a solid");
            }
            // Keeps the follower in agreement for the moment the lead ends.
            (void)catchUp.follow(*engine.world.map(),body,to,placedAt,engine.world.tick());
        } else if (!playerRuntime || !movement.started() || !alive || gathering || correction || correctionInFlight ||
            display.craft.busy() || !motion.accepting(now) || engine.world.map()->water(body.feet).swimming) catchUp.reset();
        else {
            auto const& map=*engine.world.map();
            auto began=Clock::now();
            auto p=catchUp.limited() ? catchUp.step(map,body,movement.feet(),placedAt,engine.world.tick(),ride>0 ? ride : 8.)
                                     : catchUp.follow(map,body,movement.feet(),placedAt,engine.world.tick());
            if (tracePlaces) std::cerr<<"Native follow cost_us="
                <<std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-began).count()<<'\n';
            if (p) {
                auto from=body.feet;
                double way=std::hypot(p->x-from.x,p->y-from.y,p->z-from.z);
                traversal={};
                if (steering || way>1) engine.applyMotion("stop");
                steering=false;
                engine.world.move(engine.id,p->x,p->y,p->z);
                ++moves;
                followedAt=engine.world.tick();
                if (std::hypot(p->x-from.x,p->y-from.y)>=.05) walkedAt=followedAt;
                // A longer way means the body was held somewhere before.
                if (way>1) {
                    engine.combat.encounters().refresh();
                    motion.recoveredStop();
                    std::cerr<<"Native body caught up tick="<<engine.world.tick()<<" from="<<from.x<<","<<from.y<<","<<from.z
                             <<" to="<<p->x<<","<<p->y<<","<<p->z<<'\n';
                }
            }
        }
        if (!alive) raised=false;
        else if (std::exchange(raised,false) || engine.clock->helped.contains(engine.id)) motion.helpedUp();
        auto order=motion.follow(body.feet,alive,now,
                                 body.blocked,gathering,!display.craft.busy(),!body.grounded && body.blocked,
                                 body.grounded && !body.ceiling && !body.followHeight ? engine.world.map() : nullptr);
        if (auto sample=motion.takeStop()) {
            std::cerr<<"Native stop sample tick="<<engine.world.tick()<<" age_ms="<<sample->ageMs
                     <<" xy_m="<<sample->xy<<" dz_m="<<sample->dz<<" gap_m="<<sample->gap
                     <<" grounded="<<body.grounded<<" blocked="<<body.blocked<<'\n';
            logCamera("stop");
        }
        if (order.kind==ClientMotion::Order::correct) { endLead("corrected"); logCamera("correction"); }
        // A goal of the controller would pull against the keys.
        else if (keysLead && order.kind==ClientMotion::Order::track) order={};
        if (order.kind==ClientMotion::Order::correct && motion.lastCorrection().gap>0) {
            auto detail=motion.lastCorrection();
            auto map=engine.world.map();
            auto before=body;
            traversal={};
            reportSurface(body.feet,detail.target);
            engine.applyMotion("stop");
            auto resolved=resolve(detail);
            auto safe=resolved ? resolved : recovery.fallback(*map,before);
            if (safe) {
                engine.world.move(engine.id,safe->x,safe->y,safe->z);
                engine.combat.encounters().refresh();
            }
            if (resolved || !safe) {
                motion.acknowledge();
                order={};
                std::cerr<<(resolved?"Native server body recovered":"Native recovery deferred, no safe destination")
                         <<" tick="<<engine.world.tick()<<" reason="<<detail.reason
                         <<" gap_m="<<detail.gap<<" was_blocked="<<before.blocked
                         <<" was_grounded="<<before.grounded<<" feet="<<body.feet.x<<","<<body.feet.y<<","<<body.feet.z<<'\n';
            } else {
                std::cerr<<"Native fallback tick="<<engine.world.tick()<<" was_blocked="<<before.blocked
                         <<" was_grounded="<<before.grounded<<'\n';
            }
        }
#ifdef _WIN32
        inspectStep(order);
#endif
        if (order.animated && ++animatedSteps%300==1)
            std::cerr<<"Native animation strides="<<animatedSteps<<" tick="<<engine.world.tick()<<'\n';
        if (!body.blocked || order.kind==ClientMotion::Order::correct) heldStrides=0;
        else if (order.kind==ClientMotion::Order::track && ++heldStrides>=10 &&
                 engine.world.tick()-lastSurfaceReport>=2*World::ticksPerSecond) {
            lastSurfaceReport=engine.world.tick();
            reportSurface(body.feet,order.position);
        }
        if (order.kind==ClientMotion::Order::correct) {
            traversal={};
            playerAction.cancel();
            ++correctionCount;
            correctedAt=engine.world.tick();
            correctedFor=motion.lastCorrection().reason;
            // Stop the previous controller goal before ignoring camera
            // input. Otherwise the server keeps walking into the fence
            // during the entire correction and after the client stops.
            auto detail=motion.lastCorrection();
            if (detail.gap==0) engine.applyMotion("stop");
            correction=engine.world.body(engine.id).feet;
            std::cerr<<"Native position corrected at tick "<<engine.world.tick()
                     <<" blocked="<<body.blocked<<" grounded="<<body.grounded
                     <<" x="<<correction->x<<" y="<<correction->y<<" z="<<correction->z
                     <<" reason="<<detail.reason<<" gap_m="<<detail.gap<<" apart_ms="<<detail.durationMs<<'\n';
        } else if (order.kind==ClientMotion::Order::stop) {
            engine.applyMotion("stop");
        } else if (order.kind==ClientMotion::Order::track) {
            std::ostringstream command;
            command.imbue(std::locale::classic());
            command<<"track"<<std::setprecision(std::numeric_limits<double>::max_digits10)
                   <<' '<<order.position.x<<' '<<order.position.y<<' '<<order.position.z;
            bool accepted=engine.applyMotion(command.str());
            engine.metrics.note("track",accepted);
            if (accepted) {
                ++moves; steering=true;
                // The body may stand at its goal for a tick before the next one comes.
                if (std::hypot(order.position.x-body.feet.x,order.position.y-body.feet.y)>=.05) walkedAt=engine.world.tick();
            }
        }
    }

    // The game closed, crashed or returned to its menu.
    void expire(bool stopping=false) {
        if (activation.empty() || (!stopping && Clock::now()-heard<(pendingTicket.empty() ? 20s : 60s))) return;
        Fields args{{"lease",{"text",local->lease}},{"version",{"integer","6",6}},
                    {"owner",{"text",engine.state.profiles.at(engine.id).owner}},
                    {"world_id",{"text",display.worldId}},{"activation_id",{"text",activation}}};
        try { answer("link-leave",args,false); }
        catch (Denied const&) { throw std::runtime_error("Account authorization failed"); }
        local->replicated=false;
        std::cerr<<"Native client left the world\n";
    }

    // After the simulation has put the player somewhere else: nothing from
    // the old place counts any more, and the client loads the new one.
    void relocated(auto& binding) {
        binding.interactions.endConversation(display,binding.entry->entity());
        motion.relocated(Clock::now());
        movement.reset();
        playerAction.cancel();
        traversal={};
        recovery={};
        correctionInFlight=false;
        if (standing && !standing->finished()) standing->restart("travel");
        endLead("travel",false);
        probeAcross={};
#ifdef _WIN32
        inspectorViewTime=0;
        inspectorHeightTick=0;
#endif
        correction.reset();
        binding.arrival.begin(engine.world.body(engine.id).feet);
        binding.combat.relocated();
        std::cerr<<"Native teleport queued tick="<<engine.world.tick()<<'\n';
    }
    void stopRecall(auto& binding,char const* why) {
        binding.recall.stop();
        binding.entry->channelling(*binding.stream,false,engine.state.battle.players.at(engine.id).health>0);
        binding.entry->recallEnded(false);
        std::cerr<<"Native recall ended why="<<why<<" tick="<<engine.world.tick()<<'\n';
    }
    void recall(auto& binding) {
        if (binding.recall.arrived(binding.arrival.pending())) {
            binding.entry->recallEnded(true);
            std::cerr<<"Native recall complete tick="<<engine.world.tick()<<'\n';
        }
        if (!binding.recall.channelling()) return;
        auto next=binding.recall.step(engine.world.tick(),display.live.calm(engine));
        if (next==Recall::Next::wait) return;
        if (next==Recall::Next::stop) return stopRecall(binding,"fight");
        validateLease(lease);
        bool gone=false;
        try {
            gone=profileChange(db,[&]{ return display.live.order(db,engine,display,"travel","text","inn").has_value(); });
        } catch (Denied const&) {}
        if (!gone) return stopRecall(binding,"refused");
        binding.entry->channelling(*binding.stream,false,true);
        binding.recall.away();
        relocated(binding);
    }

    NativeTransport::Channel peer(bool selector) {
        struct Binding {
            Recall recall;
            std::uint64_t version{};
            std::optional<ShedStream> stream;
            std::optional<WorldEntry> entry;
            NativeInteractions interactions;
            std::optional<SettlementPhases> phases;
            SettlementHomes homes;
            Shrines shrines;
            NativeActors actors;
            PlayerViews others;
            CampViews camps;
            NativeCombat combat;
            NativeCommands commands;
            ClientArrival arrival;
            bool pingAnswered{},reported{};
            unsigned entryMessages{};
            Clock::time_point registered{};
        };
        auto binding=std::make_shared<Binding>();
        auto const& uuid=engine.state.profiles.at(engine.id).uuid;
        NativeTransport::Channel channel;
        channel.receive=[this,receiver=StorageReceiver(uuid),binding,selector](std::span<std::uint8_t const> bytes) {
            auto& bound=binding->version;
            if (activation.empty() || lease.empty()) return false;
            if (!bound) {
                if (pendingTicket.empty() || Clock::now()>=ticketUntil) return false;
                if (local && local->services) {
                    if (!registersWith(bytes,pendingTicket,engine.state.profiles.at(engine.id).uuid,display.worldId)) {
                        std::cerr<<"Native world registration refused\n";
                        return false;
                    }
                    spentTicket=pendingTicket;
                    motion={};
                    movement.reset();
                    playerAction={};
                    traversal={};
                    recovery={};
                    correctionInFlight=false;
                    if (standing) standing.emplace();
                    endLead("new session",false);
                    mirror.reset(); mirrored=0;
                    returning=died=gaveUp=false; fell.reset(); lifeBegan=0;
                    faces=0;
                    probeAcross={};
#ifdef _WIN32
                    inspectorViewTime=0;
                    inspectorHeightTick=0;
                    inspectorTarget=inspectorSwing=0;
                    inspectorStarted=inspectorWarned=false;
#endif
                    if (engine.riding) *engine.riding=0;
                    animatedSteps=0;
                    loadMotion(db,motion,engine.trades.directory()/"locomotion.json");
                    correction.reset();
                    binding->registered=Clock::now();
                    std::cerr<<"Native world registration accepted\n";
                } else if (bytes.size()!=pendingTicket.size() ||
                           CRYPTO_memcmp(bytes.data(),pendingTicket.data(),bytes.size())!=0) return false;
                validateLease(lease);
                pendingTicket.clear();
                binding->stream.emplace(context,selector);
                binding->combat.authorize=[this]{ validateLease(lease); };
                if (local && local->services) {
                    binding->actors.load(engine.trades.directory());
                    display.live.replicated=[weak=std::weak_ptr(binding)](CombatId source) {
                        auto current=weak.lock();
                        return current && !current->arrival.pending() && current->entry && current->entry->controlAcknowledged() &&
                               current->actors.delivered(source);
                    };
                }
                auto const& c=engine.state.profiles.at(engine.id);
                auto const& player=engine.world.entity(engine.id);
                auto const& storage=engine.trades.storage();
                auto options=WorldEntryOptions::fromCharacter(c,engine.combat.levels(),
                                                               engine.combat.damage(),storage.equipment());
                // Restore only this profile's progress through the current catalogs.
                if (engine.quests) {
                    auto const& flags=engine.quests->journal().rules().achievements;
                    for (auto const& [index,name]:flags) {
                        if (index==WorldEntryOptions::cutlassAchievement && name==WorldEntryOptions::cutlassName)
                            options.cutlassModal=true;
                        if (c.quests.achievements.contains(name)) options.markAchievement(index);
                    }
                }
                for (auto recipe:c.firstCrafts)
                    options.markAchievement(engine.trades.crafting().recipe(recipe).achievement);
                if (display.clientWorld.hasLore()) {
                    Row lore(db,R"sql(
                        SELECT DISTINCT p.achievement FROM character_state d
                        JOIN characters c ON c.id=d.character_id
                        JOIN json_each(d.data,'$.read') r JOIN client_lore p ON p.page=r.value
                        WHERE d.character_id=?1 AND c.uuid=?2 AND c.owner=?3
                          AND c.deleted_at IS NULL AND c.source IS NULL AND d.system='lore'
                          AND json_extract(d.data,'$.version')=1 AND json_type(d.data,'$.read')='array'
                          AND r.type='text' AND typeof(p.achievement)='integer'
                    )sql");
                    lore.integer(1,engine.id); lore.bind(2,c.uuid); lore.bind(3,c.owner);
                    while (lore.next()) options.markAchievement(lore.number(0));
                }
                constexpr auto modal=WorldEntryOptions::cutlassAchievement;
                std::cerr<<"Native CutlassKeysRetraction mapped="<<options.cutlassModal
                         <<" seen="<<((options.achievements[modal/8]>>(modal%8))&1)<<'\n';
                options.weaponSlot=display.hand=="24"?24:display.hand=="25"?25:-1;
                options.storageCounts=selector;
                Row appearance(db,R"sql(
                    SELECT json_extract(data,'$.appearance.playerGender'),
                           json_extract(data,'$.appearance.playerRace'),
                           json_extract(data,'$.appearance.playerSkinTone'),
                           json_extract(data,'$.appearance.playerHairstyle'),
                           json_extract(data,'$.appearance.playerFacialHair'),
                           json_extract(data,'$.appearance.playerHairColor'),
                           json_extract(data,'$.appearance.playerFacialHairColor'),
                           json_extract(data,'$.appearance.playerEyeColor'),
                           json_extract(data,'$.appearance.playerFaceMark'),
                           json_extract(data,'$.appearance.playerScar'),
                           json_extract(data,'$.appearance.playerTattoo'),
                           json_extract(data,'$.appearance.playerTattooColor'),
                           coalesce(json_extract(data,'$.backstory'),json_extract(data,'$.visuals.backstory'))
                    FROM character_state WHERE character_id=?1 AND system='look' AND json_valid(data)
                )sql");
                appearance.integer(1,engine.id);
                if (appearance.next()) {
                    if (auto story=appearance.text(12); !story.empty()) options.backstory=tradeKey(story);
                    options.hasAppearance=true;
                    for (int i=0;i<static_cast<int>(options.appearance.size());++i) {
                        auto value=appearance.number(i);
                        if (appearance.type(i)!=SQLITE_INTEGER || value<0 || value>255) {
                            options.hasAppearance=false;
                            break;
                        }
                        options.appearance[i]=static_cast<std::uint8_t>(value);
                    }
                }
                if (local) {
                    auth::Writer reader(local->accounts);
                    auto rows=reader.query("SELECT t.account,p.playtime FROM tokens t JOIN account_policy p "
                        "ON p.account=t.account WHERE t.hash=X'"+auth::digestHex(local->token)+"'");
                    check(rows.size()==1);
                    options.account=std::stoull(rows[0].at(0));
                    auto seconds=std::stod(rows[0].at(1));
                    check(seconds>=0 && seconds<1.8e10);
                    options.playedNs=static_cast<std::uint64_t>(seconds*1e9);
                    reader.commit();
                }
                std::uint32_t phase{};
                if (local && local->services) {
                    binding->phases.emplace(engine.trades.directory());
                    phase=binding->phases->at({player.x,player.y,player.z});
                    std::set<std::uint32_t> visited{phase};
                    Row discoveries(db,R"sql(
                        SELECT DISTINCT json_extract(d.value,'$.territory')
                        FROM character_state s, json_each(s.data,'$.discovered') d
                        WHERE s.character_id=?1 AND s.system='territories' AND d.type='object'
                          AND json_type(d.value,'$.territory')='integer'
                          AND json_extract(d.value,'$.territory') BETWEEN 1 AND 65535
                    )sql");
                    discoveries.integer(1,engine.id);
                    while (discoveries.next()) visited.insert(static_cast<std::uint32_t>(discoveries.number(0)));
                    binding->homes.visit(storage,*binding->phases,visited);
                    // A shed visit is not a general territory or travel unlock.
                    Row shedVisits(db,R"sql(
                        SELECT v.value FROM character_state s,json_each(s.data,'$.nativeShedVisits') v
                        WHERE s.character_id=?1 AND s.system='territories' AND v.type='integer'
                          AND v.value BETWEEN 1 AND 65535
                    )sql");
                    shedVisits.integer(1,engine.id);
                    while (shedVisits.next()) visited.insert(static_cast<std::uint32_t>(shedVisits.number(0)));
                    display.clientWorld.visitSheds(storage,*binding->phases,visited);
                    binding->shrines=Shrines(engine.trades.directory());
                    Row found(db,R"sql(
                        SELECT v.value FROM character_state s,json_each(s.data,'$.nativeShrines') v
                        WHERE s.character_id=?1 AND s.system='territories' AND v.type='integer' AND v.value>0
                    )sql");
                    found.integer(1,engine.id);
                    while (found.next())
                        if (auto shrine=binding->shrines.at(static_cast<std::uint64_t>(found.number(0)))) {
                            binding->homes.shrine(shrine->id,shrine->position);
                            display.clientWorld.foundShrine(shrine->id);
                        }
                    keptHomes(binding->homes);
                    options.homes=binding->homes;
                    options.initialStorage=binding->stream->initialDirectory(storage,c,display.clientWorld.stockRules());
                    std::cerr<<"Native settlement phase="<<phase<<" storage destinations="
                             <<(options.initialStorage.empty() ? 0 : storage.destinations().size())
                             <<" item-lists="<<binding->stream->listingCount()
                             <<" directory-bytes="<<options.initialStorage.size()
                             <<" home-points="<<options.homes.points().size()<<'\n';
                }
                // The transport can discard a rejected message. Report the failing
                // stage here without printing profile contents or arbitrary errors.
                auto stage="vitals";
                try {
                    auto hp=engine.state.battle.players.at(engine.id).health;
                    auto cap=engine.combat.maximum(engine.id);
                    if (local) std::cerr<<"Native entry vitals hp="<<hp<<" cap="<<cap
                                        <<" bag="<<c.inventory.bag.size()<<" worn="<<c.inventory.worn.size()
                                        <<" slot="<<options.weaponSlot<<" context="<<unsigned(context)<<'\n';
                    if (local && local->services && engine.riding) {
                        stage="riding";
                        loadRidingProfile(db,c,engine.trades.directory(),options);
                    }
                    stage="snapshot";
                    binding->entry.emplace(display.worldId,c,player.name,std::array<double,3>{player.x,player.y,player.z},
                        hp,cap,context,static_cast<std::uint32_t>(now()),phase,options);
                    if (auto camp=engine.clock->camps.find(engine.id); camp!=engine.clock->camps.end())
                        binding->entry->ownCamp(camp->second,0);
                } catch (std::exception const& error) {
                    std::string_view what=error.what();
                    auto reason=what=="Invalid world entry state" ? "state" :
                        what=="Invalid world entry identifier" ? "identifier" :
                        what=="Invalid weapon progress" ? "mastery" :
                        what=="Item flags outside world entry format" ? "item-flags" :
                        what=="Local world queue unavailable" ? "query" : "other";
                    if (local) std::cerr<<"Native entry failed stage="<<stage<<" reason="<<reason<<'\n';
                    throw;
                }
                if (local) local->replicated=false;
                bound=++channelVersion;
                if (local) std::cerr<<"Native entry prepared riding="<<(binding->entry->ride.rules().valid() ? 1 : 0)
                    <<" riding_rank="<<options.ridingSkill.rank<<" selected_mount="<<options.ownedMount(c)
                    <<" elapsed_ms="<<std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-binding->registered).count()<<'\n';
                if (local && local->services) {
                    engine.nativeCombatStep=[this,weak=std::weak_ptr(binding)] {
                        auto current=weak.lock();
                        if (!current || current->version!=channelVersion || !current->reported ||
                            !controlled || lease.empty() || activation.empty() || !local->inWorld()) return;
                        if (!current->arrival.pending())
                            current->combat.step(db,engine,display,*current->entry,current->actors);
#ifdef _WIN32
                        if (inspecting()) {
                            inspectorTarget=current->combat.debugMark(current->actors,engine.world.tick());
                            inspectorSwing=current->combat.debugSwing();
                        }
#endif
                        current->combat.advanceEffects(consumables,db,engine,display,*current->entry,inventory);
                        auto& ride=current->entry->ride;
                        ride.step(engine.world.tick(),engine.state.battle.players.at(engine.id).health>0);
                        if (engine.riding) *engine.riding=ride.speed();
                        // The session invokes this hook once per simulation
                        // step, including all steps in a catch-up batch.
                        if (!current->arrival.pending()) follow();
                    };
                }
                return true;
            }
            if (bound!=channelVersion) return false;
            if (binding->entry->pong(bytes)) {
                if (local && !binding->pingAnswered) std::cerr<<"Native ping answered\n";
                binding->pingAnswered=true;
                if (local) local->active();
                return true;
            }
            // Delivery ACK only. No unimplemented intent may mutate state, and
            // none is served before the entry is complete.
            bool answered=binding->entry->answered(), addressed=binding->entry->addressed(bytes);
            if (local && !answered && addressed)
                std::cerr<<"Native player answered after "<<binding->entry->copies()<<" copies of its record\n";
            if (!binding->entry->finished()) return addressed;
            if (addressed) {
                if (local && local->services && engine.riding && binding->entry->completeRide(
                        bytes,engine.world.tick(),canTraverse() && !binding->arrival.pending())) {
                    *engine.riding=binding->entry->ride.speed();
                    return true;
                }
                auto result=binding->entry->gear(bytes,engine.state.profiles.at(engine.id),
                    [&](std::string_view verb,std::string const& value) {
                        validateLease(lease);
                        bool ok;
                        try {
                            ok=inventory.order(db,engine,display,verb,"object",value).has_value();
                        } catch (std::exception const&) {
                            std::cerr<<"Native gear order failed at "<<engine.stage<<" sqlite="<<sqlite3_errcode(db)<<"\n";
                            throw;
                        }
                        std::cerr<<"Native gear "<<verb<<(ok ? " accepted" : " refused")<<'\n';
                        return ok;
                    });
                if (result) return *result;
            }
            if (addressed && bytes.size()>=44 && (bytes[26]&0xc0)==0x80) {
                auto kind=(bytes[26]&63)|(bytes[27]<<6);
                if (kind==1291 && local && local->services && controlled && binding->reported) {
                    auto& commands=binding->commands;
                    auto entity=binding->entry->entity();
                    auto line=NativeCommands::parse(bytes,entity);
                    if (line.empty()) return true;
                    validateLease(lease);
                    gmtools::Attempt attempt;
                    if (!commands.ready()) {
                        attempt.command=gmtools::identify(gmtools::canonical(line.substr(1)));
                        attempt.issue=gmtools::Issue::busy;
                        commands.reply(entity,attempt.message());
                        engine.metrics.note("gm",false);
                        std::cerr<<"Native GM command "<<attempt.diagnostic()<<" tick="<<engine.world.tick()<<'\n';
                        return true;
                    }
                    auto const& bag=engine.state.profiles.at(engine.id).inventory;
                    auto before=bag;
                    auto warps=display.warps;
                    std::string reply;
                    try {
                        auto result=gm(Field{"text",std::move(line)},attempt);
                        Row message(db,"SELECT json_extract(?1,'$.message')");
                        message.bind(1,result);
                        check(message.next());
                        reply=message.text(0);
                    } catch (Denied const&) {
                        if (attempt.issue==gmtools::Issue::none) attempt.issue=gmtools::Issue::usage;
                        reply=attempt.message();
                    } catch (std::invalid_argument const&) {
                        attempt.issue=attempt.command.name=="additem" ? gmtools::Issue::inventory : gmtools::Issue::usage;
                        reply=attempt.message();
                    }
                    if (before!=bag) {
                        for (auto const& [slot,item]:bag.worn)
                            if (!before.worn.contains(slot) || before.worn.at(slot)!=item)
                                binding->entry->wornChanged(slot);
                        NativeInteractions::refresh(db,engine,display,inventory,*binding->entry,before);
                    }
                    if (display.warps!=warps) {
                        if (binding->recall.channelling()) stopRecall(*binding,"teleport");
                        relocated(*binding);
                    }
                    commands.reply(entity,reply);
                    engine.metrics.note("gm",attempt.issue==gmtools::Issue::none);
                    std::cerr<<"Native GM command "<<attempt.diagnostic()<<" tick="<<engine.world.tick()<<'\n';
                    return true;
                }
                if (kind==2297 && local && local->services && controlled && binding->entry->areaEntered(bytes)) {
                    // A shrine has an area of its own. The one recorded find
                    // came 16 m from it.
                    auto shrine=binding->shrines.nearest(engine.world.body(engine.id).feet,40);
                    if (shrine && binding->homes.shrine(shrine->id,shrine->position)) {
                        display.clientWorld.foundShrine(shrine->id);
                        binding->entry->homePoint(binding->homes,binding->homes.points().size()-1);
                        std::cerr<<"Native shrine found id="<<shrine->id<<" home-points="<<binding->homes.points().size()<<'\n';
                    }
                    return true;
                }
                if ((kind==6701 || kind==6782) && controlled) {
                    if (!binding->entry->recallCancelled(bytes)) return false;
                    if (binding->recall.channelling()) stopRecall(*binding,"client");
                    return true;
                }
                if (kind==3713 && controlled) {
                    auto inn=binding->entry->recallRequest(bytes);
                    if (!inn) return false;
                    if (binding->recall.channelling() || binding->arrival.pending()) return true;
                    validateLease(lease);
                    bool ready=false;
                    // Towns and shrines are no goals yet.
                    try { ready=*inn && profileChange(db,[&]{ return display.live.canRecall(db,engine); }); }
                    catch (Denied const&) {}
                    std::cerr<<"Native recall "<<(ready ? "begun" : "refused")<<" inn="<<*inn
                             <<" calm="<<display.live.calm(engine)<<" tick="<<engine.world.tick()<<'\n';
                    if (ready && binding->recall.begin(engine.world.tick())) binding->entry->channelling(*binding->stream,true,true);
                    else binding->entry->recallEnded(false);
                    return true;
                }
                if (kind==2236 && controlled) {
                    auto order=binding->entry->campRequest(bytes);
                    if (!order) return false;
                    validateLease(lease);
                    auto camp=makeCamp(*order);
                    std::cerr<<"Native camp "<<(camp ? "placed" : "refused")<<" blueprint="<<order->blueprint
                             <<" tier="<<(camp ? camp->tier : order->tier())<<" tick="<<engine.world.tick()<<'\n';
                    if (!camp) return true; // what the original says to a refusal was never recorded
                    auto index=binding->homes.camp(*camp,engine.world.body(engine.id).feet);
                    binding->entry->campPlaced(*order);
                    binding->entry->homePoint(binding->homes,index);
                    binding->entry->ownCamp(*camp,camp->made+60'000'000'000ULL);
                    return true;
                }
                if (kind==721 && controlled) {
                    if (!binding->entry->campPacking(bytes)) return false;
                    validateLease(lease);
                    bool packed=packCamp();
                    std::cerr<<"Native camp "<<(packed ? "packed up" : "stays")<<" component="<<std::hex;
                    for (auto b:bytes.subspan(28,8)) std::cerr<<unsigned(b)<<'.';
                    std::cerr<<std::dec<<" tick="<<engine.world.tick()<<'\n';
                    if (auto gap=packed ? binding->homes.noCamp() : std::nullopt)
                        binding->entry->campPacked(binding->homes,*gap);
                    return true;
                }
                if ((kind==1938 || kind==373) && controlled) {
                    auto wanted=binding->entry->respawnRequest(bytes);
                    if (!wanted) return false;
                    validateLease(lease);
                    if (!binding->entry->dead()) {
                        std::cerr<<"Native respawn request ignored, the player is not dead\n";
                        return true;
                    }
                    auto index=binding->homes.find(*wanted);
                    auto shrine=binding->shrines.nearest(engine.world.body(engine.id).feet);
                    char const* where="chosen";
                    bool back=index && display.live.respawnAt(engine,display,binding->homes.points()[*index].place);
                    if (back) {
                        binding->homes.use(*index);
                        binding->entry->homePoint(binding->homes,*index,true);
                    } else {
                        where="nearest shrine";
                        back=shrine && display.live.respawnAt(engine,display,shrine->position);
                    }
                    if (!back) {
                        where="home";
                        back=display.live.respawnAt(engine,display,engine.state.battle.players.at(engine.id).home);
                    }
                    auto const& feet=engine.world.body(engine.id).feet;
                    std::cerr<<"Native respawn "<<(back ? where : "has no place")<<" known="<<index.has_value()
                             <<" tick="<<engine.world.tick()<<" x="<<feet.x<<" y="<<feet.y<<" z="<<feet.z<<'\n';
                    return true;
                }
                if (kind==2473 || kind==387 || kind==2617 || kind==3970 || kind==5929 ||
                    kind==2997 || kind==2999 || kind==7044 || kind==7039 ||
                    kind==3772 || kind==794 || kind==3836 ||
                    kind==2709 || kind==1458 || kind==3158 || kind==5397) {
                    validateLease(lease);
                    if (kind==2617 || kind==5929) {
                        if (binding->entry->milestone(bytes,engine.state.profiles.at(engine.id),*binding->stream))
                            std::cerr<<"Native CutlassKeysRetraction screen acknowledged\n";
                        if (kind==5929) return true;
                    }
                    std::optional<Inventory> before;
                    if (kind==794 || kind==3836 || kind==3772 || kind==5397 ||
                        (kind==2617 && !engine.state.profiles.at(engine.id).quests.active.empty()))
                        before=engine.state.profiles.at(engine.id).inventory;
                    if (binding->interactions.request(db,engine,display,*binding->entry,*binding->stream,bytes)) {
                        if (before && *before!=engine.state.profiles.at(engine.id).inventory)
                            NativeInteractions::refresh(db,engine,display,inventory,*binding->entry,*before);
                        return true;
                    }
                }
            }
            auto message=receiver.decode(bytes);
            if (!message) return addressed;
            validateLease(lease);
            auto& client=display.clientWorld;
            auto const& selection=client.shedSelection();
            // A recognized, authenticated order can fail a gameplay rule.
            // Consume it once even on refusal, so reliable retries cannot
            // repeat a stale order after the player changes settlements.
            auto refuse=[&](char const* reason) {
                std::cerr<<"Native storage request refused reason="<<reason<<'\n';
                engine.metrics.note(message->kind==StorageMessage::select ? "storage-view" : "deposit",false);
                binding->stream->invalidate();
                return true;
            };
            if (selection.physical().empty()) return refuse("no open shed");
            auto const& character=engine.state.profiles.at(engine.id);
            std::string action, value;
            if (message->kind==StorageMessage::select) {
                client.beginShedView();
                if (!engine.trades.storage().destinations().contains(message->key))
                    return refuse("unknown destination");
                action="storage-view";
                value=R"({"settlement":")"+message->key+R"("})";
            } else if (message->kind==StorageMessage::depositClass || message->kind==StorageMessage::withdrawClass) {
                if (!selection.canTransfer()) return refuse("read-only destination");
                action=message->kind==StorageMessage::depositClass ? "deposit-class" : "withdraw-class";
                value=R"({"class":")"+message->key+R"("})";
            } else {
                if (!selection.canTransfer()) return refuse("read-only destination");
                auto items=&character.inventory.bag;
                if (message->kind==StorageMessage::withdraw) {
                    auto found=character.storage.find(selection.shown());
                    if (found==character.storage.end()) return refuse("empty shed");
                    items=&found->second;
                    action="withdraw";
                } else action="deposit";
                auto item=std::find_if(items->begin(),items->end(),[&](auto const& entry) {
                    return entry.second.instance==message->key;
                });
                if (item==items->end() || message->count>item->second.count) return refuse("stack unavailable");
                value=R"({"slot":)"+std::to_string(item->first)+R"(,"count":)"+std::to_string(message->count)+
                      R"(,"instance":")"+message->key+R"("})";
            }
            // Keep the same reach, life, eligibility and transfer limits as
            // the normal gateway. No client quantity or cached slot is trusted.
            auto before=character.inventory;
            auto success=client.act(engine,action,"object",0,db,value).has_value();
            if (success && action!="storage-view") {
                NativeInteractions::refresh(db,engine,display,inventory,*binding->entry,before);
                binding->interactions.storageChanged();
            }
            std::cerr<<"Native "<<action<<(success ? " accepted" : " refused");
            if (message->kind==StorageMessage::select) {
                auto const& places=engine.trades.storage().destinations();
                auto it=places.find(message->key);
                std::cerr<<" territory="<<(it==places.end() ? 0 : it->second.territory)
                         <<" local="<<(selection.physical()==message->key);
            }
            std::cerr<<'\n';
            engine.metrics.note(action,success);
            binding->stream->invalidate();
            return true;
        };
        channel.input=[this,binding](std::span<std::uint8_t const> bytes) {
            if (!binding->version || binding->version!=channelVersion || activation.empty() || lease.empty())
                return false;
            auto& entry=*binding->entry;
            bool positioned=entry.positioned(), released=entry.controlAcknowledged();
            if (!entry.input(bytes)) return false;
            if (!positioned && entry.positioned())
                std::cerr<<"Native first positional input at tick "<<engine.world.tick()<<'\n';
            if (!released && entry.controlAcknowledged())
                std::cerr<<"Native control release acknowledged at tick "<<engine.world.tick()<<'\n';
            if (local) local->active();
            if (local && local->services) {
                if (binding->arrival.pending()) {
                    if (binding->arrival.confirm(entry.views(),Clock::now()))
                        std::cerr<<"Native teleport destination confirmed tick="<<engine.world.tick()<<'\n';
                    // The arrival batch can include actions from before the warp.
                    return true;
                }
                auto family=entry.locomotion(engine.state.profiles.at(engine.id));
                motion.selectFamily(family);
                if (playerRuntime) if (auto push=entry.takePush(); push>0) movement.push(push);
                auto placed=placeViews(entry);
                if (binding->reported) showSelf(entry);
                motion.report(placed,engine.world.body(engine.id).feet,Clock::now());
                if (standing) probeInput(entry);
#ifdef _WIN32
                if (!placed.empty()) {
                    inspectorView=placed.back();
                    inspectorViewTime=GetTickCount64();
                }
#endif
                if (entry.controlAcknowledged() && binding->reported) {
                    if (!controlled) {
                        controlled=true;
                        saves.start(Clock::now(),changes());
                    }
                    std::size_t report=0;
                    for (auto const& frame:entry.inputs()) {
                        auto const view=report<placed.size() ? placed[report] : frame.view();
                        ++report;
                        if (engine.state.battle.players.at(engine.id).health<=0) break;
                        binding->interactions.key(frame.interacts(),engine.world.tick());
                        if (binding->recall.channelling() && frame.player().moving()) stopRecall(*binding,"step");
                        if (engine.riding) {
                            entry.riderInput(frame,engine.world.tick(),canTraverse());
                            *engine.riding=entry.ride.speed();
                        }
                        if (canTraverse() && !(report<=ledViews.size() && ledViews[report-1])) {
                            auto const& body=engine.world.body(engine.id);
                            auto feet=motion.place(view);
                            if (traversal.observe(frame,feet,body,engine.world.tick(),engine.riding && *engine.riding>0)) {
                                std::cerr<<"Native traversal start tick="<<engine.world.tick()
                                         <<" kind="<<(frame.ledge?int(frame.ledge->kind):-1)<<" z="<<body.feet.z;
                                if (frame.ledge) std::cerr<<" edge="<<frame.ledge->point.x<<","
                                    <<frame.ledge->point.y<<","<<frame.ledge->point.z;
                                std::cerr<<'\n';
                            }
                        } else traversal={};
                        entry.weapon(frame,engine.state.profiles.at(engine.id),display.hand,[&](int slot){
                            validateLease(lease);
                            bool ok=display.live.order(db,engine,display,"wield","integer",std::to_string(slot)).has_value();
                            std::cerr<<"Native weapon slot "<<slot<<(ok ? " selected" : " refused")<<'\n';
                            return ok;
                        });
                        int quick=NativeEffects::quick(frame);
                        if (quick>=0 && entry.controlAcknowledged() && !entry.holdingTool() && !display.craft.busy()) {
                            validateLease(lease);
                            auto ok=binding->combat.effects.begin(consumables,engine.state.profiles.at(engine.id),
                                engine.state.battle.players.at(engine.id),static_cast<CombatId>(engine.world.tick()),quick);
                            std::cerr<<"Native quick slot "<<quick<<(ok ? " started" : " refused")<<'\n';
                        }
                        binding->combat.input(db,engine,display,entry,frame,binding->actors);
                        if (playerRuntime) binding->combat.publishWindow(playerAction);
                    }
                    for (auto const& action:entry.interactions()) {
                        if (action.kind!=14 && action.kind!=26 && action.kind!=20 && action.kind!=63 &&
                            action.kind!=70 && action.kind!=18 && action.kind!=HelpUp::kind) continue;
                        validateLease(lease);
                        if (action.kind==18) {
                            if (!binding->interactions.checksIn(action)) continue;
                            auto name=checkIn(action);
                            binding->interactions.checkedInAt(entry.entity(),action,name.has_value());
                            std::cerr<<"Native inn check-in "<<(name ? "accepted" : "refused")<<" label="<<action.label
                                     <<" tick="<<engine.world.tick()<<'\n';
                            if (!name) continue;
                            HomeRef ref;
                            std::copy_n(action.key.begin(),ref.size(),ref.begin());
                            entry.homePoint(binding->homes,binding->homes.inn(ref,engine.world.body(engine.id).feet,
                                                                            *name,wallNs()));
                            continue;
                        }
                        std::optional<Inventory> before;
                        if (action.kind==63 || (action.kind==20 && !engine.state.profiles.at(engine.id).quests.active.empty()))
                            before=engine.state.profiles.at(engine.id).inventory;
                        binding->interactions.commit(db,engine,display,entry,*binding->stream,binding->actors,action);
                        if (before && *before!=engine.state.profiles.at(engine.id).inventory)
                            NativeInteractions::refresh(db,engine,display,inventory,entry,*before);
                    }
                    binding->interactions.held(display,entry.heldInteraction());
                }
            }
            return true;
        };
        channel.heard=[this,binding] {
            if (binding->version && binding->version==channelVersion) heard=Clock::now();
        };
        channel.authorized=[this,binding] {
            // The gateway heartbeat rechecks the lease. A replacement binding,
            // leave or disconnect must never inherit another stream's retries.
            return binding->version && binding->version==channelVersion && !activation.empty() && !lease.empty();
        };
        channel.streaming=[binding]{return binding->reported;};
        channel.next=[this,binding]() -> NativeTransport::Packet {
            // The transport does not pull again until an exclusive creation
            // bundle is acknowledged. Regular movement remains pipelined.
            if (correctionInFlight) {
                correctionInFlight=false;
                motion.acknowledge();
                movement.reset();
                std::cerr<<"Native correction acknowledged tick="<<engine.world.tick()<<'\n';
                // Any other correction moves the player off the agreed place.
                if (standing && standing->wantsAnchor() && (probeAcross.x || probeAcross.y)) standing->anchored(engine.world.body(engine.id).feet,probeAcross);
                else if (standing && !standing->finished()) standing->restart("corrected");
                probeAcross={};
                if (standing) binding->entry->answer(standing->reply());
            }
            binding->actors.acknowledge();
            binding->combat.acknowledgeImpact(engine.world.tick());
            if (binding->arrival.acknowledge(Clock::now()))
                std::cerr<<"Native teleport position acknowledged tick="<<engine.world.tick()<<'\n';
            {
                auto packet=binding->entry->next(binding->pingAnswered);
                if (!packet.bytes.empty()) {
                    validateLease(lease);
                    if (local && ++binding->entryMessages<=10)
                        std::cerr<<"Native entry queued message="<<binding->entryMessages
                                 <<" bytes="<<packet.bytes.size()<<" ping="<<binding->pingAnswered<<'\n';
                    return NativeTransport::Packet{packet.channel,std::move(packet.bytes)};
                }
                if (!binding->entry->finished()) return NativeTransport::Packet{};
            }
            if (!binding->reported) {
                // Entry is exclusive until this callback observes its final
                // ACK. Only following state runs can overlap.
                binding->reported=true;
                if (local) {
                    local->replicated=true;
                    local->active();
                }
                std::cerr<<"Native initial replication acknowledged at tick "<<engine.world.tick()<<'\n';
                if (local && local->services) {
                    auto initial=binding->interactions.initialTowns(engine.trades.storage(),
                        engine.world.body(engine.id).feet,*binding->stream,display.worldId);
                    if (!initial.bytes.empty()) return initial;
                }
            }
            auto& client=display.clientWorld;
            auto& entry=*binding->entry;
            auto& stream=*binding->stream;
            mourn(entry,binding->actors);
            if (std::exchange(returning,entry.returning()) && !returning)
                std::cerr<<"Native return from death acknowledged tick="<<engine.world.tick()<<'\n';
            if (lead) {
                if (lead->leading() && entry.animating()) endLead("server animation");
                if (lead->leading() && correction) endLead("corrected");
                entry.answer(lead->reply());
            }
            if (auto const* map=engine.world.map()) {
                // Where the keys led to, which the camera's body trails.
                auto feet=lead && lead->leading() ? lead->feet() : engine.world.body(engine.id).feet;
                entry.waterDepth(map->water(feet).depthStep(feet));
            }
            // The map around the player, when it is another one than before.
            auto cells=[&]() -> std::optional<NativeTransport::Packet> {
                if (!local || !local->services || !binding->phases) return {};
                auto feet=engine.world.body(engine.id).feet;
                auto phase=binding->phases->at(feet);
                auto update=entry.phase(feet,phase);
                if (update.bytes.empty()) return {};
                if (phase) client.visitSheds(engine.trades.storage(),*binding->phases,{phase});
                auto known=binding->homes.points().size();
                if (phase && binding->homes.visit(engine.trades.storage(),*binding->phases,{phase}))
                    for (;known<binding->homes.points().size();++known) entry.homePoint(binding->homes,known);
                std::cerr<<"Native map cells changed, settlement phase="<<phase<<'\n';
                return NativeTransport::Packet{update.channel,std::move(update.bytes),true};
            };
            // Somebody who returns far away needs the place before the body.
            if (correction && entry.controlAcknowledged() && entry.fallen())
                if (auto update=cells()) return std::move(*update);
            if (correction && entry.controlAcknowledged()) {
                // Keep this migration separate from the pipelined state
                // stream. The next pull is the ACK barrier for this packet.
                entry.place(*correction);
                auto migration=entry.tick(stream,engine.state.battle.players.at(engine.id).health);
                if (migration.channel==1 && !migration.bytes.empty()) {
                    recovery.sent(*correction);
                    correction.reset();
                    correctionInFlight=true;
                    std::cerr<<"Native correction submitted tick="<<engine.world.tick()<<'\n';
                }
                return {migration.channel,std::move(migration.bytes),true};
            }
            client.validateShed(engine.world,engine.trades,engine.state,engine.id);
            if (local && local->services && entry.controlAcknowledged()) {
                auto feet=engine.world.body(engine.id).feet;
                entry.progressUpdate(stream,engine.state.profiles.at(engine.id));
                entry.riderUpdate(stream,engine.world.tick());
                if (binding->commands.busy()) return {0,binding->commands.take(),true};
                if (binding->arrival.takeNotice()) {
                    auto notice=entry.teleportNotice();
                    return {notice.channel,std::move(notice.bytes),true};
                }
                if (auto update=cells()) return std::move(*update);
                // Phase and position are exclusive runs. Keep the ping above
                // alive while the game is still loading the destination.
                auto& arrival=binding->arrival;
                if (arrival.expire(Clock::now()))
                    std::cerr<<"Native teleport load timed out without camera confirmation tick="<<engine.world.tick()<<'\n';
                if (arrival.pending()) {
                    if (!arrival.queued()) return {};
                    entry.place(arrival.destination());
                    auto migration=entry.tick(stream,engine.state.battle.players.at(engine.id).health);
                    if (migration.channel==1 && !migration.bytes.empty()) {
                        arrival.sent();
                        std::cerr<<"Native teleport position sent tick="<<engine.world.tick()<<'\n';
                    }
                    return {migration.channel,std::move(migration.bytes),true};
                }
                binding->combat.turned(lead ? std::optional(lead->turnedTo()) : std::nullopt);
                recall(*binding);
                if (arrival.pending()) return {}; // on the way from here on
                binding->combat.tick(db,engine,display,entry,stream,binding->actors,consumables);
                auto events=binding->combat.events();
                if (!events.empty()) return {0,std::move(events)};
                // Never strand a reaction behind station scans or gear
                // updates. Keep its pose and recoil in one ordered record.
                if (stream.updates.contains(1,31)) {
                    // A push the keys know nothing about. Pulling the player back
                    // would cancel it, so the camera leads until the next rest.
                    if (lead) { endLead("hit"); entry.answer({}); }
                    auto hit=entry.tick(stream,engine.state.battle.players.at(engine.id).health);
                    if (!stream.updates.contains(1,31)) {
                        binding->combat.impactSubmitted();
                        (void)binding->actors.submitted(stream);
                    }
                    return {hit.channel,std::move(hit.bytes),true};
                }
                auto interaction=binding->interactions.next(db,engine,display,inventory,entry,stream);
                if (!interaction.bytes.empty()) return interaction;
                binding->actors.update(stream,engine.world,engine.combat,engine.state.battle,engine.id,display.worldId);
                binding->others.update(stream,engine.id,engine.world.body(engine.id).feet,engine.clock->shown);
                binding->camps.update(stream,engine.world.body(engine.id).feet,engine.clock->camps);
                if (auto removed=stream.removals(); !removed.empty()) return {1,std::move(removed),true};
            }
            auto gear=binding->entry->gearUpdate(*binding->stream,engine.state.profiles.at(engine.id),
                                                  engine.trades.storage().equipment(),display.hand);
            if (!gear.bytes.empty()) return {gear.channel,std::move(gear.bytes)};
            showLook(entry);
            if (local && local->services && entry.controlAcknowledged())
                binding->combat.publishTimers(engine,display,stream,consumables);
            auto tick=binding->entry->tick(*binding->stream,engine.state.battle.players.at(engine.id).health);
            if (!tick.bytes.empty()) {
                bool births=tick.channel==1 && binding->actors.submitted(stream);
                return {tick.channel,std::move(tick.bytes),births};
            }
            auto const& character=engine.state.profiles.at(engine.id);
            auto bytes=binding->stream->next(engine.trades.storage(),character,client.shedSelection(),
                                             client.stockRules(),client.storageBonus());
            if (!bytes.empty()) validateLease(lease);
            return {1,std::move(bytes),true};
        };
        return channel;
    }

    // Direct mode never polls the command queue. Both transports go through
    // answer(), including the owner, activation and per-operation lease checks.
    std::optional<std::string> request(std::string_view path,std::string const& payload) {
        try {
            auto split=path.find('/');
            accept(split!=path.npos && path.substr(0,split)==std::to_string(engine.id));
            auto kind=path.substr(split+1);
            accept(kind=="link-enter" || kind=="view" || kind=="exchange" || kind=="link-leave" ||
                   kind=="preference" || kind=="character" || kind=="register");
            auto fields=decode(db,payload);
            auto const& token=fields.at("lease");
            accept(token.type=="text" && engine.auth.leased(token.text));
            if (kind=="register") return issueTicket(fields);
            if (kind=="character") {
                accept(fields.size()==1);
                engine.auth.recheck();
                auto const& character=engine.state.profiles.at(engine.id);
                std::ostringstream reply;
                reply << R"({"version":6,"instance":)" << engine.id << R"(,"owner":)" << std::quoted(character.owner)
                      << R"(,"name":)" << std::quoted(engine.world.entity(engine.id).name)
                      << R"(,"character_id":)" << std::quoted(character.uuid)
                      << R"(,"world_id":)" << std::quoted(display.worldId) << '}';
                return reply.str();
            }
            // Acquire the same profile write lock used by the queue. Do not
            // publish a response until its transaction has committed.
            execute(db,"BEGIN IMMEDIATE");
            try {
                engine.stage="network-request";
                auto reply=answer(std::string(kind),fields,kind=="preference");
                execute(db,"COMMIT");
                return reply;
            } catch (...) {
                execute(db,"ROLLBACK");
                throw;
            }
        } catch (Denied const&) {
            return {};
        } catch (std::out_of_range const&) {
            return {};
        }
    }
#endif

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
                engine.stage="request";
                reply = answer(job.kind,fields,job.profile);
            } catch (Denied const&) {
                // Refuse one request without reflecting any untrusted payload.
            } catch (std::out_of_range const&) {
                // Missing required payload field.
            }
            engine.stage="reply-prepare";
            Row update(db,job.profile ?
                "UPDATE local_profile_requests SET result=?1 WHERE rowid=?2 AND result IS NULL AND expires>=?3" :
                "UPDATE local_collision_requests SET result=?1 WHERE rowid=?2 AND result IS NULL AND expires>=?3");
            update.bind(1,reply);
            update.integer(2,job.row);
            update.timestamp(3);
            engine.stage="reply-publish";
            check(!update.next() && sqlite3_changes(db)==1);
        }
        execute(db,"COMMIT");
    }
};
} // namespace

#ifdef EVERWARD_NATIVE_TRANSPORT
void loadRidingProfile(sqlite3* db,Character const& c,std::filesystem::path const& directory,
                       WorldEntryOptions& options) {
    options.mountId=importedProgress::mountId(c);
    // Riding has its own movement table. Keep the original skill and XP for
    // display even when its rank exceeds the last movement row.
    static_assert(tradeKey("Riding")==3101702780u);
    Row row(db,R"sql(
        SELECT json_extract(s.data,'$.progress."3101702780"[0]'),
               json_extract(s.data,'$.progress."3101702780"[1]')
        FROM character_state s JOIN characters ch ON ch.id=s.character_id
        WHERE ch.id=?1 AND ch.uuid=?2 AND ch.owner=?3 AND ch.deleted_at IS NULL AND ch.source IS NULL
          AND s.system='tradeskill' AND json_valid(s.data)
    )sql");
    row.integer(1,c.id);
    row.bind(2,c.uuid);
    row.bind(3,c.owner);
    if (!row.next() || row.type(0)!=SQLITE_INTEGER || row.type(1)!=SQLITE_INTEGER ||
        row.number(0)<0 || row.number(0)>65535 || row.number(1)<0) return;
    TradeProgress skill{static_cast<int>(row.number(0)),row.number(1)};
    if (row.next()) return;
    options.ridingSkill=skill;
    auto rank=std::min(200,skill.rank);
    auto path=(std::filesystem::absolute(directory)/
        "../../../data/datasheets/sharedassets/springboardentitites/datatables/mounts/javelindata_mount_movement.json").lexically_normal();
    std::ifstream input(path,std::ios::binary);
    if (!input || std::filesystem::file_size(path)>4*1024*1024) return;
    std::string doc(std::istreambuf_iterator<char>{input},{});
    Row spec(db,R"sql(SELECT json_extract(value,'$.OnRoadMaxSpeed'),json_extract(value,'$.DashSpeedScaler'),
            json_extract(value,'$.StaminaMax'),json_extract(value,'$.StaminaRegenRate'),
            json_extract(value,'$.StaminaDrainRate'),json_extract(value,'$.OffRoadMaxSpeed')
        FROM json_each(CASE WHEN json_valid(?1) THEN ?1 ELSE '{}' END,'$.rows')
        WHERE json_extract(value,'$.Id')=?2)sql");
    spec.bind(1,doc);
    spec.bind(2,"ConfigMountRiding_"+std::to_string(rank));
    if (!spec.next()) return;
    Riding::Rules rules{spec.real(0),spec.real(1),spec.real(2),spec.real(3),spec.real(4),spec.real(5)};
    if (!rules.valid() || spec.next()) return;
    std::cerr<<"Native riding movement row="<<rank<<" speed_limit="<<rules.speed*rules.dash<<'\n';
    options.riding=rules;
}

void checkNativeLocomotion(std::filesystem::path const& rules) {
    sqlite3* raw{};
    auto rc=sqlite3_open(":memory:",&raw);
    Connection db(raw,sqlite3_close);
    check(rc==SQLITE_OK);
    ClientMotion motion;
    Link::loadMotion(raw,motion,rules/"locomotion.json");
}

Task nativeLogin(ListenOptions& options,Characters& auth,World const& world,
                std::filesystem::path const& accounts,std::filesystem::path const& profile,
                std::function<Task(CombatId)> enter,NativeClient* client,bool persistent) {
    sqlite3* raw{};
    int rc=sqlite3_open_v2(":memory:",&raw,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,nullptr);
    Connection db(raw,sqlite3_close);
    check(rc==SQLITE_OK);
    NativeSession session{auth,accounts};
    std::optional<CombatId> selected;
    auto lobby=[&](std::string_view path,std::string const& payload)->std::optional<std::string> {
        try {
            accept(!selected && !session.stopRequested());
            auto fields=decode(raw,payload);
            auto text=[&](char const* field)->std::string& {
                auto& f=fields.at(field);
                accept(f.type=="text" && !f.text.empty());
                return f.text;
            };
            if (path=="login") {
                accept(session.token.empty() && fields.size()==2);
                auto& password=text("password");
                struct Erase { std::string& value; ~Erase(){ OPENSSL_cleanse(value.data(),value.size()); } } erase{password};
                session.token=auth::passwordLogin(accounts,text("name"),password);
                auth.login(session.token);
                session.lease=auth.acquireLease();
                session.heartbeat(false);
                session.handle=localChannelTicket();
                session.touch();
                return R"({"session":")"+session.handle+R"("})";
            }
            accept(session.matches(text("session")) && auth.leased(session.lease));
            if (path=="characters" && fields.size()==1) {
                auto result=nativeLoginInfo(auth.nativeRoster(world,profile));
                session.touch();
                return result;
            }
            if (path=="select" && fields.size()==2) {
                selected=auth.selectNative(world,profile,text("character_id"));
                session.touch();
                return R"({"state":"selected"})";
            }
        } catch (Denied const&) {
        } catch (std::exception const&) {
            if (!session.token.empty() && session.handle.empty()) session.ended=true;
        }
        return {};
    };
    NativeTransport::Dispatch dispatch=lobby;
    NativeTransport::Service service;
    if (client) {
        struct Erase { std::string& value; ~Erase(){ OPENSSL_cleanse(value.data(),value.size()); } } erase{client->password};
        session.finished=client->finished;
        {
            // The password check alone takes longer than a turn may. One after
            // the other, so that of two sign-ins to one account the first wins.
            static bool signing=false; // only the world's thread looks at it
            while (signing) co_await Pause{};
            struct Turn { Turn() { signing=true; } ~Turn() { signing=false; } } turn;
            co_await beside([&,here=std::this_thread::get_id()] {
                AccountThread worker(here);
                session.token=auth::passwordLogin(accounts,client->name,client->password);
                auth.login(session.token);
                session.lease=auth.acquireLease();
            });
        }
        session.heartbeat(false);
        ClientServices::Player player;
        player.valid=[&]{ return auth.leased(session.lease); };
        player.roster=[&]{ return auth.nativeRoster(world,profile); };
        player.choose=[&](std::string const& uuid) {
            if (selected) return false;
            selected=auth.selectNative(world,profile,uuid);
            return true;
        };
        player.open=[](auto const&,auto const&){ return ClientServices::Player::Entry::waiting; };
        session.services=std::make_unique<ClientServices>(client->steamId,[&session]{ return session.worldPort; },
                                                          std::move(player));
        service=[&session](ClientRequest const& request){ return session.services->answer(request); };
        dispatch={}; // the menu replaces the private sign-in requests
    }
    session.network=std::make_unique<NativeTransport>(options,dispatch,[]{return NativeTransport::Channel{};},
                                                      client ? options.storage : StorageReadiness{},service);
    session.worldPort=session.network->worldPort();
    std::cout<<R"({"event":"native-login","https_port":)"<<session.network->httpsPort()
             <<R"(,"dtls_port":)"<<session.worldPort<<R"(,"disposable":)"<<std::boolalpha<<!persistent;
    if (PlayerTurn::place) std::cout<<R"(,"player":)"<<PlayerTurn::place;
    std::cout<<'}'<<std::endl;
    if (client) client->start(session.network->httpsPort());
    if (client && client->ready) client->ready(session.network->httpsPort(),session.worldPort);
    while (!selected && !session.stopRequested()) {
        session.heartbeat(false);
        session.network->poll();
        co_await Pause{};
    }
    if (!selected) co_return client ? 0 : 1;
    // Let the selection reply leave before the world takes over this thread.
    for (auto until=Clock::now()+100ms; client && Clock::now()<until;) {
        session.network->poll();
        co_await Pause{};
    }
    options.session=&session;
    auto result=co_await enter(*selected);
    // Account writes. The others play on meanwhile.
    session.network.reset();
    co_await beside([&,here=std::this_thread::get_id()]{ AccountThread worker(here); session.end(); });
    co_return result;
}
#endif

Task Gateway::run(std::filesystem::path const& queue, std::string ready, ListenOptions const* listener) {
    legacyShedClasses = !listener;
    auto const setup=Clock::now();
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (listener && listener->gmShedVisit) {
        stage="gm-preview-shed";
        check(listener->session!=nullptr);
        previewShedVisit(*this,*listener->session);
    }
#endif
    Connection db(nullptr,sqlite3_close);
    if (publishProfile)
        check(listener && listener->session && periodic && !disposable);
    if (listener && (disposable || publishProfile)) {
        db=stageNativeProfile(queue,state.profiles.at(id),world.entity(id).name);
    } else {
        auto path=queue.u8string();
        sqlite3* file{};
        int rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&file,SQLITE_OPEN_READWRITE,nullptr);
        db.reset(file);
        check(rc==SQLITE_OK);
    }
    auto raw=db.get();
    check(sqlite3_busy_timeout(raw,1500)==SQLITE_OK);
    execute(raw,"PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON");
    Link link{*this,raw,presentation(raw,*this)};
    struct Reader {
        Gateway& engine;
        ~Reader() { engine.documents={}; }
    } reader{*this};
    if (readDocuments) documents=[&]()->std::optional<ProfilePublisher::Documents> {
        auto before=stage;
        int slot{};
        if (!link.stageProfile(slot)) return {};
        stage=before;
        return readDocuments(raw);
    };
#ifdef EVERWARD_NATIVE_TRANSPORT
    // Everything slow is read before combat knows this link. It uses only the
    // game's files and this player's own copy of the profile, so the others
    // play on meanwhile.
    bool gameMenu=listener && listener->session && listener->session->services;
    bool readyForLookup=false;
    if (gameMenu) {
        stage="native-files";
        auto path=(std::filesystem::absolute(trades.directory())/"../../../data/nw.sqlite").lexically_normal();
        co_await beside([&] {
            link.display.clientWorld.prepare(trades,state);
            readyForLookup=stageNativeCatalog(raw,path,link.display.clientWorld.masterItems(),link.gmGear.get());
            if (readyForLookup) link.consumables.load(raw,path);
            if ((disposable || publishProfile) && trades.directory().filename()=="phase9-rules")
                link.combatFiles.emplace(raw,trades.directory());
            link.creatures.load(trades.directory());
        });
    }
#else
    constexpr bool gameMenu=false;
#endif
    // Combat keeps functions that look at the link. Take them back before it goes.
    struct Release {
        Gateway& engine;
        ~Release() {
            engine.clock->observe(engine.id,{});
            engine.combat.release(engine.id);
        }
    } release{*this};
    clock->observe(id,[&](CombatNotice const& notice){ link.display.live.event(notice,world.tick(),id,this); });
    combat.observe([all=clock](CombatNotice const& notice){ all->notify(notice); });
    link.display.clientWorld.init(*this,raw);

    link.login=world.body(id).feet;
    std::optional<Row> pending;
    if (!listener) pending.emplace(raw,R"sql(
        SELECT EXISTS(SELECT 1 FROM local_collision_requests WHERE result IS NULL AND expires>=?1)
            OR EXISTS(SELECT 1 FROM local_profile_requests WHERE result IS NULL AND expires>=?1)
    )sql");
    auth.recheck();
    link.inventory.refresh(raw,*this,link.display);
    // The launcher requests the gameplay configuration before link-enter.
    // Publish the same verified directory used by storage-open at startup.
    auto storageReady=ShedTransport::readiness(trades.storage(),state.profiles.at(id));
    if (listener && storageReady.enabled() &&
        ShedReplication::summary(trades.storage(),state.profiles.at(id),
                                 link.display.clientWorld.stockRules(),3).empty())
        storageReady.selectorReady=false;
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (gameMenu) {
        auto count=link.display.clientWorld.masterItems();
        if (readyForLookup) {
            trades.addStackRules(link.gmGear->stackRules());
            auto reward=[catalog=link.gmGear,rng=std::mt19937{std::random_device{}()}](Item& item) mutable {
                std::string reason;
                if (!catalog->reward(item,rng,reason)) {
                    std::cerr<<"Native gear reward refused definition="<<item.definition<<" "<<reason<<'\n';
                    throw std::invalid_argument("Unresolved reward gear");
                }
            };
            if (quests) quests->journal().initializeGear(reward);
            if (!state.battle.population.catalog.empty()) combat.encounters().initializeGear(reward);
        }
        std::cerr<<"Native consumable definitions="<<link.consumables.items.size()<<'\n';
        std::cerr<<"Native GM item catalog entries="<<(readyForLookup ? count : 0)<<'\n';
    }
    if (gameMenu && !listener->storage.enabled()) storageReady.selectorReady=false;
    link.display.clientWorld.walking=[&link]{ return link.lately(link.walkedAt); };
#endif
    if (listener) link.display.clientWorld.useNativeStorage(storageReady.enabled());
    check(ready.ends_with('}'));
    std::ostringstream startup;
    startup.imbue(std::locale::classic());
    startup << std::string_view(ready).substr(0,ready.size()-1)
            << R"(,"storage_selector":)" << std::boolalpha << storageReady.enabled();
    if (storageReady.enabled()) ShedTransport::appendDirectory(startup,trades.storage());
    std::cerr << "Native storage directory entries=" << trades.storage().destinations().size()
              << " selector_ready=" << storageReady.enabled() << '\n';
#ifdef EVERWARD_NATIVE_TRANSPORT
    std::unique_ptr<NativeTransport> network;
    if (listener) {
        stage="network-listen";
        link.local=listener->session;
        NativeTransport::Dispatch dispatch=[&link](auto route,auto const& body) {
            return link.local ? link.menu(route,body) : link.request(route,body);
        };
        if (gameMenu) {
            dispatch={};
            link.local->services->enter(
                [&link](std::string const& uuid){ return uuid==link.engine.state.profiles.at(link.engine.id).uuid; },
                [&link](std::string const& ticket,std::string const& uuid){ return link.admit(ticket,uuid); });
        }
        auto connect=[&link,storageReady]{ return link.peer(storageReady.enabled()); };
        if (link.local) {
            network=std::move(link.local->network);
            network->activate(dispatch,connect,storageReady);
        } else network=std::make_unique<NativeTransport>(*listener,dispatch,connect,storageReady);
        startup << R"(,"https_port":)" << network->httpsPort()
                << R"(,"dtls_port":)" << network->worldPort();
    }
#else
    check(!listener);
#endif
    if (!gameMenu) std::cout << startup.str() << '}' << std::endl;
    // Most of it beside the world. What held the others is logged on its own.
    if (PlayerTurn::place) std::cerr<<"Native player setup elapsed_ms="
        <<std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-setup).count()<<'\n';
    auto nextAuth = Clock::now(), nextFrame = nextAuth;
    auto stopRequested=[&] {
#ifdef EVERWARD_NATIVE_TRANSPORT
        if (link.local) return link.local->stopRequested();
#endif
        return closed();
    };
    while (!stopRequested()) {
        if (publishProfile) {
            stage="native-periodic-completion";
            pollSave(false);
        }
        auto at = Clock::now();
        if (at>=nextAuth) {
            stage="heartbeat";
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (link.local) link.local->heartbeat(!link.activation.empty() && link.local->inWorld());
#endif
            auth.recheck();
            if (!link.lease.empty()) check(auth.leased(link.lease));
            nextAuth = at+250ms;
        }
        if (!link.activation.empty() && at>=nextFrame) {
            stage="world-step";
            check(apply("view"));
            link.display.craft.refresh(*this);
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (gameMenu) link.expire();
#endif
            constexpr auto period=std::chrono::nanoseconds(1'000'000'000/World::ticksPerSecond);
            // The simulation has already advanced for elapsed time. Keep
            // the polling phase without replaying empty calls after login.
            nextFrame+=period*(1+(at-nextFrame)/period);
        }
        auto before=link.views;
#ifdef EVERWARD_NATIVE_TRANSPORT
        if (network) {
            stage="network-poll";
            network->poll();
        } else
#endif
        {
            stage="queue-poll";
            pending->timestamp(1);
            check(pending->next());
            bool work = pending->number(0)!=0;
            check(sqlite3_reset(pending->stmt.get())==SQLITE_OK);
            if (work) {
                stage="queue-batch";
                link.batch();
            }
        }
        bool activeNative=false;
#ifdef EVERWARD_NATIVE_TRANSPORT
        // Native movement is delivered through the game channel, not the
        // queue's view action. Only checkpoint a responsive, controlled player.
        activeNative=publishProfile && gameMenu && link.controlled && link.local->inWorld();
#endif
        if (before!=link.views || activeNative) {
            // Require a fresh authenticated view and committed profile updates.
            // Keep MySQL I/O outside the queue lock. An interim save is never
            // a substitute for an authenticated leave or profile publication.
            if (periodic && !link.activation.empty() &&
                (activeNative ? link.saves.due(at,link.changes()) : at>=link.nextSave) &&
                !link.display.craft.busy() && !stopRequested()) {
                link.validateLease(link.lease);
                stage="periodic-save";
                auto saving=Clock::now();
                bool accepted=link.save(true);
                metrics.observeTime(SessionMetrics::checkpoint,saving);
                // Native success is recorded against the captured tick only
                // when the writer reports that MySQL committed.
                if (!publishProfile || !accepted) metrics.saved(accepted,world.tick());
                if (accepted) {
                    auto now=Clock::now();
                    std::cerr << "Native MySQL checkpoint " << (publishProfile ? "queued " : "")
                              << "tick=" << world.tick() << " elapsed_ms="
                              << std::chrono::duration_cast<std::chrono::milliseconds>(now-saving).count() << '\n';
                    if (activeNative) link.saves.start(now,link.changes());
                    else link.nextSave=now+30s;
                } else if (activeNative) link.saves.retry(Clock::now());
                else link.nextSave=Clock::now()+1s;
            }
        }
        // Emit lifecycle events only after the queue or network transaction commits.
        if (link.pendingReport || !link.activation.empty()) link.report(link.pendingReport);
        link.pendingReport=false;
        co_await Pause{};
    }
#ifdef EVERWARD_NATIVE_TRANSPORT
    // A normal client exit ends polling immediately, before the idle
    // disconnect timer. Leave while the account still owns its lease.
    if (gameMenu) {
        if (publishProfile) link.expire(true);
        // The final leave happens outside the polling loop. A preview
        // has no persistent leave, but its dashboard session also ended.
        if (link.pendingReport || !link.activation.empty()) {
            metrics.publish(world.tick(),state.battle.population.active.size(),world.regionCount(),0,false,true);
        }
    }
#endif
    std::cout << R"({"event":"closed","moves":)" << link.moves << R"(,"views":)" << link.views
              << R"(,"saved":)" << std::boolalpha << (link.saved && link.activation.empty());
    if (PlayerTurn::place) std::cout << R"(,"player":)" << PlayerTurn::place;
    std::cout << '}' << std::endl;
    co_return publishProfile && link.controlled && !link.saved ? 1 : 0;
}

} // namespace everward
