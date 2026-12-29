#include "database/QuestStore.hpp"

#include <algorithm>
#include <utility>

namespace everward::db {
namespace {
using I = std::int64_t;
using Key = std::uint32_t;
using Text = std::string;
constexpr auto catalog = "SELECT singleton,catalog_id FROM everward_quest_world";
constexpr auto journals = "SELECT entity_id,azoth,auto_pin FROM everward_journals";
constexpr auto quests = "SELECT entity_id,quest_id,active_flag,completed_flag,pin_order FROM everward_quests";
constexpr auto tasks = "SELECT entity_id,quest_id,task_index,progress_value FROM everward_quest_tasks";
constexpr auto achievements = "SELECT entity_id,achievement FROM everward_achievements";
constexpr auto standing = "SELECT entity_id,territory_id,rank_value,xp FROM everward_standing";

void require(bool valid) {
    if (!valid) throw std::invalid_argument("Invalid quest journal");
}

template<class T=int> T number(Value const& value) {
    I n = std::get<I>(value);
    require(std::in_range<T>(n));
    return static_cast<T>(n);
}
} // namespace

void verifyQuestSchema(Driver& db) {
    for (auto query : {catalog,journals,quests,tasks,achievements,standing})
        db.query(Text(query)+" WHERE 1=0");
}

void readQuests(Driver& db, Checkpoint& state) {
    for (auto& row : db.query(catalog)) {
        require(number(row[0])==1 && state.battle.questCatalog.empty());
        state.battle.questCatalog = std::get<Text>(row[1]);
        require(!state.battle.questCatalog.empty());
    }
    std::set<I> seen;
    for (auto& row : db.query(journals)) {
        auto id = std::get<I>(row[0]);
        require(seen.insert(id).second);
        auto& q = state.profiles.at(id).quests;
        q.azoth = std::get<I>(row[1]);
        for (auto ch : std::get<Text>(row[2])) q.autopin.push_back(ch-'0');
    }
    auto journal = [&](Row const& row) -> QuestState& {
        auto id = std::get<I>(row[0]);
        require(seen.contains(id));
        return state.profiles.at(id).quests;
    };
    for (auto& r : db.query(Text(quests)+" ORDER BY entity_id,pin_order")) {
        auto& q = journal(r);
        auto key = number<Key>(r[1]);
        auto active = number(r[2]), done = number(r[3]), pin = number(r[4]);
        require((active==0 || active==1) && (done==0 || done==1) && (active || done));
        if (active) require(q.active.try_emplace(key).second);
        if (done) require(q.completed.insert(key).second);
        if (pin) {
            require(active && std::cmp_equal(pin,q.pinned.size()+1));
            q.pinned.push_back(key);
        }
    }
    for (auto& r : db.query(tasks))
        require(journal(r).active.at(number<Key>(r[1])).emplace(number(r[2]),number(r[3])).second);
    for (auto& r : db.query(achievements))
        require(journal(r).achievements.insert(std::get<Text>(r[1])).second);
    for (auto& r : db.query(standing))
        require(journal(r).standing.emplace(number(r[1]),TradeProgress{number(r[2]),std::get<I>(r[3])}).second);
}

void checkQuests(Checkpoint const& state, Profiles const& before, Text const& previousCatalog) {
    auto& current = state.battle.questCatalog;
    require(previousCatalog.empty() || previousCatalog == current);
    require(current.empty() || (validUuid(current) && !state.battle.work.catalog.empty()));
    for (auto& [id,c] : state.profiles) {
        auto& q = c.quests;
        if (before.contains(id))
            require(std::ranges::includes(q.completed,before.at(id).quests.completed));
        if (q == QuestState{}) continue;
        require(!current.empty() && q.azoth>=0 && q.autopin.size()<=64 && !q.completed.contains(0));
        for (int flag : q.autopin) require(flag==0 || flag==1);
        std::set<Key> pinned;
        for (auto key : q.pinned) require(q.active.contains(key) && pinned.insert(key).second);
        for (auto& [key,progress] : q.active) {
            require(key!=0);
            for (auto [index,count] : progress) require(index>=0 && count>=0);
        }
        for (auto& name : q.achievements)
            require(!name.empty() && name.size()<=255 && name.find(char{})==Text::npos);
        for (auto& [region,p] : q.standing) require(region>0 && p.rank>=0 && p.xp>=0);
    }
}

// The revision lock and transaction also cover character XP, bag and purse.
// Replacing a changed journal keeps turn-in and reward delivery inseparable.
void writeQuests(Driver& db, Profiles const& previous, Text const& old, Checkpoint const& state) {
    auto& current = state.battle.questCatalog;
    if (current.empty()) return;
    if (current!=old)
        db.prepare("INSERT INTO everward_quest_world(singleton,catalog_id) VALUES (1,?)")->execute({current});
    for (auto& [id,c] : state.profiles) {
        auto& q = c.quests;
        if (previous.contains(id)) {
            if (previous.at(id).quests==q) continue;
            for (auto table : {"everward_quest_tasks","everward_quests","everward_achievements",
                               "everward_standing","everward_journals"}) {
                auto sql = Text("DELETE FROM ")+table+" WHERE entity_id=?";
                db.prepare(sql.c_str())->execute({id});
            }
        }
        if (q==QuestState{}) continue;
        Text flags;
        for (int flag : q.autopin) flags += flag ? '1' : '0';
        db.prepare("INSERT INTO everward_journals(entity_id,azoth,auto_pin) VALUES (?,?,?)")
            ->execute({id,q.azoth,flags});
        auto entry = db.prepare("INSERT INTO everward_quests(entity_id,quest_id,active_flag,completed_flag,"
                                "pin_order) VALUES (?,?,?,?,?)");
        auto step = db.prepare("INSERT INTO everward_quest_tasks(entity_id,quest_id,task_index,progress_value)"
                               " VALUES (?,?,?,?)");
        for (auto& [key,progress] : q.active) {
            auto it = std::ranges::find(q.pinned,key);
            I pin = it==q.pinned.end() ? 0 : it-q.pinned.begin()+1;
            entry->execute({id,I{key},I{1},I{q.completed.contains(key)},pin});
            for (auto [index,count] : progress) step->execute({id,I{key},I{index},I{count}});
        }
        for (auto key : q.completed)
            if (!q.active.contains(key)) entry->execute({id,I{key},I{0},I{1},I{0}});
        auto flag = db.prepare("INSERT INTO everward_achievements(entity_id,achievement) VALUES (?,?)");
        for (auto& name : q.achievements) flag->execute({id,name});
        auto region = db.prepare("INSERT INTO everward_standing(entity_id,territory_id,rank_value,xp) VALUES (?,?,?,?)");
        for (auto& [key,p] : q.standing) region->execute({id,I{key},I{p.rank},p.xp});
    }
}

} // namespace everward::db
