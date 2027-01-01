#include "game/Levels.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <fstream>
#include <limits>
#include <memory>
#include <numeric>
#include <stdexcept>

namespace everward {
namespace {

constexpr int base = 5, cap = 500;
constexpr std::size_t maxJson = 32 * 1024 * 1024;

void check(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid level rules or character progress");
}

std::string readFile(std::filesystem::path const& path) {
    auto length = std::filesystem::file_size(path);
    check(length > 0 && length <= maxJson);
    std::string text(static_cast<std::size_t>(length), '\0');
    std::ifstream stream(path, std::ios::binary);
    check(static_cast<bool>(stream.read(text.data(), static_cast<std::streamsize>(length))));
    return text;
}

// Evaluate fixed JSON1 queries against bound text only. No game or save
// database is attached. JSON booleans must not count as numeric fields.
class Json {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
public:
    Json() {
        sqlite3* raw = nullptr;
        int rc = sqlite3_open(":memory:", &raw);
        db_.reset(raw);
        if (rc != SQLITE_OK) throw std::runtime_error("Cannot open level rule parser");
    }

    void rows(std::string const& text, char const* sql, auto consume) const {
        check(text.size() <= maxJson && text.find('\0') == text.npos);
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK)
            throw std::runtime_error("Level rules require SQLite JSON support");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
        check(sqlite3_bind_text(raw, 1, text.data(), static_cast<int>(text.size()), SQLITE_STATIC) == SQLITE_OK);
        int rc;
        while ((rc = sqlite3_step(raw)) == SQLITE_ROW) consume(raw);
        check(rc == SQLITE_DONE);
    }

    void verify(std::string const& text, char const* sql) const {
        rows(text, sql, [](auto* s) { check(sqlite3_column_int(s, 0) == 1); });
    }

    void rules(std::string const& text) const {
        verify(text, R"(SELECT json_valid(?1) AND json_type(?1,'$.format')='integer'
             AND json_extract(?1,'$.format')=1
             AND NOT EXISTS(SELECT key FROM json_each(?1) GROUP BY key HAVING count(*)>1))");
    }
};

std::int64_t number(sqlite3_stmt* s, int column) {
    check(sqlite3_column_type(s, column) == SQLITE_INTEGER);
    auto value = sqlite3_column_int64(s, column);
    check(value >= 0);
    return value;
}

int small(sqlite3_stmt* s, int column) {
    auto value = number(s, column);
    check(value <= std::numeric_limits<int>::max());
    return static_cast<int>(value);
}

int indexKey(sqlite3_stmt* s) {
    check(sqlite3_column_type(s, 0) == SQLITE_TEXT);
    auto first = reinterpret_cast<char const*>(sqlite3_column_text(s, 0));
    check(first && sqlite3_column_bytes(s, 0) > 0);
    auto last = first + sqlite3_column_bytes(s, 0);
    int key{};
    auto [end, error] = std::from_chars(first, last, key);
    check(error == std::errc{} && end == last && key >= 0 && (last == first + 1 || *first > '0'));
    return key;
}

int allocated(Character const& c) {
    for (int n : c.spent) check(n >= 0 && n <= cap - base);
    return std::accumulate(c.spent.begin(), c.spent.end(), 0);
}

} // namespace

void readProgress(Character& c, std::string const& skills, std::string const& attrs) {
    Json json;
    std::int64_t xp = 0, rested = 0;
    std::array<int, 5> spent{};
    bool reset = false;
    if (!skills.empty()) {
        json.rows(skills, R"(SELECT json_valid(?1) AND json_type(?1)='object'
              AND NOT EXISTS(SELECT key FROM json_each(?1) WHERE key='xp' GROUP BY key HAVING count(*)>1)
              AND NOT EXISTS(SELECT key FROM json_each(?1,'$.xp') GROUP BY key HAVING count(*)>1)
              AND (json_type(?1,'$.xp') IS NULL OR json_type(?1,'$.xp')='null'
                   OR (json_type(?1,'$.xp')='object' AND json_type(?1,'$.xp.experiencePoints')='integer'))
              AND coalesce(json_type(?1,'$.xp.restedExp'),'integer')='integer',
              coalesce(json_extract(?1,'$.xp.experiencePoints'),0),
              coalesce(json_extract(?1,'$.xp.restedExp'),0))", [&](auto* s) {
            check(small(s, 0) == 1);
            xp = number(s, 1);
            rested = number(s, 2);
        });
    }
    if (!attrs.empty()) {
        json.rows(attrs, R"(SELECT json_valid(?1) AND json_type(?1,'$.spent')='object'
                AND json_type(?1,'$.reset') IN ('true','false') AND (SELECT count(*) FROM json_each(?1))=2,
                json_extract(?1,'$.reset'))", [&](auto* s) {
            check(small(s, 0) == 1);
            reset = small(s, 1) != 0;
        });
        json.rows(attrs, "SELECT key,value,type='integer' FROM json_each(?1,'$.spent')", [&](auto* s) {
            auto k = static_cast<std::size_t>(indexKey(s));
            int n = small(s, 1);
            check(small(s, 2) == 1 && k < spent.size() && !spent[k] && n > 0 && n <= cap - base);
            spent[k] = n;
        });
    }
    c.xp = xp;
    c.rested = rested;
    c.spent = spent;
    c.reset = reset;
}

