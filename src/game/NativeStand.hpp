#pragma once

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/World.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

namespace everward {
struct NativeStandRule {
    int startup, duration, cooldown;
    double damage, guard;
    double restoration{};
};

// Restoration replaces the stance and has a single OnEndStatusEffect.
// Its one-second child has a two-second interval, so there is no second pulse.
// Older catalogs without this chain still support the base stance.
inline double nativeStandRestoration(sqlite3* db,int duration) {
    constexpr auto sql=R"sql(
        SELECT s.BaseDuration, h.HealthModifierBasePercent
        FROM "sharedassets/springboardentitites/datatables/weaponabilities/javelindata_ability_sword" a
        JOIN "sharedassets/springboardentitites/datatables/javelindata_statuseffects_sword" s
          ON s.StatusID='Status_Ability_Sword_FinalStand_Heal'
        JOIN "sharedassets/springboardentitites/datatables/javelindata_statuseffects_sword" h
          ON h.StatusID=s.OnEndStatusEffect
        WHERE a.AbilityID='Upgrade_Sword_FinalStand_Heal' AND a.RequiredAbilityId='Ability_Sword_FinalStand'
          AND a.WeaponTag='Sword' AND a.UICategory='Passive'
          AND s.EffectCategories='Buff+LastStand' AND s.ShowInUITray=1 AND s.RemoveOnDeath=1
          AND s.RemoveOnDeathsDoor=1 AND s.StackMax=1 AND s.BaseDuration BETWEEN 0 AND 3600
          AND h.StatusID='Status_Ability_Sword_FinalStand_Heal_Heal' AND h.EffectCategories='Heal'
          AND h.FxScriptOn='POTION_Heal' AND h.TickRate>h.BaseDuration AND h.BaseDuration>0
          AND h.StackMax=1 AND h.HealthModifierBasePercent>0 AND h.HealthModifierBasePercent<=1
    )sql";
    sqlite3_stmt* row{};
    auto rc=sqlite3_prepare_v2(db,sql,-1,&row,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> query(row,sqlite3_finalize);
    if (rc!=SQLITE_OK || sqlite3_step(row)!=SQLITE_ROW ||
        std::lround(sqlite3_column_double(row,0)*World::ticksPerSecond)!=duration) return 0;
    auto amount=std::round(sqlite3_column_double(row,1)*1e7)/1e7;
    return sqlite3_step(row)==SQLITE_DONE ? amount : 0;
}

// The launcher stages client_stand in its private queue. The native profile
// has no such table. Read the same authored marker and status directly.
inline std::optional<NativeStandRule> nativeStandRule(std::filesystem::path const& root) {
    auto program=root/"local/geometry/abilities.json";
    auto source=root/"nw.sqlite";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(program,ec) || !std::filesystem::is_regular_file(source,ec)) return {};
    auto size=std::filesystem::file_size(program,ec);
    if (ec || !size || size>16*1024*1024) return {};
    std::string doc(static_cast<std::size_t>(size),'\0');
    if (!std::ifstream(program,std::ios::binary).read(doc.data(),static_cast<std::streamsize>(size))) return {};
    sqlite3* raw{};
    auto path=source.u8string();
    auto rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (rc!=SQLITE_OK || sqlite3_exec(raw,"PRAGMA trusted_schema=OFF",nullptr,nullptr,nullptr)!=SQLITE_OK) return {};
    constexpr auto sql=R"sql(
        WITH rules(rule) AS (
            SELECT json_extract(?1,'$.abilities.ability_sword_finalstand') WHERE json_extract(?1,'$.format')=1
        )
        SELECT json_extract(e.value,'$.t'),s.BaseDuration,c.Time,a.BaseDamageReduction,a.BlockDamageReduction
        FROM "sharedassets/springboardentitites/datatables/weaponabilities/javelindata_ability_sword" a
        JOIN "sharedassets/springboardentitites/datatables/javelindata_cooldowns_player" c ON c.AbilityID=a.AbilityID
        JOIN "sharedassets/springboardentitites/datatables/javelindata_statuseffects_sword" s
          ON s.StatusID='Status_Ability_Sword_FinalStand'
        JOIN rules JOIN json_each(rule,'$.phases.press') e
        WHERE lower(a.AbilityID)='ability_sword_finalstand' AND a.StatusEffectCategories='LastStand'
          AND json_extract(rule,'$.input')='press' AND json_extract(rule,'$.needs')='["shield"]'
          AND json_extract(rule,'$.mana')='[]' AND json_extract(rule,'$.cooldown.starts')='startup'
          AND json_extract(rule,'$.cooldown.from')=json_extract(e.value,'$.t')
          AND json_extract(e.value,'$.do')='effect' AND json_extract(e.value,'$.on')='caster'
          AND json_extract(e.value,'$.put')='["Status_Ability_Sword_FinalStand"]'
    )sql";
    sqlite3_stmt* row{};
    rc=sqlite3_prepare_v2(raw,sql,-1,&row,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> query(row,sqlite3_finalize);
    if (rc!=SQLITE_OK || sqlite3_bind_text(row,1,doc.data(),static_cast<int>(size),SQLITE_STATIC)!=SQLITE_OK ||
        sqlite3_step(row)!=SQLITE_ROW) return {};
    for (int i=0;i<5;++i) {
        int type=sqlite3_column_type(row,i);
        double value=sqlite3_column_double(row,i);
        if ((type!=SQLITE_INTEGER && type!=SQLITE_FLOAT) || !std::isfinite(value) ||
            value<0 || value>(i<3 ? 3600. : 1.)) return {};
    }
    auto ticks=[&](int i){return static_cast<int>(std::lround(sqlite3_column_double(row,i)*World::ticksPerSecond));};
    auto fraction=[&](int i){return std::round(sqlite3_column_double(row,i)*1e7)/1e7;};
    NativeStandRule rule{ticks(0),ticks(1),ticks(2),fraction(3),fraction(4)};
    if (sqlite3_step(row)!=SQLITE_DONE || !rule.duration || rule.cooldown<rule.duration ||
        rule.damage<=0 || rule.damage>=1 || rule.guard<=0 || rule.guard>=1) return {};
    rule.restoration=nativeStandRestoration(raw,rule.duration);
    return rule;
}
} // namespace everward
#endif
