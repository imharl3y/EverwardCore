#include "game/Mastery.hpp"
#include "game/TradeSkills.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>

namespace everward {
namespace {

using Id = std::uint32_t;

void check(bool condition, char const* message = "Invalid mastery rules or saved progress") {
    if (!condition) throw std::invalid_argument(message);
}

class Reader {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};

public:
    explicit Reader(std::filesystem::path const& file = {}) {
        sqlite3* raw{};
        auto path = file.u8string();
        auto code = file.empty() ? sqlite3_open(":memory:", &raw)
            : sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
        db_.reset(raw);
        check(code == SQLITE_OK, "Cannot open mastery.sqlite");
        check(sqlite3_exec(raw, "PRAGMA trusted_schema=OFF", nullptr, nullptr, nullptr) == SQLITE_OK);
    }

    void rows(char const* sql, auto consume, std::string const& json = {}) const {
        sqlite3_stmt* stmt{};
        check(sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr) == SQLITE_OK,
              "Invalid mastery schema or missing SQLite JSON support");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> owner(stmt, sqlite3_finalize);
        if (!json.empty()) {
            check(json.size() <= 4 * 1024 * 1024 && json.find('\0') == json.npos);
            check(sqlite3_bind_text(stmt, 1, json.data(), static_cast<int>(json.size()), SQLITE_STATIC) == SQLITE_OK);
        }
        int result;
        while ((result = sqlite3_step(stmt)) == SQLITE_ROW) consume(stmt);
        check(result == SQLITE_DONE);
    }
};

std::string text(sqlite3_stmt* row, int col) {
    check(sqlite3_column_type(row, col) == SQLITE_TEXT);
    auto p = reinterpret_cast<char const*>(sqlite3_column_text(row, col));
    check(p && *p);
    std::string value(p, static_cast<std::size_t>(sqlite3_column_bytes(row, col)));
    check(value.find('\0') == value.npos);
    return value;
}

template<typename T = int>
T number(sqlite3_stmt* row, int col) {
    check(sqlite3_column_type(row, col) == SQLITE_INTEGER);
    auto n = sqlite3_column_int64(row, col);
    check(n >= 0 && n <= static_cast<std::int64_t>(std::numeric_limits<T>::max()));
    return static_cast<T>(n);
}

Id poolKey(sqlite3_stmt* row) {
    auto key = text(row, 0);
    Id value{};
    auto [end, error] = std::from_chars(key.data(), key.data() + key.size(), value);
    check(error == std::errc{} && end == key.data() + key.size() && key.front() != '0');
    return value;
}

std::size_t slotIndex(int slot) {
    check(slot >= 0 && slot < 3, "Invalid mastery slot");
    return static_cast<std::size_t>(slot);
}

} // namespace

Mastery::Mastery(std::filesystem::path const& directory) {
    Reader db(directory / "mastery.sqlite");
    db.rows("SELECT id,cap FROM pools", [&](auto* row) {
        auto id = number<Id>(row, 0);
        auto cap = number(row, 1);
        check(id && cap && pools_.try_emplace(id).second);
        pools_.at(id).cap = cap;
    });
    db.rows("SELECT rank,xp FROM costs", [&](auto* row) {
        int cost = number(row, 1);
        check(cost && costs_.emplace(number(row, 0), cost).second);
    });
    // Older exports lack respec prices. Never assume a missing price is free.
    db.rows("SELECT 1 FROM sqlite_master WHERE type='table' AND name='refunds'", [&](auto*) {
        db.rows("SELECT rank,azoth FROM refunds", [&](auto* row) {
            check(refunds_.emplace(number(row,0),number(row,1)).second);
        });
    });
    db.rows("SELECT definition,pool FROM weapons", [&](auto* row) {
        int definition = number(row, 0);
        auto pool = number<Id>(row, 1);
        check(definition && pools_.contains(pool) && weapons_.emplace(definition, pool).second);
    });
    std::set<Id> ids;
    db.rows("SELECT id,pool,name,side,row_index,prerequisite,active,enabled FROM nodes", [&](auto* row) {
        auto id = number<Id>(row, 0), pool = number<Id>(row, 1);
        Node node{text(row, 2), number(row, 3), number(row, 4), number<Id>(row, 5),
                  number<bool>(row, 6), number<bool>(row, 7)};
        check(id && ids.insert(id).second && pools_.contains(pool) && node.side <= 1);
        check(node.name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")
              == node.name.npos);
        auto& tree = pools_.at(pool);
        auto& last = tree.lastRow[node.side];
        last = std::max(last, node.row);
        tree.nodes.emplace(id, std::move(node));
    });
    check(!weapons_.empty() && !pools_.empty());
    for (auto const& [pool, tree] : pools_) {
        check(!tree.nodes.empty());
        for (int r = 0; r < tree.cap; ++r) check(costs_.contains(r));
        for (auto const& [id, node] : tree.nodes)
            if (node.prerequisite) check(node.prerequisite != id && tree.nodes.contains(node.prerequisite));
    }
}

