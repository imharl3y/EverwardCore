#include "game/Storage.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;
namespace {
void check(bool value) {
    if (!value) throw std::runtime_error("Storage invariant failed");
}
void reject(auto fn) {
    try { fn(); } catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid transfer succeeded");
}
struct Fixture {
    fs::path root = fs::temp_directory_path() / newUuid();
    Fixture() {
        check(fs::create_directory(root));
        std::ofstream(root/"equipment.json") << R"({"format":1,"items":{
            "7":{"durability":0,"slots":[14],"binds":false,"artifact":false,"stack":10},
            "8":{"durability":750,"slots":[24],"binds":true,"artifact":false,"stack":1}}})";
        std::ofstream(root/"stations.json") << R"({"format":1,"settlements":[
            {"key":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","name":"A","sheds":[[2,0,0],[99,0,0]]},
            {"key":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb","name":"B","sheds":[[32,0,0]]}]})";
    }
    ~Fixture() { std::error_code ec; fs::remove_all(root,ec); }
};

void synthetic() {
    Fixture f;
    Storage storage(f.root);
    std::string a(32,'a'), b(32,'b');
    check(storage.name(a)=="A" && storage.nearby({}).size()==1);
    auto nearby = storage.nearby({32,0,0},100);
    check(nearby.size()==3 && nearby[0].key==b);
    Character c;
    auto id = newUuid();
    c.inventory.bag[1] = Item{id,7,8};
    auto before = c;
    reject([&]{ storage.deposit(c,{},b,1,5,id); });
    reject([&]{ storage.deposit(c,{},a,1,5,newUuid()); });
    reject([&]{ storage.deposit(c,{},a,1,9,id); });
    reject([&]{ storage.deposit(c,{-8.1,0,0},a,1,1,id); });
    check(c==before);
    storage.deposit(c,{-8,0,0},a,1,5,id);
    auto stored = c.storage.at(a).at(0);
    check(stored.count==5 && stored.instance!=id && c.inventory.bag.at(1).count==3);
    storage.deposit(c,{99,0,0},a,1,3,id);
    check(c.storage.at(a).at(0).count==8 && c.inventory.bag.empty());
    c.inventory.bag[0] = Item{newUuid(),7,5};
    storage.withdraw(c,{},a,0,8,stored.instance);
    check(c.storage.empty() && c.inventory.bag.at(0).count==10 && c.inventory.bag.at(1).count==3);
    Item gear{newUuid(),8,1,563,250,3,{11,22,0,0,0},4294967295};
    c.inventory.bag[2] = gear;
    storage.deposit(c,{},a,2,1,gear.instance);
    check(c.storage.at(a).at(0)==gear);
    storage.withdraw(c,{},a,0,1,gear.instance);
    check(c.inventory.bag.at(2)==gear);

    std::string doc = R"({"item_index":"current","storages":{"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb":[
        {"instance":"00000000-0000-0000-0000-000000000123","c502":-1,"f20":777,"top":3,
         "tail":1,"e8001":0,"v":[0,0,0,0,0,0,0,0]}]}})";
    storage.read(c,doc);
    check(c.storage.at(b).at(0).definition==777);
    auto old = c.storage.at(b).at(0);
    before = c;
    reject([&]{ storage.withdraw(c,{32,0,0},b,0,1,old.instance); });
    auto bad = doc;
    bad.replace(bad.find("current"),7,"legacy");
    reject([&]{ storage.read(c,bad); });
    bad = doc;
    bad.replace(bad.find(old.instance),36,gear.instance);
    reject([&]{ storage.read(c,bad); });
    check(c==before);
    storage.withdraw(c,{32,0,0},b,0,3,old.instance);
    check(c.inventory.bag.at(3)==old);
    for (int n=0; n<Storage::limit; ++n) c.storage[a][n] = Item{newUuid(),7,10};
    c.storage[a][0].count=9;
    before=c;
    reject([&]{ storage.deposit(c,{},a,0,2,before.inventory.bag.at(0).instance); });
    check(c==before);
    storage.deposit(c,{},a,0,1,before.inventory.bag.at(0).instance);
    check(c.storage[a][0].count==10);
    for (int n=4;n<501;++n) c.inventory.bag[n] = Item{newUuid(),7,10};
    before=c;
    reject([&]{ storage.withdraw(c,{},a,0,10,before.storage.at(a).at(0).instance); });
    check(c==before);
    std::ofstream(f.root/"stations.json") << R"({"format":1,"settlements":[
        {"key":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","name":"Town","sheds":[[0,0,true]]}]})";
    reject([&]{ Storage invalid(f.root); });
}
} // namespace
int main() try {
    synthetic();
    std::cout << "Settlement access, stacking, transfer, rollback and import passed\n";
} catch (std::exception const& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
