#include "game/Damage.hpp"
#include "game/CreatureTables.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativePerks.hpp"
#endif

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace everward {
namespace {

void require(bool ok, char const* message = "Invalid combat rules") {
    if (!ok) throw std::invalid_argument(message);
}

// All SQL is fixed. Read JSON once at startup, never during simulation.
struct Row {
    sqlite3_stmt* s;
    bool missing(int i) const { return sqlite3_column_type(s, i) == SQLITE_NULL; }
    double number(int i, double low = 0, double high = 1e9) const {
        int type = sqlite3_column_type(s, i);
        double n = sqlite3_column_double(s, i);
        if ((type != SQLITE_INTEGER && type != SQLITE_FLOAT) || !std::isfinite(n) || n<low || n>high)
            throw std::invalid_argument("Invalid combat number at column "+std::to_string(i)+" ("+
                                        std::to_string(n)+", type "+std::to_string(type)+")");
        return n;
    }
    int integer(int i, int low = 0, int high = 1'000'000'000) const {
        require(sqlite3_column_type(s, i) == SQLITE_INTEGER);
        return static_cast<int>(number(i, low, high));
    }
    std::string text(int i) const {
        if (missing(i)) return {};
        require(sqlite3_column_type(s, i) == SQLITE_TEXT,"Combat text field has wrong type");
        auto first = reinterpret_cast<char const*>(sqlite3_column_text(s, i));
        require(first && *first && std::char_traits<char>::length(first) == std::size_t(sqlite3_column_bytes(s, i)),
                "Empty or invalid combat text field");
        return first;
    }
    int key() const {
        auto k = text(0);
        int n{};
        auto [end, ec] = std::from_chars(k.data(), k.data() + k.size(), n);
        require(ec == std::errc{} && end == k.data() + k.size());
        return n;
    }
};

struct Json {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db{nullptr, sqlite3_close};
    std::string data;

    explicit Json(std::filesystem::path const& file,bool sheet=false) {
        auto size = std::filesystem::file_size(file);
        require(size && size <= 32 * 1024 * 1024);
        data.resize(static_cast<std::size_t>(size));
        std::ifstream stream(file, std::ios::binary);
        require(stream.read(data.data(), static_cast<std::streamsize>(size)) && data.find('\0') == data.npos);
        sqlite3* raw = nullptr;
        int rc = sqlite3_open(":memory:", &raw);
        db.reset(raw);
        require(rc == SQLITE_OK, "Cannot open combat rule parser");
        rows(sheet ?
             "SELECT json_valid(?1),json_type(?1,'$.rows')='array'" :
             file.filename() == "combat.json" ?
             "SELECT json_valid(?1),json_extract(?1,'$.version')" :
             "SELECT json_valid(?1),json_extract(?1,'$.format')",
             [](Row r) { require(r.integer(0) == 1 && r.integer(1) == 1, "Unsupported combat rules version"); });
    }
    void rows(char const* sql, auto consume,sqlite3* source=nullptr) const {
        sqlite3_stmt* s = nullptr;
        require(sqlite3_prepare_v2(source ? source : db.get(), sql, -1, &s, nullptr) == SQLITE_OK, "Combat requires SQLite JSON support");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(s, sqlite3_finalize);
        require(sqlite3_bind_text(s, 1, data.data(), static_cast<int>(data.size()), SQLITE_STATIC) == SQLITE_OK);
        int rc;
        while ((rc = sqlite3_step(s)) == SQLITE_ROW) consume(Row{s});
        require(rc == SQLITE_DONE, "Malformed combat rules");
    }
};

int points(double value) {
    require(value >= 0 && value <= std::numeric_limits<int>::max() - 1, "Combat result outside supported range");
    return value == 0 ? 0 : std::max(1, static_cast<int>(value + .5));
}

bool elemental(std::string const& type) {
    return type == "Arcane" || type == "Fire" || type == "Ice" || type == "Nature" ||
           type == "Lightning" || type == "Corruption" || type == "Acid";
}

template<class K, class V>
V const& lookup(std::map<K, V> const& table, K const& key) {
    auto it = table.find(key);
    require(it != table.end(), "Missing combat rule");
    return it->second;
}

double bounded(std::map<int, double> const& table, int index) {
    return lookup(table, std::clamp(index, table.begin()->first, table.rbegin()->first));
}

struct Vitals { double health{}, damage{}; };
struct Strike { double coefficient{}; std::string type; };
struct Weapon {
    bool ranged{};
    double damage{}, chance{}, critical{1};
    double lightContact{}, chargedContact{};
    int ticks{};
    Strike light, heavy, charged;
};
struct ItemRule { int score; std::string row; bool twoHanded; };
struct Armour { double physical, elemental, part; };
using StrikeTable = std::vector<EnemyStrike>;

StrikeTable readStrikes(std::filesystem::path const& file) {
    Json sheet(file,true);
    std::string name;
    sheet.rows("SELECT json_extract(?1,'$.uniqueId')",[&](Row r){ name=r.text(0); });
    StrikeTable result;
    if (name.empty()) return result;
    auto id=tradeKey(name);
    // Preserve original zero-based indices, including holes for non-attacks,
    // structure-only hits, test records and reactions.
    sheet.rows(R"(SELECT key,json_extract(value,'$.DamageID'),json_extract(value,'$.DamageType'),
          json_extract(value,'$.DmgCoef'),coalesce(json_extract(value,'$.AddDmg'),0),
          coalesce(json_extract(value,'$.ImpactDistanceX'),0),coalesce(json_extract(value,'$.ImpactDistanceY'),0),
          coalesce(json_extract(value,'$.ImpactDistanceZ'),0),coalesce(json_extract(value,'$.StunBreakoutIncrement'),0),
          json_extract(value,'$.StatusEffect'),trim(json_extract(value,'$.AttackType')),
          json_extract(value,'$.BlockImpactDistanceX'),json_extract(value,'$.BlockImpactDistanceY'),
          json_extract(value,'$.BlockImpactDistanceZ'),json_extract(value,'$.BlockStaminaDmgMod')
          FROM json_each(?1,'$.rows')
          WHERE trim(json_extract(value,'$.AttackType')) IN ('Light','Heavy','Magic')
            AND json_extract(value,'$.DamageType') NOT IN ('Falling','Siege')
            AND json_extract(value,'$.DmgCoef')>0 AND json_extract(value,'$.DmgCoef')<=100
            AND lower(json_extract(value,'$.DamageID')) NOT LIKE '%nodamage%'
            AND lower(json_extract(value,'$.DamageID')) NOT LIKE 'reaction%'
            AND lower(json_extract(value,'$.DamageID')) NOT LIKE 'test%'
          ORDER BY key)",[&](Row r) {
        EnemyStrike a;
        a.tableName=name;
        a.impact.table=id;
        a.impact.row=static_cast<std::uint16_t>(r.integer(0,0,65535));
        a.name=r.text(1);
        a.element=r.text(2);
        a.coefficient=r.number(3,0,100);
        a.flat=r.number(4);
        // The ice guardian hammer exports ImpactDistanceY as a decimal
        // string. Require a complete number instead of SQLite's lossy cast.
        for (int i=0;i<3;++i) {
            auto& value=a.impact.distance[i];
            if (sqlite3_column_type(r.s,5+i)!=SQLITE_TEXT) value=r.number(5+i,-1000,1000);
            else {
                auto text=r.text(5+i);
                auto end=text.data()+text.size();
                auto parsed=std::from_chars(text.data(),end,value);
                require(parsed.ec==std::errc{} && parsed.ptr==end && value>=-1000 && value<=1000,
                        "Invalid attack displacement");
            }
        }
        a.impact.stun=r.number(8,0,100);
        a.status=r.text(9);
        a.kind=r.text(10);
        if (!r.missing(11) && !r.missing(12) && !r.missing(13)) {
            auto& distance=a.blockDistance.emplace();
            for (int i=0;i<3;++i) distance[i]=r.number(11+i,-1000,1000);
        }
        if (!r.missing(14)) a.blockStaminaMod=r.number(14,0,100);
        result.push_back(std::move(a));
    });
    return result;
}

