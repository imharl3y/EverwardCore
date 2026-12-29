#include "game/Abilities.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace everward {
namespace {

void check(bool condition) {
    if (!condition) throw std::invalid_argument("Invalid ability rules");
}

std::string text(sqlite3_stmt* row, int i) {
    check(sqlite3_column_type(row, i) == SQLITE_TEXT);
    auto data = reinterpret_cast<char const*>(sqlite3_column_text(row, i));
    check(data && sqlite3_column_bytes(row, i) <= 1024);
    std::string value(data);
    check(value.size() == static_cast<std::size_t>(sqlite3_column_bytes(row, i)));
    return value;
}

double number(sqlite3_stmt* row, int i, double maximum) {
    int type = sqlite3_column_type(row, i);
    check(type == SQLITE_FLOAT || type == SQLITE_INTEGER);
    double value = sqlite3_column_double(row, i);
    check(value >= 0 && value <= maximum);
    return value;
}

int integer(sqlite3_stmt* row, int i, int maximum) {
    check(sqlite3_column_type(row, i) == SQLITE_INTEGER);
    return static_cast<int>(number(row, i, maximum));
}

void read(sqlite3* db, char const* sql, auto consume) {
    sqlite3_stmt* raw = nullptr;
    check(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    int rc;
    while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
        auto name = text(raw, 0), keys = text(raw, 1);
        check(!name.empty() && !keys.ends_with(','));
        std::istringstream input(keys);
        std::vector<std::string> upgrades;
        for (std::string key; std::getline(input, key, ',');) {
            check(!key.empty());
            upgrades.push_back(key);
        }
        std::sort(upgrades.begin(), upgrades.end());
        check(std::adjacent_find(upgrades.begin(), upgrades.end()) == upgrades.end());
        consume(raw, name, upgrades);
    }
    check(rc == SQLITE_DONE);
}

} // namespace

int AbilityHit::travelTicks(double distance) const {
    check(std::isfinite(distance) && distance >= 0);
    if (speed == 0) return 0;
    double ticks = std::ceil(distance * 30 / speed);
    check(ticks >= 0 && ticks <= 108000);
    return static_cast<int>(ticks);
}

double AbilityHit::scale(int current, int maximum) const {
    return current < threshold * maximum ? bonus : 1;
}

Abilities::Abilities(std::filesystem::path const& directory) {
    auto path = (directory / "ability-rules.sqlite").u8string();
    sqlite3* raw = nullptr;
    int rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    if (rc != SQLITE_OK) throw std::runtime_error("Cannot open ability-rules.sqlite");

    // The original four-column rules contain only unshielded attacks.
    read(raw, "SELECT * FROM casts",
        [&](sqlite3_stmt* row, auto const& name, auto const& upgrades) {
            constexpr std::string_view columns[]{"name", "upgrades", "cooldown", "mana", "shield"};
            int count = sqlite3_column_count(row);
            check(count == 4 || count == 5);
            for (int i = 0; i < count; ++i) {
                auto column = sqlite3_column_name(row, i);
                check(column && columns[i] == column);
            }
            AbilityPlan plan;
            plan.cooldownTicks = integer(row, 2, 108000);
            plan.mana = integer(row, 3, 10000);
            plan.shield = count == 5 && integer(row, 4, 1) == 1;
            check(plan.cooldownTicks > 0 || (!upgrades.empty() && plan.mana == 0));
            check(rules_[name].emplace(upgrades, plan).second);
        });

    read(raw, "SELECT name, upgrades, delay, coefficient, element, reach, speed, threshold, bonus "
              "FROM strikes ORDER BY delay, rowid",
        [&](sqlite3_stmt* row, auto const& name, auto const& upgrades) {
            auto it = rules_.find(name);
            check(it != rules_.end() && it->second.contains(upgrades));
            AbilityPlan& plan = it->second.at(upgrades);
            AbilityHit hit{number(row, 3, 100), text(row, 4), integer(row, 2, 108000),
                           number(row, 5, 10000), number(row, 6, 100000), number(row, 7, 1), number(row, 8, 100)};
            check(plan.hits.size() < 128 && hit.coefficient > 0 && !hit.element.empty() && hit.reach > 0 && hit.bonus > 0);
            hit.travelTicks(hit.reach);
            plan.reach = std::max(plan.reach, hit.reach);
            plan.hits.push_back(hit);
        });

    check(!rules_.empty());
    for (auto const& [name, variants] : rules_) {
        check(variants.contains({}));
        for (auto const& [keys, plan] : variants) check(plan.hits.empty() == (plan.cooldownTicks == 0));
    }
}

AbilityPlan Abilities::plan(std::string const& name, Upgrades const& upgrades) const {
    auto it = rules_.find(name);
    if (it == rules_.end()) throw std::invalid_argument("Unsupported direct attack");
    auto learned = upgrades;
    std::sort(learned.begin(), learned.end());
    auto best = it->second.begin(); // Empty upgrade set is always present.
    for (auto variant = best; variant != it->second.end(); ++variant) {
        auto const& required = variant->first;
        if (required.size() > best->first.size() &&
            std::includes(learned.begin(), learned.end(), required.begin(), required.end())) best = variant;
    }
    if (best->second.hits.empty()) throw std::invalid_argument("Unsupported attack upgrade");
    return best->second;
}

} // namespace everward
