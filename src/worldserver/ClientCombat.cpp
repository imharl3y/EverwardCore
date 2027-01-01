#include "worldserver/ClientCombat.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/PreviewTravel.hpp"
#include "game/Navigation.hpp"
#include "game/NativeStand.hpp"
#include "game/Trades.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativeBonuses.hpp"
#include "game/NativeEffects.hpp"
#include "worldserver/NativeSweep.hpp"
#endif

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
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
constexpr std::string_view finalStand="ability_sword_finalstand";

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
    double norm=std::hypot(dx,dy,dz);
    if (norm<1e-6) return 0;
    auto& origin=engine.world.entity(engine.id);
    ProjectilePath ray{{origin.x,origin.y,origin.z},{dx/norm,dy/norm,dz/norm}};
    double nearest=std::numeric_limits<double>::infinity();
    Id target{};
    for (auto const& [key,enemy] : engine.state.battle.enemies) {
        if (key<=spawnBase || !enemy.health) continue;
        auto& mob=engine.world.entity(key);
        auto along=ray.contact({mob.x,mob.y,mob.z},nearest);
        if (!along || !ray.pass(engine.world.map(),*along)) continue;
        if (*along<nearest || key<target) {
            target=key;
            nearest=*along;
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
        }
        if (fields.contains("dir") || fields.contains("origin")) {
            require(fields.contains("dir"));
            for (auto key : {"dir","origin"}) if (fields.contains(key)) {
                if (std::string_view(key)=="origin" && fields.at(key).type=="null") {
                    fields.erase(key);
                    continue;
                }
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
                if (std::string_view(key)=="dir") {
                    require(std::hypot(vector[0],vector[1],vector[2])>1e-6);
                    order.aim=vector;
                }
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
        require(fields.empty() && (!order.targets.empty() || action=="ability"));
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

double ClientCombat::Effort::burden(Character const& c) const {
    double total=0;
    for (int slot : {0,1,2,3,4,27}) {
        auto item=c.inventory.worn.find(slot);
        if (item==c.inventory.worn.end()) continue;
        auto row=items.find(item->second.definition);
        if (row!=items.end()) total+=row->second.weight;
    }
    return total/capacity*100;
}

void ClientCombat::Effort::load(Character const& c) {
    double ratio=burden(c);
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

#ifdef EVERWARD_NATIVE_TRANSPORT
ClientCombat::Files::Files(sqlite3* db,std::filesystem::path const& rules) {
    // Native sessions have no staged client_stamina table. Stock weights
    // truncate fractions, which can put a load on the wrong side of a
    // dodge threshold. Use the authored weights as native_stamina does.
    auto dir=std::filesystem::absolute(rules);
    auto source=(dir/"../../../data/nw.sqlite").lexically_normal().u8string();
    std::ifstream file(dir/"gear.json",std::ios::binary|std::ios::ate);
    auto size=static_cast<std::streamoff>(file.tellg());
    if (file && size>0 && size<=16*1024*1024) {
        std::string doc(static_cast<std::size_t>(size),'\0');
        sqlite3* raw{};
        auto rc=sqlite3_open_v2(reinterpret_cast<char const*>(source.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> source_db(raw,sqlite3_close);
        if (rc==SQLITE_OK && file.seekg(0).read(doc.data(),size) &&
            sqlite3_exec(raw,"PRAGMA trusted_schema=OFF",nullptr,nullptr,nullptr)==SQLITE_OK) {
            auto rows=prepare(raw,R"sql(
                WITH weights(name,weight,stability) AS MATERIALIZED (
                    SELECT lower(WeaponID),WeightOverride,0
                    FROM "sharedassets/springboardentitites/datatables/javelindata_itemdefinitions_armor"
                    UNION ALL
                    SELECT lower(WeaponID),WeightOverride,BlockStability
                    FROM "sharedassets/springboardentitites/datatables/javelindata_itemdefinitions_weapons"
                )
                SELECT CAST(i.key AS INTEGER),w.weight,w.stability
                FROM json_each(?1,'$.items') i CROSS JOIN weights w ON w.name=lower(json_extract(i.value,'$.row'))
                WHERE json_extract(?1,'$.format')=1 AND w.weight>=0
            )sql");
            require(sqlite3_bind_text(rows.get(),1,doc.data(),static_cast<int>(size),SQLITE_STATIC)==SQLITE_OK);
            while ((rc=sqlite3_step(rows.get()))==SQLITE_ROW) {
                int definition=sqlite3_column_int(rows.get(),0);
                double weight=sqlite3_column_double(rows.get(),1);
                double stability=std::clamp(sqlite3_column_double(rows.get(),2),0.,100.)/100.;
                if (definition>0 && std::isfinite(weight)) gear.push_back({definition,weight,stability});
            }
            require(rc==SQLITE_DONE);
        }
    }
    auto root=(std::filesystem::absolute(rules)/"../../../data").lexically_normal();
    scream=nativeScreamRule(root/"nw.sqlite");
    auto known=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_catalog'");
    catalog=sqlite3_step(known.get())==SQLITE_ROW;
    setsLoaded=sets.load(db,root/"nw.sqlite");
    stand=nativeStandRule(root);
}

void ClientCombat::bind(sqlite3* db, Gateway& engine, Presentation& display, Files const* ready) {
    std::optional<Files> own;
    auto files=[&]()->Files const& {
        if (!ready) ready=&own.emplace(db,engine.trades.directory());
        return *ready;
    };
#else
void ClientCombat::bind(sqlite3* db, Gateway& engine, Presentation& display) {
#endif
    auto shapes=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_contacts'");
    if (sqlite3_step(shapes.get())==SQLITE_ROW) engine.combat.bindContacts(db);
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
#ifdef EVERWARD_NATIVE_TRANSPORT
    } else if ((engine.disposable || engine.publishProfile) && engine.trades.directory().filename()=="phase9-rules") {
        for (auto const& gear:files().gear) {
            Item item{};
            item.definition=gear.definition;
            s.items[gear.definition]={gear.weight,gear.stability,engine.combat.damage().supportsShield(item)};
        }
        s.load(engine.state.profiles.at(engine.id));
        std::cerr<<"Native stamina equipment="<<s.items.size()<<" dodge-cost="<<s.dodgeCost<<'\n';
#endif
    }
    auto defense=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_stand'");
    if (sqlite3_step(defense.get())==SQLITE_ROW) {
        auto row=prepare(db,"SELECT startup,duration,cooldown,damage,guard FROM client_stand");
        require(sqlite3_step(row.get())==SQLITE_ROW);
        stand_.startup=sqlite3_column_int(row.get(),0);
        stand_.duration=sqlite3_column_int(row.get(),1);
        stand_.cooldown=sqlite3_column_int(row.get(),2);
        stand_.damage=sqlite3_column_double(row.get(),3);
        stand_.guard=sqlite3_column_double(row.get(),4);
        require(stand_.startup>=0 && stand_.duration>0 && stand_.cooldown>=stand_.duration &&
                stand_.damage>0 && stand_.damage<1 && stand_.guard>0 && stand_.guard<1 &&
                sqlite3_step(row.get())==SQLITE_DONE);
#ifdef EVERWARD_NATIVE_TRANSPORT
    } else if ((engine.disposable || engine.publishProfile) && engine.trades.directory().filename()=="phase9-rules") {
        scream_=files().scream;
        gearEffects_=files().catalog;
        sets_=files().sets;
        std::cerr<<"Native gear set definitions="<<sets_.size()<<" loaded="<<files().setsLoaded<<'\n';
        engine.combat.onCast(engine.id,[this,&engine](Id player,int hand) {
            if (player!=engine.id || !gearEffects_) return;
            auto const& c=engine.state.profiles.at(player);
            auto now=static_cast<Id>(engine.world.tick());
            sets_.sync(c,effects_,now,effort_.exhausted);
            sets_.cast(effects_,now,engine.combat.damage().weapon(c.inventory.worn.at(hand)));
        });
        engine.combat.modifiers(engine.id,[this,&engine](Id player,int hand,std::string_view kind,
                std::string_view element,std::string const& base,double range,double own,double target) {
            if (player!=engine.id || !gearEffects_) return Combat::Bonuses{};
            auto const& c=engine.state.profiles.at(player);
            auto now=static_cast<Id>(engine.world.tick());
            sets_.sync(c,effects_,now,effort_.exhausted);
            auto bonus=nativeBonuses(engine.combat.damage(),c,sets_,effects_,now,hand,kind,element,range,own,target);
            if (families_ && !base.empty()) bonus.damage+=NativeConsumables::outgoing(*families_,base,effects_.statuses,now);
            return bonus;
        });
        std::cerr<<"Native Scream Fortify rules "<<(scream_ ? "loaded" : "unavailable")<<'\n';
        if (auto const& rule=files().stand) {
            stand_.startup=rule->startup;
            stand_.duration=rule->duration;
            stand_.cooldown=rule->cooldown;
            stand_.damage=rule->damage;
            stand_.guard=rule->guard;
            stand_.restoration=rule->restoration;
        }
        std::cerr<<"Native Final Stand rules "<<(stand_.duration ? "loaded" : "unavailable")
                 <<" restoration="<<stand_.restoration<<'\n';
#endif
    }
    s.tick=engine.world.tick();
    s.reset();
    engine.combat.defendingHand(engine.id,[&engine,&display](Id player,int previous) {
        auto current=weapon(display);
        return player==engine.id && current ? current : previous;
    });
#ifdef EVERWARD_NATIVE_TRANSPORT
    engine.combat.visibleTarget(engine.id,[this,&engine](Id player,Id target) {
        return player!=engine.id || !replicated || replicated(target);
    });
#endif
    engine.combat.armorBonus(engine.id,[this,&engine,&display](Id player,Id now,[[maybe_unused]] bool magic) {
        if (player!=engine.id) return 0.;
        auto armor=effects_.statuses.total(PlayerEffects::armor,now);
#ifdef EVERWARD_NATIVE_TRANSPORT
        armor+=effects_.statuses.total(magic ? NativeConsumables::elemental : NativeConsumables::physical,now);
        if (gearEffects_) {
            auto const& c=engine.state.profiles.at(player);
            auto hand=weapon(display);
            auto own=engine.state.battle.players.at(player).health/engine.combat.maximum(player);
            armor+=NativePerks::evaluate(c,hand,activeShield(engine.combat.damage(),c,hand),own).armor;
        }
#endif
        return armor;
    });
    engine.combat.defend(engine.id,[this,&engine,&display](Id player,Id source,int& damage) {
#ifdef EVERWARD_NATIVE_TRANSPORT
        // Never take a hit from a placement the native connection cannot
        // represent, including the interval before player control is released.
        if (player==engine.id && replicated && !replicated(source)) return true;
#endif
        return player==engine.id && defend(engine,display,source,damage);
    });
}

bool ClientCombat::defend(Gateway& engine, Presentation const& display, Id source,int& damage) {
    auto& s=effort_;
    s.advance(engine.world.tick());
    if (s.dodge) return true;
    auto tick=static_cast<Id>(s.tick);
    effects_.checkGear(engine.state.profiles.at(engine.id),weapon(display),tick);
    damage=effects_.damageTaken(damage,tick);
#ifdef EVERWARD_NATIVE_TRANSPORT
    auto const* attack=engine.combat.enemyStrike(source);
    if (gearEffects_ && damage>0) {
        auto const& c=engine.state.profiles.at(engine.id);
        sets_.sync(c,effects_,tick,s.exhausted);
        auto const& base=engine.state.battle.enemies.at(source).base;
        auto element=attack ? std::string_view(attack->element) : engine.combat.damage().enemyElement(base,source-spawnBase);
        auto extra=sets_.taken(effects_,tick,element);
        // The creature's generic melee contact has no light/heavy tag.
        // Only apply reductions valid for every attack type here.
        auto hand=weapon(display);
        auto own=engine.state.battle.players.at(engine.id).health/engine.combat.maximum(engine.id);
        auto perks=NativePerks::evaluate(c,hand,activeShield(engine.combat.damage(),c,hand),own);
        auto absorption=effects_.statuses.total(NativeConsumables::protection(element),tick);
        extra-=perks.abilityReduction+std::min(.30,perks.typedReduction(element)+absorption);
        damage=std::max(1,static_cast<int>(std::round(damage*(1.+extra))));
    }
    if (families_) {
        auto it=engine.state.battle.enemies.find(source);
        if (it!=engine.state.battle.enemies.end())
            damage=NativeConsumables::absorb(damage,*families_,it->second.base,effects_.statuses,tick);
    }
#endif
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
    // Keep the existing authored guard cost unless this action has a
    // specific stamina modifier. The existing NPC weapon basis is 100.
    double baseCost=row==s.enemies.end() ? 33. : row->second.cost;
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (attack && attack->blockStaminaMod) baseCost=100.* *attack->blockStaminaMod;
#endif
    double cost=baseCost*(1-gear(slot).stability);
    cost=effects_.blockCost(cost,tick);
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (gearEffects_) {
        auto const& base=engine.state.battle.enemies.at(source).base;
        auto type=attack ? std::string_view(attack->element) : engine.combat.damage().enemyElement(base,source-spawnBase);
        cost*=1.-effects_.statuses.total(NativeConsumables::blocking(type),tick);
    }
#endif
    bool broken=s.cur<=cost;
    s.regen=s.delay;
    if (broken) {
        s.cur=0;
        s.blocking=false;
        s.exhausted=true;
        s.rolled=false;
        s.winded=s.windedDelay;
    } else s.cur-=cost;
    engine.state.battle.players.at(engine.id).healAt=static_cast<Id>(s.tick)+engine.combat.damage().regenDelay();
    engine.trades.cancel(engine.id);
#ifdef EVERWARD_NATIVE_TRANSPORT
    // A blocked blow bypasses Combat::retaliate's ordinary damage observer.
    CombatNotice guard;
    guard.enemy=source;
    guard.player=engine.id;
    guard.incoming=true;
    auto const& base=engine.state.battle.enemies.at(source).base;
    guard.impact=guardImpact(attack,engine.combat.damage().enemyImpact(base,source-spawnBase));
    feedback(engine,std::move(guard),true,s.tick);
#endif
    s.hit=R"({"tick":)"+to_string(s.tick)+R"(,"id":)"+to_string(source-spawnBase)+R"(,"stamina":)"+
          to_string(cost)+R"(,"broken":)"+(broken?"true":"false")+R"(,"from":)"+vectorJson({mob.x,mob.y,mob.z})+"}";
    return true;
}

#ifdef EVERWARD_NATIVE_TRANSPORT
void ClientCombat::steady(StatusEffects::Tick now,bool on) { NativePerks::steady(effects_,now,on); }

void ClientCombat::feedback(Gateway& engine,CombatNotice hit,bool blocked,std::uint64_t tick) {
    auto sink=nativeNotices_.lock();
    if (!sink || sink->size()>256 || hit.enemy<=spawnBase ||
        !engine.state.battle.enemies.contains(hit.enemy)) return;
    Feedback event;
    event.tick=tick;
    event.blocked=blocked;
    if (hit.incoming) {
        // Capture both ends at contact. On a multi-step catch-up tick either
        // body can already be somewhere else when the sender drains this.
        auto const& from=engine.world.entity(hit.enemy);
        auto const& to=engine.world.entity(hit.player);
        event.attacker={from.x,from.y,from.z};
        event.victim={to.x,to.y,to.z};
        event.maximum=engine.combat.maximum(hit.player);
        auto const& enemy=engine.state.battle.enemies.at(hit.enemy);
        if (enemy.level>0 && enemy.level<=255) event.level=static_cast<std::uint8_t>(enemy.level);
        event.impact=hit.impact;
        // Grit suppresses the knockback and breakout stun, not the health
        // loss, damage row, direction or feedback event.
        for (auto const& [key,e]:effects_.statuses.active()) {
            if (e.activeAt(static_cast<Id>(tick)) && e.spec.categories.contains(tradeKey("Grit"))) {
                event.impact.distance={};
                event.impact.stun=0;
                break;
            }
        }
    } else {
        auto const& from=engine.world.entity(hit.player);
        event.attacker={from.x,from.y,from.z};
        // Resolve the flinch direction from the same contact as damage.
        // The creature can move or turn before its next network update.
        auto const& active=engine.state.battle.population.active;
        if (auto it=active.find(hit.enemy);it!=active.end()) {
            auto const& victim=engine.world.entity(hit.enemy);
            event.victim={victim.x,victim.y,victim.z};
            event.victimYaw=it->second.yaw;
        }
    }
    event.hit=std::move(hit);
    sink->push_back(std::move(event));
}
#endif

bool ClientCombat::handles(std::string_view action) {
    return action=="attack" || action=="strike" || action=="swing" || action=="ability" ||
           action=="wield" || action=="await-respawn" || action=="respawn-at" ||
           action=="respawn-home" || action=="travel" || action=="dodge" || action=="block" || action=="stagger" ||
           action=="engage" || action=="disengage";
}

void ClientCombat::event(CombatNotice const& notice, std::uint64_t tick, Id player, Gateway* engine) {
    if (notice.player!=player) return;
    (void)engine;
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (engine) feedback(*engine,notice,false,tick);
    if (notice.incoming && notice.dealt>0) {
        ++damageSerial_;
        effects_.statuses.damageReceived(static_cast<Id>(tick));
        if (!notice.periodic && notice.remaining>0 && harms_ && !notice.status.empty()) {
            auto key=tradeKey(notice.status);
            auto row=harms_->find(key);
            if (row!=harms_->end() && row->second.name==notice.status &&
                NativeEffects::inflict(row->second,effects_,static_cast<Id>(tick),notice.enemy,
                                       notice.periodicBase,notice.details.factor)) {
                if (row->second.fx && statusFx_.size()<32) statusFx_.push_back(key);
                std::cerr<<"Native NPC effect "<<notice.status<<" source="<<notice.enemy
                         <<" period="<<row->second.period<<" tick="<<tick<<'\n';
            }
        }
    }
    if (gearEffects_ && engine && notice.dealt>0 && !notice.periodic) {
        auto& v=engine->state.battle.players.at(player);
        auto now=static_cast<Id>(tick);
        auto const& c=engine->state.profiles.at(player);
        auto const& p=engine->world.entity(player);
        auto const& q=engine->world.entity(notice.enemy);
        auto distance=std::hypot(p.x-q.x,p.y-q.y,p.z-q.z);
        double maximum=engine->combat.maximum(player);
        auto const& hit=notice.details;
        sets_.sync(c,effects_,now,effort_.exhausted);
        if (!notice.incoming) sets_.spendEnrage(effects_,now,hit.kind,slots_,v.cooldowns);
        auto steal=sets_.hit(effects_,now,notice.incoming,distance,notice.remaining<=0,hit.kind,v.health/maximum,hit.weapon);
        if (!notice.incoming && v.health>0) {
            sets_.cooldowns(effects_,now,slots_,v.cooldowns);
            auto heal=steal*notice.dealt;
            auto it=c.inventory.worn.find(hit.slot);
            if (it!=c.inventory.worn.end() && it->second.instance==hit.instance) {
                auto shield=activeShield(engine->combat.damage(),c,hit.slot);
                if (hit.critical) NativePerks::onCritical(effects_,c,hit.slot,shield,now);
                heal+=NativePerks::leech(effects_,c,hit.slot,shield,now,notice.dealt);
            }
            if (heal>0) {
                heal*=1.+effects_.statuses.total(NativeConsumables::lifesteal,now);
                v.health=std::min(maximum,v.health+heal);
            }
        }
    }
#endif
    lastBlow_=tick;
    if (notice.incoming) killer_=notice.enemy;
    if (notice.incoming && !notice.remaining) {
        effects_.statuses.removeOnDeath();
        effects_.endStand();
#ifdef EVERWARD_NATIVE_TRANSPORT
        statusFx_.clear();
#endif
    }
    if (notice.enemy<=spawnBase) return;
#ifdef EVERWARD_NATIVE_TRANSPORT
    if (scream_ && notice.screamFortify && !notice.incoming && notice.dealt>0 &&
        notice.ability=="ability_voidgauntlet_scream" &&
        effects_.fortify(static_cast<Id>(tick),scream_->duration,scream_->stacks,scream_->armor)) {
        if (scream_->fx && statusFx_.size()<32) statusFx_.push_back(PlayerEffects::screamFortify);
        std::cerr<<"Native Scream Fortify applied tick="<<tick<<'\n';
    }
#endif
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
    effects_.checkGear(engine.state.profiles.at(id),weapon(display),static_cast<Id>(engine.world.tick()));
    auto& battle=engine.state.battle;
    auto& v=battle.players.at(id);
    if (v.health>0) waiting_=false;
    if (engaged_ && v.attackReady<=static_cast<Id>(engine.world.tick())) {
        try {
            engine.combat.attack(id,engaged_,weapon(display),"light");
            if (!battle.enemies.at(engaged_).health) engaged_=0;
        } catch (std::invalid_argument const&) { engaged_=0; }
    }
    refreshAbilities(engine,display);
}

// Native play does not poll the legacy view. Restore the active hand and
// any outstanding timers on login or weapon change without auto-attacking.
void ClientCombat::refreshAbilities(Gateway& engine,Presentation const& display) {
    auto id=engine.id;
    auto const& v=engine.state.battle.players.at(id);
    slots_={};
    nativeAim_={};
    activePool_=0;
    auto const& character=engine.state.profiles.at(id);
    auto const& worn=character.inventory.worn;
    auto hand=weapon(display);
    if (hand && worn.contains(hand)) {
        auto& mastery=engine.combat.mastery();
        if (auto pool=mastery.poolFor(worn.at(hand))) {
            activePool_=pool;
            for (int i=0;i<3;++i) {
                slots_[i]=mastery.ability(character,pool,i);
                if (!slots_[i].empty() && slots_[i]!=finalStand)
                    nativeAim_[i]=engine.combat.nativeAim(id,pool,slots_[i]);
            }
        }
    }
    std::erase_if(timers_,[&](auto const& timer){ return !v.cooldowns.contains(timer.first); });
    for (int i=0;i<3;++i) if (!slots_[i].empty() && v.cooldowns.contains(slots_[i])) {
        auto it=timers_.try_emplace(slots_[i],static_cast<Id>(engine.world.tick()),i).first;
        it->second.index=i;
    }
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
        if (slots_[i].empty()) out << "null";
        else out << R"({"input":"press","asks_at":0,"targets":)" << (slots_[i]!=finalStand && !nativeAim_[i]) << '}';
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

// Nothing begun at the old place goes on at the new one.
void ClientCombat::moved(Gateway& engine,Presentation& display) {
    engine.combat.cancelContacts(engine.id);
    engine.apply("stop");
    engine.trades.cancel(engine.id);
    display.craft.cancel();
    display.clientWorld.act(engine,"storage-close","null",0);
    waiting_=false;
    engaged_=0;
    ++display.warps;
}

bool ClientCombat::calm(Gateway const& engine) const {
    auto const& battle=engine.state.battle;
    return battle.players.at(engine.id).health>0 && !engaged_ &&
           (!lastBlow_ || engine.world.tick()-*lastBlow_>=quietTicks) &&
           std::ranges::none_of(battle.enemies,[&](auto const& row){ return row.second.target==engine.id; });
}

bool ClientCombat::canRecall(sqlite3* db,Gateway const& engine) const {
    if (!calm(engine)) return false;
    try { (void)supported(engine,destination(db,engine,true,false,0)); }
    catch (std::invalid_argument const&) { return false; }
    return true;
}

void ClientCombat::awaitRespawn(Gateway& engine) {
    auto& v=engine.state.battle.players.at(engine.id);
    if (v.health || !v.respawn) return;
    v.respawn=static_cast<Id>(engine.world.tick())+choiceTicks;
    waiting_=true;
}

bool ClientCombat::respawnAt(Gateway& engine,Presentation& display,Vec3 place) {
    auto const& v=engine.state.battle.players.at(engine.id);
    if (v.health || !v.respawn) return false;
    try { place=supported(engine,place); }
    catch (std::invalid_argument const&) { return false; }
    engine.combat.respawn(engine.id,place);
    moved(engine,display);
    return true;
}

std::optional<std::string> ClientCombat::order(sqlite3* db, Gateway& engine, Presentation& display,
                                                std::string_view action, std::string_view type,
                                                std::string_view text) {
    retry_.clear();
    refusal_={};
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
                require(calm(engine));
            } else require(!v.health && v.respawn);
            Id key=(home || inn || camp) ? 0 : value.integer(1,std::numeric_limits<Id>::max());
            auto point=supported(engine,home ? v.home : destination(db,engine,inn,camp,key));
            auto origin=engine.world.body(id).feet;
            if (travel) {
                engine.world.move(id,point.x,point.y,point.z);
                if (inn) recalled(db,id,now);
                combat.encounters().refresh();
            } else combat.respawn(id,point);
            moved(engine,display);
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
            require(type=="null");
            if (s.spent()) throw std::invalid_argument("Insufficient stamina");
            if (s.dodge>4) throw std::invalid_argument("Dodge still active");
            s.load(engine.state.profiles.at(id));
            s.regen=s.delay;
            s.dodge=15;
            if (s.cur<s.dodgeCost) {
                s.cur=0;
                s.winded=s.windedDelay;
                s.exhausted=s.rolled=true;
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
            if (slot!=weapon(display)) combat.cancelContacts(id,true);
            if (slot!=24) effects_.endStand();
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
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (gearEffects_ && sets_.silenced(effects_,now)) throw std::invalid_argument("Silenced");
#endif
            auto name=combat.mastery().ability(character,combat.pool(id,hand),request.slot);
            auto start=now;
            if (name==finalStand) {
                auto& worn=character.inventory.worn;
                if (!stand_.duration) throw std::invalid_argument("Missing stance rules");
                if (hand!=24 || !worn.contains(27)) throw std::invalid_argument("Shield required");
                if (v.cooldowns.contains(name) && v.cooldowns.at(name)>now)
                    throw std::invalid_argument("Ability on cooldown");
                require(now<=std::numeric_limits<Id>::max()-stand_.startup-stand_.cooldown);
                start=now+stand_.startup;
                double restoration{};
#ifdef EVERWARD_NATIVE_TRANSPORT
                if (stand_.restoration && std::ranges::any_of(
                    combat.mastery().upgrades(character,combat.pool(id,hand)),[](auto const& upgrade) {
                        return tradeKey(upgrade)==tradeKey("Upgrade_Sword_FinalStand_Heal");
                    })) restoration=stand_.restoration;
#endif
                require(effects_.startStand(character,start,stand_.duration,stand_.damage,stand_.guard,restoration));
#ifdef EVERWARD_NATIVE_TRANSPORT
                if (gearEffects_) sets_.cast(effects_,now,combat.damage().weapon(worn.at(hand)));
#endif
                v.cooldowns[name]=start+combat.abilityCooldown(id,hand,stand_.cooldown);
            } else if (request.aim && !combat.nativeAim(id,combat.pool(id,hand),name) &&
                       combat.damage().ranged(character.inventory.worn.at(hand))) {
                target=aimedAt(engine,*request.aim);
                std::vector<Id> aimed;
                if (target) aimed.push_back(target);
                auto const& dir=*request.aim;
                combat.cast(id,aimed,hand,request.slot,Vec3{dir[0],dir[1],dir[2]});
            } else {
                std::optional<Vec3> aim;
                if (request.aim) aim=Vec3{request.aim->at(0),request.aim->at(1),request.aim->at(2)};
                else require(!combat.nativeAim(id,combat.pool(id,hand),name));
                Combat::ContactTarget atContact;
#ifdef EVERWARD_NATIVE_TRANSPORT
                if (name=="ability_greataxe_executioner" && aim && replicated) {
                    // The visibility predicate holds a weak connection. Never
                    // retain the input frame, presentation or an actor pointer.
                    atContact=[id,target,&combat,&battle,&world=engine.world,shown=replicated](Vec3 dir,double reach) {
                        auto result=NativeSweep::executioner(battle.enemies,world.body(id).feet,dir,reach,target,
                            [&](Id other) { auto const& e=world.entity(other); return Vec3{e.x,e.y,e.z}; },
                            shown,[&](Id other) { return combat.meleeContact(id,other); },
                            [&](Id other) { return battle.population.active.contains(other) ?
                                combat.encounters().source(other).radius : 0.; });
                        std::cerr<<"Native combat executioner contact tick="<<world.tick()
                                 <<" visible="<<result.visible<<" in-reach="<<result.inReach
                                 <<" in-arc="<<result.inArc<<" clear="<<result.clear
                                 <<" selected="<<(result.selected ? result.selected-spawnBase : 0)<<'\n';
                        return result.selected;
                    };
                }
#endif
                combat.cast(id,request.targets,hand,request.slot,aim,std::move(atContact));
            }
            timers_[name]={start,request.slot};
            engaged_=0;
            engine.trades.cancel(id);
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << R"({"ability":)" << std::quoted(name) << R"(,"slot":)" << request.slot
                << R"(,"start":)" << start << R"(,"end":)" << v.cooldowns.at(name)
                << R"(,"mana":)" << v.mana << R"(,"hits":[]})";
            return out.str();
        }
        if (now<v.attackReady) {
            refusal_="Weapon on cooldown";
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
    } catch (std::invalid_argument const& error) {
        // Never forward free-form exception text, payloads or identifiers.
        refusal_="Invalid combat request";
        for (std::string_view reason:{"Insufficient stamina","Dodge still active",
             "Ability on cooldown","Empty ability slot","Shield required","Silenced",
             "Insufficient mana","No living target in reach","Expected horizontal aim","Expected living character",
             "Unsupported direct attack","Unsupported attack upgrade","Missing stance rules","Invalid ability rules",
             "Equip a weapon in slot 24 or 25","Weapon has no mastery rules","Enter the population simulation first",
             "Target out of reach or obstructed","Expected living enemy","Weapon on cooldown"})
            if (reason==error.what()) { refusal_=reason; break; }
        return {};
    } catch (std::out_of_range const&) {
        refusal_="Missing combat data";
        return {};
    }
}
} // namespace everward