struct Creature {
    Vitals modifiers;
    double healthMod{};
    double coefficient{}, flat{}, physical{-1}, elemental{-1}, xp{};
    bool magic{};
    std::string attackType;
    EnemyImpact impact;
    bool gearOverride{};
    StrikeTable const* shared{};
    std::map<std::int64_t,StrikeTable const*> variants;
    std::map<std::string, double> weak;
};
struct Effects {
    double health{}, physical{}, elemental{}, chance{}, damage{}, critical{};
};
struct Condition {
    std::string op;
    double percent;
    bool holds(double fraction) const {
        return op.empty() || (op == "below" ? fraction * 100 < percent : fraction * 100 == percent);
    }
};
struct Bonus {
    int attribute, points;
    Effects effects;
    std::string category, first, second;
    Condition own, target;
};
struct Perk {
    std::string group;
    int limit;
    std::vector<double> values;
};

} // namespace

struct Damage::Rules {
    std::map<std::string_view,StrikeTable> tables;
    std::string population;
    int base{}, ticks{}, enemyTicks{}, respawn{}, delay{};
    double reach{}, enemyReach{}, regen{};
    std::map<int, Vitals> levels;
    std::map<int, double> scores, gap;
    std::map<int, ItemRule> items;
    std::map<std::string, Weapon> weapons;
    std::map<std::string, Armour> armour;
    std::map<std::string, Creature> creatures;
    std::vector<double> health, power, kills;
    std::map<std::string, std::array<double,4>> scaling;
    std::vector<Bonus> bonuses;
    std::map<int,double> trinkets;
    // By how many levels a creature is above the player.
    struct Above { double damage{},physical{},elemental{}; };
    std::map<int,Above> above;
    Above higher(int gap) const {
        if (above.empty() || gap<above.begin()->first) return {};
        return above.at(std::min(gap,above.rbegin()->first));
    }
    std::map<int,std::vector<Perk>> perks;

