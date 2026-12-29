#include "game/Inventory.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void check(bool ok, char const* message) {
    if (!ok) throw std::runtime_error(message);
}

void reject(auto&& call) {
    try { call(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid inventory action succeeded");
}

struct Fixture {
    fs::path root = fs::temp_directory_path() / ("ew-inv-" + newUuid());
    fs::path file = root / "equipment.json";
    Fixture() {
        check(fs::create_directory(root), "Unable to create inventory fixture");
        std::ofstream(file) << R"({
            "format":1,
            "items":{
                "10":{"slots":[24,25],"stack":1,"durability":750,"binds":true,"artifact":true},
                "11":{"slots":[24,25],"stack":1,"durability":10,"binds":false,"artifact":false},
                "12":{"slots":[0],"stack":1,"durability":25,"binds":false,"artifact":true},
                "13":{"slots":[1],"stack":1,"durability":25,"binds":false,"artifact":true},
                "14":{"slots":[14,15],"stack":10,"durability":0,"binds":false,"artifact":false}
            }
        })";
        std::ofstream(root / "crafting.json") << R"({"format":2,"items":{"15":{"stack":4}}})";
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void imported() {
    std::string data = R"({
        "version":1,
        "bag":[
          {"instance":"00000000-0000-0000-0000-000000000000","f20":0,"top":0,"c502":-1,"v":[0,0,0,0,0,0,0,0]},
          {"instance":"00000000-0000-0000-0000-000000000007","f20":15,"top":4,"e8001":0,"tail":2,
           "c502":1,"v":[0,0,0,0,0,0,0,0]}
        ],
        "owned":{
          "4":{"instance":"00000000-0000-0000-0000-000000000008","f20":10,"top":1,"e8001":750,"tail":3,
               "c502":-1,"x32":4294967295,"v":[750,90,600,6,5,3,2,1]},
          "7":{"instance":"00000000-0000-0000-0000-000000000009","f20":99,"top":5,"e8001":0,"tail":0,
               "c502":-1,"v":[0,0,0,0,0,0,0,0]}
        }
    })";
    auto loadout = [](std::string const& pairs) {
        return R"({"version":1,"loadouts":{"0":["main",{"a":[)" + pairs + R"(]}]}})";
    };
    auto worn = loadout("[24,4]");
    auto inv = readInventory(data, worn);
    check(inv.bag.size() == 1 && inv.bag.at(1).count == 4, "Bag hole");
    check(inv.reserve.size() == 1 && inv.reserve.at(7).definition == 99, "Reserved handle");
    auto const& weapon = inv.worn.at(24);
    check(weapon.durability == 750 && weapon.score == 600 && weapon.perks == std::array{6,5,3,2,1}
        && weapon.flags == 3 && weapon.x32 == 4294967295LL, "Equipment metadata");
    check(readInventory(data, "").reserve.size() == 2 && readInventory("", "") == Inventory{}, "No loadout");
    for (auto pairs : {"[24,42]", "[24,4],[24,7]", "[24,4],[25,4]", "[50,4]", "[24,true]"})
        reject([&] { (void)readInventory(data, loadout(pairs)); });
    for (auto [key, value] : {std::pair{"\"top\":4","\"top\":true"}, {"\"top\":4","\"top\":-1"},
                            {"\"c502\":1","\"c502\":0"}, {"4294967295","4294967296"},
                            {"000000000008","000000000009"}, {"\"owned\":","\"owned\":{},\"owned\":"}}) {
        auto copy = data;
        copy.replace(copy.find(key), std::string_view(key).size(), value);
        reject([&] { (void)readInventory(copy, worn); });
    }
    reject([&] { (void)readInventory("{}", ""); });
    reject([&] { (void)readInventory(data, "bad"); });
}

