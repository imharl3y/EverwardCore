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
#include <memory>
#include <optional>
#include <set>
#include <string_view>

namespace everward {
struct NativeScreamRule {
    int duration;
    unsigned stacks;
    double armor;
    bool fx;
};

// The first Scream upgrade tests the target's health for root duration.
// Fortify is a separate, unconditional OnHit on the second upgrade.
inline std::optional<NativeScreamRule> nativeScreamRule(std::filesystem::path const& nwSqlitePath) {
    auto path=nwSqlitePath.u8string();
    sqlite3* raw{};
    int rc=sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (rc!=SQLITE_OK || sqlite3_exec(raw,"PRAGMA trusted_schema=OFF",nullptr,nullptr,nullptr)!=SQLITE_OK) return {};
    constexpr auto sql=R"sql(
        SELECT s.BaseDuration,s.StackMax,s.PhysicalArmor,s.ElementalArmor,s.DurationMax,
               s.FxScriptOn='StatFX_ArmorBuff_ON',a.*,s.*
        FROM "sharedassets/springboardentitites/datatables/weaponabilities/javelindata_ability_voidgauntlet" a
        JOIN "sharedassets/springboardentitites/datatables/weaponabilities/javelindata_ability_voidgauntlet" prerequisite
          ON prerequisite.AbilityID=a.RequiredAbilityId
        JOIN "sharedassets/springboardentitites/datatables/javelindata_statuseffects_voidgauntlet" s
          ON s.StatusID=a.SelfApplyStatusEffect
        WHERE a.AbilityID='Upgrade_VoidGauntlet_Scream_FortifyPerHit'
          AND prerequisite.AbilityID='Upgrade_VoidGauntlet_Scream_BonusDurVsLowHP'
          AND prerequisite.RequiredAbilityId='Ability_VoidGauntlet_Scream'
          AND a.WeaponTag='VoidGauntlet' AND a.UICategory='Passive'
          AND a.OnHit=1 AND a.DamageTableRow='VoidGauntlet_Scream'
          AND s.StatusID='VoidGauntlet_Scream_Fortify' AND s.EffectCategories='Buff+ArmorFortify'
          AND s.ShowInUITray=1 AND s.RemoveOnDeath=1 AND s.RemoveOnDeathsDoor=1
          AND coalesce(s.FxScriptOn,'') IN ('','StatFX_ArmorBuff_ON')
    )sql";
    sqlite3_stmt* row{};
    rc=sqlite3_prepare_v2(raw,sql,-1,&row,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> query(row,sqlite3_finalize);
    if (rc!=SQLITE_OK || sqlite3_step(row)!=SQLITE_ROW) return {};

    // Decline a changed trigger, extra payoff, alternate replication, or
    // different stacking policy rather than applying only part of the rule.
    static const std::set<std::string_view> fields{
        "AbilityID","DisplayName","Description","UICategory","Icon","WeaponTag","RequiredAbilityId",
        "TreeRowPosition","OnHit","DamageTableRow","SelfApplyStatusEffect","StatusID","EffectCategories",
        "PlaceholderIcon","ShowInUITray","FxScriptOn","BaseDuration","DurationMax","TickRate","RemoveOnDeath",
        "RemoveOnDeathsDoor","PhysicalArmor","ElementalArmor","StackMax","UIPriority","UiNameplatePriority",
        "ShowInNameplates"
    };
    for (int i=6;i<sqlite3_column_count(row);++i) {
        auto type=sqlite3_column_type(row,i);
        if (type==SQLITE_NULL || ((type==SQLITE_INTEGER || type==SQLITE_FLOAT) && sqlite3_column_double(row,i)==0)
            || (type==SQLITE_TEXT && sqlite3_column_bytes(row,i)==0)) continue;
        auto name=sqlite3_column_name(row,i);
        if (!name || !fields.contains(name)) return {};
    }
    for (int i=0;i<5;++i) {
        auto type=sqlite3_column_type(row,i);
        auto value=sqlite3_column_double(row,i);
        if ((type!=SQLITE_INTEGER && type!=SQLITE_FLOAT) || !std::isfinite(value) || value<=0) return {};
    }
    double seconds=sqlite3_column_double(row,0),stacks=sqlite3_column_double(row,1);
    double physical=sqlite3_column_double(row,2),elemental=sqlite3_column_double(row,3);
    if (seconds>3600 || seconds>sqlite3_column_double(row,4) || stacks!=std::floor(stacks) || stacks>255 ||
        physical!=elemental || physical>1) return {};
    NativeScreamRule rule{static_cast<int>(std::lround(seconds*World::ticksPerSecond)),static_cast<unsigned>(stacks),
                          std::round(physical*1e7)/1e7,sqlite3_column_int(row,5)!=0};
    if (!rule.duration || !rule.armor || sqlite3_step(row)!=SQLITE_DONE) return {};
    return rule;
}
} // namespace everward
#endif