    explicit Rules(std::filesystem::path const& path) {
        combat(Json(path / "combat.json"));
        gear(Json(path / "gear.json"));
        progression(Json(path / "levels.json"));
        auto file = path / "damage-extra.json";
        if (std::filesystem::exists(file)) extra(Json(file));
        file = path / "level-gap.json";
        if (std::filesystem::exists(file)) levelGap(Json(file));
        creatureStrikes(path.lexically_normal());
    }

    void creatureStrikes(std::filesystem::path const& root) {
        namespace fs=std::filesystem;
        auto geometry=root, sheets=root/"datatables";
        if (root.filename()=="phase9-rules") {
            auto data=(fs::absolute(root)/"../../../data").lexically_normal();
            if (!fs::exists(geometry/"creatures.json")) geometry=data/"local/geometry";
            if (!fs::exists(sheets)) sheets=data/"datasheets/sharedassets/springboardentitites/datatables";
        }
        if (!fs::is_regular_file(geometry/"creatures.json") || !fs::is_directory(sheets) ||
            !fs::is_regular_file(root/"population.sqlite") || population.empty()) return;
        Json catalog(geometry/"creatures.json");
        auto path=fs::absolute(root/"population.sqlite").u8string();
        sqlite3* raw{};
        int rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        require(rc==SQLITE_OK && sqlite3_exec(raw,"PRAGMA trusted_schema=OFF; BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK,
                "Cannot read attack population");
        // Match Population and NativeActors exactly. Some variants sharing
        // one base ID wield different weapons, even within one settlement.
        catalog.rows(R"(SELECT s.id,s.base,json_extract(j.value,'$[' ||
                  (s.id % json_array_length(j.value)) || ']'),m.id
              FROM json_each(?1,'$.spawns') j CROSS JOIN spawns s CROSS JOIN metadata m
              WHERE s.id=CAST(j.key AS INTEGER) AND s.hostile=1 AND j.type='array'
                AND json_array_length(j.value)>0)",[&](Row r){
            require(r.text(3)==population,"Mismatched attack population");
            auto i=creatures.find(r.text(1));
            if (i==creatures.end() || i->second.gearOverride) return;
            auto sheet=creatureTable(r.text(2));
            auto [it,added]=tables.try_emplace(sheet);
            if (added && !sheet.empty() && fs::is_regular_file(sheets/sheet)) {
                try { it->second=readStrikes(sheets/sheet); }
                catch (std::invalid_argument const& error) {
                    throw std::invalid_argument(std::string(sheet)+": "+error.what());
                }
            }
            auto& c=i->second;
            if (c.variants.empty()) c.shared=&it->second;
            else if (c.shared!=&it->second) c.shared=nullptr;
            c.variants.emplace(sqlite3_column_int64(r.s,0),&it->second);
        },raw);
    }

    void combat(Json const& json) {
        json.rows("SELECT json_extract(?1,'$.population_id')", [&](Row r) { population = r.text(0); });
        double fallback{};
        json.rows(R"(SELECT json_extract(?1,'$.max_health'),json_extract(?1,'$.reach'),
             json_extract(?1,'$.enemy_reach'),json_extract(?1,'$.regen_per_second'),
             json_extract(?1,'$.cooldown_ticks'),json_extract(?1,'$.enemy_cooldown_ticks'),
             json_extract(?1,'$.respawn_ticks'),json_extract(?1,'$.regen_delay_ticks'),
             json_extract(?1,'$.default_coefficient'))", [&](Row r) {
            base = r.integer(0, 1, 10'000'000);
            reach = r.number(1, .1, 16);
            enemyReach = r.number(2, .1, 16);
            regen = r.number(3, 0, base);
            ticks = r.integer(4, 1, 36000);
            enemyTicks = r.integer(5, 1, 36000);
            respawn = r.integer(6, 1, 36000);
            delay = r.integer(7, 0, 36000);
            fallback = r.number(8, .001, 100);
        });
        json.rows("SELECT key,json_extract(value,'$[0]'),json_extract(value,'$[1]') FROM json_each(?1,'$.levels')",
                  [&](Row r) { require(r.key() > 0 && levels.emplace(r.key(), Vitals{r.number(1,1),r.number(2)}).second); });
        std::map<std::string,Vitals> types;
        json.rows("SELECT key,json_extract(value,'$[0]'),json_extract(value,'$[1]') FROM json_each(?1,'$.types')",
                  [&](Row r) { require(types.emplace(r.text(0), Vitals{r.number(1,.001),r.number(2)}).second); });
        json.rows(R"(SELECT key,json_extract(value,'$.type'),json_extract(value,'$.health_mod'),
                 json_extract(value,'$.damage_mod'),json_extract(value,'$.coefficient'),json_extract(value,'$.flat'),
                 json_extract(value,'$.damage_type'),json_extract(value,'$.table_id'),json_extract(value,'$.row'),
                 json_extract(value,'$.impact[0]'),json_extract(value,'$.impact[1]'),json_extract(value,'$.impact[2]'),
                 json_extract(value,'$.stun'),json_array_length(value,'$.impact')
                 FROM json_each(?1,'$.creatures'))", [&](Row r) {
            if (r.missing(1)) return; // Untyped legacy rows have no supported health calculation.
            auto& c = creatures[r.text(0)];
            require(!c.modifiers.health);
            c.modifiers = lookup(types, r.text(1));
            c.modifiers.damage *= r.number(3);
            // Keep the health modifier separate: the game floors before applying the type.
            c.healthMod = r.number(2,.001);
            c.coefficient = r.missing(4) ? fallback : r.number(4,.001,100);
            c.flat = r.missing(4) ? 0 : r.number(5);
            if (!r.missing(4)) {
                c.attackType=r.text(6);
                c.magic=elemental(c.attackType);
                if (!r.missing(7) && !r.missing(8)) {
                    require(sqlite3_column_type(r.s,7)==SQLITE_INTEGER && r.integer(13)==3,
                            "Invalid creature reaction");
                    c.impact.table=static_cast<std::uint32_t>(r.number(7,0,0xffffffffu));
                    c.impact.row=static_cast<std::uint16_t>(r.integer(8,0,65535));
                    for (int i=0;i<3;++i) c.impact.distance[i]=r.number(9+i,-1000,1000);
                    c.impact.stun=r.number(12,0,100);
                }
            }
        });
        require(!levels.empty() && !creatures.empty());
        // The two CutTrunk barrier slices reference WB_TreeSoftwoodMedium.
        // LevelVariantVitals_WorldBoss gives level 1. BaseVitals_WorldBoss
        // has Solo, HealthMod 0.1, zero mitigation and no melee weakness.
        // It is absent from the encounter export because it has no Family.
        if (types.contains("Solo") && levels.contains(1) && !creatures.contains("WB_TreeSoftwoodMedium")) {
            Creature wood{};
            wood.modifiers.health=types.at("Solo").health;
            wood.healthMod=.1;
            wood.physical=wood.elemental=0;
            creatures.emplace("WB_TreeSoftwoodMedium",std::move(wood));
        }
    }

    void gear(Json const& json) {
        json.rows("SELECT key,json_extract(value,'$.score') FROM json_each(?1,'$.levels')",
                  [&](Row r) { require(scores.emplace(r.key(), r.number(1,1)).second); });
        json.rows(R"(SELECT key,json_extract(value,'$.ranged'),json_extract(value,'$.damage'),
            json_extract(value,'$.ticks'),json_extract(value,'$.chance'),json_extract(value,'$.critical'),
            json_extract(value,'$.light[0]'),json_extract(value,'$.light[1]'),
            json_extract(value,'$.heavy[0]'),json_extract(value,'$.heavy[1]'),
            json_extract(value,'$.charged[0]'),json_extract(value,'$.charged[1]'),
            json_extract(value,'$.hit.light'),json_extract(value,'$.hit.charged') FROM json_each(?1,'$.weapons'))",
            [&](Row r) {
                auto [it, inserted] = weapons.try_emplace(r.text(0));
                require(inserted);
                auto& w = it->second;
                w.ranged = !r.missing(1) && r.integer(1,0,1);
                if (w.ranged) return;
                w.damage = r.number(2,.001);
                w.ticks = r.missing(3) ? ticks : r.integer(3,1,36000);
                if (!r.missing(4)) w.chance = r.number(4,0,1);
                if (!r.missing(5)) w.critical = r.number(5,1);
                auto strike = [&](int i) {
                    require(!r.missing(i+1));
                    return Strike{r.number(i,.001),r.text(i+1)};
                };
                w.light = strike(6);
                w.heavy = r.missing(8) ? w.light : strike(8);
                w.charged = r.missing(10) ? w.heavy : strike(10);
                if (!r.missing(12)) w.lightContact=r.number(12);
                if (!r.missing(13)) w.chargedContact=r.number(13);
            });
        json.rows(R"(SELECT key,json_extract(value,'$.physical'),json_extract(value,'$.elemental'),
                     json_extract(value,'$.part') FROM json_each(?1,'$.armour'))", [&](Row r) {
            require(armour.emplace(r.text(0), Armour{r.number(1),r.number(2),r.number(3)}).second);
        });
        json.rows(R"(SELECT key,json_extract(value,'$.score'),json_extract(value,'$.row'),
                     json_extract(value,'$.two_handed') FROM json_each(?1,'$.items'))", [&](Row r) {
            auto row = r.text(2);
            require(row.empty() || weapons.contains(row) || armour.contains(row));
            require(items.emplace(r.key(), ItemRule{r.integer(1),row,!r.missing(3) && r.integer(3,0,1)}).second);
        });
        json.rows(R"(SELECT key,json_extract(value,'$.physical'),json_extract(value,'$.elemental'),
             json_extract(value,'$.attack.type'),json_extract(value,'$.attack.coefficient'),
             json_extract(value,'$.attack.flat') FROM json_each(?1,'$.creatures'))", [&](Row r) {
            auto it = creatures.find(r.text(0));
            if (it == creatures.end()) return;
            auto& c = it->second;
            require(c.physical < 0, "Duplicate creature mitigation");
            c.physical = r.number(1);
            c.elemental = r.number(2);
            require(c.physical < 1 && c.elemental < 1);
            if (!r.missing(4)) {
                // A gear override describes a different attack. Never play
                // the default creature strike's reaction for that attack.
                c.impact={};
                c.gearOverride=true;
                c.attackType=r.text(3);
                c.magic = elemental(c.attackType);
                c.coefficient = r.number(4,.001,100);
                c.flat = r.number(5);
            }
        });
        json.rows(R"(SELECT c.key,w.key,w.value FROM json_each(?1,'$.creatures') c,
                     json_each(c.value,'$.weak') w)", [&](Row r) {
            auto it = creatures.find(r.text(0));
            if (it != creatures.end()) require(it->second.weak.emplace(r.text(1), r.number(2,-1)).second);
        });
        require(!scores.empty() && !weapons.empty() && !items.empty());
        for (auto const& [name, c] : creatures)
            require(c.physical >= 0, "Missing creature mitigation");
    }

    void progression(Json const& json) {
        json.rows("SELECT value FROM json_each(?1,'$.health') ORDER BY key", [&](Row r) { health.push_back(r.number(0)); });
        json.rows("SELECT value FROM json_each(?1,'$.power') ORDER BY key", [&](Row r) { power.push_back(r.number(0)); });
        json.rows("SELECT value FROM json_each(?1,'$.kills') ORDER BY key", [&](Row r) { kills.push_back(r.number(0)); });
        json.rows("SELECT key,value FROM json_each(?1,'$.gap')", [&](Row r) { require(gap.emplace(r.key(), r.number(1,-1)).second); });
        json.rows("SELECT key,value FROM json_each(?1,'$.creatures')", [&](Row r) {
            auto it = creatures.find(r.text(0));
            if (it != creatures.end()) it->second.xp = r.number(1);
        });
        require(health.size() == 496 && power.size() == 496 && kills.size() >= 2 && !gap.empty());
        json.rows(R"(SELECT key,json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),
                 json_extract(value,'$[3]') FROM json_each(?1,'$.scaling'))", [&](Row r) {
            require(scaling.emplace(r.text(0), std::array{r.number(1),r.number(2),r.number(3),r.number(4)}).second);
        });
        json.rows(R"(SELECT json_extract(value,'$.attribute'),json_extract(value,'$.points'),
            json_extract(value,'$.health'),json_extract(value,'$.physical'),json_extract(value,'$.elemental'),
            json_extract(value,'$.chance'),json_extract(value,'$.damage'),json_extract(value,'$.critical'),
            json_extract(value,'$.category'),json_extract(value,'$.kinds[0]'),json_extract(value,'$.kinds[1]'),
            json_extract(value,'$.own[0]'),json_extract(value,'$.own[1]'),
            json_extract(value,'$.target[0]'),json_extract(value,'$.target[1]') FROM json_each(?1,'$.bonuses'))",
            [&](Row r) {
                auto effect = [&](int i) { return r.missing(i) ? 0 : r.number(i); };
                auto condition = [&](int i) {
                    auto op = r.text(i);
                    require(op.empty() || op == "below" || op == "is");
                    return Condition{op,op.empty() ? 0 : r.number(i+1,0,100)};
                };
                bonuses.push_back({r.integer(0,0,4),r.integer(1,0,500),
                    {effect(2),effect(3),effect(4),effect(5),effect(6),effect(7)},
                    r.text(8),r.text(9),r.text(10),condition(11),condition(13)});
            });
    }

    void levelGap(Json const& json) {
        json.rows(R"(SELECT key,json_extract(value,'$.damage'),json_extract(value,'$.physical'),
                     json_extract(value,'$.elemental') FROM json_each(?1,'$.gaps'))", [&](Row r) {
            require(above.emplace(r.key(),Above{r.number(1,0,10),r.number(2,0,10),r.number(3,0,10)}).second);
        });
        require(!above.empty() && above.begin()->first > 0 &&
                above.rbegin()->first-above.begin()->first+1 == static_cast<int>(above.size()));
    }

    void extra(Json const& json) {
        json.rows(R"(SELECT key,json_extract(value,'$.damage'),json_extract(value,'$.chance'),
                     json_extract(value,'$.critical') FROM json_each(?1,'$.ranged'))", [&](Row r) {
            auto it = weapons.find(r.text(0));
            require(it != weapons.end() && it->second.ranged && !it->second.damage);
            it->second.damage = r.number(1,.001);
            it->second.chance = r.number(2,0,1);
            it->second.critical = r.number(3,1);
        });
        json.rows("SELECT key,value FROM json_each(?1,'$.trinkets')", [&](Row r) {
            require(trinkets.emplace(r.key(),r.number(1)).second);
        });
        json.rows(R"(SELECT json_extract(p.value,'$.perk'),json_extract(p.value,'$.group'),
             json_extract(p.value,'$.limit'),v.key,v.value FROM json_each(?1,'$.perks') p,
             json_each(p.value,'$.values') v ORDER BY p.key,v.key)", [&](Row r) {
            auto& entries = perks[r.integer(0,1)];
            if (!r.integer(3)) entries.push_back({r.text(1),r.integer(2),{}});
            require(!entries.empty() && entries.back().values.size() == std::size_t(r.integer(3)));
            entries.back().values.push_back(r.number(4));
        });
    }

    double gearHealth(Character const& c) const {
        double sum = 0;
        std::map<std::pair<std::string,int>,std::vector<double>> stacks;
        for (auto const& [slot, item] : c.inventory.worn) {
            if (slot < 0 || slot > 7) continue;
#ifdef EVERWARD_NATIVE_TRANSPORT
            if (perks.contains(1488) && !NativePerks::usable(item)) continue;
#endif
            auto trinket = trinkets.find(item.definition);
            if (trinket != trinkets.end()) sum += trinket->second * item.score / 100;
            for (int raw : item.perks) {
                int id=raw;
#ifdef EVERWARD_NATIVE_TRANSPORT
                // The original affix stays on the item. Resolve legacy stat
                // swaps against the installed health table only at evaluation.
                if (perks.contains(1488)) id=NativePerks::resolve(raw,slot);
#endif
                auto entry = perks.find(id);
                if (entry == perks.end()) continue;
                for (auto const& perk : entry->second) {
                    require(std::size_t(item.score) < perk.values.size(), "Health perk score outside exported range");
                    double amount = perk.values[item.score];
                    if (!perk.limit) sum += amount;
                    else stacks[{perk.group, perk.limit}].push_back(amount);
                }
            }
        }
        for (auto& [key, values] : stacks) {
            std::ranges::sort(values, std::greater<>{});
            for (int i = 0; i < key.second && std::size_t(i) < values.size(); ++i) sum += values[i];
        }
        return std::round(sum * 1e7) / 1e7;
    }

    double bonus(std::array<int,5> const& stats, double Effects::*field, std::string const& kind = {},
                 bool magic = false, double own = 1, double target = 1) const {
        std::string_view label = kind == "light" ? "Light" : kind == "heavy" || kind == "charged" ? "Heavy" : "";
        double sum{};
        for (auto const& b : bonuses) {
            if (stats[b.attribute] < b.points || !b.own.holds(own) || !b.target.holds(target)) continue;
            if (!b.first.empty() && (label.empty() || (b.first != label && b.second != label))) continue;
            if (!b.category.empty() && b.category != (magic ? "Elemental" : "Physical")) continue;
            sum += b.effects.*field;
        }
        return sum;
    }

    double rating(Character const& c, int slot, bool magic,bool shield) const {
        auto const& worn = c.inventory.worn;
        auto tenth = [](double x) { return std::floor(x * 10 + .5) / 10; };
        double total = 0;
        for (auto const& [position, item] : worn) {
            if (position == 27) {
                if (slot != 24 || !shield) continue;
            } else if (position < 0 || position > 4) continue;
            auto definition = items.find(item.definition);
            if (definition == items.end()) continue;
            auto it = armour.find(definition->second.row);
            if (it == armour.end()) continue;
            auto const& a = it->second;
            int score = item.score ? item.score : definition->second.score;
            total += tenth(tenth(std::pow(score,1.2) * (magic ? a.elemental : a.physical)) * a.part);
        }
        return total;
    }
};