Levels::Levels(std::filesystem::path const& file) {
    Json json;
    auto data = readFile(file);
    json.rules(data);
    json.verify(data, R"(SELECT json_type(?1,'$.levels')='array' AND json_type(?1,'$.slots')='object'
                             AND json_type(?1,'$.required')='object')");
    int total = 0;
    json.rows(data, R"(SELECT json_extract(value,'$.xp'),json_extract(value,'$.points'),
                            json_extract(value,'$.reset'),json_extract(value,'$.score'),
                            type='object' AND json_type(value,'$.xp')='integer'
                              AND json_type(value,'$.points')='integer' AND json_type(value,'$.reset')='integer'
                              AND json_type(value,'$.score')='integer' AND
                              (SELECT count(*) FROM json_each(r.value))=4
                       FROM json_each(?1,'$.levels') r ORDER BY key)", [&](auto* s) {
        auto xp = number(s, 0);
        auto points = small(s, 1);
        check(small(s, 4) == 1 && (ranks_.empty() ? xp == 0 : xp > ranks_.back().xp));
        check(points <= std::numeric_limits<int>::max() - total);
        total += points;
        ranks_.push_back({xp, number(s, 2), total, small(s, 3)});
    });
    check(!ranks_.empty());
    auto requirement = [&](auto& table, sqlite3_stmt* s) {
        auto required = small(s, 1);
        check(small(s, 2) == 1 && required > 0 && table.emplace(indexKey(s), required).second);
    };
    json.rows(data, "SELECT key,value,type='integer' FROM json_each(?1,'$.slots')",
              [&](auto* s) { requirement(slots_, s); });
    json.rows(data, "SELECT key,value,type='integer' FROM json_each(?1,'$.required')",
              [&](auto* s) { requirement(required_, s); });

    // A score on the instance takes priority over its item definition.
    if (auto path = file.parent_path() / "gear.json"; std::filesystem::exists(path)) {
        auto gear = readFile(path);
        json.rules(gear);
        json.verify(gear, "SELECT json_type(?1,'$.items')='object'");
        json.rows(gear, R"(SELECT key,json_extract(value,'$.score'),type='object'
                           AND json_type(value,'$.score')='integer' FROM json_each(?1,'$.items'))",
                  [&](auto* s) { check(small(s, 2) == 1 && defaultScores_.emplace(indexKey(s), small(s, 1)).second); });
    }
    if (auto path = file.parent_path() / "attribute-perks.json"; std::filesystem::exists(path)) {
        auto perks = readFile(path);
        json.rules(perks);
        json.verify(perks, "SELECT json_type(?1,'$.bonuses')='array'");
        json.rows(perks, R"(SELECT json_extract(value,'$.slot'),json_extract(value,'$.perk'),
                   json_extract(value,'$.points[0]'),json_extract(value,'$.points[1]'),
                   json_extract(value,'$.points[2]'),json_extract(value,'$.points[3]'),json_extract(value,'$.points[4]'),
                   type='object' AND json_type(value,'$.slot')='integer' AND json_type(value,'$.perk')='integer'
                   AND json_array_length(value,'$.points')=5
                   AND NOT EXISTS(SELECT 1 FROM json_each(r.value,'$.points') WHERE type!='integer')
                   FROM json_each(?1,'$.bonuses') r)", [&](auto* s) {
            auto slot = small(s, 0), perk = small(s, 1);
            check((slot == 0 || slot == 3) && perk > 0 && small(s, 7) == 1);
            std::array<int, 5> points{};
            int i = 2;
            for (auto& n : points) {
                n = small(s, i++);
                check(n <= cap);
            }
            check(bonuses_.emplace(std::pair{slot, perk}, points).second);
        });
    }
}

