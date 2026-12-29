#include "worldserver/ClientCombat.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/PreviewTravel.hpp"
#include "game/Navigation.hpp"
#include "game/Trades.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <numbers>
#include <set>
#include <sstream>

namespace everward {
namespace {
using Id = CombatId;
using std::to_string;
constexpr int maxSwing = 8; // local_combat.MOST
constexpr Id choiceTicks = 127 * World::ticksPerSecond;
constexpr std::uint64_t quietTicks = 10 * World::ticksPerSecond;

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid combat request");
}

int weapon(Presentation const& display) {
    return display.hand=="24" ? 24 : display.hand=="25" ? 25 : 0;
}

struct Value {
    std::string type, text;
    Id integer(Id low, Id high) const {
        Id v{};
        auto [end,error] = std::from_chars(text.data(),text.data()+text.size(),v);
        require(type=="integer" && error==std::errc{} && end==text.data()+text.size() && low<=v && v<=high);
        return v;
    }
    Id enemy() const {
        // The public id in Session::population is relative to spawnBase.
        return spawnBase+integer(1,std::numeric_limits<Id>::max()-spawnBase);
    }
};

auto prepare(sqlite3* db, char const* sql) {
    sqlite3_stmt* raw{};
    auto rc=sqlite3_prepare_v2(db,sql,-1,&raw,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
    require(rc==SQLITE_OK);
    return stmt;
}

Vec3 destination(sqlite3* db, Gateway const& engine, bool inn, bool camp, Id key) {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(nullptr,sqlite3_finalize);
    if (inn || camp) {
        auto tick=static_cast<Id>(engine.world.tick());
        auto doc=previewTravel(db,engine.id,tick,"home","null",{});
        require(doc.has_value());
        stmt=prepare(db,R"sql(
            SELECT json_extract(?1,?2||'[0]'),json_extract(?1,?2||'[1]'),json_extract(?1,?2||'[2]'),
                   json_extract(?1,'$.recalled'),json_extract(?1,'$.recall_every')
        )sql");
        require(sqlite3_bind_text(stmt.get(),1,doc->c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK &&
                sqlite3_bind_text(stmt.get(),2,inn ? "$.inn.position" : "$.camp.position",-1,SQLITE_STATIC)==SQLITE_OK &&
                sqlite3_step(stmt.get())==SQLITE_ROW);
        if (inn && sqlite3_column_type(stmt.get(),3)!=SQLITE_NULL) {
            auto last=sqlite3_column_int64(stmt.get(),3);
            require(tick<last || tick-last>=sqlite3_column_int64(stmt.get(),4));
        }
    } else {
        // Old queues may not have a staged shrine catalog. Never substitute
        // a default point for a missing or unknown explicit selection.
        stmt=prepare(db,"SELECT x,y,z FROM client_respawns WHERE id=?1");
        require(sqlite3_bind_int64(stmt.get(),1,key)==SQLITE_OK && sqlite3_step(stmt.get())==SQLITE_ROW);
    }
    auto coordinate=[&](int index) {
        int type=sqlite3_column_type(stmt.get(),index);
        require(type==SQLITE_FLOAT || type==SQLITE_INTEGER);
        return sqlite3_column_double(stmt.get(),index);
    };
    Vec3 result{coordinate(0),coordinate(1),coordinate(2)};
    require(sqlite3_step(stmt.get())==SQLITE_DONE);
    return result;
}

Vec3 supported(Gateway const& engine, Vec3 point) {
    auto map=engine.world.map();
    require(map!=nullptr);
    Navigation nav(map);
    for (double rise : {0.,1.,2.,3.}) {
        auto landing=nav.stand({point.x,point.y,point.z+rise});
        if (landing && landing->z<=point.z+3. && map->place(*landing).grounded) return *landing;
    }
    throw std::invalid_argument("No supported destination");
}

void recalled(sqlite3* db, Id id, Id tick) {
    // The movement has committed in memory. A write failure must abort the
    // gateway transaction, never publish a recall without its cooldown.
    sqlite3_stmt* raw{};
    auto rc=sqlite3_prepare_v2(db,R"sql(
        UPDATE character_state SET data=json_set(data,'$.recalled',?1),updated_at=CURRENT_TIMESTAMP
        WHERE character_id=?2 AND system='home'
    )sql",-1,&raw,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
    if (rc!=SQLITE_OK || sqlite3_bind_int64(raw,1,tick)!=SQLITE_OK || sqlite3_bind_int64(raw,2,id)!=SQLITE_OK ||
        sqlite3_step(raw)!=SQLITE_DONE || sqlite3_changes(db)!=1)
        throw std::runtime_error("Cannot store inn recall");
}

std::string vectorJson(Vec3 p) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << '[' << p.x << ',' << p.y << ',' << p.z << ']';
    return out.str();
}

auto entries(sqlite3* db, std::string_view json, std::size_t limit=maxSwing) {
    sqlite3_stmt* raw{};
    auto rc = sqlite3_prepare_v2(db,"SELECT key,type,value FROM json_each(?1)",-1,&raw,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
    require(rc==SQLITE_OK && sqlite3_bind_text(raw,1,json.data(),static_cast<int>(json.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    auto column = [&](int i) {
        auto s = reinterpret_cast<char const*>(sqlite3_column_text(raw,i));
        return s ? std::string(s,static_cast<std::size_t>(sqlite3_column_bytes(raw,i))) : std::string{};
    };
    std::vector<std::pair<std::string,Value>> result;
    while ((rc=sqlite3_step(raw))==SQLITE_ROW) {
        require(result.size()<limit && (column(1)!="integer" || sqlite3_column_type(raw,2)==SQLITE_INTEGER));
        result.emplace_back(column(0),Value{column(1),column(2)});
    }
    require(rc==SQLITE_DONE);
    return result;
}

struct Request {
    std::vector<Id> targets;
    std::string kind{"light"};
    int slot{-1};
    std::optional<std::array<double,3>> aim{};
    std::map<Id,int> stagger{};
};

// The host supplies melee candidates even for a ranged cast. Match
// local_ranged.along's sight line using the authoritative actor position.
Id aimedAt(Gateway const& engine, std::array<double,3> const& aim) {
    auto [dx,dy,dz]=aim;
    double flat=std::hypot(dx,dy);
    if (flat<1e-6) return 0;
    double ux=dx/flat, uy=dy/flat;
    auto& origin=engine.world.entity(engine.id);
    double nearest=std::numeric_limits<double>::infinity();
    Id target{};
    for (auto const& [key,enemy] : engine.state.battle.enemies) {
        if (key<=spawnBase || !enemy.health) continue;
        auto& mob=engine.world.entity(key);
        double x=mob.x-origin.x, y=mob.y-origin.y;
        double ahead=x*ux+y*uy;
        if (ahead<=0 || ahead>nearest || std::abs(x*uy-y*ux)>.9) continue;
        double height=origin.z+dz*ahead/flat;
        if (dz!=0 && (height<mob.z-1.5 || height>mob.z+3.5)) continue;
        if (ahead<nearest || key<target) {
            target=key;
            nearest=ahead;
        }
    }
    return target;
}

Request parse(sqlite3* db, std::string_view action, Value const& value) {
    if (action=="engage" || action=="attack") return {{value.enemy()},"light",-1};
    require(value.type=="object");
    std::map<std::string,Value> fields;
    for (auto& [key,v] : entries(db,value.text)) require(fields.emplace(key,v).second);
    Request order;
    if (action=="ability") {
        order.slot=static_cast<int>(fields.at("slot").integer(0,2));
        fields.erase("slot");
        // Timing, origin and reach are authoritative in C++. Only accept
        // the optional aim metadata the application sends for a direct cast.
        if (fields.contains("began")) {
            fields.at("began").integer(0,5*World::ticksPerSecond);
            fields.erase("began");
            for (auto key : {"dir","origin"}) if (fields.contains(key)) {
                require(fields.at(key).type=="array");
                auto xyz=entries(db,fields.at(key).text);
                require(xyz.size()==3);
                std::array<double,3> vector{};
                for (std::size_t i=0;i<xyz.size();++i) {
                    auto const& v=xyz[i].second;
                    require(v.type=="integer" || v.type=="real");
                    double n{};
                    auto [end,error]=std::from_chars(v.text.data(),v.text.data()+v.text.size(),n);
                    require(error==std::errc{} && end==v.text.data()+v.text.size() && std::abs(n)<1e7);
                    vector[i]=n;
                }
                if (std::string_view(key)=="dir") order.aim=vector;
                fields.erase(key);
            }
        }
    } else {
        auto& kind=fields.at("kind");
        require(kind.type=="text" && (kind.text=="light" || kind.text=="heavy" || kind.text=="charged"));
        order.kind=kind.text;
        fields.erase("kind");
    }
    if (action=="strike") {
        require(fields.size()==1);
        order.targets.push_back(fields.at("target").enemy());
    } else {
        require(fields.at("targets").type=="array");
        std::set<Id> seen;
        for (auto& entry : entries(db,fields.at("targets").text)) {
            Id key=entry.second.enemy();
            require(seen.insert(key).second);
            order.targets.push_back(key);
        }
        fields.erase("targets");
        if (fields.contains("stagger")) {
            require(fields.at("stagger").type=="array");
            auto ticks=entries(db,fields.at("stagger").text);
            require(ticks.size()==order.targets.size());
            for (std::size_t i=0;i<ticks.size();++i)
                order.stagger[order.targets[i]]=static_cast<int>(ticks[i].second.integer(0,5*World::ticksPerSecond));
            fields.erase("stagger");
        }
        require(fields.empty() && (!order.targets.empty() || order.aim));
    }
    return order;
}

std::string append(std::string json, std::string const& extra) {
    json.pop_back();
    return json+extra+"}";
}

} // namespace

void ClientCombat::Effort::reset() {
    cur=maximum;
    winded=regen=dodge=0;
    blocking=exhausted=false;
    yaw.reset();
    hit="null";
}

void ClientCombat::Effort::load(Character const& c) {
    double total=0;
    for (int slot : {0,1,2,3,4,27}) {
        auto item=c.inventory.worn.find(slot);
        if (item==c.inventory.worn.end()) continue;
        auto row=items.find(item->second.definition);
        if (row!=items.end()) total+=row->second.weight;
    }
    double ratio=total/capacity*100;
    dodgeCost=ratio>=slow ? heavy : ratio>=normal ? medium : light;
}

void ClientCombat::Effort::advance(std::uint64_t now) {
    // Elapsed world ticks, independent of the frequency of client polls.
    while (tick<now) {
        ++tick;
        if (dodge && !--dodge) regen=delay+1;
        if (winded) --winded;
        if (regen) --regen;
        else if (!blocking && !dodge) cur=std::min(maximum,cur+rate);
        if (cur>=maximum) exhausted=false;
        if (!dodge && !regen && !winded && (blocking || cur>=maximum)) break;
    }
    tick=now;
}

void ClientCombat::bind(sqlite3* db, Gateway& engine, Presentation& display) {
    auto& s=effort_;
    auto tables=prepare(db,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('client_effort','client_stamina','client_guard')");
    require(sqlite3_step(tables.get())==SQLITE_ROW);
    if (sqlite3_column_int(tables.get(),0)==3) {
        auto read=prepare(db,"SELECT maximum,delay,winded,rate,capacity,normal,slow,light,medium,heavy FROM client_effort");
        require(sqlite3_step(read.get())==SQLITE_ROW);
        auto number=[&](int i){return sqlite3_column_double(read.get(),i);};
        s.maximum=number(0);
        s.delay=sqlite3_column_int(read.get(),1);
        s.windedDelay=sqlite3_column_int(read.get(),2);
        s.rate=number(3);
        s.capacity=number(4);
        s.normal=number(5);
        s.slow=number(6);
        s.light=number(7);
        s.medium=number(8);
        s.heavy=number(9);
        require(s.maximum>0 && s.rate>0 && s.capacity>0 && s.delay>=0 && s.windedDelay>=0);
        read=prepare(db,"SELECT definition,weight,stability,shield_user FROM client_stamina");
        int rc{};
        while ((rc=sqlite3_step(read.get()))==SQLITE_ROW)
            s.items[sqlite3_column_int(read.get(),0)]={number(1),number(2),number(3)!=0};
        require(rc==SQLITE_DONE);
        read=prepare(db,"SELECT base,cost,stagger FROM client_guard");
        while ((rc=sqlite3_step(read.get()))==SQLITE_ROW) {
            auto name=reinterpret_cast<char const*>(sqlite3_column_text(read.get(),0));
            require(name && number(1)>=0);
            s.enemies[name]={number(1),number(2)!=0};
        }
        require(rc==SQLITE_DONE);
    }
    s.tick=engine.world.tick();
    s.reset();
    engine.combat.defend([this,&engine,&display](Id player,Id source) {
        return player==engine.id && defend(engine,display,source);
    });
}

bool ClientCombat::defend(Gateway& engine, Presentation const& display, Id source) {
    auto& s=effort_;
    s.advance(engine.world.tick());
    if (s.dodge) return true;
    if (!s.blocking || source<=spawnBase) return false;
    auto& p=engine.world.entity(engine.id);
    auto& mob=engine.world.entity(source);
    double x=mob.x-p.x,y=mob.y-p.y;
    constexpr double pi=std::numbers::pi;
    if (s.yaw && (x || y) && std::abs(std::remainder(std::atan2(-x,y)-*s.yaw,2*pi))>pi/2) return false;
    auto& worn=engine.state.profiles.at(engine.id).inventory.worn;
    int slot=weapon(display);
    auto gear=[&](int key) {
        if (worn.contains(key) && s.items.contains(worn.at(key).definition)) return s.items.at(worn.at(key).definition);
        return Effort::Gear{};
    };
    if (slot==24 && gear(slot).shield && worn.contains(27)) slot=27;
    auto row=s.enemies.find(mob.name);
    // stamina_rules' documented fallback is 100 * 0.33 without a table.
    double cost=(row==s.enemies.end() ? 33. : row->second.cost)*(1-gear(slot).stability);
    bool broken=s.cur<=cost;
    s.regen=s.delay;
    if (broken) {
        s.cur=0;
        s.blocking=false;
        s.exhausted=true;
        s.winded=s.windedDelay;
    } else s.cur-=cost;
    engine.state.battle.players.at(engine.id).healAt=static_cast<Id>(s.tick)+engine.combat.damage().regenDelay();
    engine.trades.cancel(engine.id);
    s.hit=R"({"tick":)"+to_string(s.tick)+R"(,"id":)"+to_string(source-spawnBase)+R"(,"stamina":)"+
          to_string(cost)+R"(,"broken":)"+(broken?"true":"false")+R"(,"from":)"+vectorJson({mob.x,mob.y,mob.z})+"}";
    return true;
}

bool ClientCombat::handles(std::string_view action) {
    return action=="attack" || action=="strike" || action=="swing" || action=="ability" ||
           action=="wield" || action=="await-respawn" || action=="respawn-at" ||
           action=="respawn-home" || action=="travel" || action=="dodge" || action=="block" || action=="stagger" ||
           action=="engage" || action=="disengage";
}

void ClientCombat::event(CombatNotice const& notice, std::uint64_t tick, Id player) {
    if (notice.player!=player) return;
    lastBlow_=tick;
    if (notice.enemy<=spawnBase) return;
    auto target=notice.enemy-spawnBase;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::boolalpha << std::setprecision(17)
        << R"({"tick":)" << tick << R"(,"id":)" << target << R"(,"damage":)" << notice.dealt;
    if (notice.incoming) {
        lastHit_=out.str()+"}";
        if (!notice.remaining) {
            engaged_=0;
            effort_.reset();
        }
        return;
    }
    out << R"(,"health":)" << notice.remaining << R"(,"killed":)" << (notice.remaining==0)
        << R"(,"critical":)" << notice.details.critical << R"(,"type":)" << std::quoted(notice.details.element)
        << R"(,"factor":)" << notice.details.factor << R"(,"full_damage":)" << notice.full;
    lastStrike_=out.str()+"}";
    lastTarget_=notice.enemy;
    if (notice.ability.empty()) {
        contacts_[notice.enemy]=lastStrike_;
    } else {
        // The application consumes this sequence once. Do not echo the
        // same hit in the command receipt when the first impact is instant.
        out << R"(,"cause":"ability","ability":)" << std::quoted(notice.ability)
            << R"(,"seq":)" << ++sequence_ << '}';
        events_.push_back(out.str());
        if (events_.size()>64) events_.pop_front();
    }
}

void ClientCombat::refresh(Gateway& engine, Presentation const& display) {
    auto id=engine.id;
    hasLore_=display.clientWorld.hasLore();
    effort_.advance(engine.world.tick());
    effort_.load(engine.state.profiles.at(id));
    auto& battle=engine.state.battle;
    auto& v=battle.players.at(id);
    if (v.health>0) waiting_=false;
    if (engaged_ && v.attackReady<=static_cast<Id>(engine.world.tick())) {
        try {
            engine.combat.attack(id,engaged_,weapon(display),"light");
            if (!battle.enemies.at(engaged_).health) engaged_=0;
        } catch (std::invalid_argument const&) { engaged_=0; }
    }
    slots_={};
    auto const& character=engine.state.profiles.at(id);
    auto const& worn=character.inventory.worn;
    auto hand=weapon(display);
    if (worn.contains(hand)) {
        auto& mastery=engine.combat.mastery();
        if (auto pool=mastery.poolFor(worn.at(hand))) {
            for (int i=0;i<3;++i) slots_[i]=mastery.ability(character,pool,i);
        }
    }
    std::erase_if(timers_,[&](auto const& timer){ return !v.cooldowns.contains(timer.first); });
    for (int i=0;i<3;++i) if (!slots_[i].empty() && v.cooldowns.contains(slots_[i]))
        timers_.try_emplace(slots_[i],static_cast<Id>(engine.world.tick()),i);
}

std::string ClientCombat::fields(Battle const& battle, Id id, std::uint64_t tick) const {
    auto const& v=battle.players.at(id);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << R"(,"target":)" << (engaged_ ? to_string(engaged_-spawnBase) : "null")
        << R"(,"last_hit":)" << lastHit_ << R"(,"last_strike":)" << lastStrike_
        << R"(,"orders":["swing","ability","loot-look","mastery","bag-move","lock","discard","salvage","salvage-class","consume","block","dodge")"
        << (effort_.enemies.empty() ? "" : R"(,"stagger")")
        << (hasLore_ ? R"(,"lore","lore-read","chests")" : "")
        << std::boolalpha << std::setprecision(17)
        << R"(],"stamina":{"cur":)" << effort_.cur << R"(,"max":)" << effort_.maximum
        << R"(,"regen":)" << effort_.regen << R"(,"winded":)" << effort_.winded
        << R"(,"dodging":)" << effort_.dodge << R"(,"blocking":)" << effort_.blocking
        << R"(,"exhausted":)" << effort_.exhausted << R"(,"delay":)" << effort_.delay
        << R"(,"rate":)" << effort_.rate << R"(,"dodge_cost":)" << effort_.dodgeCost
        << R"(,"hit":)" << effort_.hit << R"(},"abilities":{"slots":[)";
    for (int i=0;i<3;++i) {
        if (i) out << ',';
        if (slots_[i].empty()) out << "null";
        else out << std::quoted(slots_[i]);
    }
    out << R"(],"programs":[)";
    // The native plan accounts for windup and projectile travel itself.
    // Request immediately so the transport doesn't apply the delay twice.
    for (int i=0;i<3;++i) {
        if (i) out << ',';
        out << (slots_[i].empty() ? "null" : R"({"input":"press","asks_at":0,"targets":true})");
    }
    out << R"(],"cooldowns":{)";
    bool first=true;
    for (auto const& [name,timer] : timers_) {
        auto entry=v.cooldowns.find(name);
        if (entry==v.cooldowns.end() || entry->second<=static_cast<Id>(tick)) continue;
        if (!first) out << ',';
        out << std::quoted(name) << ":[" << timer.start << ',' << entry->second << ',' << timer.index << ']';
        first=false;
    }
    out << R"(}},"ranged":{"events":[)";
    for (std::size_t i=0;i<events_.size();++i) {
        if (i) out << ',';
        out << events_[i];
    }
    out << "]}";
    return out.str();
}

std::optional<std::string> ClientCombat::order(sqlite3* db, Gateway& engine, Presentation& display,
                                                std::string_view action, std::string_view type,
                                                std::string_view text) {
    retry_.clear();
    if (!handles(action)) return {};
    Value value{std::string(type),std::string(text)};
    auto id=engine.id;
    auto& battle=engine.state.battle;
    auto& v=battle.players.at(id);
    auto& combat=engine.combat;
    auto now=static_cast<Id>(engine.world.tick());
    try {
        combat.encounters().requireParticipant(id);
        if (action=="await-respawn") {
            require(type=="null" && !v.health && v.respawn && now<=std::numeric_limits<Id>::max()-choiceTicks);
            if (!waiting_) v.respawn=now+choiceTicks;
            waiting_=true;
            return R"({"respawn_tick":)"+to_string(v.respawn)+"}";
        }
        if (action=="respawn-at" || action=="respawn-home" || action=="travel") {
            bool travel=action=="travel";
            bool inn=travel && type=="text" && text=="inn";
            bool camp=action=="respawn-home";
            bool home=action=="respawn-at" && type=="null";
            if (camp) require(type=="text" && text=="camp");
            if (travel) {
                combat.requireAlive(id);
                require(!engaged_ && (!lastBlow_ || engine.world.tick()-*lastBlow_>=quietTicks));
                for (auto& [key,enemy] : battle.enemies) require(enemy.target!=id);
            } else require(!v.health && v.respawn);
            Id key=(home || inn || camp) ? 0 : value.integer(1,std::numeric_limits<Id>::max());
            auto point=supported(engine,home ? v.home : destination(db,engine,inn,camp,key));
            auto origin=engine.world.body(id).feet;
            if (travel) {
                engine.world.move(id,point.x,point.y,point.z);
                if (inn) recalled(db,id,now);
                combat.encounters().refresh();
            } else combat.respawn(id,point);
            engine.apply("stop");
            engine.trades.cancel(id);
            display.craft.cancel();
            display.clientWorld.act(engine,"storage-close","null",0);
            waiting_=false;
            engaged_=0;
            ++display.warps;
            std::string label=home ? "null" : inn ? R"("inn")" : camp ? R"("camp")" : to_string(key);
            return R"({"point":)"+label+R"(,"position":)"+vectorJson(engine.world.body(id).feet)+
                   (travel ? R"(,"origin":)"+vectorJson(origin) : "")+"}";
        }
        if (action=="disengage") {
            require(type=="null");
            bool was=engaged_!=0;
            engaged_=0;
            return was ? R"({"stopped":true})" : R"({"stopped":false})";
        }
        combat.requireAlive(id);
        auto& s=effort_;
        s.advance(engine.world.tick());
        if (action=="dodge") {
            require(type=="null" && !s.spent() && s.dodge<=4);
            s.load(engine.state.profiles.at(id));
            s.regen=s.delay;
            s.dodge=15;
            if (s.cur<s.dodgeCost) {
                s.cur=0;
                s.winded=s.windedDelay;
                s.exhausted=true;
            } else s.cur-=s.dodgeCost;
            return R"({"until":)"+to_string(now+s.dodge)+R"(,"stamina":)"+to_string(s.cur)+
                   R"(,"exhausted":)"+(s.exhausted ? "true" : "false")+"}";
        }
        auto stagger=[&](Id target,int ticks) {
            if (!ticks || (!contacts_.contains(target) && lastTarget_!=target) ||
                !battle.enemies.contains(target) || !battle.enemies.at(target).health) return Id{};
            auto found=s.enemies.find(battle.enemies.at(target).base);
            if (found==s.enemies.end() || !found->second.staggers) return Id{};
            return combat.encounters().stagger(target,ticks);
        };
        if (action=="block" || action=="stagger") {
            require(type=="object");
            std::map<std::string,Value> fields;
            for (auto& [key,vv] : entries(db,text)) require(fields.emplace(key,vv).second);
            require(fields.size()==2);
            if (action=="block") {
                auto flag=fields.at("on").type;
                require(flag=="true" || flag=="false");
                bool on=flag=="true";
                require(!on || !s.spent());
                auto& yaw=fields.at("yaw");
                std::optional<double> facing;
                if (yaw.type!="null") {
                    require(yaw.type=="integer" || yaw.type=="real");
                    double angle{};
                    auto [p,err]=std::from_chars(yaw.text.data(),yaw.text.data()+yaw.text.size(),angle);
                    require(err==std::errc{} && p==yaw.text.data()+yaw.text.size() && std::isfinite(angle));
                    facing=angle;
                }
                if (s.blocking && !on) s.regen=s.delay;
                s.blocking=on;
                s.yaw=facing;
                return R"({"blocking":)"+flag+R"(,"stamina":)"+to_string(s.cur)+"}";
            }
            auto& ticks=fields.at("ticks");
            if (fields.contains("target")) {
                Id until=stagger(fields.at("target").enemy(),static_cast<int>(ticks.integer(1,150)));
                require(until!=0);
                return R"({"until":)"+to_string(until)+"}";
            }
            require(fields.at("targets").type=="array" && ticks.type=="array");
            auto targets=entries(db,fields.at("targets").text,32);
            auto times=entries(db,ticks.text,32);
            require(!targets.empty() && targets.size()==times.size());
            std::string response=R"({"until":[)";
            for (std::size_t i=0;i<targets.size();++i) {
                if (i) response+=',';
                Id until{};
                try { until=stagger(targets[i].second.enemy(),static_cast<int>(times[i].second.integer(1,150))); }
                catch (std::invalid_argument const&) { /* another valid target may still stagger */ }
                response+=until ? to_string(until) : "null";
            }
            return response+"]}";
        }
        if (action=="wield") {
            auto slot=static_cast<int>(value.integer(24,25));
            require(engine.state.profiles.at(id).inventory.worn.contains(slot));
            display.hand=to_string(slot);
            engaged_=0;
            return R"({"slot":)"+display.hand+"}";
        }
        auto request=parse(db,action,value);
        int hand=weapon(display);
        require(hand!=0);
        auto target=request.targets.empty() ? Id{} : request.targets.front();
        contacts_.clear();
        if (action=="ability") {
            auto& character=engine.state.profiles.at(id);
            auto name=combat.mastery().ability(character,combat.pool(id,hand),request.slot);
            if (request.aim && combat.damage().ranged(character.inventory.worn.at(hand)))
                target=aimedAt(engine,*request.aim);
            require(target!=0);
            // Native plans are single-target. Preserve the adapter's aim
            // order and validate range and cover at cast and impact.
            combat.cast(id,target,hand,request.slot);
            timers_[name]={now,request.slot};
            engaged_=0;
            engine.trades.cancel(id);
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << R"({"ability":)" << std::quoted(name) << R"(,"slot":)" << request.slot
                << R"(,"start":)" << now << R"(,"end":)" << v.cooldowns.at(name)
                << R"(,"mana":)" << v.mana << R"(,"hits":[]})";
            return out.str();
        }
        if (now<v.attackReady) {
            retry_="Attack ready at tick "+to_string(v.attackReady);
            return {};
        }
        if (action=="swing" || action=="strike") combat.swing(id,request.targets,hand,request.kind);
        else combat.attack(id,target,hand,request.kind);
        if (!contacts_.empty()) {
            engine.trades.cancel(id);
            engaged_=(action=="engage" && battle.enemies.at(target).health) ? target : 0;
        }
        if (action=="swing") {
            std::string result=R"({"hits":[)";
            for (auto key : request.targets) {
                if (key!=target) result+=',';
                if (contacts_.contains(key)) {
                    auto& hit=contacts_.at(key);
                    auto ticks=request.stagger[key];
                    if (ticks && battle.enemies.at(key).health)
                        result+=append(hit,R"(,"staggered":)"+to_string(stagger(key,ticks)));
                    else result+=hit;
                }
                else result+=R"({"id":)"+to_string(key-spawnBase)+R"(,"error":"No valid contact"})";
            }
            return result+R"(],"cooldown":)"+to_string(v.attackReady)+"}";
        }
        return append(contacts_.at(target),R"(,"cooldown":)"+to_string(v.attackReady)+
                      R"(,"engaged":)"+(engaged_ ? "true" : "false"));
    } catch (std::invalid_argument const&) {
        return {};
    } catch (std::out_of_range const&) {
        return {};
    }
}
} // namespace everward