Damage::Damage(std::filesystem::path const& directory) : rules_(std::make_shared<Rules>(directory)) {}
int Damage::baseHealth() const { return rules_->base; }
std::string const& Damage::populationId() const { return rules_->population; }
double Damage::reach() const { return rules_->reach; }
int Damage::cooldown() const { return rules_->ticks; }
double Damage::enemyReach() const { return rules_->enemyReach; }
int Damage::enemyCooldown() const { return rules_->enemyTicks; }
int Damage::respawnTicks() const { return rules_->respawn; }
int Damage::regenDelay() const { return rules_->delay; }
double Damage::regenPerSecond() const { return rules_->regen; }

std::string Damage::weapon(Item const& item) const {
    auto const& row = lookup(rules_->items, item.definition).row;
    require(rules_->weapons.contains(row), "Equipped item has no weapon rules");
    return row;
}

bool Damage::ranged(Item const& item) const { return rules_->weapons.at(weapon(item)).ranged; }

std::string Damage::basicElement(Item const& item,std::string_view kind) const {
    auto const& w=rules_->weapons.at(weapon(item));
    return (kind=="light" ? w.light : kind=="heavy" ? w.heavy : w.charged).type;
}

double Damage::contactTime(Item const& item,bool charged) const {
    auto row=rules_->items.find(item.definition);
    if (row==rules_->items.end()) return 0;
    auto found=rules_->weapons.find(row->second.row);
    if (found==rules_->weapons.end()) return 0;
    return charged ? found->second.chargedContact : found->second.lightContact;
}

