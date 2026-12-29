#include "game/Loot.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void check(bool ok, char const* reason) {
    if (!ok) throw std::runtime_error(reason);
}
void reject(auto fn) {
    try { fn(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid loot action succeeded");
}

struct Fixture {
    fs::path root = fs::temp_directory_path() / ("ew-loot-" + newUuid());
    std::string catalog = R"({
      "version":1,"id":"00000000-0000-0000-0000-000000000001","source":"00000000-0000-0000-0000-000000000002",
      "items":[{"item":"Sword","index":7,"stack":1},{"item":"Ore","index":8,"stack":5},
               {"item":"Helm","index":9,"stack":1}],
      "rules":{
        "Dummy":{"chance":1,"tags":["Common"],"table":"All","levels":[1,2]},
        "Other":{"chance":1,"tags":[],"table":"All","levels":[1]},
        "Tied":{"chance":1,"tags":[],"table":"Ties","levels":[2]}},
      "tables":{
        "All":{"mode":"AND","condition":"Common","maximum":1,"entries":[
          {"target":"Ore","threshold":0,"low":6,"high":6},
          {"target":"Sword","threshold":1,"low":1,"high":1},
          {"target":"[LTID]Blade","threshold":0,"low":1,"high":1},
          {"target":"[LBID]Gear","threshold":0,"low":1,"high":1}]},
        "Blade":{"mode":"OR","condition":"Level","maximum":0,"entries":[
          {"target":null,"threshold":1,"low":1,"high":1},
          {"target":"Sword","threshold":0,"low":1,"high":1}]},
        "Ties":{"mode":"OR","condition":"EnemyLevel","maximum":0,"entries":[
          {"target":"Ore","threshold":2,"low":2,"high":4},
          {"target":"Helm","threshold":2,"low":1,"high":1},
          {"target":"Sword","threshold":1,"low":1,"high":1}]}},
      "buckets":{"Gear":[
         {"item":"Sword","count":1,"tags":["Elite"],"low":1,"high":2},
         {"item":"Helm","count":1,"tags":["Common"],"low":2,"high":2,"player":[1,1]}]}
    })";

    Fixture() {
        check(fs::create_directory(root),"Cannot create loot fixture");
        std::ofstream(root/"levels.json") << R"({"format":1,"slots":{},"required":{},"levels":[
            {"xp":0,"points":0,"score":100,"reset":0},{"xp":10,"points":2,"score":200,"reset":0}]})";
        std::ofstream(root/"equipment.json") << R"({"format":1,"items":{
            "7":{"slots":[24],"stack":1,"durability":500,"binds":false,"artifact":false},
            "9":{"slots":[0],"stack":1,"durability":250,"binds":false,"artifact":false}}})";
        std::ofstream(root/"gear.json") << R"({"format":1,"items":{"7":{"score":75},"9":{"score":333,"fixed":true}},
            "levels":{"1":{"loot":100},"2":{"loot":250}}})";
        std::ofstream(root/"loot.json") << catalog;
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root,ec);
    }
};

void synthetic() {
    Fixture fixture;
    Loot loot(fixture.root);
    check(loot.identity().ends_with("001") && loot.source().ends_with("002"),"Catalog bindings");
    std::mt19937 rng(12);
    Character c;
    check(loot.roll("Other",1,c,rng).empty() && loot.roll("Dummy",3,c,rng).empty() &&
          loot.roll("Absent",1,c,rng).empty(),"Unexpected creature drop");
    auto first = loot.roll("Dummy",2,c,rng);
    check(first == std::vector<Drop>{{8,6,0},{7,1,250}},"Player, tag, gear or maximum rule");
    loot.take(c,first);
    auto& bag = c.inventory.bag;
    check(bag.size()==3 && bag.at(0).count==5 && bag.at(1).count==1 && bag.at(2).score==250 &&
          bag.at(2).durability==500 && validUuid(bag.at(2).instance),"Split or scored grant");
    auto sword = bag.at(2);
    loot.take(c,Drop{7,1,100});
    check(bag.at(2)==sword && bag.at(3).score==100 && bag.at(3).instance!=sword.instance,"Instance changed");

    c.xp = 10;
    check(loot.roll("Dummy",1,c,rng) == std::vector<Drop>{{8,6,0}},"Null outcome or bucket level ignored");
    auto second = loot.roll("Dummy",2,c,rng);
    check(second == std::vector<Drop>{{8,6,0},{9,1,333}},"Fixed score or bucket player gate");
    loot.take(c,second);
    check(bag.at(1).count==5 && bag.at(4).count==2 && bag.at(5).score==333,"Merge or fixed score");
    bool helm = false, ore = false;
    for (int n = 0; n < 100; ++n) {
        auto tied = loot.roll("Tied",2,c,rng);
        check(tied.size()==1,"OR roll count");
        if (tied[0]==Drop{9,1,333}) helm = true;
        else {
            check(tied[0].definition==8 && tied[0].count>=2 && tied[0].count<=4,"Tie or quantity");
            ore = true;
        }
    }
    check(helm && ore,"Tied entries did not both occur");
    auto before = c;
    for (auto bad : {Drop{7,1,20},Drop{9,1,250},Drop{8,1,250},Drop{8,0,0},Drop{10,1,0}})
        reject([&]{ loot.take(c,std::vector<Drop>{{8,1,0},bad}); });
    check(c==before,"Invalid bag changed inventory");
    for (int slot = 6; slot <= 500; ++slot)
        bag.emplace(slot,Item{newUuid(),7,1});
    before = c;
    reject([&]{ loot.take(c,std::vector<Drop>{{8,1,0},{9,1,333}}); });
    check(c==before,"Full bag partially credited loot");
    for (auto replacement : {"[LTID]All","[LTID]Missing","[LBID]Missing","Missing"}) {
        auto data = fixture.catalog;
        data.replace(data.find("[LTID]Blade"),11,replacement);
        std::ofstream(fixture.root/"loot.json") << data;
        reject([&]{ Loot invalid(fixture.root); });
    }
}
} // namespace

int main(int argc, char** argv) try {
    synthetic();
    if (argc == 2) {
        Loot local(argv[1]);
        std::cout << "Loaded local loot rules\n";
    }
    std::cout << "Loot eligibility, rolls, scores and atomic pickup passed\n";
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
