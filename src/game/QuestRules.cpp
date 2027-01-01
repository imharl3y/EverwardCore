#include "game/QuestRules.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Id = std::uint32_t;
using Count = std::int64_t;
constexpr int maxItem = (1 << 20) - 1;

void check(bool valid, char const* message = "Invalid quest catalog") {
    if (!valid) throw std::invalid_argument(message);
}

struct Row {
    sqlite3_stmt* stmt;

    Count integer(int col, Count low, Count high) const {
        check(sqlite3_column_type(stmt,col) == SQLITE_INTEGER);
        auto value = sqlite3_column_int64(stmt,col);
        check(value >= low && value <= high);
        return value;
    }
    int number(int col, int low = 0, int high = std::numeric_limits<int>::max()) const {
        return static_cast<int>(integer(col,low,high));
    }
    Id key() const { return static_cast<Id>(integer(0,1,std::numeric_limits<Id>::max())); }
    bool flag(int col) const { return number(col,0,1) != 0; }
    double coordinate(int col) const {
        int type = sqlite3_column_type(stmt,col);
        check(type == SQLITE_INTEGER || type == SQLITE_FLOAT);
        double value = sqlite3_column_double(stmt,col);
        check(std::isfinite(value) && std::abs(value) <= 1e7);
        return value;
    }
    std::string text(int col, bool empty = false) const {
        check(sqlite3_column_type(stmt,col) == SQLITE_TEXT);
        auto p = reinterpret_cast<char const*>(sqlite3_column_text(stmt,col));
        int size = sqlite3_column_bytes(stmt,col);
        check(p && (empty || size > 0) && size <= 4096 &&
              std::char_traits<char>::length(p) == static_cast<std::size_t>(size));
        return p;
    }
};

// A post-order task index is part of the persisted progress key. Require a
// single connected tree with each child occurring exactly once in row order.
void validateTree(std::vector<QuestTask> const& tasks) {
    check(!tasks.empty(),"Quest has no tasks");
    std::vector<int> start, depth;
    for (auto& row : tasks) {
        bool container = row.type == "simpletaskcontainer" || row.type == "consecutivetaskcontainer" ||
                         row.type == "partialtaskcontainer";
        check(container == !row.children.empty(),"Invalid task container");
        int cursor = static_cast<int>(start.size());
        int height = 0;
        for (auto child = row.children.rbegin(); child != row.children.rend(); ++child) {
            check(*child == cursor-1,"Invalid quest task order");
            auto i = static_cast<std::size_t>(*child);
            cursor = start.at(i);
            height = std::max(height,depth.at(i)+1);
        }
        check(height <= 32,"Quest task tree too deep");
        start.push_back(cursor);
        depth.push_back(height);
    }
    check(start.back() == 0,"Disconnected quest task tree");
}
} // namespace

QuestRules::QuestRules(std::filesystem::path const& dir) {
    auto path = (dir/"quests.sqlite").u8string();
    sqlite3* raw{};
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    check(rc == SQLITE_OK,"Cannot open quests.sqlite");
    check(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr) == SQLITE_OK);
    auto rows = [&](char const* sql, auto visit) {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(raw,sql,-1,&stmt,nullptr) == SQLITE_OK,"Missing quest tables or columns");
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(stmt,sqlite3_finalize);
        int status;
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) visit(Row{stmt});
        check(status == SQLITE_DONE,"Cannot read quest table");
    };
    rows("SELECT format,id,azoth_cap FROM metadata",[&](Row r) {
        check(identity.empty() && r.number(0) == 1);
        identity = r.text(1);
        check(validUuid(identity),"Invalid quest catalog identity");
        azothCap = r.number(2,1);
    });
    check(!identity.empty());
    rows("SELECT key,id,type,destination,achievement,requires_achievement,level,repeatable,abandonable,"
         "unsupported,xp,copper,standing,azoth,chance,tokens,reputation FROM quests",[&](Row r) {
        QuestRule q;
        q.id = r.text(1);
        check(tradeKey(q.id) == r.key(),"Quest key does not match objective name");
        q.type = r.text(2);
        q.destination = r.text(3,true);
        q.achievement = r.text(4,true);
        q.requiresAchievement = r.text(5,true);
        q.level = r.number(6);
        q.repeatable = r.flag(7);
        q.abandonable = r.flag(8);
        q.unsupportedReward = r.flag(9);
        q.reward = {r.number(10),r.number(11),r.number(12),r.number(13),r.number(14,0,100),
                    r.number(15),r.number(16),{}};
        check(quests.emplace(r.key(),std::move(q)).second,"Duplicate quest");
    });
    check(!quests.empty(),"Empty quest catalog");
    auto quest = [&](Row r) -> QuestRule& {
        auto it = quests.find(r.key());
        check(it != quests.end(),"Unknown quest reference");
        return it->second;
    };
    rows("SELECT quest,idx,id,type,name,target,topic,tag,quantity,definition,chance,stay,x,y,radius "
         "FROM tasks ORDER BY quest,idx",[&](Row r) {
        auto& tasks = quest(r).tasks;
        check(tasks.size() == static_cast<std::size_t>(r.number(1,0,4095)),"Noncontiguous quest tasks");
        tasks.push_back({r.text(2),r.text(3),r.text(4,true),r.text(5,true),r.text(6,true),r.text(7,true),
                         r.number(8,1),r.number(9,0,maxItem),r.number(10,0,100),r.flag(11),{},
                         r.coordinate(12),r.coordinate(13),r.coordinate(14)});
        check(tasks.back().radius >= 0);
    });
    rows("SELECT quest,parent,ordinal,child FROM children ORDER BY quest,parent,ordinal",[&](Row r) {
        auto& tasks = quest(r).tasks;
        int parent = r.number(1,1,static_cast<int>(tasks.size())-1);
        auto& children = tasks[static_cast<std::size_t>(parent)].children;
        check(children.size() == static_cast<std::size_t>(r.number(2,0,19)));
        children.push_back(r.number(3,0,parent-1));
    });
    for (auto& [key,q] : quests) validateTree(q.tasks);
    rows("SELECT quest,npc FROM offers",[&](Row r){ check(quest(r).offers.insert(r.text(1)).second); });
    rows("SELECT quest,definition,quantity FROM rewards",[&](Row r) {
        check(quest(r).reward.items.emplace(r.number(1,1,maxItem),r.number(2,1,10000)).second);
    });
    rows("SELECT base,tag FROM families",[&](Row r){ check(families[r.text(0)].insert(r.text(1)).second); });
    rows("SELECT step,cost FROM standing ORDER BY step",[&](Row r) {
        check(standing.size() == static_cast<std::size_t>(r.number(0)));
        standing.push_back(r.number(1,1));
    });
    rows("SELECT definition FROM mission_items",[&](Row r){ check(missionItems.insert(r.number(0,1,maxItem)).second); });
    rows("SELECT name FROM sqlite_master WHERE type='table' AND name='standing_territories'",[&](Row) {
        rows("SELECT id FROM standing_territories",[&](Row r) {
            check(standingTerritories.insert(r.number(0,1)).second);
        });
    });
    rows("SELECT name FROM sqlite_master WHERE type='table' AND name='achievements'",[&](Row) {
        rows("SELECT number,name FROM achievements",[&](Row r) {
            check(achievements.emplace(r.number(0),r.text(1)).second);
        });
    });
}

} // namespace everward
