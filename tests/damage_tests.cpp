#include "game/Damage.hpp"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace everward;
namespace fs = std::filesystem;

void check(bool ok, char const* error) {
    if (!ok) throw std::runtime_error(error);
}
void rejects(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Expected combat validation failure");
}

struct Fixture {
    fs::path root = fs::temp_directory_path() /
        ("ew-damage-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() {
        check(fs::create_directory(root), "Cannot create temporary directory");
        std::ofstream(root / "combat.json") << R"({
          "version":1,"max_health":800,"reach":3,"enemy_reach":2,"regen_per_second":40,
          "cooldown_ticks":24,"enemy_cooldown_ticks":60,"respawn_ticks":150,"regen_delay_ticks":300,
          "default_coefficient":0.5,"levels":{"1":[101.9,100]},"types":{"Solo":[2,1]},
          "creatures":{"Dummy":{"type":"Solo","health_mod":1.5,"damage_mod":1},
                       "Caster":{"type":"Solo","health_mod":1,"damage_mod":1}}})";
        std::ofstream(root / "gear.json") << R"({
          "format":1,"levels":{"1":{"score":100}},
          "items":{"1":{"score":100,"row":"blade"},"2":{"score":100,"row":"plate"},
                   "3":{"score":100,"row":"blade","two_handed":true},"4":{"score":100,"row":"bow"}},
          "weapons":{"blade":{"damage":100,"ticks":20,"light":[1,"Strike"],"heavy":[2,"Slash"],
                              "critical":1.5,"chance":0.1},"bow":{"ranged":true}},
          "armour":{"plate":{"physical":1,"elemental":0,"part":1}},
          "creatures":{"Dummy":{"physical":0.5,"elemental":0.25,"weak":{"Strike":0.2}},
                       "Caster":{"physical":0,"elemental":0,"attack":{"type":"Ice","coefficient":0.2,"flat":2}}}})";
        std::ofstream levels(root / "levels.json");
        levels << R"({"format":1,"levels":[{"xp":0,"score":100,"points":0,"reset":0},
                   {"xp":100,"score":125,"points":10,"reset":0}],"required":{},"slots":{},
                   "kills":[0,10],"gap":{"-1":-0.5,"1":0},"creatures":{"Dummy":1.25},
                   "scaling":{"blade":[0.01,0,0,0]},
                   "bonuses":[{"attribute":0,"points":6,"health":0.1},{"attribute":2,"points":6,"chance":0.1},
                      {"attribute":2,"points":6,"kinds":["Light"],"damage":0.1,"own":["is",100]},
                      {"attribute":2,"points":6,"category":"Elemental","damage":0.2,"target":["below",50]}])";
        for (auto name : {"health","power"}) {
            levels << ",\"" << name << "\":[0";
            for (int i = 1; i < 496; ++i) levels << ',' << 10 * i;
            levels << ']';
        }
        levels << '}';
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void combat(Fixture const& fixture) {
    Damage d(fixture.root);
    Levels l(fixture.root / "levels.json");
    Character c;
    check(d.cooldown() == 24 && d.reach() == 3 && d.enemyReach() == 2 && d.enemyCooldown() == 60 &&
          d.regenPerSecond() == 40 && d.regenDelay() == 300 && d.respawnTicks() == 150, "Timing rules");
    check(d.baseHealth() == 800 && d.maxHealth(c,l) == 800, "Base health");
    auto enemy = d.enemy("Dummy",1,c,l,24);
    check(enemy.maxHealth == 302 && enemy.damage == 50 && enemy.xp == 26, "Health floors, fallback, XP");
    rejects([&] { (void)d.hit(c,l,24,"Dummy",1,"light"); });
    auto& hand = c.inventory.worn[24];
    hand.definition = 1;
    check(d.cooldown(hand) == 20 && d.weapon(hand) == "blade" && !d.ranged(hand), "Weapon");
    check(d.hit(c,l,24,"Dummy",1,"light") == 60, "Weakness");
    check(d.hit(c,l,24,"Dummy",1,"charged") == 100, "Heavy fallback");
    check(d.hit(c,l,24,"Dummy",1,"ability",2,"Fire") == 150, "Elemental mitigation");
    check(d.hit(c,l,24,"Dummy",1,"light",0,{},1,1,true) == 90, "Critical");
    hand.score = 505;
    check(d.hit(c,l,24,"Caster",1,"light") == 246, "Gear score steps");
    hand.score = 0;
    c.inventory.worn[27].definition = 2;
    check(d.enemy("Dummy",1,c,l,24).damage == 25, "Shield equipped");
    hand.definition = 3;
    check(d.enemy("Dummy",1,c,l,24).damage == 50, "Two-handed weapon");
    c.inventory.worn[0].definition = 2;
    check(d.enemy("Caster",1,c,l,24).damage == 22, "Elemental attack and flat damage");
    c.xp = 100;
    c.spent[0] = c.spent[2] = 1;
    check(d.maxHealth(c,l) == 893 && d.enemy("Dummy",1,c,l,24).xp == 14, "Health and XP gap");
    check(d.criticalChance(hand,c,l) == .2, "Critical chance");
    check(d.hit(c,l,24,"Caster",1,"light") == 124 && d.hit(c,l,24,"Caster",1,"light",0,{},.9) == 113,
          "Weapon scaling, level and full-health bonus");
    check(d.hit(c,l,24,"Caster",1,"ability",1,"Ice",1,.49) == 135 &&
          d.hit(c,l,24,"Caster",1,"ability",1,"Ice",1,.5) == 113, "Strict target threshold");
    rejects([&] { (void)d.hit(c,l,24,"Caster",1,"ability",NAN,"Ice"); });
    rejects([&] { (void)d.hit(c,l,27,"Caster",1,"light"); });
    rejects([&] { (void)d.enemyHealth("Dummy",2); });
    rejects([&] { (void)d.enemyHealth("Missing",1); });
    hand.definition = 4;
    check(d.ranged(hand), "Ranged flag");
    rejects([&] { (void)d.hit(c,l,24,"Dummy",1,"ability",1,"Fire"); });
}

void extra(Fixture const& fixture) {
    std::ofstream(fixture.root / "damage-extra.json") << R"({
      "format":1,"ranged":{"bow":{"damage":75,"chance":0.1,"critical":1.5}},
      "trinkets":{"9":0.05},"perks":[{"perk":20,"group":"health","limit":1,"values":[0.02,0.1]}]})";
    Damage d(fixture.root);
    Levels l(fixture.root / "levels.json");
    Character c;
    c.inventory.worn[25].definition = 4;
    check(d.hit(c,l,25,"Caster",1,"ability",2,"Fire") == 150, "Ranged ability stats");
    rejects([&] { (void)d.hit(c,l,25,"Caster",1,"light"); });
    c.inventory.worn[5].definition = 9;
    c.inventory.worn[5].score = 100;
    c.inventory.worn[1].perks[0] = c.inventory.worn[2].perks[0] = 20;
    c.inventory.worn[2].score = 1;
    check(d.maxHealth(c,l) == 920, "Trinket and strongest health stack");
    std::ofstream(fixture.root / "combat.json") << R"({"version":1,"max_health":-1})";
    rejects([&] { (void)Damage(fixture.root); });
}
} // namespace

int main() try {
    Fixture fixture;
    combat(fixture);
    extra(fixture);
} catch (std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
