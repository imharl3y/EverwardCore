#include "worldserver/ClientCraft.hpp"
#include "worldserver/Gateway.hpp"
#include "game/Trades.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>

namespace everward {
namespace {
constexpr std::uint64_t craftTicks=32; // local_craft.CRAFT_TICKS

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid craft request");
}

Vec3 position(Gateway const& engine) {
    auto& player=engine.world.entity(engine.id);
    return {player.x,player.y,player.z};
}

// Require exactly the four host fields. Reject duplicate keys, JSON
// booleans, fractional identifiers and invalid extra ingredient choices.
constexpr auto request=R"sql(
    SELECT json_extract(?1,'$.recipe'),json_extract(?1,'$.quantity'),json_extract(?1,'$.station'),
           i.type,i.value
    FROM (SELECT 1) LEFT JOIN json_each(?1,'$.ingredients') i
    WHERE (SELECT count(*) FROM json_each(?1))=4
      AND json_type(?1,'$.recipe')='integer' AND json_extract(?1,'$.recipe') BETWEEN 0 AND 4294967295
      AND json_type(?1,'$.quantity')='integer' AND json_extract(?1,'$.quantity') BETWEEN 1 AND 10000
      AND json_type(?1,'$.station')='text'
      AND json_type(?1,'$.ingredients')='array' AND json_array_length(?1,'$.ingredients')<=16
    ORDER BY i.key
)sql";
}

std::optional<std::string> ClientCraft::order(sqlite3* db, Gateway& engine, Presentation& display,
                                               std::string_view action, std::string_view type,
                                               std::string_view value) {
    try {
        if (action=="cancel-craft") {
            require(type=="null");
            bool active=busy();
            cancel();
            return active ? R"({"cancelled":true})" : R"({"cancelled":false})";
        }
        require(action=="craft" && type=="object" && !busy());
        CraftOrder parsed;
        sqlite3_stmt* raw{};
        int rc=sqlite3_prepare_v2(db,request,-1,&raw,nullptr);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
        require(rc==SQLITE_OK && sqlite3_bind_text(raw,1,value.data(),static_cast<int>(value.size()),SQLITE_TRANSIENT)==SQLITE_OK);
        require(sqlite3_step(raw)==SQLITE_ROW);
        parsed.recipe=static_cast<std::uint32_t>(sqlite3_column_int64(raw,0));
        parsed.quantity=sqlite3_column_int(raw,1);
        auto station=reinterpret_cast<char const*>(sqlite3_column_text(raw,2));
        require(station!=nullptr);
        std::string location(station,static_cast<std::size_t>(sqlite3_column_bytes(raw,2)));
        do {
            if (sqlite3_column_type(raw,3)==SQLITE_NULL) break; // empty array
            std::string_view kind(reinterpret_cast<char const*>(sqlite3_column_text(raw,3)));
            auto pick=sqlite3_column_int64(raw,4);
            require(kind=="null" || (kind=="integer" && 1<=pick && pick<(1<<20)));
            parsed.choices.push_back(static_cast<int>(pick));
        } while ((rc=sqlite3_step(raw))==SQLITE_ROW);
        require(rc==SQLITE_DONE || parsed.choices.empty());
        begin(engine,display,std::move(location),std::move(parsed));
        return status();
    } catch (std::invalid_argument const&) { return {}; }
      catch (std::out_of_range const&) { return {}; }
}

void ClientCraft::begin(Gateway& engine,Presentation& display,std::string station,CraftOrder intent) {
    require(!busy());
    auto id=engine.id;
    engine.combat.encounters().requireParticipant(id);
    engine.combat.requireAlive(id);
    engine.trades.requireIdle(id);
    ClientCraft job;
    job.recipe_=intent.recipe;
    job.quantity_=intent.quantity;
    job.station_=std::move(station);
    job.choices_=std::move(intent.choices);
    auto& book=engine.trades.crafting();
    auto& recipe=book.recipe(job.recipe_);
    require(job.choices_.size()==recipe.ingredients.size());
    job.name_=recipe.name;
    using namespace std::chrono;
    auto epoch=duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    book.preflight(engine.state.profiles.at(id),position(engine),job.station_,job.recipe_,
                   job.quantity_,job.choices_,epoch);
    job.start_=engine.world.tick();
    require(job.start_<=std::numeric_limits<std::uint64_t>::max()-craftTicks);
    job.id_=std::max(id_+1,job.start_);
    job.end_=job.start_+craftTicks;
    job.state_=State::crafting;
    display.live.stop();
    *this=std::move(job);
}

void ClientCraft::refresh(Gateway& engine) {
    if (!busy()) return;
    try {
        auto id=engine.id;
        engine.combat.requireAlive(id);
        require(engine.trades.crafting().inReach(position(engine),station_));
        if (engine.world.tick()<end_) return;
        result_=engine.trades.craft(id,station_,recipe_,quantity_,choices_);
        state_=State::completed;
    } catch (std::invalid_argument const&) { cancel(); }
      catch (std::out_of_range const&) { cancel(); }
}

std::string ClientCraft::status() const {
    if (state_==State::idle) return "null";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    auto state=busy() ? "crafting" : state_==State::completed ? "completed" : "cancelled";
    out << R"({"id":)" << id_ << R"(,"state":)" << std::quoted(state)
        << R"(,"recipe":)" << recipe_ << R"(,"name":)" << std::quoted(name_)
        << R"(,"quantity":)" << quantity_ << R"(,"station":)" << std::quoted(station_)
        << R"(,"start_tick":)" << start_ << R"(,"end_tick":)" << end_
        << R"(,"reason":)" << (state_==State::cancelled ? R"("Cancelled")" : "null")
        << R"(,"items":[)";
    if (result_.count) out << '[' << result_.definition << ',' << result_.count << ']';
    out << ']';
    if (result_.unlock) out << R"(,"camp_unlock":)" << result_.unlock;
    return out.str()+"}";
}

void ClientCraft::append(std::ostream& out, Character const& character, Crafting const& book) const {
    out << R"(,"crafting":)" << status() << R"(,"first_crafts":[)";
    std::set<int> first;
    for (auto id : character.firstCrafts) {
        auto achievement=book.recipe(id).achievement;
        if (achievement>=0) first.insert(achievement);
    }
    for (auto it=first.begin();it!=first.end();++it) {
        if (it!=first.begin()) out << ',';
        out << *it;
    }
    out << ']';
}
} // namespace everward