bool Damage::towerShield(Item const& item) const {
    auto found=rules_->items.find(item.definition);
    return found!=rules_->items.end() && std::string_view(found->second.row).starts_with("1hshieldd");
}

bool Damage::supportsShield(Item const& item) const {
    auto found=rules_->items.find(item.definition);
    if (found==rules_->items.end()) return false;
    if (found->second.twoHanded) return false;
    // Native offhand exceptions from local_gear.shield_supported. These
    // weapon rows keep the shield on the back despite lacking a 2H tag.
    std::string_view row=found->second.row;
    if (!row.empty() && row.back()>='2' && row.back()<='5') {
        row.remove_suffix(1);
        for (auto family:{"hatchett","rapiert","1helementalgauntlet_icet","voidgauntlett","lifestafft","firestafft"})
            if (row==family) return false;
    }
    return true;
}

int Damage::cooldown(Item const& item) const {
    auto const& w = rules_->weapons.at(weapon(item));
    require(!w.ranged, "Ranged basic attack timing unavailable");
    return w.ticks;
}

double Damage::criticalChance(Item const& item, Character const& c, Levels const& levels) const {
    return std::min(1., rules_->weapons.at(weapon(item)).chance + rules_->bonus(levels.effective(c), &Effects::chance));
}

double Damage::baseHealth(int level, int constitution) const {
    double rank = level - 1.0;
    return baseHealth() + 1.75 * rank * rank + rules_->health.at(constitution-5);
}

