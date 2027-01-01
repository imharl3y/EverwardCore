#include "game/Dialogue.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
void check(bool condition, char const* why = "Invalid dialogue catalog") {
    if (!condition) throw std::invalid_argument(why);
}

struct Row {
    sqlite3_stmt* s;
    std::uint32_t key(int i) const {
        auto value = sqlite3_column_int64(s,i);
        check(sqlite3_column_type(s,i)==SQLITE_INTEGER && value>=0 && value<=UINT32_MAX);
        return static_cast<std::uint32_t>(value);
    }
    int integer(int i, int max=INT32_MAX) const {
        auto value = key(i);
        check(value<=static_cast<std::uint32_t>(max));
        return static_cast<int>(value);
    }
    double number(int i) const {
        int type = sqlite3_column_type(s,i);
        auto value = sqlite3_column_double(s,i);
        check((type==SQLITE_FLOAT || type==SQLITE_INTEGER) && std::isfinite(value) && std::abs(value)<=1e7);
        return value;
    }
    std::string text(int i, bool empty=false) const {
        check(sqlite3_column_type(s,i)==SQLITE_TEXT);
        auto value = reinterpret_cast<char const*>(sqlite3_column_text(s,i));
        int size = sqlite3_column_bytes(s,i);
        check(value && (empty || size) && size<=8192 && std::char_traits<char>::length(value)==std::size_t(size));
        return value;
    }
};

double distance(Vec3 p, Speaker const& speaker) {
    auto q = speaker.position;
    return std::hypot(q.x-p.x,q.y-p.y,q.z-p.z);
}

std::string lower(std::string name) {
    for (char& c : name)
        if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    return name;
}
}

Dialogue::Dialogue(std::filesystem::path const& directory) {
    auto path = (directory/"dialogue.sqlite").u8string();
    sqlite3* raw{};
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    check(rc==SQLITE_OK,"Cannot open dialogue.sqlite");
    check(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK);
    auto rows = [&](char const* sql, auto visit) {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(raw,sql,-1,&stmt,nullptr)==SQLITE_OK);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(stmt,sqlite3_finalize);
        int status;
        while ((status=sqlite3_step(stmt))==SQLITE_ROW) visit(Row{stmt});
        check(status==SQLITE_DONE);
    };
    rows("SELECT format,population FROM metadata",[&](Row r) {
        check(population_.empty() && r.integer(0)==1);
        population_=r.text(1);
        check(validUuid(population_));
    });
    auto& known=placed_;
    rows("SELECT spawn,npc,name,x,y,z,territory,reach FROM speakers",[&](Row r) {
        Speaker speaker{lower(r.text(1)),r.text(2),{r.number(3),r.number(4),r.number(5)},r.integer(6,65535),r.number(7)};
        check(speaker.reach>0 && speaker.reach<=12);
        known.insert(speaker.npc);
        check(speakers_.emplace(r.integer(0),std::move(speaker)).second);
    });
    rows("SELECT id,npc,line,level,achievement,completed,active,task FROM states",[&](Row r) {
        State state;
        state.npc=lower(r.text(1));
        state.line=r.text(2);
        state.level=r.integer(3,1000);
        state.achievement=lower(r.text(4,true));
        state.completed=r.key(5);
        state.active=r.key(6);
        state.task=lower(r.text(7,true));
        check(known.contains(state.npc) && (state.task.empty() || state.active));
        check(states_.emplace(r.integer(0),std::move(state)).second);
    });
    rows("SELECT state,topic,prompt,response,unlock,level,achievement FROM topics ORDER BY state,topic",[&](Row r) {
        int id = r.integer(0);
        check(states_.contains(id));
        auto& options = states_.at(id).options;
        Topic topic{lower(r.text(1)),r.text(2),r.text(3),lower(r.text(4,true))};
        check(std::ranges::none_of(options,[&](auto& other){ return other.topic.id==topic.id; }));
        options.push_back({std::move(topic),r.integer(5,1000),lower(r.text(6,true))});
    });
    rows("SELECT state,quest FROM offers",[&](Row r) {
        auto id = r.integer(0);
        auto quest = r.key(1);
        check(quest && states_.contains(id) && states_.at(id).offers.insert(quest).second);
    });
    check(!population_.empty() && !states_.empty() && !speakers_.empty());
}

std::vector<Speaker> Dialogue::nearby(Vec3 p, double radius) const {
    check(radius>0 && radius<=192 && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),
          "Invalid dialogue search");
    std::vector<Speaker> found;
    for (auto& [spawn,speaker] : speakers_)
        if (distance(p,speaker)<=radius) found.push_back(speaker);
    std::ranges::stable_sort(found,{},[&](Speaker const& s){return distance(p,s);});
    return found;
}

Speaker const& Dialogue::require(Vec3 p, std::string const& npc) const {
    auto name = lower(npc);
    Speaker const* best{};
    double nearest{};
    for (auto& [spawn,speaker] : speakers_) {
        if (speaker.npc!=name) continue;
        auto d = distance(p,speaker);
        if (d<=speaker.reach && (!best || d<nearest)) {
            best=&speaker;
            nearest=d;
        }
    }
    check(best!=nullptr,"Unknown NPC or outside interaction range");
    return *best;
}

bool Dialogue::definesTopic(std::string const& npc,std::uint32_t topic) const {
    for (auto const& [id,state]:states_)
        if (state.npc==npc && std::ranges::any_of(state.options,[&](auto const& option){
            return tradeKey(option.topic.id)==topic;
        })) return true;
    return false;
}

Conversation Dialogue::view(Character const& c, int level, Quests const& quests, Vec3 p, std::string const& npc) const {
    auto& speaker = require(p,npc);
    Conversation result;
    std::set<std::string> lines, topics;
    for (auto& [id,state] : states_) {
        if (state.npc!=speaker.npc || state.level>level || !Quests::meets(c,state.achievement)) continue;
        if (state.completed && !c.quests.completed.contains(state.completed)) continue;
        if (state.active && !c.quests.active.contains(state.active)) continue;
        if (!state.task.empty() && !quests.started(c,state.active,state.task)) continue;
        if (lines.insert(state.line).second) result.lines.push_back(state.line);
        for (auto& option : state.options)
            if (option.level<=level && Quests::meets(c,option.achievement) && topics.insert(option.topic.id).second)
                result.topics.push_back(option.topic);
        for (auto key : state.offers)
            if (quests.available(c,key,speaker.npc) && placed(quests.rules().quests.at(key).destination))
                result.offers.insert(key);
    }
    return result;
}

Topic Dialogue::choose(Character& c, int level, Quests const& quests, Vec3 p, std::string const& npc,
                       std::string const& topic) const {
    auto menu = view(c,level,quests,p,npc);
    auto selected = std::ranges::find(menu.topics,lower(topic),&Topic::id);
    check(selected!=menu.topics.end(),"Conversation topic unavailable");
    if (!selected->unlock.empty()) c.quests.achievements.insert(selected->unlock);
    return *selected;
}

} // namespace everward
