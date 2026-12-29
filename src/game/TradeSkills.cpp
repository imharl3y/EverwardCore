#include "game/TradeSkills.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <limits>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Id = std::uint32_t;
using Points = std::int64_t;
constexpr auto maxRank = std::numeric_limits<int>::max();

void check(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid trade skill rules or progression");
}

struct Row {
    sqlite3_stmt* s;
    Points number(int i, Points low, Points high) const {
        check(sqlite3_column_type(s,i) == SQLITE_INTEGER);
        auto n = sqlite3_column_int64(s,i);
        check(n >= low && n <= high);
        return n;
    }
    Id id(int i) const { return static_cast<Id>(number(i,1,std::numeric_limits<Id>::max())); }
    int integer(int i, int low = 0, int high = maxRank) const { return static_cast<int>(number(i,low,high)); }
    std::string text(int i) const {
        check(sqlite3_column_type(s,i) == SQLITE_TEXT);
        auto n = sqlite3_column_bytes(s,i);
        auto p = reinterpret_cast<char const*>(sqlite3_column_text(s,i));
        check(p && n > 0 && n <= 255 && std::char_traits<char>::length(p) == std::size_t(n));
        return p;
    }
};
} // namespace

TradeSkills::TradeSkills(std::filesystem::path const& dir) {
    auto path = (dir/"trades.sqlite").u8string();
    sqlite3* raw{};
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (rc != SQLITE_OK) throw std::invalid_argument("Cannot open trades.sqlite");
    check(sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr) == SQLITE_OK);
    auto rows = [&](char const* query, auto consume) {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(raw,query,-1,&stmt,nullptr) == SQLITE_OK);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(stmt,sqlite3_finalize);
        int status;
        while ((status = sqlite3_step(stmt)) == SQLITE_ROW) consume(Row{stmt});
        check(status == SQLITE_DONE);
    };
    std::set<std::string> names;
    rows("SELECT id,name,cap,post,cost FROM skills", [&](Row r) {
        auto label = r.text(1);
        auto post = r.id(3);
        check(names.insert(label).second && names.insert(label+"_postcap").second);
        check(skills_.emplace(r.id(0),Skill{label,post,r.integer(2,1,1000),0,{}}).second);
        check(skills_.emplace(post,Skill{label+"_postcap",0,0,r.integer(4,1),{}}).second);
    });
    check(!skills_.empty());
    rows("SELECT skill,step,cost,reward FROM ranks ORDER BY skill,step", [&](Row r) {
        auto it = skills_.find(r.id(0));
        check(it != skills_.end());
        auto& skill = it->second;
        check(r.integer(1,0,skill.cap-1) == static_cast<int>(skill.steps.size()));
        skill.steps.push_back({r.integer(2,1),r.integer(3)});
    });
    for (auto& [id,skill] : skills_) check(static_cast<int>(skill.steps.size()) == skill.cap);
    rows("SELECT name,xp FROM events", [&](Row r) {
        check(events_.emplace(r.text(0),r.integer(1)).second);
    });
}

std::string TradeSkills::name(Id id) const {
    auto it = skills_.find(id);
    return it == skills_.end() ? std::string{} : it->second.name;
}

Points TradeSkills::event(std::string const& label) const {
    auto it = events_.find(label);
    return it == events_.end() ? 0 : it->second;
}

void TradeSkills::validate(Character const& c) const {
    for (auto& [id,p] : c.trades) {
        check(known(id) && p.rank >= 0 && p.xp >= 0);
        auto& skill = skills_.at(id);
        if (skill.repeatCost) {
            // Historical saves may already track a post-cap progression
            // before the base skill has reached its current expansion cap.
            check(p.xp < skill.repeatCost);
        } else {
            check(p.rank <= skill.cap);
            if (p.rank < skill.cap) check(p.xp < skill.steps[std::size_t(p.rank)].cost);
        }
    }
}

Points TradeSkills::award(Character& c, Id id, Points xp) const {
    check(known(id) && xp >= 0);
    validate(c);
    if (!xp) return 0;
    auto& base = skills_.at(id);
    // Select the destination once per award. Reaching the cap during this
    // award preserves the base remainder. Only subsequent awards redirect.
    if (base.post && c.trades.contains(id) && c.trades.at(id).rank == base.cap) id = base.post;
    auto& skill = skills_.at(id);
    auto p = c.trades.contains(id) ? c.trades.at(id) : TradeProgress{};
    check(xp <= std::numeric_limits<Points>::max()-p.xp);
    p.xp += xp;
    Points reward = 0;
    if (skill.repeatCost) {
        auto ranks = p.xp/skill.repeatCost;
        check(ranks <= maxRank-p.rank);
        p.rank += static_cast<int>(ranks);
        p.xp %= skill.repeatCost;
    } else {
        while (p.rank < skill.cap) {
            auto step = skill.steps[std::size_t(p.rank)];
            if (p.xp < step.cost) break;
            p.xp -= step.cost;
            ++p.rank;
            reward += step.reward;
        }
    }
    c.trades[id] = p;
    return reward;
}

} // namespace everward