int Damage::maxHealth(Character const& c, Levels const& levels) const {
    auto stats = levels.effective(c);
    double base = baseHealth(levels.level(c),stats[0]);
    double multiplier = 1 + rules_->bonus(stats,&Effects::health) + rules_->gearHealth(c);
    // Percent bonuses are truncated to ten-thousandths before applying them.
    return points(base * std::floor(multiplier * 10000 + 1e-6) / 10000);
}

std::vector<EnemyStrike> const& Damage::enemyStrikes(std::string const& base,std::int64_t spawn) const {
    static const StrikeTable none;
    auto const& c=rules_->creatures.at(base);
    if (!spawn) return c.shared ? *c.shared : none;
    auto found=c.variants.find(spawn);
    return found!=c.variants.end() ? *found->second : none;
}

EnemyStrike const* Damage::enemyDefault(std::string const& base,std::int64_t spawn) const {
    auto const& table=enemyStrikes(base,spawn);
    auto const& old=rules_->creatures.at(base).impact;
    EnemyStrike const* basic=nullptr;
    for (auto const& a:table) {
        if (old.table==a.impact.table && old.row==a.impact.row) return &a;
        // Same conservative generic basic rule as the combat catalog. Do
        // not start a special, magical or heavy attack without an action.
        if (!basic && a.kind=="Light" && !elemental(a.element)) basic=&a;
    }
    return basic;
}

