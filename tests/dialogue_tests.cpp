#include "QuestFixture.hpp"
#include "game/Dialogue.hpp"
#include "worldserver/QuestImport.hpp"
#include <iostream>

namespace {
using namespace everward;
constexpr auto mainId = tradeKey("main");
void check(bool ok) {
    if (!ok) throw std::runtime_error("Dialogue check failed");
}

void reject(auto run) {
    try { run(); }
    catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Unexpected dialogue or quest import success");
}

void writeDialogue(QuestFixture const& f) {
    auto path=(f.root/"dialogue.sqlite").u8string();
    sqlite3* raw{};
    int rc=sqlite3_open(reinterpret_cast<char const*>(path.c_str()),&raw);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    check(rc==SQLITE_OK);
    check(sqlite3_exec(raw,R"sql(
        CREATE TABLE metadata(format,population);
        INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000008');
        CREATE TABLE speakers(spawn,npc,name,x,y,z,territory,reach);
        INSERT INTO speakers VALUES(1,'keeper','Gatekeeper',0,0,0,2,12),(2,'guide','Guide',5,0,0,3,2);
        CREATE TABLE states(id,npc,line,level,achievement,completed,active,task);
        INSERT INTO states VALUES(1,'keeper','Hello',1,'',0,0,''),
          (2,'keeper','Help',1,'!dismissed',0,3207122276,'chat1'),
          (3,'guide','Farewell',2,'spoke',3207122276,0,'');
        CREATE TABLE topics(state,topic,prompt,response,unlock,level,achievement);
        INSERT INTO topics VALUES(2,'begin','Ready?','Yes!','spoke',1,''),
          (2,'locked','More?','Later','',3,'wizard');
        CREATE TABLE offers(state,quest);
        INSERT INTO offers VALUES(1,3207122276);
    )sql",nullptr,nullptr,nullptr)==SQLITE_OK);
}

void conversations(QuestFixture const& f, Quests const& q) {
    writeDialogue(f);
    Dialogue d(f.root);
    check(d.population()=="00000000-0000-0000-0000-000000000008");
    check(d.nearby({},6).size()==2 && d.nearby({},1).size()==1);
    check(d.require({3,0,0},"Guide").territory==3);
    reject([&]{ (void)d.nearby({},193); });
    reject([&]{ (void)d.require({0,0,13},"keeper"); });
    reject([&]{ (void)d.require({},"guide"); });
    Character c;
    auto menu=d.view(c,1,q,{},"Keeper");
    check(menu.lines.size()==1 && menu.topics.empty() && menu.offers.contains(mainId));
    reject([&]{ d.choose(c,1,q,{},"keeper","begin"); });
    q.accept(c,mainId,"keeper");
    check(d.view(c,1,q,{},"keeper").topics.size()==1);
    reject([&]{ d.choose(c,1,q,{},"keeper","locked"); });
    reject([&]{ d.choose(c,1,q,{0,0,20},"keeper","begin"); });
    check(c.quests.achievements.empty());
    auto choice=d.choose(c,1,q,{},"keeper","Begin");
    check(choice.response=="Yes!" && c.quests.achievements.contains("spoke"));
    q.talk(c,"keeper",choice.id);
    reject([&]{ d.choose(c,1,q,{},"keeper","begin"); });
    check(d.view(c,2,q,{5,0,0},"guide").lines.empty());
    c.quests.completed.insert(mainId);
    check(d.view(c,1,q,{5,0,0},"guide").lines.empty());
    check(d.view(c,2,q,{5,0,0},"guide").lines.size()==1);
}

void imports(Quests const& q) {
    Character c;
    auto json = std::string(R"({"format":1,"tracked":[18446744073709551614],"completed":[],"done":[],
        "active":[[3207122276,18446744073709551614,0,"00000000000000000000000000000000",0,0,"01","00","00","00",0,"00",[]]],
        "tasks":[[18446744073709551614,0,)")+std::to_string(tradeKey("chat1"))+R"(,1,2]],
        "autopin":[1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0]})";
    readQuestProgress(c,json,&q.rules());
    check(c.quests.pinned.at(0)==mainId && c.quests.autopin.size()==36);
    check(c.quests.active.at(mainId).at(0)==1);
    auto azoth=std::to_string(tradeKey("azoth_currency"));
    auto area=std::to_string(tradeKey("4"));
    auto skills="{\"progress\":{\""+azoth+"\":[0,42],\""+area+"\":[1,55]}}";
    readQuestCurrencies(c,skills);
    check(c.quests.azoth==42 && c.quests.standing.at(4)==TradeProgress{1,55});
    q.validate(c);
    auto before=c.quests;
    reject([&]{readQuestProgress(c,json);});
    reject([&]{readQuestProgress(c,"{}",&q.rules());});
    reject([&]{readQuestCurrencies(c,"{\"progress\":{\""+area+"\":[-1,1]}}");});
    json.replace(json.find("18446744073709551614"),20,"18446744073709551615");
    reject([&]{readQuestProgress(c,json,&q.rules());});
    check(before==c.quests);
}
}

int main() {
    try {
        QuestFixture f;
        everward::Quests q(f.root);
        conversations(f,q);
        imports(q);
    } catch (std::exception const& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
