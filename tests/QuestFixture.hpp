#pragma once

#include "game/Quests.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <fstream>
#include <memory>
#include <stdexcept>

struct QuestFixture {
    std::filesystem::path root = std::filesystem::temp_directory_path()/everward::newUuid();

    void sql(char const* script) const {
        auto path = (root/"quests.sqlite").u8string();
        sqlite3* raw = nullptr;
        int rc = sqlite3_open(reinterpret_cast<char const*>(path.c_str()),&raw);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        if (rc != SQLITE_OK || sqlite3_exec(raw,script,nullptr,nullptr,nullptr) != SQLITE_OK)
            throw std::runtime_error(raw ? sqlite3_errmsg(raw) : "Cannot create quest fixture");
    }

    QuestFixture() {
        if (!std::filesystem::create_directory(root)) throw std::runtime_error("Quest fixture path collision");
        std::ofstream(root/"levels.json") << R"({"format":1,"slots":{},"required":{},"levels":[
            {"xp":0,"points":0,"score":100,"reset":0},{"xp":100,"points":5,"score":125,"reset":0},
            {"xp":200,"points":5,"score":150,"reset":0}]})";
        std::ofstream(root/"equipment.json") << R"({"format":1,"items":{
            "7":{"slots":[24],"durability":500,"binds":false,"artifact":false,"stack":1}}})";
        std::ofstream(root/"quest-items.json") << R"({"version":1,"items":[
            {"index":8,"stack":50},{"index":9,"stack":100}]})";
        sql(R"sql(
            CREATE TABLE metadata(format INTEGER,id TEXT,azoth_cap INTEGER);
            INSERT INTO metadata VALUES(1,'00000000-0000-0000-0000-000000000009',100);
            CREATE TABLE quests(key INTEGER PRIMARY KEY,id TEXT,type TEXT,destination TEXT,achievement TEXT,
                requires_achievement TEXT,level INTEGER,repeatable INTEGER,abandonable INTEGER,unsupported INTEGER,
                xp INTEGER,copper INTEGER,standing INTEGER,azoth INTEGER,chance INTEGER,tokens INTEGER,reputation INTEGER);
            INSERT INTO quests VALUES
                (3207122276,'main','Journey','guide','first','',1,0,1,0,100,90,170,15,100,0,0),
                (1748255856,'follow','Journey','guide','second','first && !banned',2,1,0,0,0,5,0,0,0,0,0);
            CREATE TABLE tasks(quest INTEGER,idx INTEGER,id TEXT,type TEXT,name TEXT,target TEXT,topic TEXT,tag TEXT,
                quantity INTEGER,definition INTEGER,chance INTEGER,stay INTEGER,x REAL,y REAL,radius REAL,
                PRIMARY KEY(quest,idx));
            INSERT INTO tasks VALUES
                (3207122276,0,'chat1','taskconversationtopic','keeper','','begin','',1,0,0,0,0,0,0),
                (3207122276,1,'hunt','taskkillcontribution','','bear','','',2,0,0,0,0,0,0),
                (3207122276,2,'hide','taskgatherandreturnitems','hide','elk, bear','','',2,8,100,1,0,0,0),
                (3207122276,3,'items','simpletaskcontainer','','','','',1,0,0,0,0,0,0),
                (3207122276,4,'story','consecutivetaskcontainer','','','','',1,0,0,0,0,0,0),
                (1748255856,0,'make','taskcraftrecipe','','recipe_a','','',3,0,0,0,0,0,0),
                (1748255856,1,'visit','taskconversationstate','guide','','','',1,0,0,0,0,0,0),
                (1748255856,2,'choice','partialtaskcontainer','','','','',1,0,0,0,0,0,0);
            CREATE TABLE children(quest INTEGER,parent INTEGER,ordinal INTEGER,child INTEGER,PRIMARY KEY(quest,parent,ordinal));
            INSERT INTO children VALUES(3207122276,3,0,1),(3207122276,3,1,2),(3207122276,4,0,0),(3207122276,4,1,3),
                                       (1748255856,2,0,0),(1748255856,2,1,1);
            CREATE TABLE offers(quest INTEGER,npc TEXT,PRIMARY KEY(quest,npc));
            INSERT INTO offers VALUES(3207122276,'keeper'),(1748255856,'keeper');
            CREATE TABLE rewards(quest INTEGER,definition INTEGER,quantity INTEGER,PRIMARY KEY(quest,definition));
            INSERT INTO rewards VALUES(3207122276,7,1);
            CREATE TABLE families(base TEXT,tag TEXT,PRIMARY KEY(base,tag));
            INSERT INTO families VALUES('brown_bear','bear');
            CREATE TABLE standing(step INTEGER PRIMARY KEY,cost INTEGER);
            INSERT INTO standing VALUES(0,50),(1,100),(2,200);
            CREATE TABLE standing_territories(id INTEGER PRIMARY KEY);
            INSERT INTO standing_territories VALUES(4);
            CREATE TABLE mission_items(definition INTEGER PRIMARY KEY);
            INSERT INTO mission_items VALUES(8);
        )sql");
    }

    ~QuestFixture() {
        std::error_code ec;
        std::filesystem::remove_all(root,ec);
    }
};