std::string_view Damage::enemyElement(std::string const& base,std::int64_t spawn) const {
    if (auto a=enemyDefault(base,spawn)) return a->element;
    return rules_->creatures.at(base).attackType;
}

EnemyImpact const& Damage::enemyImpact(std::string const& base,std::int64_t spawn) const {
    if (auto a=enemyDefault(base,spawn)) return a->impact;
    return rules_->creatures.at(base).impact;
}

bool Damage::elementalAttack(std::string const& base,std::int64_t spawn,EnemyStrike const* strike) const {
    if (!strike) strike=enemyDefault(base,spawn);
    if (strike) return elemental(strike->element);
    return rules_->creatures.at(base).magic;
}

int Damage::enemyHealth(std::string const& base, int level) const {
    auto const& c = lookup(rules_->creatures,base);
    double hp = std::floor(lookup(rules_->levels,level).health);
    hp = std::floor(std::floor(hp * c.healthMod) * c.modifiers.health);
    require(hp >= 1, "Invalid creature health");
    return points(hp);
}

EnemyStats Damage::enemy(std::string const& base, int level, Character const& character, Levels const& levels, int slot,
                         double armorBonus,EnemyStrike const* strike,std::int64_t spawn) const {
    require(slot == 24 || slot == 25, "Invalid weapon slot");
    auto hp = enemyHealth(base,level);
    auto const& r = *rules_;
    auto const& c = r.creatures.at(base);
    auto const& worn=character.inventory.worn;
    if (!strike) strike=enemyDefault(base,spawn);
    bool magic=strike ? elemental(strike->element) : c.magic;
    double rating = r.rating(character,slot,magic,worn.contains(slot) && supportsShield(worn.at(slot)));
    rating *= 1 + r.bonus(levels.effective(character), magic ? &Effects::elemental : &Effects::physical) + armorBonus;
    double factor = 1 / (1 + rating / std::pow(bounded(r.scores,level),1.2));
    double attackBase=r.levels.at(level).damage*c.modifiers.damage;
    double damage = strike ? attackBase*strike->coefficient+strike->flat : attackBase*c.coefficient+c.flat;
    // Armour is a factor as well, so the order of the two makes no difference.
    damage *= 1 + r.higher(level - levels.level(character)).damage;
    int gap = std::clamp(level - levels.level(character), r.gap.begin()->first, r.gap.rbegin()->first);
    double adjust = r.gap.contains(gap) ? r.gap.at(gap) : 0;
    double xp = c.xp * r.kills[std::min(std::size_t(level),r.kills.size()-1)] * (1 + adjust);
    return {hp,points(damage * factor),points(std::ceil(std::round(xp * 1e4) / 1e4) * 2),factor,attackBase};
}

