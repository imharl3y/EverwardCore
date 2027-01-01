#pragma once

#include <initializer_list>
#include <map>
#include <string_view>

namespace everward {

// Exact references on the local creature slices, relative to slices/ and
// sharedassets/springboardentitites/datatables/. No prefix or family guesses.
// The runtime reads coefficients, row numbers and names from those sheets.
inline std::string_view creatureTable(std::string_view path) {
    constexpr std::string_view prefix="slices/",suffix=".dynamicslice";
    if (!path.starts_with(prefix) || !path.ends_with(suffix)) return {};
    path.remove_prefix(prefix.size());
    path.remove_suffix(suffix.size());
    static const auto references=[] {
        std::map<std::string_view,std::string_view> paths;
        auto bind=[&](std::string_view sheet,std::initializer_list<std::string_view> slices) {
            for (auto slice:slices) paths.emplace(slice,sheet);
        };
        bind("charactertables/alligator_datatables/javelindata_damagetable_alligatoryoung.json", {
            "characters/alligator_young",
            "characters/alligator_young_cursed",
        });
        bind("charactertables/ancientguardian_datatables/javelindata_damagetable_ag_ice_bowman.json", {
            "characters/ancientguardian_bowman_icevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_bow_ice_10305",
        });
        bind("charactertables/ancientguardian_datatables/javelindata_damagetable_ag_ice_greatsword.json", {
            "characters/ancientguardian_greatsword_icevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_greatsword_ice_10305",
        });
        bind("charactertables/ancientguardian_datatables/javelindata_damagetable_ag_ice_spearman.json", {
            "characters/ancientguardian_spearman_icevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_spearman_ice_10305",
        });
        bind("charactertables/ancientguardian_datatables/javelindata_damagetable_ag_ice_warhammer.json", {
            "characters/ancientguardian_warhammer_icevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_ancient_warhammer_ice_10305",
        });
        bind("charactertables/ancientguardian_datatables/javelindata_damagetable_ancientguardian.json", {
            "characters/ancientguardian_javelineer",
            "characters/ancientguardian_mage",
            "characters/ancientguardian_reaver",
            "characters/ancientguardian_spearman",
            "characters/anubianguardian_reaver",
            "characters/anubianguardian_spearman",
            "characters/seasons/season_02/season_02_herikai",
            "characters/skeleton_reaver_gold",
            "characters/wex_levelvariants/ancientguardian_javelineer_12",
            "characters/wex_levelvariants/ancientguardian_javelineer_19",
            "characters/wex_levelvariants_elite/09fl_firstlight/ancientguardian_mage_named_09fl06",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_reaver_10306",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_spearman_10306",
        });
        bind("charactertables/anubianguardian_datatables/javelindata_damagetable_anubianguardian_brute.json", {
            "characters/anubianguardian_brute",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_brute_10306",
        });
        bind("charactertables/anubianguardian_datatables/javelindata_damagetable_anubianguardian_horus.json", {
            "characters/anubianguardian_horus",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_horus_10306",
        });
        bind("charactertables/anubianscarab_datatables/javelindata_damagetable_anubianscarab.json", {
            "characters/anubian_scarab",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_scarab_10306",
        });
        bind("charactertables/armored_dragon/javelindata_damagetable_armoreddragon.json", {
            "characters/armoreddragon",
        });
        bind("charactertables/bear_datatables/javelindata_damagetable_bear.json", {
            "characters/bear",
            "characters/bear_grizzly_cursed",
            "characters/wex_levelvariants_named/bear_grizzly_named_00",
            "pois/wexvariants/r_+02_+02_ebonscalereach/grizzlybear_towerbeam_08qp08_elite",
        });
        bind("charactertables/bear_datatables/javelindata_damagetable_bear_black.json", {
            "characters/bear_black",
            "characters/bear_black_cursed",
        });
        bind("charactertables/bear_datatables/javelindata_damagetable_bear_cub.json", {
            "characters/bear_black_cub",
            "characters/bear_grizzly_cub",
        });
        bind("charactertables/bear_datatables/javelindata_damagetable_bear_damned.json", {
            "characters/bear_damned",
        });
        bind("charactertables/bear_datatables/javelindata_damagetable_bear_elemental.json", {
            "characters/bear_elemental",
        });
        bind("charactertables/bison_datatables/javelindata_damagetable_bison.json", {
            "characters/bison",
        });
        bind("charactertables/bison_datatables/javelindata_damagetable_bison_strange.json", {
            "characters/bison_strange",
        });
        bind("charactertables/bomber_datatables/javelindata_damagetable_bloated_corpse.json", {
            "characters/undead_bloated_corpse",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_bloated_corpse_10304",
        });
        bind("charactertables/bomber_datatables/javelindata_damagetable_invasion_bomber.json", {
            "characters/invasion/invasion_bomber",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_2haxe.json", {
            "characters/damned_villager_lumberaxe",
            "characters/damned_villager_lumberaxe_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_2hpick.json", {
            "characters/damned_villager_miner_legion",
            "characters/damned_villager_pickaxe",
            "characters/wex_levelvariants/damned_villager_pickaxe_15",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_axethrower.json", {
            "characters/damned_villager_axethrower",
            "characters/damned_villager_axethrower_female",
            "characters/damned_villager_settler_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_cleaver.json", {
            "characters/damned_villager_cleaver",
            "characters/damned_villager_cleaver_legion",
            "characters/damned_villager_cleaver_spectral",
            "characters/wex_levelvariants/damned_villager_cleaver_15",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_hammer.json", {
            "characters/damned_villager_hammer",
            "characters/damned_villager_hammer_legion",
            "characters/wex_dungeon_affiliation/damned_villager_hammer_dg_aff",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_knife.json", {
            "characters/damned_villager_kitchenknife",
            "characters/damned_villager_kitchenknife_legion",
            "characters/damned_villager_knife",
            "characters/damned_villager_knife_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_ladel.json", {
            "characters/damned_villager_ladel",
            "characters/damned_villager_ladel_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_pitchfork.json", {
            "characters/damned_villager_pitchfork",
            "characters/damned_villager_pitchfork_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_prong.json", {
            "characters/damned_villager_prong_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_rake.json", {
            "characters/damned_villager_rake",
            "characters/damned_villager_rake_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_shovel.json", {
            "characters/damned_villager_shovel",
            "characters/damned_villager_shovel_legion",
        });
        bind("charactertables/broken_datatables/javelindata_damagetable_brokenvillager_sickle.json", {
            "characters/damned_villager_sickle",
        });
        bind("charactertables/brother_umberto_datatables/javelindata_damagetable_brother_umberto.json", {
            "characters/brother_umberto_human",
        });
        bind("charactertables/brute_datatables/javelindata_damagetable_brute.json", {
            "characters/dryad_beast",
        });
        bind("charactertables/brute_datatables/javelindata_damagetable_brute_yeti.json", {
            "characters/brute_yeti",
        });
        bind("charactertables/chameleon_datatables/javelindata_damagetable_chameleon.json", {
            "characters/chameleon",
        });
        bind("charactertables/corruptionheavy_datatables/javelindata_damagetable_corruption_heavy.json", {
            "characters/corruptionheavy_dt5",
            "characters/corruptionheavy_dt6",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corruption_heavy_10223",
        });
        bind("charactertables/corruptionheavy_datatables/javelindata_damagetable_dynasty_heavy.json", {
            "characters/dynastyheavy",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynastyheavy_towerbeam_08qp08_elite",
        });
        bind("charactertables/damned_datatables/javelindata_damagetable_damned_acolyte.json", {
            "characters/damned_acolyte",
            "characters/damned_acolyte_dt1",
            "characters/damned_acolyte_dt2",
            "characters/damned_acolyte_dt3",
            "characters/damned_acolyte_dt4",
            "characters/damned_acolyte_dt5",
            "characters/damned_acolyte_dt6",
            "characters/outpostrush/or_corrupted_acolyte",
        });
        bind("charactertables/damned_datatables/javelindata_damagetable_damned_cultist.json", {
            "characters/damned_cultist",
            "characters/damned_cultist_dt6",
        });
        bind("charactertables/damned_datatables/javelindata_damagetable_damned_firstmate.json", {
            "characters/namedcharacters/corrupted_sailor_starterbeach_named_00",
        });
        bind("charactertables/damned_datatables/javelindata_damagetable_damned_greataxe.json", {
            "characters/damned_great_axeman",
            "characters/damned_great_axeman_female",
            "characters/namedcharacters/quests/corrupted_covenant_axeman",
            "characters/namedcharacters/quests/master_smith_mccoy",
        });
        bind("charactertables/damned_datatables/javelindata_damagetable_damned_priest.json", {
            "characters/damned_priest",
            "characters/outpostrush/or_corrupted_priest",
        });
        bind("charactertables/dryad_datatables/javelindata_damagetable_dryadarcher.json", {
            "characters/dryad_archer",
            "characters/outpostrush/or_dryad_archer",
            "characters/swamp_dryad_archer",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_swamparcher_20220",
        });
        bind("charactertables/dryad_datatables/javelindata_damagetable_dryadprowler.json", {
            "characters/dryad_prowler",
            "characters/swamp_dryad_prowler",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_prowler_20220",
        });
        bind("charactertables/dryad_datatables/javelindata_damagetable_dryadshaman.json", {
            "characters/dryad_shaman",
            "characters/swamp_dryad_shaman",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_shaman_20220",
        });
        bind("charactertables/dryad_datatables/javelindata_damagetable_dryadsoldier.json", {
            "characters/dryad_soldier",
            "characters/dryad_soldier_easy",
            "characters/outpostrush/or_dryad_soldier",
            "characters/swamp_dryad_soldier",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_soldier_20220",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_swampsoldier_20220",
        });
        bind("charactertables/dryad_datatables/javelindata_damagetable_dryadtendril.json", {
            "characters/dryad_tendril",
        });
        bind("charactertables/dunephantom_datatables/javelindata_damagetable_dunephantom_berserker.json", {
            "characters/dunephantom_berserker",
        });
        bind("charactertables/dunephantom_datatables/javelindata_damagetable_dunephantom_huntress.json", {
            "characters/dunephantom_huntress",
        });
        bind("charactertables/dunephantom_datatables/javelindata_damagetable_dunephantom_tank.json", {
            "characters/dunephantom_tank",
        });
        bind("charactertables/dynasty_datatables/javelindata_damagetable_dynasty_musketeer.json", {
            "characters/corrupted_dynasty_musketeer",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_musketeer_dg_aff",
        });
        bind("charactertables/dynasty_datatables/javelindata_damagetable_dynasty_spearman.json", {
            "characters/corrupted_dynasty_spearman",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_spearman_dg_aff",
            "pois/wexvariants/r_+02_+02_ebonscalereach/corrupted_dynasty_spearman_towerbeam_08qp08_elite",
        });
        bind("charactertables/dynasty_datatables/javelindata_damagetable_dynasty_summoner.json", {
            "characters/corrupted_dynasty_summoner",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_summoner_towerbeam_08qp08_elite",
        });
        bind("charactertables/dynasty_datatables/javelindata_damagetable_dynasty_warrior.json", {
            "characters/corrupted_dynasty_warrior",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_warrior_dg_aff",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_warrior_towerbeam_08qp08_elite",
        });
        bind("charactertables/elk_datatables/javelindata_damagetable_elk_corrupted.json", {
            "characters/elk_corrupted",
        });
        bind("charactertables/elk_datatables/javelindata_damagetable_elk_springstag.json", {
            "characters/spring_stag",
            "characters/spring_stag_elysian_09fl",
        });
        bind("charactertables/empress_datatables/javelindata_damagetable_maiden.json", {
            "characters/dynasty_maiden",
            "pois/wexvariants/r_+02_+02_ebonscalereach/dynasty_maiden_towerbeam_08qp08_elite",
        });
        bind("charactertables/feralghoul_datatables/javelindata_damagetable_feralghoul.json", {
            "characters/lost_feral_ghoul",
        });
        bind("charactertables/ghastly_datatables/javelindata_damagetable_ghastly_villager_hatchet.json", {
            "characters/lost_ghastlyvillager_hatchet",
        });
        bind("charactertables/ghastly_datatables/javelindata_damagetable_ghastly_villager_shovel.json", {
            "characters/lost_ghastlyvillager_shovel",
        });
        bind("charactertables/ghastly_datatables/javelindata_damagetable_ghastly_villager_sniper.json", {
            "characters/lost_ghastlysniper",
        });
        bind("charactertables/gorilla_datatables/javelindata_damagetable_gorilla.json", {
            "characters/gorilla_fire",
            "characters/gorilla_ice",
            "characters/gorilla_lightning",
            "characters/gorilla_melee",
            "characters/gorilla_melee_pounce",
            "characters/gorilla_ranged",
        });
        bind("charactertables/grunt_datatables/javelindata_damagetable_bloodbeast.json", {
            "characters/lost_bloodbeast",
        });
        bind("charactertables/grunt_datatables/javelindata_damagetable_grunt.json", {
            "characters/damned_grunt",
            "characters/invasion/invasion_grunt",
            "characters/wex_levelvariants/variants_10ws/withered_grunt_named_10ws03",
            "characters/withered_grunt",
            "characters/withered_grunt_hard",
            "dunwood/ai/withered_grunt_inquisitor",
        });
        bind("charactertables/grunt_datatables/javelindata_damagetable_upyrgrunt.json", {
            "characters/upyr_thrall_grunt",
        });
        bind("charactertables/hercyne_datatables/javelindata_damagetable_elephant_h.json", {
            "characters/expeditions/hercyneraid/broodmother/hercyne_elephant_broodmother",
        });
        bind("charactertables/hercyne_datatables/javelindata_damagetable_hercyneboar.json", {
            "characters/hercyne_boar",
            "characters/hercyne_boar_alpha",
        });
        bind("charactertables/hercyne_datatables/javelindata_damagetable_hercynecorvid.json", {
            "characters/hercyne_corvid",
            "characters/hercyne_corvid_alpha",
        });
        bind("charactertables/hercyne_datatables/javelindata_damagetable_hercynereindeer.json", {
            "characters/hercyne_reindeer",
            "characters/hercyne_reindeer_alpha",
            "firstlight/redoubt/base_-_angry_earth_-_hercyne_reindeer_alpha_09fl02",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_evil_knight_bow_icevariant.json", {
            "characters/evil_knight_bow_icevariant",
            "characters/evil_knight_bow_icevariant_frostknight",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_evil_knight_spear_icevariant.json", {
            "characters/evil_knight_spear_icevariant",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_evil_knight_swordice.json", {
            "characters/evil_knight_longsword_fodder_icevariant",
            "characters/evil_knight_longsword_fodder_icevariant_frostknight",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_blunderbuss.json", {
            "characters/evil_knight_commander",
            "characters/evil_knight_commander_firevariant",
            "characters/goldcursed_pirate_blunderbuss",
            "characters/lost_pirate_blackbone_blunderbuss",
            "characters/lost_pirate_spectral_blunderbuss",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_blunderbuss_10304",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_bow.json", {
            "characters/evil_knight_bow",
            "characters/evil_knight_bow_firevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_bow_20338",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_caster_icevariant.json", {
            "characters/evil_knight_caster_icevariant",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_greataxe.json", {
            "characters/evil_knight_great_axe",
            "characters/evil_knight_great_axe_firevariant",
            "characters/evil_knight_great_axe_soulvariant",
            "characters/lost_pirate_blackbone_greataxe",
            "characters/lost_pirate_spectral_greataxe",
            "characters/seasons/season_02/dunewalker_warmonger_greataxe",
            "characters/seasons/season_02/dunewalker_warmonger_greataxe_n2",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_greataxe_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_greataxe_10304",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_greataxe_icevariant.json", {
            "characters/evil_knight_great_axe_icevariant_frostknight",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_heavy.json", {
            "characters/evil_knight_heavy",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_lifestaff.json", {
            "characters/evil_knight_lifestaff",
            "characters/evil_knight_lifestaff_firevariant",
            "characters/evil_knight_lifestaff_icevariant_frostknight",
            "characters/seasons/season_02/dunewalker_lifegiver_lifestaff",
            "characters/seasons/season_02/dunewalker_lifegiver_lifestaff_n2",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_lifestaff_20338",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_mace.json", {
            "characters/evil_knight_mace_tank",
            "characters/evil_knight_mace_tank_firevariant",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_mace_20338",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_maceice.json", {
            "characters/evil_knight_mace_tank_icevariant",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_rapier.json", {
            "characters/seasons/season_02/dunewalker_wanderer_rapier",
            "characters/seasons/season_02/dunewalker_wanderer_rapier_n3",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_spear.json", {
            "characters/evil_knight_spear",
            "characters/goldcursed_pirate_2hspear",
            "characters/lost_pirate_blackbone_2hspear",
            "characters/lost_pirate_spectral_2hspear",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_spear_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_spear_10304",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_spellcaster.json", {
            "characters/evil_knight_caster",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff_n2",
            "characters/seasons/season_02/dunewalker_waterseeker_icestaff_n3",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_caster_20338",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_sword.json", {
            "characters/evil_knight_longsword_fodder",
            "characters/evil_knight_longsword_fodder_firevariant",
            "characters/evil_knight_longsword_fodder_soulvariant",
            "characters/seasons/season_02/dunewalker_wanderer_longsword",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_sword_20338",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_warhammer.json", {
            "characters/evil_knight_warhammer",
            "characters/evil_knight_warhammer_firevariant",
            "characters/goldcursed_pirate_warhammer",
            "characters/lost_knight_warhammer",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer_n1",
            "characters/seasons/season_02/dunewalker_warmonger_warhammer_n2",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_warhammer_20338",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_warhammer_10304",
        });
        bind("charactertables/human_datatables/javelindata_damagetable_human_warhammer_icevariant.json", {
            "characters/evil_knight_warhammer_icevariant",
        });
        bind("charactertables/icedryad_datatables/javelindata_damagetable_icedryad_fiend_shivers_2.json", {
            "characters/icedryad_fiend_shivers",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_shiver_10305",
        });
        bind("charactertables/icedryad_datatables/javelindata_damagetable_icedryad_frostfang.json", {
            "characters/icedryad_melee_frostfang",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_frostfang_10305",
        });
        bind("charactertables/icedryad_datatables/javelindata_damagetable_icedryad_frostgrip.json", {
            "characters/icedryad_range_frostgrip",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_icedryad_frostgrip_10305",
        });
        bind("charactertables/inquisitor_datatables/javelindata_damagetable_inquisitor_cleric.json", {
            "characters/inquisitor_cleric",
        });
        bind("charactertables/inquisitor_datatables/javelindata_damagetable_inquisitor_flamekeeper.json", {
            "characters/inquisitor_flamekeeper",
        });
        bind("charactertables/inquisitor_datatables/javelindata_damagetable_inquisitor_markswoman.json", {
            "characters/inquisitor_markswoman",
        });
        bind("charactertables/inquisitor_datatables/javelindata_damagetable_inquisitor_seraphim.json", {
            "characters/inquisitor_seraphim",
        });
        bind("charactertables/inquisitor_datatables/javelindata_damagetable_inquisitor_warden.json", {
            "characters/catacombs_underworld/underworld_catacombs_boss_green_warden",
            "characters/catacombs_underworld/underworld_catacombs_boss_purple_warden",
            "characters/inquisitor_warden",
            "characters/inquisitor_warden_noshield",
        });
        bind("charactertables/legion_datatables/javelindata_damagetable_legion_legionnaire.json", {
            "characters/corrupted_legion_legionnaire_noshield_male",
            "characters/corrupted_legion_legionnaire_phantom_male",
            "characters/corrupted_legion_legionnaire_standard_male",
            "characters/wex_levelvariants_elite/16bs_brimstone/corrupted_legion_legionnaire_phantom_male_elite_16bs08c",
        });
        bind("charactertables/legion_datatables/javelindata_damagetable_legion_sagittarii.json", {
            "characters/corrupted_legion_sagittarii_female",
        });
        bind("charactertables/legion_datatables/javelindata_damagetable_legion_signifer.json", {
            "characters/corrupted_legion_signifer_male",
        });
        bind("charactertables/lion_datatables/javelindata_damagetable_corrupted_tiger.json", {
            "characters/corrupted_tiger",
            "pois/wexvariants/r_+02_+02_ebonscalereach/corrupted_tiger_towerbeam_08qp08_elite",
        });
        bind("charactertables/lion_datatables/javelindata_damagetable_lion.json", {
            "characters/anubianguardian_panther",
            "characters/barbary_lion",
            "characters/bobcat",
            "characters/bobcat_cursed",
            "characters/lynx",
            "characters/mountain_lion",
            "characters/mountain_lion_cursed",
            "characters/mountain_lion_spectral",
            "characters/mountain_lion_spectral_cursed",
            "characters/primal_lion",
            "characters/primal_lion_pounce",
            "characters/wex_levelvariants/anubianguardian_panther_shortleashvariant_bs02",
            "pois/wexvariants/r_+02_+04_brimstonesands/barbary_lion_named_02_16bs04a",
            "worldevents/firstlight/eliteisland/lbi_fl_pounce_lion_anubianpanther_small",
            "worldevents/firstlight/eliteisland/primal_lion_pounce_09fl12",
        });
        bind("charactertables/lion_datatables/javelindata_damagetable_tiger.json", {
            "characters/tiger",
        });
        bind("charactertables/lostknights_datatables/javelindata_damagetable_lost_fencer.json", {
            "characters/goldcursed_pirate_1hsword",
            "characters/lost_fencer",
            "characters/lost_merc_fencer",
            "characters/lost_pirate_blackbone_1hsword",
            "characters/lost_pirate_spectral_1hsword",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_sword_10304",
        });
        bind("charactertables/lostknights_datatables/javelindata_damagetable_lost_knight_bow.json", {
            "characters/lost_knight_bow",
            "characters/lost_merc_bow",
        });
        bind("charactertables/lostknights_datatables/javelindata_damagetable_lost_knight_tank.json", {
            "characters/lost_knight_tank",
            "characters/lost_merc_tank",
        });
        bind("charactertables/lostknights_datatables/javelindata_damagetable_lost_monarch.json", {
            "characters/seasons/season_04/season_04_frost_king",
        });
        bind("charactertables/lostknights_datatables/javelindata_damagetable_lost_pikeman.json", {
            "characters/lost_merc_pikeman",
            "characters/lost_pikeman",
        });
        bind("charactertables/mammoth_datatables/javelindata_damagetable_mammoth.json", {
            "characters/mammoth",
            "characters/mammoth_ice",
            "characters/mammoth_lava",
            "characters/mammoth_lightning",
            "characters/mammoth_nature",
        });
        bind("charactertables/medusa_datatables/javelindata_damagetable_medusa.json", {
            "characters/naga_withered_bride",
        });
        bind("charactertables/megaflora_datatables/javelindata_damagetable_megaflora_razorlotus.json", {
            "characters/megaflora_razorlotus",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_razorbloom_20220",
        });
        bind("charactertables/ogre_datatables/javelindata_damagetable_corrupted_ogre.json", {
            "characters/corrupted_ogre",
        });
        bind("charactertables/overgrownbeetle_datatables/javelindata_damagetable_overgrownbeetle.json", {
            "characters/angryearth_overgrownbeetle",
        });
        bind("charactertables/rat_datatables/javelindata_damagetable_rat_hercynerat.json", {
            "characters/wildlife_rat_hercynerat",
        });
        bind("charactertables/rat_datatables/javelindata_damagetable_rat_plaguerat.json", {
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_magic_nogatherable",
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_nogatherable",
            "characters/disabledgatherablevariants/wildlife_rat_plaguerat_nogatherable_b",
            "characters/wex_levelvariants_named/wildlife_rat_plaguerat_named_00",
            "characters/wildlife_rat_plaguerat",
            "characters/wildlife_rat_plaguerat_small",
        });
        bind("charactertables/reindeer_datatables/javelindata_damagetable_reindeer_bull.json", {
            "characters/reindeer",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_blightfiend.json", {
            "characters/blight_fiend",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_dryad_fiend_20220",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_corruptionentity.json", {
            "characters/risen_corruption_entity",
            "characters/risen_corruption_entity_dt1",
            "characters/risen_corruption_entity_dt2",
            "characters/risen_corruption_entity_dt3",
            "characters/risen_corruption_entity_dt4",
            "characters/risen_corruption_entity_dt5",
            "characters/risen_corruption_entity_dt6",
            "characters/risen_corruption_impaler",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corrupted_entity_10223",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corruption_impaler_10223",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_risen.json", {
            "characters/outpostrush/or_withered",
            "characters/outpostrush/or_withered_regurgitator",
            "characters/risen",
            "characters/risen_left_arm",
            "characters/risen_regurgitator",
            "characters/risen_right_arm",
            "characters/wex_levelvariants/risen_left_arm_17",
            "characters/wex_levelvariants/risen_left_arm_9",
            "characters/wex_levelvariants/risen_regurgitator_19",
            "characters/wex_levelvariants/risen_right_arm_17",
            "characters/wex_levelvariants/risen_right_arm_9",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_onearm_20214",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_regurgitator_20214",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_whole_20214",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_swamp_fiend.json", {
            "characters/swamp_fiend",
            "characters/unstable_swamp_fiend",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_withered_feculent.json", {
            "characters/withered_feculent",
        });
        bind("charactertables/risen_datatables/javelindata_damagetable_withered_swarmancer.json", {
            "characters/withered_swarmancer",
        });
        bind("charactertables/sand_elemental_soldier/javelindata_damagetable_sand_elemental_soldier.json", {
            "characters/sand_elemental_soldier",
            "characters/seasons/season_02/sulfur_elemental_soldier",
        });
        bind("charactertables/sandelemental_datatables/javelindata_damagetable_sandelemental_heavy.json", {
            "characters/sand_elemental_heavy",
            "characters/seasons/season_02/season_02_sulfur_elemental_heavy_n1",
            "characters/seasons/season_02/sulfur_elemental_heavy",
        });
        bind("charactertables/sandelemental_datatables/javelindata_damagetable_sandelemental_shaman.json", {
            "characters/sand_elemental_shaman",
            "characters/seasons/season_02/sulfur_elemental_shaman",
        });
        bind("charactertables/scorpion_datatables/javelindata_damagetable_scorpion.json", {
            "characters/angryearth_overgrownbeetle_small",
            "characters/desert_scorpion",
            "characters/desert_scorpion_medium",
            "characters/desert_scorpion_small",
            "characters/disabledgatherablevariants/desert_scorpion_small_nogatherable",
        });
        bind("charactertables/scorpion_datatables/javelindata_damagetable_scorpion_impaler.json", {
            "characters/desert_scorpion_impaler",
            "characters/desert_scorpion_impaler_medium",
        });
        bind("charactertables/scorpion_datatables/javelindata_damagetable_scorpion_slinger.json", {
            "characters/desert_scorpion_slinger",
            "characters/desert_scorpion_slinger_medium",
        });
        bind("charactertables/scorpion_datatables/javelindata_damagetable_scorpion_sulfur.json", {
            "characters/desert_scorpion_sulfur",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeleton1hsword.json", {
            "characters/catacombs_underworld/underworld_catacombs_skeleton_sword",
            "characters/skeleton_1h_sword",
            "characters/skeleton_1h_sword_gold",
            "characters/wex_levelvariants/skeleton_1h_sword_11",
            "characters/wex_levelvariants/skeleton_1h_sword_37",
            "characters/wex_levelvariants/variants_17dw/skeleton_1h_sword_hard_southhall",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeleton2hsword.json", {
            "characters/catacombs_underworld/underworld_catacombs_skeleton_2h_sword",
            "characters/skeleton_2h_sword",
            "characters/skeleton_2h_sword_gold",
            "characters/wex_levelvariants/variants_17dw/skeleton_2h_sword_hard_southhall",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeletonarcher.json", {
            "characters/anubianguardian_archer",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_archer",
            "characters/skeleton_archer",
            "characters/skeleton_archer_gold",
            "characters/wex_levelvariants/variants_17dw/skeleton_archer_hard_southhall",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_anubiuan_archer_10306",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeletonclub.json", {
            "characters/catacombs_underworld/underworld_catacombs_skeleton_club",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_dark_club",
            "characters/skeleton_club",
            "characters/wex_levelvariants/skeleton_club_10",
            "characters/wex_levelvariants/variants_17dw/skeleton_club_hard_southhall",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeletonmage.json", {
            "characters/skeleton_mage",
            "characters/skeleton_mage_gold",
        });
        bind("charactertables/skeleton_datatables/javelindata_damagetable_skeletonspear.json", {
            "characters/skeleton_spear",
            "characters/skeleton_spear_gold",
        });
        bind("charactertables/spider_datatables/javelindata_damagetable_spider.json", {
            "characters/catacombs_underworld/underworld_catacombs_spider_dark",
            "characters/hercyne_spider_ordealofspider_boss",
            "characters/spider",
            "characters/spider_melee",
            "characters/spider_ranged",
            "characters/spider_small",
            "characters/spider_t2",
        });
        bind("charactertables/sulfur_dragon/javelindata_damagetable_sulfurdragon.json", {
            "characters/sulfurdragon",
        });
        bind("charactertables/sulfur_dragon/javelindata_damagetable_sulfurlizard.json", {
            "characters/sulfurlizard",
        });
        bind("charactertables/sulfurelemental_damagetables/javelindata_damagetable_sulfurelementalentity.json", {
            "characters/sulfur_elemental_entity",
            "characters/sulfur_elemental_entity_trap",
        });
        bind("charactertables/swarmer_datatables/javelindata_damagetable_corruptedswarmer.json", {
            "characters/corruption_swarmer",
            "characters/corruption_swarmer_dt1",
            "characters/corruption_swarmer_dt2",
            "characters/corruption_swarmer_dt3",
            "characters/corruption_swarmer_dt4",
            "characters/corruption_swarmer_dt5",
            "characters/corruption_swarmer_dt6",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_corrupted_swarmer_10223",
        });
        bind("charactertables/swarmer_datatables/javelindata_damagetable_skeletoncrawler.json", {
            "characters/catacombs_underworld/underworld_catacombs_skeleton_crawler",
            "characters/catacombs_underworld/underworld_catacombs_skeleton_dark_crawler",
            "characters/skeleton_crawler",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_berserker.json", {
            "characters/undead_berserker",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_cryptkeeper.json", {
            "characters/undead_cryptkeeper",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_gravedigger.json", {
            "characters/undead_gravedigger",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_grenadier.json", {
            "characters/drowned_miner",
            "characters/undead_grenadier",
            "characters/undead_grenadier_disease",
            "characters/undead_grenadier_molotov",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_lost_pirate_grenadier_10304",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_hunter.json", {
            "characters/undead_hunter",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_javelineer.json", {
            "characters/undead_javelineer",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_mummifiedcorpse.json", {
            "characters/undead_mummifiedcorpse",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_mutatednurse.json", {
            "characters/lost_mutated_nurse",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_navigator.json", {
            "characters/undead_navigator",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_officer.json", {
            "characters/undead_officer",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_pirate_brute.json", {
            "characters/undead_brute_gold",
            "characters/undead_pirate_brute",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_pistoleer.json", {
            "characters/undead_pistoleer",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_sailor.json", {
            "characters/undead_sailor_1h_club",
            "characters/undead_sailor_1h_sword",
            "characters/undead_sailor_1h_sword_shield",
            "characters/undead_sailor_2h_axe",
        });
        bind("charactertables/undead_datatables/javelindata_damagetable_undead_shaman.json", {
            "characters/undead_shaman",
        });
        bind("charactertables/undeadnaga_datatables/javelindata_damagetable_undeadnaga.json", {
            "characters/catacombs_underworld/underworld_catacombs_boss_ice_naga",
            "characters/lost_undead_naga",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrbaroness.json", {
            "characters/upyr_baroness",
            "characters/wex_levelvariants_named/upyr_baroness_named_carmilla_00",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrguardian.json", {
            "characters/upyr_guardian",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrmindthief.json", {
            "characters/upyr_mindthief",
            "characters/wex_levelvariants_named/upyr_mindthief_named_dracul_00",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrthrall_soulhunter.json", {
            "characters/upyr_thrall_soul_hunter",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrthrallaggressor.json", {
            "characters/upyr_thrall_aggressor",
        });
        bind("charactertables/upyr_datatables/javelindata_damagetable_upyrthrallmeatbag.json", {
            "characters/upyr_thrall_meatbag",
            "characters/upyr_thrall_meatbag_green",
            "characters/upyr_thrall_meatbag_purple",
            "characters/upyr_thrall_meatbag_red",
        });
        bind("charactertables/werebeast_datatables/javelindata_damagetable_werebear.json", {
            "characters/werebear",
            "characters/werebear_crusher",
            "characters/werebear_rabid",
        });
        bind("charactertables/werebeast_datatables/javelindata_damagetable_wereraven.json", {
            "characters/wereraven",
            "characters/wereraven_alpha",
            "characters/wereraven_caster",
            "characters/wereraven_nohover",
        });
        bind("charactertables/witheredbeetle_datatables/javelindata_damagetable_witheredbeetle.json", {
            "characters/withered_beetle",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_risen_beetle_20214",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_damned_hound.json", {
            "characters/damned_hound",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_knight_wolf.json", {
            "characters/evil_knight_wolf",
            "worldevents/dunwood/gimmicks/arcanatarot/tarottower_bossfight/worldevent_ai_evilknight_wolf_20338",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_wolf.json", {
            "characters/fox",
            "characters/wex_levelvariants/wolf_grey_5",
            "characters/wex_levelvariants/wolf_timber_9",
            "characters/wolf",
            "characters/wolf_grey",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_wolf_alpha.json", {
            "characters/disabledgatherablevariants/wolf_alpha_nominions_nogatherable",
            "characters/outpostrush/or_wolf_alpha",
            "characters/wolf_alpha",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_wolf_brown.json", {
            "characters/desert_coyote",
            "characters/outpostrush/or_wolf",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote_64",
            "characters/wex_levelvariants_elite/16bs_brimstone/legion_desert_coyote_elite",
            "characters/wolf_black",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_wolf_white.json", {
            "characters/wolf_white",
        });
        bind("charactertables/wolf_datatables/javelindata_damagetable_wolf_winter.json", {
            "characters/wolf_elemental",
            "characters/wolf_elemental_earth",
            "characters/wolf_elemental_earth_fl_noblight",
        });
        bind("javelindata_damagetable_alligator.json", {
            "characters/alligator",
            "characters/alligator_cursed",
            "characters/alligator_strange",
            "characters/wex_levelvariants/variants_10ws/alligator_strange_10ws03",
        });
        bind("javelindata_damagetable_boar.json", {
            "characters/armadillo",
            "characters/boar",
            "characters/boar_aggressive",
            "characters/boar_cursed",
            "characters/boar_spectral",
            "characters/boar_spectral_cursed",
            "characters/boar_strange",
            "characters/pig_domestic",
            "characters/pig_domestic_spectral",
            "characters/pig_domestic_spectral_cursed",
            "characters/wex_levelvariants/boar_3",
        });
        bind("javelindata_damagetable_damned.json", {
            "characters/corrupted_dynasty_trainee",
            "characters/damned_2h_spearman_a",
            "characters/damned_2h_spearman_female",
            "characters/damned_axeman",
            "characters/damned_axeman_female",
            "characters/damned_bowman",
            "characters/damned_bowman_female",
            "characters/damned_pistoleer",
            "characters/damned_pistoleer_female",
            "characters/damned_rifleman",
            "characters/damned_rifleman_female",
            "characters/damned_rifleman_medium",
            "characters/damned_swordsman",
            "characters/damned_swordsman_female",
            "characters/namedcharacters/quests/corrupted_covenant_swordsman",
            "characters/outpostrush/or_corrupted_legionnaire",
            "characters/wex_dungeon_affiliation/corrupted_dynasty_trainee_dg_aff",
            "characters/wex_levelvariants/corrupted_rifleman_ef_a10_shortaggrovariant",
            "characters/wex_levelvariants/damned_1h_swordsman_male_16",
        });
        bind("javelindata_damagetable_elk.json", {
            "characters/elk",
            "characters/elk_elemental",
            "characters/elk_female",
            "characters/elk_strange",
        });
        bind("javelindata_damagetable_goat.json", {
            "characters/goat",
            "characters/sheepchurro",
            "characters/sheepeastern",
            "characters/wex_levelvariants/sheep_churro_8",
            "characters/wex_levelvariants/sheep_eastern_20",
        });
        bind("javelindata_damagetable_tendril_corrupted.json", {
            "characters/tendril_corruption",
        });
        bind("javelindata_ftue_damagetable_damned.json", {
            "characters/corrupted_sailor_1h_club",
            "characters/corrupted_sailor_1h_sword",
            "characters/corrupted_sailor_1h_sword_shield",
            "characters/corrupted_sailor_2h_axe",
            "characters/drowned_sailor_1h_club",
            "characters/drowned_sailor_1h_sword",
            "characters/drowned_sailor_1h_sword_shield",
            "characters/drowned_sailor_2h_axe",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_club_10ws08",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_sword_10ws08",
            "characters/wex_levelvariants/variants_10ws/drowned_sailor_1h_sword_shield_10ws08",
        });
        bind("javelindata_ftue_damagetable_undead_grenadier.json", {
            "characters/corrupted_sailor_miner",
        });
        return paths;
    }();
    auto it=references.find(path);
    return it!=references.end() ? it->second : std::string_view{};
}

} // namespace everward
