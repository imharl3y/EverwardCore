#include "worldserver/ClientQuests.hpp"
#include "game/BundledContent.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/QuestCommands.hpp"
#include "game/NativeJournal.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/WorldEntry.hpp"
#include "worldserver/NativeSpeaker.hpp"
#include "game/ShedStream.hpp"
#include <cmath>
#include <iostream>
#endif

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
    std::vector<std::string> result;
    for (auto const& row:NativeJournal::tasks(journal,c,key,instance))
        result.push_back("["+to_string(instance)+","+to_string(row.index)+","+to_string(row.key)+","+
                         to_string(row.count)+","+to_string(row.state)+"]");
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
        if (BundledContent::unlocked(q.achievements,name)) achievements.push_back(index);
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
#ifdef EVERWARD_NATIVE_TRANSPORT
bool ClientQuests::held(std::optional<Commit> const& commit) {
    if (speakerKey_ && speakerKey_!=commit) {
        speakerKey_.reset();
        speaker_.clear();
        topics_.clear();
        return true;
    }
    return false;
}

bool ClientQuests::cancel(std::span<std::uint8_t const> args) {
    return speakerKey_ && std::ranges::equal(*speakerKey_,args) && held({});
}

bool ClientQuests::npc(sqlite3* db,Gateway& e,NativeInteraction const& a) {
    held({});
    if (!e.quests || a.kind!=63 || a.label.size()>512) return false;
    auto pos=e.world.body(e.id).feet;
    auto match=NativeSpeaker::resolve(e.quests->dialogue(),pos,a);
    if (match.npc.empty()) {
        std::cerr<<"Native NPC match refused tick="<<e.world.tick();
        match.report(std::cerr,pos,a);
        std::cerr<<'\n';
        return false;
    }
    speaker_=match.npc;
    std::ostringstream query;
    query<<R"({"action":"talk","npc":)"<<std::quoted(speaker_)<<"}";
    bool ok=order(db,e,"object",query.str()).has_value();
    if (ok) speakerKey_=a.key;
    else speaker_.clear();
    e.metrics.note("npc",ok);
    std::cerr<<"Native NPC conversation "<<(ok ? "accepted" : "refused")<<" npc="<<match.npc
             <<" tick="<<e.world.tick()<<'\n';
    return ok;
}

