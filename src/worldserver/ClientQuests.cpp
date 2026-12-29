#include "worldserver/ClientQuests.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/QuestCommands.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>

namespace everward {
namespace {
using Key=std::uint32_t;
using Id=std::int64_t;
using std::to_string;
void require(bool condition) {
    if (!condition) throw std::invalid_argument("Invalid journal request");
}

struct Field {
    std::string type,text;
    Id value;
    Id number(Id top) const {
        require(type=="integer" && value>=0 && value<=top);
        return value;
    }
    std::string const& string() const {
        require(type=="text" && !text.empty() && text.size()<=64 && text.find('\0')==std::string::npos);
        return text;
    }
};

auto parse(sqlite3* db, std::string_view text, std::size_t limit) {
    sqlite3_stmt* raw{};
    int rc=sqlite3_prepare_v2(db,"SELECT key,type,value FROM json_each(?1)",-1,&raw,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt(raw,sqlite3_finalize);
    require(rc==SQLITE_OK && sqlite3_bind_text(raw,1,text.data(),static_cast<int>(text.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    auto column=[&](int i) {
        auto data=reinterpret_cast<char const*>(sqlite3_column_text(raw,i));
        require(data!=nullptr);
        return std::string(data,static_cast<std::size_t>(sqlite3_column_bytes(raw,i)));
    };
    std::map<std::string,Field> result;
    while ((rc=sqlite3_step(raw))==SQLITE_ROW) {
        auto type=column(1);
        require(result.size()<limit && (type!="integer" || sqlite3_column_type(raw,2)==SQLITE_INTEGER));
        require(result.emplace(column(0),Field{type,column(2),sqlite3_column_int64(raw,2)}).second);
    }
    require(rc==SQLITE_DONE);
    return result;
}

std::string array(auto const& values, auto render) {
    std::string result="[";
    for (auto const& value : values) {
        if (result.size()>1) result+=',';
        result+=render(value);
    }
    return result+"]";
}
std::string numbers(auto const& values) {
    return array(values,[](auto x){return to_string(x);});
}

// Local objective task states are post-order. Rebuild container completion
// and propagate the reversible inventory state (3) up the same child tree.
std::vector<std::string> rows(Quests const& journal, Character const& c, Key key, Id instance) {
    auto& tasks=journal.rules().quests.at(key).tasks;
    std::vector<int> states(tasks.size(),1),counts(tasks.size());
    for (auto step : journal.steps(c,key)) {
        auto& type=tasks.at(step.index).type;
        bool items=type=="taskhaveitems" || type=="taskhaveandreturnitems" ||
                   type=="taskgatheritems" || type=="taskgatherandreturnitems" || type=="taskrequiregatheritems";
        counts[step.index]=step.count;
        if (step.done) states[step.index]=items ? 3 : 2;
    }
    std::vector<std::string> result;
    for (std::size_t i=0;i<tasks.size();++i) {
        auto& task=tasks[i];
        bool reversible=false;
        for (int child : task.children) {
            if (states[child]>1) ++counts[i];
            if (states[child]==3) reversible=true;
        }
        if (!counts[i]) continue;
        if (!task.children.empty() && (task.type=="partialtaskcontainer" ||
            static_cast<std::size_t>(counts[i])==task.children.size())) states[i]=reversible ? 3 : 2;
        result.push_back("["+to_string(instance)+","+to_string(i)+","+to_string(tradeKey(task.id))+","+
                         to_string(counts[i])+","+to_string(states[i])+"]");
    }
    return result;
}
auto raw=[](std::string const& s){ return s; };
} // namespace

ClientQuests::Instance ClientQuests::instance(Key key) {
    if (instances_.contains(key)) return instances_.at(key);
    Id id{};
    do {
        sqlite3_randomness(sizeof(id),&id);
        id&=std::numeric_limits<Id>::max();
    } while (!id || std::ranges::any_of(instances_,[&](auto const& pair){return pair.second==id;}));
    return instances_.emplace(key,id).first->second;
}

ClientQuests::Key ClientQuests::lookup(Instance id) const {
    for (auto [key,value] : instances_) if (id==value) return key;
    throw std::invalid_argument("Stale objective");
}

void ClientQuests::refresh(Gateway& engine) {
    if (!engine.quests) return;
    auto& journal=engine.quests->journal();
    auto& c=engine.state.profiles.at(engine.id);
    auto& q=c.quests;
    if (previous_ && *previous_==q) return;
    std::erase_if(instances_,[&](auto const& pair){return !q.active.contains(pair.first);});
    std::vector<std::string> active,tasks,areas,talks;
    for (auto& [key,progress] : q.active) {
        Id id=instance(key);
        active.push_back("["+to_string(key)+","+to_string(id)+
            R"(,0,"00000000000000000000000000000000",0,0,"01","00","00","00",0,"00",[]])");
        for (auto& row : rows(journal,c,key,id)) tasks.push_back(std::move(row));
        for (auto step : journal.steps(c,key)) {
            if (step.done) continue;
            auto& t=journal.rules().quests.at(key).tasks.at(step.index);
            if (t.type=="taskconversationstate") {
                std::ostringstream out;
                out << std::quoted(t.name);
                talks.push_back(out.str());
            }
            if (t.radius>0) areas.push_back("["+to_string(id)+","+to_string(step.index)+","+
                to_string(t.x)+","+to_string(t.y)+","+to_string(t.radius)+"]");
        }
    }
    std::vector<int> achievements;
    for (auto& [index,name] : journal.rules().achievements)
        if (q.achievements.contains(name)) achievements.push_back(index);
    fields_=R"(,"objectives":{"tracked":)"+array(q.pinned,[&](Key key){return to_string(instances_.at(key));})+
        R"(,"active":)"+array(active,raw)+R"(,"tasks":)"+array(tasks,raw)+
        R"(,"achievements":)"+numbers(achievements)+R"(,"turned":)"+array(turned_,raw)+
        R"(,"areas":)"+array(areas,raw)+R"(,"talks":)"+array(talks,raw)+
        R"(,"board":null,"faction":null,"watched":[],"waiting":[],"client":)"+to_string(bytes_)+
        R"(,"autopin":)"+(q.autopin.empty() ? "null" : numbers(q.autopin))+"}";
    previous_=q;
}

std::optional<std::string> ClientQuests::order(sqlite3* db, Gateway& engine, std::string_view type,
                                               std::string_view value) {
    try {
        require(engine.quests && type=="object");
        auto args=parse(db,value,3);
        auto action=args.at("action").string();
        require(args.size()==((action=="accept" || action=="complete") ? 3u : 2u));
        auto id=engine.id;
        auto& journal=engine.quests->journal();
        auto& dialogue=engine.quests->dialogue();
        auto& c=engine.state.profiles.at(id);
        if (action=="client") {
            bytes_=static_cast<int>(args.at("bytes").number(2147483647));
            previous_.reset();
            return R"({"client":)"+to_string(bytes_)+"}";
        }
        auto list=[&](char const* name,std::size_t limit,Id top) {
            auto& field=args.at(name);
            require(field.type=="array");
            auto values=parse(db,field.text,limit);
            std::vector<Id> result;
            for (std::size_t i=0;i<values.size();++i) result.push_back(values.at(to_string(i)).number(top));
            return result;
        };
        if (action=="autopin") {
            auto flags=list("flags",64,1);
            c.quests.autopin.clear();
            for (auto flag : flags) c.quests.autopin.push_back(static_cast<int>(flag));
            return R"({"autopin":)"+numbers(flags)+"}";
        }
        engine.combat.requireAlive(id);
        engine.combat.encounters().requireParticipant(id);
        engine.trades.requireIdle(id);
        int before=engine.combat.maximum(id);
        auto next=c;
        journal.refresh(next);
        std::string answer;
        Key removed{};
        if (action=="pin") {
            next.quests.pinned.clear();
            for (Id n : list("ids",8,std::numeric_limits<Id>::max())) journal.pin(next,lookup(n),true);
            answer=R"({"tracked":)"+array(next.quests.pinned,[&](Key key){return to_string(instances_.at(key));})+"}";
        } else if (action=="abandon") {
            Id n=args.at("instance").number(std::numeric_limits<Id>::max());
            removed=lookup(n);
            journal.abandon(next,removed);
            answer=R"({"abandoned":)"+to_string(n)+"}";
        } else {
            auto& player=engine.world.entity(id);
            Vec3 position{player.x,player.y,player.z};
            auto& speaker=dialogue.require(position,args.at("npc").string());
            auto& npc=speaker.npc;
            auto menu=dialogue.view(next,engine.combat.level(id),journal,position,npc);
            if (action=="talk") {
                require(!menu.lines.empty());
                int done=0;
                for (auto& [key,p] : next.quests.active) for (auto step : journal.steps(next,key)) {
                    auto& t=journal.rules().quests.at(key).tasks.at(step.index);
                    if (!step.done && t.type=="taskconversationstate" && t.name==npc) ++done;
                }
                journal.talk(next,npc);
                answer=R"({"tasks":)"+to_string(done)+"}";
            } else {
                Key key=static_cast<Key>(args.at("id").number(std::numeric_limits<Key>::max()));
                if (action=="accept") {
                    require(menu.offers.contains(key));
                    journal.accept(next,key,npc);
                    answer=R"({"instance":)"+to_string(instance(key))+"}";
                } else {
                    require(action=="complete" && next.quests.active.contains(key));
                    Id n=instance(key);
                    auto finished=rows(journal,next,key,n);
                    journal.complete(next,key,npc,speaker.territory);
                    auto standing=journal.rules().standingTerritories.contains(speaker.territory) ?
                        journal.rules().quests.at(key).reward.standing : 0;
                    answer=R"({"instance":)"+to_string(n)+R"(,"objective":)"+to_string(key)+
                        R"(,"mission":0,"tasks":)"+array(finished,raw)+R"(,"xp":)"+to_string(next.xp-c.xp)+
                        R"(,"coin":)"+to_string(next.currency-c.currency)+R"(,"azoth":)"+to_string(next.quests.azoth-c.quests.azoth)+
                        R"(,"standing":)"+to_string(standing)+R"(,"territory":)"+to_string(speaker.territory)+
                        R"(,"owed":[],"tick":)"+to_string(engine.world.tick())+"}";
                    removed=key;
                }
            }
        }
        journal.validate(next);
        c=std::move(next);
        engine.combat.resize(id,before);
        if (removed) instances_.erase(removed);
        if (action=="complete") {
            turned_.push_back(answer);
            if (turned_.size()>8) turned_.pop_front();
        }
        previous_.reset();
        return answer;
    } catch (std::invalid_argument const&) { return {}; }
      catch (std::out_of_range const&) { return {}; }
}
} // namespace everward