void Mastery::read(Character& c, std::string const& skills, std::string const& abilities, TradeSkills const* trades) const {
    Reader db;
    Character next;
    // Import the independent character documents only. A missing bar stays
    // empty even when weapon progress exists. Never assign a default ability.
    auto verify = [&](std::string const& json) {
        db.rows(R"(SELECT json_valid(?1) AND json_type(?1)='object'
            AND NOT EXISTS (SELECT parent,key FROM json_tree(?1) GROUP BY parent,key HAVING count(*)>1))",
            [](auto* row) { check(number(row, 0) == 1); }, json);
    };
    if (!skills.empty()) {
        verify(skills);
        db.rows("SELECT coalesce(json_type(?1,'$.progress'),'object')='object'",
                [](auto* row) { check(number(row, 0) == 1); }, skills);
        db.rows(R"(SELECT key,type,value FROM json_each(?1,'$.progress'))", [&](auto* row) {
            Id pool = poolKey(row);
            bool trade = trades && trades->known(pool);
            if (!trade && !pools_.contains(pool)) return;
            check(text(row, 1) == "array");
            db.rows(R"(SELECT json_array_length(?1),json_type(?1,'$[0]'),json_type(?1,'$[1]'),
                              json_extract(?1,'$[0]'),json_extract(?1,'$[1]'))", [&](auto* values) {
                check(number(values, 0) == 2 && text(values, 1) == "integer" && text(values, 2) == "integer");
                if (trade) next.trades[pool] = {number(values,3),number(values,4)};
                else {
                    auto& m = next.mastery[pool];
                    m.rank = number(values, 3);
                    m.xp = number(values, 4);
                }
            }, text(row, 2));
        }, skills);
    }
    if (!abilities.empty()) {
        verify(abilities);
        db.rows(R"(SELECT json_type(?1,'$.version')='integer' AND json_extract(?1,'$.version')=1
             AND json_type(?1,'$.bought')='object' AND json_type(?1,'$.slots')='object'
             AND coalesce(json_type(?1,'$.chosen'),'array')='array'
             AND coalesce(json_type(?1,'$.reset'),'array')='array'
             AND NOT EXISTS (SELECT 1 FROM json_each(?1) WHERE key NOT IN ('version','bought','slots','chosen','reset')))",
             [](auto* row) { check(number(row, 0) == 1); }, abilities);
        std::set<Id> bars;
        for (bool slots : {false, true}) {
            db.rows(slots ? "SELECT key,type,value FROM json_each(?1,'$.slots')"
                          : "SELECT key,type,value FROM json_each(?1,'$.bought')", [&](auto* row) {
                auto pool = poolKey(row);
                check(pools_.contains(pool) && text(row, 1) == "array");
                std::vector<Id> list;
                db.rows("SELECT type,value FROM json_each(?1) ORDER BY key", [&](auto* n) {
                    check(text(n, 0) == "integer");
                    list.push_back(number<Id>(n, 1));
                }, text(row, 2));
                auto& m = next.mastery[pool];
                if (slots) {
                    check(list.size() == m.slots.size());
                    std::ranges::copy(list, m.slots.begin());
                    bars.insert(pool);
                } else {
                    check(!list.empty());
                    m.bought = std::move(list);
                }
            }, abilities);
        }
        for (bool chosen : {false, true}) {
            std::set<Id> seen;
            db.rows(chosen ? "SELECT type,value FROM json_each(?1,'$.chosen')"
                           : "SELECT type,value FROM json_each(?1,'$.reset')", [&](auto* row) {
                auto pool = number<Id>(row, 1);
                check(text(row, 0) == "integer" && seen.insert(pool).second && pools_.contains(pool));
                if (chosen) check(bars.contains(pool));
            }, abilities);
        }
    }
    validate(next);
    if (trades) {
        trades->validate(next);
        c.trades.swap(next.trades);
    }
    c.mastery.swap(next.mastery);
}

bool Mastery::Pool::buyable(std::span<Id const> owned, Id key) const {
    if (!nodes.contains(key) || std::ranges::find(owned, key) != owned.end()) return false;
    auto const& node = nodes.at(key);
    if (!node.enabled || (node.prerequisite && std::ranges::find(owned, node.prerequisite) == owned.end()))
        return false;
    if (node.row == 0) return true;
    // Row gates apply independently to the two sides of the weapon tree.
    int points = 0;
    bool previousRow = false;
    for (auto id : owned) {
        auto const& other = nodes.at(id);
        if (other.side != node.side) continue;
        ++points;
        if (other.row == node.row - 1) previousRow = true;
    }
    return previousRow && (node.row != lastRow[node.side] || points >= 10);
}

