#include "worldserver/PreviewTravel.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <memory>
#include <stdexcept>

int main() {
    auto check = [](bool pass) {
        if (!pass) throw std::runtime_error("Preview travel check failed");
    };
    sqlite3* db{};
    check(sqlite3_open(":memory:",&db)==SQLITE_OK);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> connection(db,sqlite3_close);
    auto run = [&](char const* sql) { check(sqlite3_exec(db,sql,nullptr,nullptr,nullptr)==SQLITE_OK); };
    run(R"sql(
        CREATE TABLE characters(id,updated_at TEXT NOT NULL);
        INSERT INTO characters VALUES(7,CURRENT_TIMESTAMP);
        CREATE TABLE everward_preview(cid,version);
        INSERT INTO everward_preview VALUES(7,6);
        CREATE TABLE character_state(character_id,system,data,updated_at TEXT NOT NULL,PRIMARY KEY(character_id,system));
        BEGIN IMMEDIATE;
    )sql");
    using everward::previewTravel;
    auto read = [&]{return previewTravel(db,7,125,"home","null","");};
    check(read()==R"({"version":1,"inn":null,"camp":null,"recalled":null,"now":125,"recall_every":27000})");
    check(sqlite3_total_changes(db)==2);
    check(!previewTravel(db,8,125,"home","null",""));
    check(!previewTravel(db,7,125,"home","text",""));
    run(R"sql(
        INSERT INTO character_state VALUES(7,'home','{"version":1,
        "inn":{"name":"Inn","position":[3,4,5],"ref":"a123456789abcdef0123456789abcdef","tick":1},
        "camp":{"at":[3,4,6],"position":[3,4,5],"ref":"b123456789abcdef0123456789abcdef","tick":3},
        "recalled":7}',CURRENT_TIMESTAMP);
    )sql");
    auto saved=read();
    check(saved && saved->contains(R"("name":"Inn")") && saved->contains(R"("at":[3,4,6])"));
    run("UPDATE character_state SET data=json_set(data,'$.camp.at[0]',json('true'))");
    check(!read());
    auto discover = [&](std::string_view payload){return previewTravel(db,7,126,"discover","object",payload);};
    constexpr auto data=R"({"ref":"AA3456789abcdef0123456789abcdef0","other":"b123456789abcdef0123456789abcdef","territory":65535,"value":4294967295})";
    check(discover(data)==R"({"new":true,"discovered":1})");
    int changes = sqlite3_total_changes(db);
    check(discover(data)==R"({"new":false,"discovered":1})");
    check(!discover(R"({"ref":"AA3456789abcdef0123456789abcdef0","other":"b123456789abcdef0123456789abcdef","territory":65536,"value":1})"));
    check(!discover(R"({"ref":"AA3456789abcdef0123456789abcdef0","other":"b123456789abcdef0123456789abcdef","territory":false,"value":1})"));
    check(!discover(R"({"ref":"AA3456789abcdef0123456789abcdefZ","other":"b123456789abcdef0123456789abcdef","territory":1,"value":1})"));
    check(!discover("{"));
    check(changes==sqlite3_total_changes(db));
    run("ROLLBACK");
    check(!discover(data));
    run("BEGIN IMMEDIATE");
    check(discover(data)==R"({"new":true,"discovered":1})");
    run("ROLLBACK");
}