void changes(EquipmentRules const& rules) {
    Inventory inv;
    auto refuses = [&](auto action) {
        auto before = inv;
        reject(action);
        check(inv == before, "Partial inventory edit");
    };
    rules.grant(inv, 10, 2);
    auto a = inv.bag.at(0).instance;
    auto b = inv.bag.at(1).instance;
    check(a != b && inv.bag.at(0).durability == 750, "Grant instance or durability");
    refuses([&] { rules.equip(inv, 0, 24, b); });
    refuses([&] { rules.equip(inv, 0, 0, a); });
    rules.equip(inv, 0, 24, a);
    check(inv.worn.at(24).flags == 1 && !inv.bag.contains(0), "Bind on equip");
    refuses([&] { rules.equip(inv, 1, 25, b); });
    rules.equip(inv, 1, 24, b);
    check(inv.bag.at(0).instance == a && inv.bag.at(0).flags == 1, "Replacement slot");
    refuses([&] { rules.unequip(inv, 24, a); });
    rules.unequip(inv, 24, b);
    check(inv.bag.at(1).instance == b && inv.worn.empty(), "Unequip");
    rules.grant(inv, 12, 1);
    rules.grant(inv, 13, 1);
    rules.equip(inv, 2, 0, inv.bag.at(2).instance);
    refuses([&] { rules.equip(inv, 3, 1, inv.bag.at(3).instance); });
    rules.equip(inv, 1, 25, b);
    rules.grant(inv, 14, 14);
    auto stack = inv.bag.at(1).instance;
    auto second = inv.bag.at(2).instance;
    refuses([&] { rules.move(inv, 2, 1, 1, second); });
    refuses([&] { rules.move(inv, 1, 501, 1, stack); });
    refuses([&] { rules.move(inv, 1, 4, 1, second); });
    refuses([&] { rules.move(inv, 1, 0, 1, stack); });
    refuses([&] { rules.move(inv, 1, 4, -1, stack); });
    rules.move(inv, 1, 500, 3, stack);
    auto split = inv.bag.at(500).instance;
    check(split != stack && inv.bag.at(1).count == 7 && inv.bag.at(500).count == 3, "Split stack");
    rules.move(inv, 500, 2, 3, split);
    check(!inv.bag.contains(500) && inv.bag.at(2).count == 7 && inv.bag.at(2).instance == second, "Merge");
    inv.bag.at(1).flags = 2;
    refuses([&] { rules.move(inv, 1, 2, 2, stack); });
    rules.move(inv, 1, 0, 7, stack);
    check(inv.bag.at(0).instance == stack && inv.bag.at(1).instance == a, "Swap");
    inv.bag.at(2).count = 11;
    refuses([&] { rules.move(inv, 2, 4, 3, second); });
    inv.bag.at(2).count = 7;
    rules.grant(inv, 14, 3);
    check(inv.bag.at(0).count == 7 && inv.bag.at(2).count == 10, "Grant merge respects flags");
    rules.grant(inv, 15, 6);
    check(inv.bag.at(4).count == 4 && inv.bag.at(5).count == 2, "Material stack cap");
    refuses([&] { rules.equip(inv, 4, 14, inv.bag.at(4).instance); });
    refuses([&] { rules.grant(inv, 999, 1); });
    refuses([&] { rules.grant(inv, 14, 0); });
    for (int i = 6; i <= 500; ++i)
        inv.bag.emplace(i, Item{newUuid(), 11, 1});
    refuses([&] { rules.unequip(inv, 25, b); });
    refuses([&] { rules.grant(inv, 15, 4); });
    rules.equip(inv, 500, 25, inv.bag.at(500).instance);
    check(inv.bag.at(500).instance == b, "Full bag replacement");
    inv.reserve.emplace(0, inv.bag.at(500));
    reject([&] { validateInventory(inv); });
}
} // namespace

int main() {
    try {
        Fixture fixture;
        imported();
        changes(EquipmentRules(fixture.file));
        auto loot = fixture.root / "loot.json";
        std::ofstream(loot) << R"({"version":1,"items":[{"index":16,"stack":5},{"index":15,"stack":4}]})";
        EquipmentRules rules(fixture.file);
        Inventory inv;
        rules.grant(inv,16,6);
        auto id = inv.bag.at(0).instance;
        check(inv.bag.at(0).count == 5 && inv.bag.at(1).count == 1, "Loot-only stack limits");
        reject([&] { rules.equip(inv,0,24,id); });
        rules.move(inv,0,1,4,id);
        check(inv.bag.at(1).count == 5, "Loot-only merge");
        std::ofstream(loot) << R"({"version":1,"items":[{"index":15,"stack":5}]})";
        reject([&] { EquipmentRules bad(fixture.file); });
        fs::remove(loot);
        std::ofstream(fixture.file) << R"({"format":1,"items":{"2":{"slots":[50],"stack":1,
            "durability":15,"binds":false,"artifact":false}}})";
        reject([&] { EquipmentRules bad(fixture.file); });
        std::cout << "Inventory import, stacking, equipment and atomic edits passed\n";
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