int Levels::level(Character const& c) const {
    check(c.xp >= 0);
    return static_cast<int>(std::ranges::upper_bound(ranks_, c.xp, {}, &Rank::xp) - ranks_.begin());
}

void Levels::setLevel(Character& c, int displayed) const {
    if (displayed<1 || static_cast<std::size_t>(displayed)>ranks_.size())
        throw std::invalid_argument("Invalid level");
    if (level(c)==displayed) return;
    auto const& rank=ranks_[static_cast<std::size_t>(displayed-1)];
    c.xp=rank.xp;
    if (allocated(c)>rank.totalPoints) {
        c.spent={};
        c.reset=true;
    }
    validate(c);
}

int Levels::unspent(Character const& c) const {
    auto budget = ranks_[static_cast<std::size_t>(level(c) - 1)].totalPoints;
    return std::max(0, budget - allocated(c));
}

void Levels::validate(Character const& c) const {
    check(c.rested >= 0 && c.currency >= 0 && allocated(c) <= ranks_[static_cast<std::size_t>(level(c) - 1)].totalPoints);
}

std::int64_t Levels::award(Character& c, std::int64_t amount, bool useRested) const {
    validate(c);
    // Saturate before adding, even if the award is INT64_MAX.
    auto remaining = ranks_.back().xp - c.xp;
    if (amount <= 0 || remaining <= 0) return 0;
    auto rested = useRested ? std::min(c.rested, amount) : 0;
    auto earned = std::min(amount, remaining);
    earned += std::min(rested, remaining - earned);
    c.xp += earned;
    c.rested -= rested;
    return earned;
}

void Levels::spend(Character& c, int attribute, int count) const {
    if (attribute < 0 || attribute >= static_cast<int>(c.spent.size()) || count <= 0)
        throw std::invalid_argument("Expected an attribute index and positive point count");
    if (count > unspent(c)) throw std::invalid_argument("Not enough unspent points");
    auto& value = c.spent[static_cast<std::size_t>(attribute)];
    if (count > cap - base - value) throw std::invalid_argument("Attribute limit exceeded");
    value += count;
}

std::int64_t Levels::respecCost(Character const& c) const {
    return ranks_[static_cast<std::size_t>(level(c) - 1)].resetCost;
}

void Levels::respec(Character& c) const {
    validate(c);
    if (!allocated(c)) throw std::invalid_argument("No points allocated");
    auto cost = respecCost(c);
    if (c.currency < cost) throw std::invalid_argument("Insufficient currency");
    c.currency -= cost;
    c.spent = {};
    c.reset = true;
}

void Levels::require(Character const& c, Item const& item, int slot) const {
    check(slot >= 0 && slot < 50 && item.definition > 0 && item.score >= 0);
    int current = level(c);
    if (auto i = slots_.find(slot); i != slots_.end() && current < i->second)
        throw std::invalid_argument("Equipment slot is level locked");
    if (auto i = required_.find(item.definition); i != required_.end()) {
        if (current < i->second) throw std::invalid_argument("Item level requirement not met");
        return;
    }
    int score = item.score;
    if (auto i = defaultScores_.find(item.definition); !score && i != defaultScores_.end()) score = i->second;
    // An item without an explicit minimum level opens at the first score
    // threshold that accepts it. The final rank admits over-cap scores.
    auto first = std::ranges::find_if(ranks_, [score](Rank const& rank) { return rank.score >= score; });
    if (current < static_cast<int>(ranks_.size()) && current <= first - ranks_.begin())
        throw std::invalid_argument("Gear score level requirement not met");
}

std::array<int, 5> Levels::effective(Character const& c) const {
    (void)allocated(c);
    auto result = c.spent;
    for (auto& value : result) value += base;
    for (auto const& [rule, points] : bonuses_) {
        auto worn = c.inventory.worn.find(rule.first);
        if (worn == c.inventory.worn.end()) continue;
        auto const& perks = worn->second.perks;
        if (std::ranges::find(perks, rule.second) == perks.end()) continue;
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i] = std::min(cap, result[i] + points[i]);
    }
    for (std::size_t i=0;i<result.size();++i)
        result[i]=std::min(cap,result[i]+c.foodBonus[i]);
    return result;
}

} // namespace everward