int Damage::hit(Character const& character, Levels const& levels, int slot, std::string const& base, int level,
                std::string const& kind, double coefficient, std::string const& element,
                double own, double target, bool critical, HitDetails* details, double damageBonus) const {
    require(slot == 24 || slot == 25, "Invalid weapon slot");
    require(own > 0 && own <= 1 && target > 0 && target <= 1, "Invalid combat health fractions");
    auto const& item = lookup(character.inventory.worn,slot);
    auto const& r = *rules_;
    auto const row = weapon(item);
    auto const& w = r.weapons.at(row);
    auto const& c = lookup(r.creatures,base);
    require(r.levels.contains(level), "Unsupported enemy level");
    Strike strike{coefficient,element};
    if (kind == "ability") {
        require(w.damage > 0, "Missing weapon damage rules for ability");
        require(coefficient > 0 && std::isfinite(coefficient) && !element.empty(), "Missing ability damage");
    } else {
        require(!w.ranged, "Ranged basics require projectile and range rules");
        require(kind == "light" || kind == "heavy" || kind == "charged", "Unsupported attack");
        strike = kind == "light" ? w.light : kind == "heavy" ? w.heavy : w.charged;
    }

    auto stats = levels.effective(character);
    constexpr std::array order{2,3,4,1}; // Strength, dexterity, intelligence, focus.
    double scaled = 0;
    if (auto it = r.scaling.find(row); it != r.scaling.end())
        for (std::size_t i = 0; i < order.size(); ++i)
            scaled += it->second[i] * r.power.at(stats[order[i]]-5);
    bool magic = elemental(strike.type);
    double more = r.bonus(stats,&Effects::damage,kind,magic,own,target) + damageBonus;
    if (critical) more += w.critical - 1 + r.bonus(stats,&Effects::critical,kind,magic,own,target);
    double power = (1 + scaled + .025 * (levels.level(character)-1)) * (1 + more);

    int score = std::max(1, item.score ? item.score : r.items.at(item.definition).score);
    int early = std::max(0, (std::min(score,500)-100)/5);
    int late = std::max(0, (score-500)/5);
    double steps = std::pow(1 + .0112, early) * std::pow(1 + .0112 * .6667, late);
    double mitigation = magic ? c.elemental : c.physical;
    double against = mitigation / (1 - mitigation) * std::pow(bounded(r.scores,level) / score, 1.2);
    // INFERRED: the armour columns raise the creature's own rating. Up to 2.5
    // times, so they can't be meant for the player's.
    auto higher = r.higher(level - levels.level(character));
    against *= 1 + (magic ? higher.elemental : higher.physical);
    double weak = c.weak.contains(strike.type) ? c.weak.at(strike.type) : 0;
    double factor = (1 + weak) / (1 + against);
    if (details) *details = {strike.type, factor, critical, kind, slot, item.instance, row};
    return std::max(1, points(w.damage * steps * strike.coefficient * power * factor));
}

} // namespace everward
