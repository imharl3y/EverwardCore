#include "QuestFixture.hpp"

#include <algorithm>
#include <iostream>
#include <limits>

using namespace everward;
namespace {
constexpr auto story = tradeKey("main"), follow = tradeKey("follow");

void check(bool ok) {
    if (!ok) throw std::runtime_error("Quest invariant failed");
}
void reject(Character const& c, auto action) {
    auto before = c;
    try { action(); }
    catch (std::invalid_argument const&) { check(c==before); return; }
    throw std::runtime_error("Invalid quest request succeeded");
}

void storyTest() {
    QuestFixture data;
    Quests q(data.root);
    Character c;
    c.rested = 500;
    c.quests.azoth = 90;
    c.quests.standing[9] = {0,608};
    check(q.available(c,story,"Keeper") && !q.available(c,follow,"keeper"));
    reject(c,[&]{q.accept(c,story,"guide");});
    reject(c,[&]{q.accept(c,follow,"keeper");});
    q.accept(c,story,"keeper");
    q.validate(c);
    check(c.quests.pinned.size()==1 && q.started(c,story,"CHAT1") && !q.started(c,story,"hunt"));
    reject(c,[&]{q.accept(c,story,"keeper");});
    q.pin(c,story,false);
    check(c.quests.pinned.empty());
    q.pin(c,story,true);
    q.pin(c,story,true);
    q.talk(c,"keeper","wrong");
    q.talk(c,"guide","begin");
    q.killed(c,"brown_bear");
    q.gathered(c,"elk");
    check(q.steps(c,story).size()==1 && q.steps(c,story).front().count==0 && c.inventory.bag.empty());
    q.talk(c,"Keeper","Begin");
    check(q.started(c,story,"hunt") && !q.started(c,story,"chat1"));
    q.killed(c,"elk");
    q.killed(c,"Brown_Bear");
    check(q.steps(c,story).at(1).count==1 && c.inventory.bag.empty());
    q.gathered(c,"elk");
    q.gathered(c,"brown_bear");
    q.gathered(c,"brown_bear");
    check(!q.ready(c,story) && c.inventory.bag.at(0).count==2);
    q.killed(c,"Brown_Bear");
    check(q.ready(c,story));
    --c.inventory.bag.at(0).count;
    reject(c,[&]{q.complete(c,story,"guide",4);});
    q.refresh(c);
    check(!q.ready(c,story));
    q.gathered(c,"elk");
    check(q.ready(c,story));
    reject(c,[&]{q.complete(c,story,"keeper",4);});
    auto broken = c;
    broken.quests.active.at(story)[3] = 1;
    reject(broken,[&]{q.validate(broken);});
    broken = c;
    broken.quests.active.at(story)[2] = 12;
    reject(broken,[&]{q.validate(broken);});
    broken = c;
    broken.quests.pinned.push_back(story);
    reject(broken,[&]{q.validate(broken);});
    broken = c;
    broken.quests.standing[4] = {0,60};
    reject(broken,[&]{q.validate(broken);});
    broken = c;
    broken.currency = std::numeric_limits<std::int64_t>::max();
    reject(broken,[&]{q.complete(broken,story,"guide",4);});
    // Keeping one extra hide means the hand-in cannot free a slot for the reward.
    broken = c;
    broken.inventory.bag.at(0).count++;
    for (int i=1; i<=500; ++i) broken.inventory.bag.emplace(i,Item{newUuid(),7,1,500});
    reject(broken,[&]{q.complete(broken,story,"guide",4);});
    q.complete(c,story,"Guide",4);
    check(c.quests.completed.contains(story) && c.quests.active.empty() && c.quests.pinned.empty());
    check(c.inventory.bag.size()==1 && c.inventory.bag.at(0).definition==7 && c.inventory.bag.at(0).durability==500);
    check(c.currency==90 && c.xp==100 && c.rested==500 && c.quests.azoth==100);
    check(c.quests.standing.at(4)==TradeProgress{2,20} && c.quests.standing.at(9)==TradeProgress{0,608});
    check(c.quests.achievements.contains("first") && q.available(c,follow,"keeper"));
    check(!q.available(c,story,"keeper"));
    reject(c,[&]{q.complete(c,story,"guide",4);});
    reject(c,[&]{q.accept(c,story,"keeper");});
    q.accept(c,follow,"keeper");
    reject(c,[&]{q.abandon(c,follow);});
    q.crafted(c,"recipe_b",30);
    q.crafted(c,"Recipe_A",2);
    check(!q.ready(c,follow));
    q.crafted(c,"recipe_a",2);
    check(q.ready(c,follow));
    q.complete(c,follow,"guide");
    q.accept(c,follow,"keeper");
    check(!q.ready(c,follow));
    q.talk(c,"guide");
    check(q.ready(c,follow) && c.currency==95);
    q.complete(c,follow,"guide");
    check(c.currency==100);
}

void instantTest() {
    QuestFixture data;
    data.sql(R"sql(
        UPDATE tasks SET type='taskgiveitem',definition=8,quantity=2,name='badge' WHERE id='chat1';
        UPDATE tasks SET type='taskunlockachievement',name='joined' WHERE id='hunt';
        UPDATE tasks SET type='taskachievement',name='joined',definition=0 WHERE id='hide';
    )sql");
    Quests q(data.root);
    Character c;
    q.accept(c,story,"keeper");
    q.refresh(c);
    check(q.ready(c,story) && c.quests.achievements.contains("joined") && c.inventory.bag.at(0).count==2);
    q.abandon(c,story);
    check(c.inventory.bag.empty() && c.quests.pinned.empty() && c.quests.completed.empty());
    check(Quests::meets(c,"(Joined || other) && !blocked"));
    check(Quests::meets(c,"missing && ignored || JOINED"));
    check(!Quests::meets(c,"joined || ("));
    check(!Quests::meets(c,"!()"));
    check(!Quests::meets(c,"joined &&"));
    check(!Quests::meets(c,"joined other"));
    for (int i=0; i<=500; ++i) c.inventory.bag.emplace(i,Item{newUuid(),7,1,500});
    reject(c,[&]{q.accept(c,story,"keeper");});
    data.sql("UPDATE quests SET unsupported=1 WHERE id='main'");
    check(!Quests(data.root).available(c,story,"keeper"));
    data.sql("UPDATE children SET child=1 WHERE parent=4 AND ordinal=0");
    reject(c,[&]{Quests invalid(data.root);});
}

void movementTest() {
    QuestFixture data;
    data.sql(R"sql(
        UPDATE tasks SET type='tasktriggerarea',x=10,y=10,radius=5 WHERE id='chat1';
        UPDATE tasks SET type='taskhavelevel' WHERE id='hunt';
        UPDATE tasks SET type='taskhaveandreturnitems',target='bear' WHERE id='hide';
    )sql");
    Quests q(data.root);
    Character c;
    q.accept(c,story,"keeper");
    q.visit(c,{15.01,10,0});
    check(q.steps(c,story).size()==1);
    q.visit(c,{13,14,10});
    q.gathered(c,"brown_bear");
    check(c.inventory.bag.empty());
    q.killed(c,"brown_bear");
    q.killed(c,"brown_bear");
    check(!q.ready(c,story) && c.inventory.bag.at(0).count==2);
    c.xp = 100;
    q.refresh(c);
    check(q.ready(c,story));
}

void alternativeTest() {
    QuestFixture data;
    data.sql(R"sql(
        UPDATE tasks SET type='taskhaveandreturnitems',name='hide',definition=8,quantity=2 WHERE id='hunt';
        UPDATE tasks SET type='partialtaskcontainer' WHERE id='items';
    )sql");
    Quests q(data.root);
    Character c;
    c.inventory.bag.emplace(0,Item{newUuid(),8,3});
    q.accept(c,story,"keeper");
    q.talk(c,"keeper","begin");
    check(q.ready(c,story));
    q.complete(c,story,"guide");
    check(c.inventory.bag.at(0).count==1 && c.inventory.bag.at(0).definition==8);
}

void real(std::filesystem::path const& path) {
    Quests q(path);
    int supported = 0, fresh = 0;
    for (auto& [id,rule] : q.rules().quests) {
        if (rule.offers.empty()) continue;
        auto& npc = *rule.offers.begin();
        Character c;
        if (q.available(c,id,npc)) {
            ++fresh;
            q.accept(c,id,npc);
            q.validate(c);
        }
        c = {};
        c.xp = std::numeric_limits<std::int64_t>::max();
        if (q.available(c,id,npc)) {
            ++supported;
            q.accept(c,id,npc);
            q.validate(c);
        }
    }
    std::cout << fresh << " initial offers and " << supported << " with maximum level and no achievements\n";
    EquipmentRules equipment(path/"equipment.json");
    Character c;
    constexpr auto bait = tradeKey("C91_FQ_01_UnpathedWaters");
    q.accept(c,bait,"fish_perronelle");
    equipment.grant(c.inventory,5120,3);
    q.refresh(c);
    check(q.ready(c,bait));
    q.complete(c,bait,"fish_perronelle");
    check(c.quests.completed.contains(bait) && c.xp==450 && c.currency==4375);
    check(c.inventory.bag.size()==2 && c.inventory.bag.at(0).definition==40210 &&
          c.inventory.bag.at(1).definition==40211);
    std::cout << "Local catalog accepted a three-item hand-in and paid both equipment rewards\n";
}
} // namespace

int main(int argc, char** argv) {
    storyTest();
    instantTest();
    movementTest();
    alternativeTest();
    if (argc>1) real(argv[1]);
    std::cout << "Quest lifecycle, objectives, gates, inventory and atomic payout passed\n";
}
