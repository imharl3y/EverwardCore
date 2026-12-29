#include "game/Levels.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace everward;
namespace fs = std::filesystem;

void check(bool ok, char const* error) {
    if (!ok) throw std::runtime_error(error);
}
void rejects(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid input accepted");
}

struct Fixtures {
    fs::path root = fs::temp_directory_path() /
        ("ew-levels-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path file = root / "levels.json";
    Fixtures() {
        check(fs::create_directory(root), "Cannot reserve temporary directory");
        std::ofstream(file) << R"({
          "format":1,
          "levels":[{"xp":0,"score":100,"points":0,"reset":0},
                    {"xp":10,"score":150,"points":8,"reset":0},
                    {"xp":100,"score":500,"points":500,"reset":50}],
          "slots":{"7":3}, "required":{"8":2,"9":3}})";
        std::ofstream(root / "gear.json") << R"({"format":1,"items":{"12":{"score":200}}})";
        std::ofstream(root / "attribute-perks.json") << R"({"format":1,"bonuses":[
          {"slot":0,"perk":15,"points":[10,5,0,4,0]},
          {"slot":3,"perk":20,"points":[0,6,3,0,1]}]})";
    }
    ~Fixtures() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void importChecks(Levels const& rules) {
    Character c;
    c.currency = 250;
    readProgress(c, R"({"xp":{"level":333,"experiencePoints":10,"restedExp":3}})",
                 R"({"spent":{"0":6},"reset":true})");
    check(c.xp == 10 && c.rested == 3 && c.reset && c.spent[0] == 6 && c.currency == 250,
          "Progress fields");
    check(rules.level(c) == 2 && rules.unspent(c) == 2, "XP-derived level");
    auto before = c;
    for (auto text : {R"({"xp":{}})", R"({"xp":{"experiencePoints":-1}})",
                      R"({"xp":{"experiencePoints":true}})", R"({"xp":{"experiencePoints":1,"restedExp":-2}})",
                      R"({"xp":{"experiencePoints":9223372036854775808}})", R"({"xp":null,"xp":null})", "[]"})
        rejects([&] { readProgress(c, text, ""); });
    for (auto text : {R"({"spent":{"0":1},"reset":0})", R"({"spent":{"1":true},"reset":false})",
                      R"({"spent":{"1":5,"1":6},"reset":false})", R"({"spent":{"01":1},"reset":false})",
                      R"({"spent":{"0":496},"reset":false})", R"({"spent":{"5":1},"reset":false})"})
        rejects([&] { readProgress(c, "{}", text); });
    check(c == before, "Malformed import changed character");
    readProgress(c, "", "");
    Character blank;
    blank.currency = 250;
    check(c == blank, "Missing systems retained obsolete progress");
    c.spent[0] = 1;
    rejects([&] { rules.validate(c); });
}

void progression(Levels const& rules) {
    Character c;
    c.rested = 6;
    check(rules.level(c) == 1 && rules.unspent(c) == 0, "New character");
    check(rules.award(c, 4) == 8 && c.rested == 2 && rules.level(c) == 1, "Rested XP");
    check(rules.award(c, 1) == 2 && rules.level(c) == 2 && rules.unspent(c) == 8, "XP threshold");
    rules.spend(c, 2, 8);
    rejects([&] { rules.spend(c, 2, 1); });
    check(rules.unspent(c) == 0 && rules.effective(c)[2] == 13, "Point spend");
    rules.respec(c);
    check(c.reset && rules.unspent(c) == 8 && c.currency == 0, "Free reset");
    rejects([&] { rules.respec(c); });
    check(rules.award(c, std::numeric_limits<std::int64_t>::max()) == 90 && c.xp == 100, "XP cap");
    check(rules.award(c, 5) == 0 && c.xp == 100 && rules.level(c) == 3, "Max level");
    for (int n : {-1, 5}) rejects([&] { rules.spend(c, n, 1); });
    for (int n : {-1, 0, 496, std::numeric_limits<int>::max()}) rejects([&] { rules.spend(c, 0, n); });
    rules.spend(c, 0, 495);
    auto before = c;
    rejects([&] { rules.respec(c); });
    check(before == c && rules.respecCost(c) == 50, "Underfunded reset changed state");
    c.currency = 58;
    rules.respec(c);
    check(c.currency == 8 && rules.unspent(c) == 508 && rules.effective(c)[0] == 5, "Paid reset");
}

void equipment(Levels const& rules) {
    Character c;
    c.xp = 10;
    Item item;
    item.definition = 12;
    rejects([&] { rules.require(c, item, 0); }); // Default gear score.
    item.score = 125;
    rules.require(c, item, 0);
    rejects([&] { rules.require(c, item, 7); }); // Slot.
    item.definition = 9;
    rejects([&] { rules.require(c, item, 0); }); // Explicit item level.
    item.definition = 8;
    item.score = 500;
    rules.require(c, item, 0);
    item.definition = 12;
    item.score = 600;
    rejects([&] { rules.require(c, item, 0); });
    c.xp = 100;
    rules.require(c, item, 0); // Final rank accepts over-cap scores.
    c.xp = 10;
    item.perks = {15, 15, 20, 0, 0};
    c.inventory.bag[0] = c.inventory.reserve[1] = c.inventory.worn[4] = item;
    check(rules.effective(c)[0] == 5, "Unexpected bonus from inactive slot");
    c.inventory.worn[0] = c.inventory.worn[3] = item;
    check(rules.effective(c) == std::array<int, 5>{15,16,8,9,6} && rules.unspent(c) == 8, "Perk stacking");
    c.xp = 100;
    rules.spend(c, 0, 490);
    check(rules.effective(c)[0] == 500, "Effective attribute cap");
    c.inventory.worn.clear();
    check(rules.effective(c)[0] == 495, "Stale bonus on unequip");
}
} // namespace

int main() {
    try {
        Fixtures files;
        Levels rules(files.file);
        importChecks(rules);
        progression(rules);
        equipment(rules);
        std::ofstream(files.root / "attribute-perks.json") << R"({"format":1,"bonuses":[
            {"slot":0,"perk":10,"points":[0,0,0,true,0]}]})";
        rejects([&] { Levels bad(files.file); });
        fs::remove(files.root / "attribute-perks.json");
        std::ofstream(files.root / "gear.json") << R"({"format":1,"items":{"12":{"score":false}}})";
        rejects([&] { Levels bad(files.file); });
        fs::remove(files.root / "gear.json");
        Levels standalone(files.file);
        check(standalone.level(Character{}) == 1, "No optional tables");
        for (auto text : {R"({"format":1,"levels":[],"slots":{},"required":{}})",
                          R"({"format":1,"levels":[{"xp":1,"points":5,"reset":0,"score":100}],"slots":{},"required":{}})",
                          R"({"format":1,"levels":[{"xp":0,"points":true,"reset":0,"score":100}],"slots":{},"required":{}})"}) {
            std::ofstream(files.file) << text;
            rejects([&] { Levels bad(files.file); });
        }
        std::cout << "Experience, spending, reset costs, equipment level gates and bonuses passed\n";
    } catch (std::exception const& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