MasteryState const& Mastery::state(Character const& c, Id pool) const {
    check(pools_.contains(pool), "Unknown mastery pool");
    static MasteryState const empty;
    auto found = c.mastery.find(pool);
    if (found == c.mastery.end()) return empty;
    auto const& m = found->second;
    auto const& tree = pools_.at(pool);
    check(m.rank >= 0 && m.rank <= tree.cap && m.bought.size() <= static_cast<std::size_t>(m.rank));
    // Some profiles have XP exactly at the next threshold. Preserve that
    // progress until the next server award instead of silently ranking up.
    check(m.xp >= 0 && m.xp <= (m.rank == tree.cap ? 0 : costs_.at(m.rank)));
    for (std::size_t i = 0; i < m.bought.size(); ++i)
        check(tree.buyable(std::span{m.bought}.first(i), m.bought[i]), "Invalid saved mastery purchase");
    for (auto id : m.slots)
        if (id) check(std::ranges::find(m.bought, id) != m.bought.end() && tree.nodes.at(id).active &&
                      std::ranges::count(m.slots, id) == 1, "Invalid saved ability bar");
    return m;
}

void Mastery::validate(Character const& c) const {
    for (auto const& [pool, progress] : c.mastery) state(c, pool);
}

Id Mastery::poolFor(Item const& item) const {
    auto found = weapons_.find(item.definition);
    return found == weapons_.end() ? 0 : found->second;
}

int Mastery::unspent(Character const& c, Id pool) const {
    auto const& m = state(c, pool);
    return m.rank - static_cast<int>(m.bought.size());
}

std::vector<std::pair<Id, std::string>> Mastery::available(Character const& c, Id pool) const {
    std::vector<std::pair<Id, std::string>> choices;
    auto const& m = state(c, pool);
    if (static_cast<int>(m.bought.size()) < m.rank) {
        auto const& tree = pools_.at(pool);
        for (auto const& [key, node] : tree.nodes)
            if (tree.buyable(m.bought, key)) choices.emplace_back(key, node.name);
    }
    return choices;
}

void Mastery::award(Character& c, Id pool, int amount) const {
    check(amount > 0, "Mastery XP must be positive");
    auto next = state(c, pool);
    int cap = pools_.at(pool).cap;
    if (next.rank == cap) return;
    next.xp += amount;
    while (next.rank < cap && next.xp >= costs_.at(next.rank)) {
        next.xp -= costs_.at(next.rank);
        ++next.rank;
    }
    if (next.rank == cap) next.xp = 0;
    c.mastery[pool] = std::move(next);
}

void Mastery::buy(Character& c, Id pool, Id node) const {
    check(unspent(c, pool) > 0, "No mastery points remaining");
    auto& m = c.mastery.at(pool);
    auto const& tree = pools_.at(pool);
    check(tree.buyable(m.bought, node), "Mastery node unavailable");
    m.bought.push_back(node);
    if (tree.nodes.at(node).active) {
        auto slot = std::ranges::find(m.slots, 0u);
        if (slot != m.slots.end()) *slot = node;
    }
}

int Mastery::refund(Character& c, Id pool) const {
    auto const& current = state(c,pool);
    check(!current.bought.empty() && refunds_.contains(current.rank), "Mastery refund unavailable");
    auto cost = refunds_.at(current.rank);
    check(c.quests.azoth>=cost,"Insufficient Azoth");
    auto& m = c.mastery.at(pool);
    m.bought.clear();
    m.slots = {};
    c.quests.azoth -= cost;
    return cost;
}

void Mastery::assign(Character& c, Id pool, int slot, Id node) const {
    auto index = slotIndex(slot);
    auto const& m = state(c, pool);
    if (m.slots[index] == node) return;
    auto slots = m.slots;
    if (node) {
        check(std::ranges::find(m.bought, node) != m.bought.end() && pools_.at(pool).nodes.at(node).active,
              "Slot requires a learned active ability");
        auto old = std::ranges::find(slots, node);
        if (old != slots.end()) *old = slots[index];
    }
    slots[index] = node;
    c.mastery.at(pool).slots = slots;
}

std::string Mastery::ability(Character const& c, Id pool, int slot) const {
    auto id = state(c, pool).slots[slotIndex(slot)];
    if (!id) return {};
    auto name = pools_.at(pool).nodes.at(id).name;
    for (char& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return name;
}

std::vector<std::string> Mastery::upgrades(Character const& c, Id pool) const {
    std::vector<std::string> result;
    for (auto id : state(c, pool).bought) {
        auto const& node = pools_.at(pool).nodes.at(id);
        if (!node.active) result.push_back(node.name);
    }
    return result;
}

} // namespace everward
