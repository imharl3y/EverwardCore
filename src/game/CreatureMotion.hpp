#pragma once
#include "game/Population.hpp"
#include <array>
#include <map>
#include <string_view>

namespace everward {
// Selected by exact slice at catalog load. Each entry joins a numbered
// action from the grid's ActionList to a fragment and its CAGE-Damage
// DamageTableRow. Contact offsets are absolute ticks since the clip began.
// A repeated DamageKey extends the same strike rather than damaging twice.
struct CreatureAttack {
    std::string_view name;
    unsigned fragment,action;
    int windup,duration,cooldown;
    std::array<int,4> followups{};
};
namespace creature_moves {
// Durations for observed poses use first transition out of the body pose,
// rounded to ticks. Zero retains the existing clip/cooldown fallback.
inline constexpr CreatureAttack attacks[]{
    // boar.grid. Only Boar_6 has an observed minimum start interval.
    {"Attack_Gore",23,9,21,44,0},
    // wolf.grid
    {"Attack_01_Bite",6,9,17,34,0},
    {"Attack_01_Bite",68,10,15,36,0},
    // lion.grid. 34/7 has atk1 at .433s and atk2 at .767 and .833s.
    {"Attack_Leap",31,5,44,90,0},
    {"Attack_Swipe",9,12,21,39,0},
    {"Attack_Bite",7,10,25,66,0},
    {"Attack_Swipe",8,11,21,39,0},
    {"Attack_Left_Right_Combo",34,7,13,39,0,{23}},
    // risen.grid
    {"Attack",100,15,13,0,0},
    {"Attack",101,16,14,0,0},
    {"Attack_Leap",102,18,25,0,0},
    {"Attack_Leap",103,19,25,0,0},
    // dynastyheavy.grid, 2H_Melee+Sword+Dynasty. No compound
    // animations combining differently named damage rows.
    {"Attack_SwipeR",48,12,33,130,0},
    {"Attack_SwipeR",40,2,33,0,0},
    {"Attack_SwipeL",42,4,31,0,0},
    {"Attack_SpinSlashL",41,7,42,0,0},
    {"Attack_SpinSlashR",47,8,42,0,0},
    // withered_swarmancer.grid and npc_damned_1h_knifeanims.adb.
    {"1H_Knife_Stab_Attack1",137,8,18,45,0},
    {"1H_Knife_Slash_Attack1",138,9,16,0,0,{32}}
};
inline constexpr CreatureAttack gore{"Attack_Gore",23,9,21,44,120};
} // namespace creature_moves

// Brain::action holds a one-based move index. A legacy spawn or a cold
// checkpoint with no active selection takes the previous single strike.
inline constexpr CreatureAttack const* creatureAttack(std::string_view base,std::size_t action) {
    if (!action || action>std::size(creature_moves::attacks)) return nullptr;
    // One Boar_6 encounter had eight full gore starts 4.06–4.84 s
    // apart. Use only the conservative lower bound for that variant.
    if (action==1 && base=="Boar_6") return &creature_moves::gore;
    return &creature_moves::attacks[action-1];
}

inline constexpr CreatureMoves creatureMoves(std::string_view slice) {
    if (slice=="slices/characters/boar.dynamicslice") return {1,1};
    if (slice=="slices/characters/wolf.dynamicslice") return {2,2};
    if (slice=="slices/characters/lynx.dynamicslice") return {4,5};
    if (slice=="slices/characters/risen.dynamicslice" ||
        slice=="slices/characters/risen_regurgitator.dynamicslice") return {9,4};
    if (slice=="slices/characters/risen_left_arm.dynamicslice") return {9,1};
    if (slice=="slices/characters/risen_right_arm.dynamicslice") return {10,1};
    if (slice=="slices/characters/dynastyheavy.dynamicslice") return {13,5};
    if (slice=="slices/characters/withered_swarmancer.dynamicslice") return {18,2};
    return {};
}

// Never select a clip on its name alone. Its damage row must resolve
// for this exact placement. Rotate eligible actions deterministically
// without consuming loot rolls or encoding any recorded sequence.
template<class Strikes>
std::size_t nextCreatureMove(Spawn const& s, std::size_t previous, Strikes const& strikes) {
    auto [first,count]=s.moves;
    auto start=previous>=first && previous-first<count ? previous-first+1 : 0;
    for (std::size_t i=0;i<count;++i) {
        auto index=first+(start+i)%count;
        if (auto move=creatureAttack(s.base,index))
            for (auto const& strike:strikes)
                if (move->name==strike.name) return index;
    }
    return 0;
}

// Local creature config parameters, matched by exact variant from creatures.json.
// AmbientNavMaxSpeed (m/s), AmbientNavMaxTurnSpeed and CombatRunMaxTurnSpeed
// (degrees/s), WanderDistanceMin/Max (m). Three fiends use Min/MaxWanderDistance.
// Last three numbers are the Wander, Flee and CombatLeash nav speeds.
// Where AmbientNavMaxSpeed is absent use Wander. Zero means no override.
// Keep unknown variants on the host fallback. Never infer a pace from a name prefix.
inline CreatureMotion creatureMotion(std::string_view path) {
    using namespace std::string_view_literals;
    if (!path.starts_with("slices/"sv) || !path.ends_with(".dynamicslice"sv)) return {};
    path.remove_prefix("slices/"sv.size());
    path.remove_suffix(".dynamicslice"sv.size());
    static const auto profiles=[] {
        std::map<std::string_view,CreatureMotion> result;
        auto add=[&](CreatureMotion motion,std::initializer_list<std::string_view> variants) {
            for (auto name:variants) result.emplace(name,motion);
        };
        add({0.1,0,0,4,6,0.1,0,0}, {
            "characters/dryad_tendril",
            "characters/tendril_corruption",
        });
        add({0.36,180,180,3,6,0.54,0,4}, {
            "characters/damned_villager_cleaver",
            "characters/damned_villager_cleaver_legion",
            "characters/damned_villager_cleaver_spectral",
            "characters/damned_villager_kitchenknife",
            "characters/damned_villager_kitchenknife_legion",
            "characters/damned_villager_knife",
            "characters/damned_villager_knife_legion",
            "characters/damned_villager_shovel",
            "characters/damned_villager_shovel_legion",
            "characters/wex_levelvariants/damned_villager_cleaver_15",
        });
        add({0.36,180,180,3,6,0.54,6,4}, {
            "characters/damned_villager_axethrower",
            "characters/damned_villager_axethrower_female",
            "characters/damned_villager_hammer",
            "characters/damned_villager_hammer_legion",
            "characters/damned_villager_ladel",
            "characters/damned_villager_ladel_legion",
            "characters/damned_villager_lumberaxe",
            "characters/damned_villager_lumberaxe_legion",
            "characters/damned_villager_miner_legion",
            "characters/damned_villager_pickaxe",
            "characters/damned_villager_pitchfork",
            "characters/damned_villager_pitchfork_legion",
            "characters/damned_villager_prong_legion",
            "characters/damned_villager_rake",
            "characters/damned_villager_rake_legion",
            "characters/damned_villager_settler_legion",
            "characters/damned_villager_sickle",
            "characters/wex_dungeon_affiliation/damned_villager_hammer_dg_aff",
            "characters/wex_levelvariants/damned_villager_pickaxe_15",
        });
        add({0.36,180,180,3,6,0.65,0,0}, {
            "characters/ancientguardian_greatsword_icevariant",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_2h_sword",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_club",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_dark_club",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_sword",
            "characters/skeleton_1h_sword",
            "characters/skeleton_1h_sword_gold",
            "characters/skeleton_2h_sword",
            "characters/skeleton_2h_sword_gold",
            "characters/skeleton_club",
            "characters/skeleton_spear",
            "characters/skeleton_spear_gold",
            "characters/wex_levelvariants/skeleton_1h_sword_11",
            "characters/wex_levelvariants/skeleton_1h_sword_37",
            "characters/wex_levelvariants/skeleton_club_10",
            "characters/wex_levelvariants/variants_17dw/skeleton_1h_sword_hard_southhall",
            "characters/wex_levelvariants/variants_17dw/skeleton_2h_sword_hard_southhall",
            "characters/wex_levelvariants/variants_17dw/skeleton_club_hard_southhall",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_greatsword_ice_10305",
        });
        add({0.36,90,1080,3,6,0.36,0,0}, {
            "characters/megaflora_razorlotus",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_razorbloom_20220",
        });
        add({0.5,180,180,3,6,0.5,0,0}, {
            "characters/catacombs_underworld/underworld_catacombs_skeleton_crawler",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_dark_crawler",
            "characters/skeleton_crawler",
        });
        add({0.5,180,180,8,18,0.5,0,0}, {
            "characters/corruption_swarmer",
            "characters/corruption_swarmer_dt1",
            "characters/corruption_swarmer_dt2",
            "characters/corruption_swarmer_dt3",
            "characters/corruption_swarmer_dt4",
            "characters/corruption_swarmer_dt5",
            "characters/corruption_swarmer_dt6",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corrupted_swarmer_10223",
        });
        add({0.5,90,120,5,10,1.75,0,0}, {
            "characters/barbary_lion",
            "characters/primal_lion",
            "pois/wexvariants/r_+02_+04_brimstonesands/barbary_lion_named_02_16bs04a",
        });
        add({0.55,180,180,3,6,0.55,0,4}, {
            "characters/undead_mummifiedcorpse",
        });
        add({0.7,90,120,8,10,1.5,0,0}, {
            "characters/mammoth",
            "characters/mammoth_ice",
            "characters/mammoth_lava",
            "characters/mammoth_lightning",
            "characters/mammoth_nature",
        });
        add({0.7,90,120,8,10,2,0,7}, {
            "characters/armoreddragon",
            "characters/chameleon",
            "characters/sulfurdragon",
        });
        add({0.77,0,0,0,0,0.77,3.1,4.53}, {
            "characters/jackrabbit",
            "characters/rabbit_snowshoe",
            "characters/rabbit_spotted",
            "characters/rabbit_strange",
            "characters/wex_levelvariants/rabbit_snowshoe_3",
            "characters/wex_levelvariants/rabbit_snowshoe_8",
            "characters/wex_levelvariants/rabbit_spotted_17",
            "characters/wex_levelvariants/rabbit_spotted_5",
            "worldevents/firstlight/encounters/hercyne_rabbit",
        });
        add({0.85,120,1018,3,6,0.85,6,5.5}, {
            "characters/corrupted_dynasty_musketeer",
            "characters/damned_rifleman",
            "characters/damned_rifleman_female",
            "characters/damned_rifleman_medium",
            "characters/lost_ghastlysniper",
            "characters/upyr_thrall_soul_hunter",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_musketeer_dg_aff",
            "characters/wex_levelvariants/corrupted_rifleman_ef_a10_shortaggrovariant",
        });
        add({0.85,120,720,3,5,1.15,0,5.5}, {
            "characters/corruptionheavy_dt5",
            "characters/corruptionheavy_dt6",
            "characters/dynastyheavy",
            "characters/evil_knight_heavy",
            "characters/sand_elemental_heavy",
            "characters/seasons/season_02/season_02_sulfur_elemental_heavy_n1",
            "characters/seasons/season_02/sulfur_elemental_heavy",
            "characters/seasons/season_04/season_04_frost_king",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynastyheavy_towerbeam_08qp08_elite",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corruption_heavy_10223",
        });
        add({0.85,120,720,3,6,0.85,0,5.5}, {
            "characters/dynasty_maiden",
            "characters/sand_elemental_shaman",
            "characters/seasons/season_02/sulfur_elemental_shaman",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_maiden_towerbeam_08qp08_elite",
        });
        add({0.85,120,720,3,6,0.85,6,5.5}, {
            "characters/ancientguardian_bowman_icevariant",
            "characters/ancientguardian_mage",
            "characters/ancientguardian_warhammer_icevariant",
            "characters/anubianguardian_archer",
            "characters/anubianguardian_horus",
            "characters/brother_umberto_human",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_archer",
            "characters/corrupted_dynasty_spearman",
            "characters/corrupted_dynasty_summoner",
            "characters/corrupted_dynasty_trainee",
            "characters/corrupted_dynasty_warrior",
            "characters/corrupted_legion_legionnaire_noshield_male",
            "characters/corrupted_legion_legionnaire_phantom_male",
            "characters/corrupted_legion_legionnaire_standard_male",
            "characters/corrupted_legion_sagittarii_female",
            "characters/corrupted_legion_signifer_male",
            "characters/damned_2h_spearman_a",
            "characters/damned_2h_spearman_female",
            "characters/damned_acolyte",
            "characters/damned_acolyte_dt1",
            "characters/damned_acolyte_dt2",
            "characters/damned_acolyte_dt3",
            "characters/damned_acolyte_dt4",
            "characters/damned_acolyte_dt5",
            "characters/damned_acolyte_dt6",
            "characters/damned_axeman",
            "characters/damned_axeman_female",
            "characters/damned_bowman",
            "characters/damned_bowman_female",
            "characters/damned_cultist",
            "characters/damned_cultist_dt6",
            "characters/damned_great_axeman",
            "characters/damned_great_axeman_female",
            "characters/damned_pistoleer",
            "characters/damned_pistoleer_female",
            "characters/damned_priest",
            "characters/damned_swordsman",
            "characters/damned_swordsman_female",
            "characters/dryad_archer",
            "characters/dryad_shaman",
            "characters/dryad_soldier",
            "characters/dryad_soldier_easy",
            "characters/dunephantom_tank",
            "characters/evil_knight_bow",
            "characters/evil_knight_bow_firevariant",
            "characters/evil_knight_bow_icevariant",
            "characters/evil_knight_bow_icevariant_frostknight",
            "characters/evil_knight_caster",
            "characters/evil_knight_caster_icevariant",
            "characters/evil_knight_commander",
            "characters/evil_knight_commander_firevariant",
            "characters/evil_knight_great_axe",
            "characters/evil_knight_great_axe_firevariant",
            "characters/evil_knight_great_axe_icevariant_frostknight",
            "characters/evil_knight_great_axe_soulvariant",
            "characters/evil_knight_lifestaff",
            "characters/evil_knight_lifestaff_firevariant",
            "characters/evil_knight_lifestaff_icevariant_frostknight",
            "characters/evil_knight_longsword_fodder",
            "characters/evil_knight_longsword_fodder_firevariant",
            "characters/evil_knight_longsword_fodder_icevariant",
            "characters/evil_knight_longsword_fodder_icevariant_frostknight",
            "characters/evil_knight_longsword_fodder_soulvariant",
            "characters/evil_knight_mace_tank",
            "characters/evil_knight_mace_tank_firevariant",
            "characters/evil_knight_mace_tank_icevariant",
            "characters/evil_knight_spear",
            "characters/evil_knight_spear_icevariant",
            "characters/evil_knight_warhammer",
            "characters/evil_knight_warhammer_firevariant",
            "characters/evil_knight_warhammer_icevariant",
            "characters/goldcursed_pirate_1hsword",
            "characters/goldcursed_pirate_2hspear",
            "characters/goldcursed_pirate_blunderbuss",
            "characters/goldcursed_pirate_warhammer",
            "characters/icedryad_range_frostgrip",
            "characters/inquisitor_cleric",
            "characters/lost_fencer",
            "characters/lost_ghastlyvillager_hatchet",
            "characters/lost_ghastlyvillager_shovel",
            "characters/lost_knight_bow",
            "characters/lost_knight_tank",
            "characters/lost_knight_warhammer",
            "characters/lost_merc_bow",
            "characters/lost_merc_fencer",
            "characters/lost_merc_pikeman",
            "characters/lost_merc_tank",
            "characters/lost_pikeman",
            "characters/lost_pirate_blackbone_1hsword",
            "characters/lost_pirate_blackbone_2hspear",
            "characters/lost_pirate_blackbone_blunderbuss",
            "characters/lost_pirate_blackbone_greataxe",
            "characters/lost_pirate_spectral_1hsword",
            "characters/lost_pirate_spectral_2hspear",
            "characters/lost_pirate_spectral_blunderbuss",
            "characters/lost_pirate_spectral_greataxe",
            "characters/namedcharacters/quests/corrupted_covenant_axeman",
            "characters/namedcharacters/quests/corrupted_covenant_swordsman",
            "characters/namedcharacters/quests/master_smith_mccoy",
            "characters/outpostrush/or_corrupted_acolyte",
            "characters/outpostrush/or_corrupted_legionnaire",
            "characters/outpostrush/or_corrupted_priest",
            "characters/outpostrush/or_dryad_archer",
            "characters/outpostrush/or_dryad_soldier",
            "characters/sand_elemental_soldier",
            "characters/seasons/season_02/dunewalker_lifegiver_lifestaff",
            "characters/seasons/season_02/dunewalker_lifegiver_lifestaff_n2",
            "characters/seasons/season_02/dunewalker_wanderer_longsword",
            "characters/seasons/season_02/dunewalker_wanderer_rapier",
            "characters/seasons/season_02/dunewalker_wanderer_rapier_n3",
            "characters/seasons/season_02/dunewalker_warmonger_greataxe",
            "characters/seasons/season_02/dunewalker_warmonger_greataxe_n2",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer_n1",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer_n2",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff_n2",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff_n3",
            "characters/seasons/season_02/sulfur_elemental_soldier",
            "characters/skeleton_archer",
            "characters/skeleton_archer_gold",
            "characters/skeleton_mage",
            "characters/skeleton_mage_gold",
            "characters/swamp_dryad_archer",
            "characters/swamp_dryad_shaman",
            "characters/swamp_dryad_soldier",
            "characters/undead_shaman",
            "characters/upyr_thrall_aggressor",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_spearman_dg_aff",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_trainee_dg_aff",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_warrior_dg_aff",
            "characters/wex_levelvariants/damned_1h_swordsman_male_16",
            "characters/wex_levelvariants/variants_17dw/skeleton_archer_hard_southhall",
            "characters/wex_levelvariants_elite/09fl_firstlight/ancientguardian_mage_named_09fl06",
            "characters/wex_levelvariants_elite/16bs_brimstone/corrupted_legion_legionnaire_phantom_male_elite_16bs08c",
            "characters/withered_swarmancer",
            "pois/wexvariants/r_+02_+02_ebonscalereach/corrupted_dynasty_spearman_towerbeam_08qp08_elite",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_summoner_towerbeam_08qp08_elite",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_warrior_towerbeam_08qp08_elite",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_bow_ice_10305",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_warhammer_ice_10305",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_archer_10306",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_horus_10306",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_shaman_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_soldier_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_swamparcher_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_swampsoldier_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_bow_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_caster_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_greataxe_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_lifestaff_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_mace_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_spear_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_sword_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_warhammer_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_frostgrip_10305",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_blunderbuss_10304",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_greataxe_10304",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_spear_10304",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_sword_10304",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_warhammer_10304",
        });
        add({0.85,120,720,3,6,1.4,0,8.08}, {
            "characters/catacombs_underworld/underworld_catacombs_boss_ice_naga",
            "characters/lost_undead_naga",
        });
        add({0.85,120,720,4,10,0.6,6,5.5}, {
            "characters/corrupted_sailor_2h_axe",
            "characters/drowned_sailor_2h_axe",
            "characters/undead_sailor_2h_axe",
        });
        add({0.85,120,720,4,6,0.6,6,5.5}, {
            "characters/corrupted_sailor_1h_club",
            "characters/corrupted_sailor_1h_sword",
            "characters/corrupted_sailor_1h_sword_shield",
            "characters/drowned_sailor_1h_club",
            "characters/drowned_sailor_1h_sword",
            "characters/drowned_sailor_1h_sword_shield",
            "characters/undead_sailor_1h_club",
            "characters/undead_sailor_1h_sword",
            "characters/undead_sailor_1h_sword_shield",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_club_10ws08",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_sword_10ws08",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_sword_shield_10ws08",
        });
        add({0.85,120,720,4,6,0.85,6,5.5}, {
            "characters/namedcharacters/corrupted_sailor_starterbeach_named_00",
        });
        add({0.85,120,720,4,8,0.5,0,5.5}, {
            "characters/inquisitor_flamekeeper",
        });
        add({0.85,120,720,8,18,0.7,0,4.5}, {
            "characters/dunephantom_huntress",
        });
        add({0.85,120,720,8,18,0.85,0,5.5}, {
            "characters/dunephantom_berserker",
            "characters/invasion/invasion_bomber",
            "characters/undead_berserker",
            "characters/undead_bloated_corpse",
            "characters/undead_navigator",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_bloated_corpse_10304",
        });
        add({0.85,120,720,8,18,0.85,6,5.5}, {
            "characters/undead_pistoleer",
        });
        add({0.85,120,720,8,18,1.15,0,6}, {
            "characters/undead_cryptkeeper",
        });
        add({0.85,120,720,8,18,1.25,0,5.5}, {
            "characters/undead_gravedigger",
            "characters/undead_officer",
        });
        add({0.85,120,720,8,18,1.6,0,4.5}, {
            "characters/hercyne_corvid",
            "characters/hercyne_corvid_alpha",
            "characters/hercyne_reindeer",
            "characters/hercyne_reindeer_alpha",
            "characters/wereraven",
            "characters/wereraven_alpha",
            "characters/wereraven_caster",
            "characters/wereraven_nohover",
            "firstlight/redoubt/base_-_angry_earth_-_hercyne_reindeer_alpha_09fl02",
        });
        add({0.85,120,720,8,18,2,0,4.5}, {
            "characters/lost_mutated_nurse",
        });
        add({0.85,120,720,8,18,2,0,5.5}, {
            "characters/damned_grunt",
            "characters/lost_bloodbeast",
            "characters/upyr_thrall_grunt",
            "characters/wex_levelvariants/variants_10ws/withered_grunt_named_10ws03",
            "characters/withered_grunt",
            "characters/withered_grunt_hard",
            "dunwood/ai/withered_grunt_inquisitor",
        });
        add({0.85,120,720,8,18,2.375,0,4.5}, {
            "characters/inquisitor_markswoman",
            "characters/undead_hunter",
        });
        add({0.85,120,720,8,18,2.75,0,4.5}, {
            "characters/corrupted_sailor_miner",
            "characters/drowned_miner",
            "characters/undead_grenadier",
            "characters/undead_grenadier_disease",
            "characters/undead_grenadier_molotov",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_grenadier_10304",
        });
        add({0.85,120,720,8,25,3.8,0,8.08}, {
            "characters/anubianguardian_brute",
            "characters/brute_yeti",
            "characters/corrupted_ogre",
            "characters/dryad_beast",
            "characters/undead_brute_gold",
            "characters/undead_pirate_brute",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_brute_10306",
        });
        add({0.85,120,720,8,25,7.2,0,8.08}, {
            "characters/naga_withered_bride",
        });
        add({0.85,90,720,3,6,0.85,0,0}, {
            "characters/ancientguardian_javelineer",
            "characters/ancientguardian_reaver",
            "characters/ancientguardian_spearman",
            "characters/ancientguardian_spearman_icevariant",
            "characters/anubianguardian_reaver",
            "characters/anubianguardian_spearman",
            "characters/seasons/season_02/season_02_herikai",
            "characters/skeleton_reaver_gold",
            "characters/wex_levelvariants/ancientguardian_javelineer_12",
            "characters/wex_levelvariants/ancientguardian_javelineer_19",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_spearman_ice_10305",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_reaver_10306",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_spearman_10306",
        });
        add({0.85,90,720,3,6,0.85,0,5.5}, {
            "characters/undead_javelineer",
        });
        add({0.85,90,720,3,6,0.85,6,5.5}, {
            "characters/dryad_prowler",
            "characters/icedryad_melee_frostfang",
            "characters/swamp_dryad_prowler",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_prowler_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_frostfang_10305",
        });
        add({0.89,0,0,0,0,0.89,4.53,4.53}, {
            "characters/turkey",
            "characters/turkey_peacock",
            "characters/turkey_peacock_cursed",
            "characters/turkey_vulture",
            "characters/turkey_waterfowl",
            "characters/turkey_waterfowl_cursed",
            "characters/wex_levelvariants/turkey_27",
        });
        add({1.15,0,0,0,0,1.15,5,5.25}, {
            "characters/goat",
            "characters/sheepchurro",
            "characters/sheepeastern",
            "characters/wex_levelvariants/sheep_churro_8",
            "characters/wex_levelvariants/sheep_eastern_20",
        });
        add({1.15,150,720,4,6,0.75,0,4.5}, {
            "characters/sulfur_elemental_entity",
            "characters/sulfur_elemental_entity_trap",
        });
        add({1.15,150,720,4,6,1.15,0,4.5}, {
            "characters/risen_corruption_entity",
            "characters/risen_corruption_entity_dt1",
            "characters/risen_corruption_entity_dt2",
            "characters/risen_corruption_entity_dt3",
            "characters/risen_corruption_entity_dt4",
            "characters/risen_corruption_entity_dt5",
            "characters/risen_corruption_entity_dt6",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corrupted_entity_10223",
        });
        add({1.15,150,720,4,6,1.15,0,6}, {
            "characters/catacombs_underworld/underworld_catacombs_boss_green_warden",
            "characters/catacombs_underworld/underworld_catacombs_boss_purple_warden",
            "characters/inquisitor_warden",
            "characters/inquisitor_warden_noshield",
            "characters/invasion/invasion_grunt",
            "characters/outpostrush/or_withered",
            "characters/outpostrush/or_withered_regurgitator",
            "characters/risen",
            "characters/risen_corruption_impaler",
            "characters/risen_left_arm",
            "characters/risen_regurgitator",
            "characters/risen_right_arm",
            "characters/upyr_mindthief",
            "characters/upyr_thrall_meatbag",
            "characters/upyr_thrall_meatbag_green",
            "characters/upyr_thrall_meatbag_purple",
            "characters/upyr_thrall_meatbag_red",
            "characters/wex_levelvariants/risen_left_arm_17",
            "characters/wex_levelvariants/risen_left_arm_9",
            "characters/wex_levelvariants/risen_regurgitator_19",
            "characters/wex_levelvariants/risen_right_arm_17",
            "characters/wex_levelvariants/risen_right_arm_9",
            "characters/wex_levelvariants_named/upyr_mindthief_named_dracul_00",
            "characters/withered_feculent",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corruption_impaler_10223",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_onearm_20214",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_regurgitator_20214",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_whole_20214",
        });
        add({1.15,150,720,4,6,1.25,0,5.5}, {
            "characters/lost_feral_ghoul",
        });
        add({1.15,150,720,4,6,1.5,0,5.5}, {
            "characters/expeditions/hercyneraid/broodmother/hercyne_elephant_broodmother",
            "characters/hercyne_boar",
            "characters/hercyne_boar_alpha",
            "characters/werebear",
            "characters/werebear_crusher",
            "characters/werebear_rabid",
        });
        add({1.15,150,720,4,6,1.5,0,6}, {
            "characters/upyr_baroness",
            "characters/wex_levelvariants_named/upyr_baroness_named_carmilla_00",
        });
        add({1.15,150,720,5,16,1.25,0,2}, {
            "characters/blight_fiend",
            "characters/icedryad_fiend_shivers",
            "characters/swamp_fiend",
            "characters/unstable_swamp_fiend",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_fiend_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_shiver_10305",
        });
        add({1.25,0,0,0,0,1.25,4.53,4.53}, {
            "characters/cow",
        });
        add({1.25,120,720,5,10,1.25,0,10}, {
            "characters/angryearth_overgrownbeetle",
            "characters/anubian_scarab",
            "characters/withered_beetle",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_scarab_10306",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_beetle_20214",
        });
        add({1.575,0,0,0,0,1.575,10,10}, {
            "characters/elk",
            "characters/elk_elemental",
            "characters/elk_female",
            "characters/elk_strange",
            "characters/reindeer",
            "characters/spring_stag",
            "characters/spring_stag_elysian_09fl",
        });
        add({1.575,0,0,4,6,1.575,0,0}, {
            "characters/elk_corrupted",
        });
        add({1.64,150,720,4,6,1.64,0,6.25}, {
            "characters/upyr_guardian",
        });
        add({1.75,120,720,5,10,1.75,0,0}, {
            "characters/damned_hound",
            "characters/desert_coyote",
            "characters/disabledgatherablevariants/wolf_alpha_nominions_nogatherable",
            "characters/evil_knight_wolf",
            "characters/outpostrush/or_wolf",
            "characters/outpostrush/or_wolf_alpha",
            "characters/wex_levelvariants/wolf_grey_5",
            "characters/wex_levelvariants/wolf_timber_9",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote_64",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote_elite",
            "characters/wolf",
            "characters/wolf_alpha",
            "characters/wolf_black",
            "characters/wolf_elemental",
            "characters/wolf_elemental_earth",
            "characters/wolf_elemental_earth_fl_noblight",
            "characters/wolf_grey",
            "characters/wolf_white",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_wolf_20338",
        });
        add({1.75,120,720,5,10,1.75,8,4.53}, {
            "characters/fox",
        });
        add({1.77,0,0,0,0,1.77,10,10}, {
            "characters/bison",
        });
        add({1.77,0,0,0,0,1.77,12,10}, {
            "characters/bison_strange",
        });
        add({1.81,0,0,0,0,1.81,1.81,1.81}, {
            "characters/pig_domestic",
            "characters/pig_domestic_spectral",
            "characters/pig_domestic_spectral_cursed",
        });
        add({1.81,90,120,15,25,1.75,0,0}, {
            "characters/boar",
            "characters/boar_cursed",
            "characters/boar_spectral",
            "characters/boar_spectral_cursed",
            "characters/boar_strange",
            "characters/wex_levelvariants/boar_3",
        });
        add({1.81,90,120,15,25,1.75,6.5,7}, {
            "characters/armadillo",
        });
        add({1.81,90,120,5,10,1.75,0,0}, {
            "characters/anubianguardian_panther",
            "characters/boar_aggressive",
            "characters/bobcat",
            "characters/bobcat_cursed",
            "characters/corrupted_tiger",
            "characters/lynx",
            "characters/mountain_lion",
            "characters/mountain_lion_cursed",
            "characters/mountain_lion_spectral",
            "characters/mountain_lion_spectral_cursed",
            "characters/primal_lion_pounce",
            "characters/tiger",
            "characters/wex_levelvariants/anubianguardian_panther_shortleashvariant_bs02",
            "pois/wexvariants/r_+02_+02_ebonscalereach/corrupted_tiger_towerbeam_08qp08_elite",
            "worldevents/firstlight/eliteisland/lbi_fl_pounce_lion_anubianpanther_small",
            "worldevents/firstlight/eliteisland/primal_lion_pounce_09fl12",
        });
        add({1.81,90,120,8,10,1,40,7.25}, {
            "characters/sulfurlizard",
        });
        add({1.81,90,120,8,10,1.81,0,7.25}, {
            "characters/alligator",
            "characters/alligator_cursed",
            "characters/alligator_strange",
            "characters/wex_levelvariants/variants_10ws/alligator_strange_10ws03",
        });
        add({1.81,90,190,8,10,1.81,0,7.25}, {
            "characters/alligator_young",
            "characters/alligator_young_cursed",
        });
        add({1.935,120,720,3,5,1.15,0,5.5}, {
            "characters/inquisitor_seraphim",
        });
        add({2,180,180,8,18,1.25,0,0}, {
            "characters/bear",
            "characters/bear_black",
            "characters/bear_black_cub",
            "characters/bear_black_cursed",
            "characters/bear_damned",
            "characters/bear_elemental",
            "characters/bear_grizzly_cub",
            "characters/bear_grizzly_cursed",
            "characters/wex_levelvariants_named/bear_grizzly_named_00",
            "pois/wexvariants/r_+02_+02_ebonscalereach/grizzlybear_towerbeam_08qp08_elite",
        });
        add({2,180,180,8,18,1.5,0,0}, {
            "characters/gorilla_fire",
            "characters/gorilla_ice",
            "characters/gorilla_lightning",
            "characters/gorilla_melee",
            "characters/gorilla_melee_pounce",
            "characters/gorilla_ranged",
        });
        add({2.28,120,720,5,10,1.2,0,10}, {
            "characters/hercyne_spider_ordealofspider_boss",
        });
        add({2.28,120,720,5,10,1.75,0,8}, {
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_magic_nogatherable",
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_nogatherable",
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_nogatherable_b",
            "characters/wex_levelvariants_named/wildlife_rat_plaguerat_named_00",
            "characters/wildlife_rat_hercynerat",
            "characters/wildlife_rat_plaguerat",
        });
        add({2.28,120,720,5,10,1.75,25,8}, {
            "characters/wildlife_rat_plaguerat_small",
        });
        add({2.28,120,720,5,10,2.28,0,10}, {
            "characters/catacombs_underworld/underworld_catacombs_spider_dark",
            "characters/desert_scorpion",
            "characters/desert_scorpion_impaler",
            "characters/desert_scorpion_impaler_medium",
            "characters/desert_scorpion_medium",
            "characters/desert_scorpion_slinger",
            "characters/desert_scorpion_slinger_medium",
            "characters/desert_scorpion_sulfur",
            "characters/spider",
            "characters/spider_melee",
            "characters/spider_ranged",
            "characters/spider_t2",
        });
        add({2.28,120,720,5,10,2.28,50,10}, {
            "characters/spider_small",
        });
        add({2.28,120,720,5,10,8,25,12}, {
            "characters/angryearth_overgrownbeetle_small",
            "characters/desert_scorpion_small",
            "characters/disabledgatherablevariants/desert_scorpion_small_nogatherable",
        });
        return result;
    }();
    auto it=profiles.find(path);
    return it==profiles.end() ? CreatureMotion{} : it->second;
}
} // namespace everward