bool ClientQuests::receive(sqlite3* db,Gateway& e,unsigned type,std::span<std::uint8_t const> args,
                           std::uint64_t entity,std::uint64_t target,bool& rejectedConversation) {
    rejectedConversation=false;
    bool conversation=type==3772 || type==794 || type==3158 || type==5397;
    if (!conversation && type!=2709 && type!=1458 && type!=3836) return false;
    auto offset=conversation ? 0x1c116d259b43203dULL : 0x588a5c029aec02acULL;
    if (!e.quests || target!=entity+offset) return false;
    auto& c=e.state.profiles.at(e.id);
    auto& journal=e.quests->journal();
    auto number=[](std::span<std::uint8_t const> v) {
        std::uint64_t result{};
        for (auto b:v) result=(result<<8)|b;
        return result;
    };
    auto vector=[&](std::size_t width,std::size_t limit) {
        // Each supported vector is bounded below the multi-byte VLQ range.
        require(!args.empty() && args.front()<=limit && args.size()==1+args.front()*width);
        std::vector<std::uint64_t> values;
        for (std::size_t i=1;i<args.size();i+=width) values.push_back(number(args.subspan(i,width)));
        return values;
    };
    auto apply=[&](std::string const& request){return order(db,e,"object",request).has_value();};
    auto handle=[&]() -> bool {
        if (type==2709) {
            auto flags=vector(1,64);
            if (flags.empty() || std::ranges::equal(flags,c.quests.autopin)) return true;
            return apply(R"({"action":"autopin","flags":)"+numbers(flags)+"}");
        }
        if (type==1458) {
            auto ids=vector(8,8);
            // Login sends an empty tracked list before it receives the journal.
            if (!std::exchange(pinRequest_,true) && ids.empty()) return true;
            if (std::set<std::uint64_t>(ids.begin(),ids.end()).size()!=ids.size()) return false;
            return apply(R"({"action":"pin","ids":)"+numbers(ids)+"}");
        }
        if (type==3836)
            return args.size()==8 && apply(R"({"action":"abandon","instance":)"+to_string(number(args))+"}");
        if (!speakerKey_) return false;
        auto const& dialogue=e.quests->dialogue();
        auto pos=e.world.body(e.id).feet;
        (void)dialogue.require(pos,speaker_);
        if (type==3158) {
            if (args.size()!=4 || topics_.size()>=64) return false;
            topics_.insert(static_cast<Key>(number(args)));
            return true;
        }
        if (type==5397) {
            auto ids=vector(4,64);
            e.combat.requireAlive(e.id);
            e.combat.encounters().requireParticipant(e.id);
            e.trades.requireIdle(e.id);
            auto next=c;
            auto pending=topics_;
            for (auto id:ids) {
                if (!pending.erase(static_cast<Key>(id))) continue;
                auto menu=dialogue.view(next,e.combat.level(e.id),journal,pos,speaker_);
                auto match=std::ranges::find_if(menu.topics,[&](auto const& t){return tradeKey(t.id)==id;});
                std::string topic;
                if (match!=menu.topics.end())
                    topic=dialogue.choose(next,e.combat.level(e.id),journal,pos,speaker_,match->id).id;
                // A known topic hidden by level or dialogue gates cannot be
                // reintroduced by a quest task referencing the same topic.
                else if (!dialogue.definesTopic(speaker_,static_cast<Key>(id)))
                    for (auto const& [key,progress]:next.quests.active)
                    for (auto step:journal.steps(next,key)) {
                        auto const& t=journal.rules().quests.at(key).tasks.at(step.index);
                        if (!step.done && t.type=="taskconversationtopic" && t.name==speaker_ &&
                            tradeKey(t.topic)==id) topic=t.topic;
                    }
                if (!topic.empty()) journal.talk(next,speaker_,topic);
            }
            journal.validate(next);
            c=std::move(next);
            topics_=std::move(pending);
            return true;
        }
        if (args.size()!=4) return false;
        Key id=static_cast<Key>(number(args));
        std::ostringstream query;
        query<<R"({"action":")"<<(type==3772 ? "accept" : "complete")<<R"(","id":)"<<id
             <<R"(,"npc":)"<<std::quoted(speaker_)<<"}";
        if (type==3772) return apply(query.str());
        if (!turnIn_.empty() || !c.quests.active.contains(id)) return false;
        for (auto const& [key,progress]:c.quests.active) instance(key);
        auto finalTasks=NativeJournal::encode(journal,c,instances_,sequence_+1,id);
        if (!apply(query.str())) return false;
        ++sequence_;
        turnIn_=std::move(finalTasks);
        return true;
    };
    bool ok=false;
    try { ok=handle(); }
    catch (std::invalid_argument const&) {}
    catch (std::out_of_range const&) {}
    // Startup resends autopin preferences even on characters with no quests.
    // They are not a journal action by the player.
    if (type!=2709) e.metrics.note("objective",ok);
    if (!ok || type!=2709) {
        std::cerr<<"Native objective request="<<type<<(ok ? " accepted" : " refused");
        if (type==3772 || type==794) {
            std::cerr<<" npc="<<(speaker_.empty() ? "none" : speaker_)<<" bytes="<<args.size();
            if (args.size()==4) {
                auto key=static_cast<Key>(number(args));
                std::cerr<<" objective="<<key<<" in-catalog="<<journal.rules().quests.contains(key);
                if (auto it=journal.rules().quests.find(key);it!=journal.rules().quests.end())
                    std::cerr<<" name="<<it->second.id;
                if (!ok && type==3772) {
                    auto why=journal.blocker(c,key,speaker_);
                    if (why.empty() && !e.quests->dialogue().placed(journal.rules().quests.at(key).destination))
                        why="unplaced-turn-in";
                    std::cerr<<" reason="<<(why.empty() ? "dialogue-or-transaction" : why);
                }
            }
            rejectedConversation=!ok;
        }
        std::cerr<<'\n';
    }
    return true;
}

void ClientQuests::publish(Gateway& e,WorldUpdates& changes,WorldEntry& entry,ShedStream& stream) {
    if (!e.quests) return;
    auto const& c=e.state.profiles.at(e.id);
    auto const& q=c.quests;
    auto const& journal=e.quests->journal();
    if (xp_>=0 && (xp_!=c.xp || rested_!=c.rested)) {
        auto level=e.combat.level(e.id);
        NativeJournal out;
        out.number(70); out.number(899);
        if (level!=level_) { out.fixed(3); out.fixed(1); out.fixed(level-1,4); }
        else out.fixed(2);
        out.fixed(3); out.fixed(c.xp,4); out.fixed(c.rested,4);
        changes.set(1,70,std::move(out.data));
        level_=level;
    }
    if (xp_<0) level_=e.combat.level(e.id);
    xp_=c.xp; rested_=c.rested;
    if (!turnIn_.empty()) {
        changes.set(1,22,std::exchange(turnIn_,{}));
        followUp_=e.world.tick()+2;
        return;
    }
    if (e.world.tick()<followUp_ || (sent_ && *sent_==q)) return;
    if (sent_ && (q.achievements!=sent_->achievements || q.completed!=sent_->completed)) {
        std::vector<int> earned,revoked;
        for (auto const& [index,key]:journal.rules().achievements) {
            bool was=sent_->achievements.contains(key),now=q.achievements.contains(key);
            if (was!=now) (now ? earned : revoked).push_back(index);
        }
        entry.progressUpdate(stream,c,earned,revoked);
    }
    if (!sent_ ? !q.active.empty() : (q.active!=sent_->active || q.pinned!=sent_->pinned || followUp_)) {
        std::erase_if(instances_,[&](auto const& pair){return !q.active.contains(pair.first);});
        for (auto const& [key,progress]:q.active) instance(key);
        auto packet=NativeJournal::encode(journal,c,instances_,++sequence_);
        std::cerr<<"Native objective journal active="<<q.active.size()<<" pinned="<<q.pinned.size()
                 <<" bytes="<<packet.size()<<'\n';
        changes.set(1,22,std::move(packet));
    }
    followUp_=0;
    sent_=q;
}
#endif
} // namespace everward
