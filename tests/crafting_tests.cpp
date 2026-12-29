#include "game/Crafting.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;
namespace {
void check(bool ok, char const* message) {
    if (!ok) throw std::runtime_error(message);
}
void rejects(auto action) {
    try { action(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Unexpected craft success");
}

struct Fixture {
    fs::path dir = fs::temp_directory_path() / ("ew-craft-" + newUuid());
    Fixture() {
        check(fs::create_directory(dir),"Cannot create fixture");
        std::ofstream(dir/"stations.json") << R"({
          "format":1,"stations":[
          {"id":"good","settlement":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","type":"forge","tier":3,"x":0,"y":1,"z":2},
          {"id":"low","settlement":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","type":"forge","tier":1,"x":0,"y":2,"z":2}]})";
        std::ofstream(dir/"crafting.json") << R"({
          "format":1,"skills":{"Smith":{"roll":[0,10000],"gear":{"2":[0,50]},"thresholds":[100]}},
          "buckets":{"rolls":{"roll":[1,[2,3,4,5]]},
                     "perks":{"1":[[],[],["a"]],"2":[[],[],["a"]],"3":[["tool"],[],[]],
                              "4":[["blade"],[],["b"]],"5":[[],["blade"],[]]}},
          "items":{
            "7":{"name":"Ore","stack":50,"tier":1,"primary":0,"secondary":0,"extra":0,"score_bonus":3},
            "8":{"name":"Bar","stack":50,"tier":1,"primary":0,"secondary":0,"extra":0,"score_bonus":5},
            "9":{"name":"Sword","stack":1,"tier":2,"primary":0,"secondary":0,"extra":0,"score_bonus":0,
                 "cap":200,"durability":500,"class":["blade"],"perks":[1,0,0,0,0],
                 "buckets":[null,"roll","roll",null,null]}},
          "categories":{"metal":[7,8]},"recipes":{
            "4294967295":{"id":"Refine","out":8,"qty":1,"fee":2,"skill":"Smith","level":0,
                     "stations":[["forge",2]],"in":[["item",7,2]],"event":["Smith",10],"first":5,
                     "gear":false,"refining":true,"procedural":false,"base_score":0,"score":null,"no_bonus":false,
                     "chance":0,"up":[],"down":[],"cooldown":[10,2]},
            "42":{"id":"Forge","out":9,"qty":1,"fee":0,"skill":"Smith","level":1,
                  "stations":[["forge",3]],"in":[["item",8,1],["category","metal",1]],"event":null,"first":null,
                  "gear":true,"refining":false,"procedural":true,"base_score":100,"score":null,"no_bonus":false,
                  "chance":0,"up":[],"down":[],"cooldown":null}}})";
    }
    ~Fixture() { std::error_code ec; fs::remove_all(dir,ec); }
};

void synthetic() {
    Fixture f;
    Crafting book(f.dir);
    check(book.nearby({0,1,2},.5).size()==1 && book.recipes("low").empty(),"Wrong station filters");
    check(book.recipes("good").size()==2 && book.recipe(42).ingredients[1].choices.size()==2,"Recipe discovery");
    Character c;
    auto town = std::string(32,'a');
    c.inventory.bag[1] = {newUuid(),7,1};
    c.storage[town][3] = {newUuid(),7,3};
    c.storage[std::string(32,'b')][1] = {newUuid(),7,10};
    std::mt19937 rng(3);
    constexpr auto refine = UINT32_MAX;
    auto use = [&](auto key, int n, int now, std::vector<int> picks = {}) {
        return book.craft(c,{},"good",key,n,picks,now,rng);
    };
    auto before = c;
    rejects([&]{ use(refine,1,12); });
    check(c==before,"Insufficient copper consumed materials");
    c.currency = 20;
    before = c;
    rejects([&]{ (void)book.craft(c,{0,0,30},"good",refine,1,{},12,rng); });
    rejects([&]{ (void)book.craft(c,{},"low",refine,1,{},12,rng); });
    rejects([&]{ use(42u,1,12,{0,8}); });
    rejects([&]{ use(refine,1,12,{8}); });
    check(c==before,"Failed craft mutated state");
    auto a = use(refine,2,12);
    check(a.skill==tradeKey("smith") && a.xp==40 && a.fee==4 && a.count==2 && a.first &&
          !c.storage.contains(town) && c.inventory.bag.at(0).definition==8 && c.currency==16,"Refining");
    before = c;
    rejects([&]{ use(refine,1,21); });
    rejects([&]{ use(refine,1,22); }); // Other settlement has the materials.
    check(c==before,"Cross-town or cooldown check");
    c.trades[a.skill].rank = 1;
    rejects([&]{ use(42u,1,22); });
    rejects([&]{ use(42u,1,22,{0,9}); });
    auto blade = use(42u,1,22,{0,8});
    auto& item = c.inventory.bag.at(0);
    check(blade.count==1 && blade.fee==1 && item.definition==9 && item.score==155 &&
          item.durability==500 && item.perks==std::array<int,5>{1,4,0,0,0},"Crafted gear");
    c.storage[town][0] = {newUuid(),7,6};
    before = c;
    rejects([&]{ use(refine,1,21); });
    check(c==before,"Cooldown ignored");
    auto b = use(refine,1,22);
    check(!b.first && b.count==2 && b.xp==20 && c.craftCooldowns.at(refine).second==22,"Bonus or reset");
    for (int i = 2; i <= 500; ++i) c.inventory.bag[i] = {newUuid(),7,50};
    before = c;
    rejects([&]{ use(42u,1,25,{0,7}); });
    check(c==before,"Full inventory changed");
    Character imported;
    book.read(imported,R"({"first":[4294967295],"cooldowns":{"4294967295":[1,22]}})");
    check(imported.craftCooldowns == c.craftCooldowns && imported.firstCrafts == c.firstCrafts,"History import");
    rejects([&]{ book.read(imported,R"({"first":[],"cooldowns":{"4294967295":[3,22]}})"); });
    rejects([&]{ book.read(imported,R"({"first":[],"first":[],"cooldowns":{}})"); });
}
} // namespace

int main(int argc, char** argv) try {
    synthetic();
    if (argc==2) {
        Crafting book(argv[1]);
        std::set<std::uint32_t> keys;
        auto stations = book.nearby({},1000000);
        for (auto& s : stations) {
            auto available = book.recipes(s.id);
            keys.insert(available.begin(),available.end());
        }
        std::cout << stations.size() << " stations and " << keys.size() << " available recipes\n";
    }
    return 0;
} catch (std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
