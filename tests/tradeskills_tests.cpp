#include "game/TradeSkills.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

using namespace everward;
namespace fs = std::filesystem;

namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("Trade skill test failed");
}
void rejects(auto action) {
    try { action(); }
    catch (std::invalid_argument const&) { return; }
    throw std::runtime_error("Invalid trade state accepted");
}

struct Fixture {
    fs::path path = fs::temp_directory_path()/newUuid();
    void execute(char const* sql) const {
        auto file = (path/"trades.sqlite").u8string();
        sqlite3* raw{};
        int rc = sqlite3_open(reinterpret_cast<char const*>(file.c_str()),&raw);
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        require(rc == SQLITE_OK && sqlite3_exec(raw,sql,nullptr,nullptr,nullptr) == SQLITE_OK);
    }
    Fixture() {
        require(fs::create_directory(path));
        execute(R"(
            CREATE TABLE skills(id INTEGER PRIMARY KEY,name,cap,post,cost);
            INSERT INTO skills VALUES(123,'Digging',2,4000000000,40);
            CREATE TABLE ranks(skill,step,cost,reward,PRIMARY KEY(skill,step));
            INSERT INTO ranks VALUES(123,0,10,2),(123,1,30,7);
            CREATE TABLE events(name TEXT PRIMARY KEY,xp);
            INSERT INTO events VALUES('Find',4);
        )");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(path,ec);
    }
};
} // namespace

int main(int argc, char** argv) {
    Fixture f;
    TradeSkills rules(f.path);
    constexpr std::uint32_t post = 4'000'000'000u;
    require(rules.name(123) == "Digging" && rules.known(post) && !rules.known(999));
    require(rules.name(999).empty() && rules.event("Find") == 4 && rules.event("Other") == 0);
    Character c;
    require(rules.award(c,123,0) == 0 && c.trades.empty());
    rejects([&]{ rules.award(c,123,-1); });
    rejects([&]{ rules.award(c,999,2); });
    c.trades[post] = {3,10};
    rules.validate(c);
    require(rules.award(c,123,9) == 0 && c.trades.at(123) == TradeProgress{0,9});
    require(rules.award(c,123,33) == 9 && c.trades.at(123) == TradeProgress{2,2});
    require(c.trades.at(post) == TradeProgress{3,10} && c.xp == 0);
    require(rules.award(c,123,70) == 0 && c.trades.at(post) == TradeProgress{5,0});
    require(rules.award(c,post,41) == 0 && c.trades.at(post) == TradeProgress{6,1});
    auto before = c;
    rejects([&]{ rules.award(c,123,std::numeric_limits<std::int64_t>::max()); });
    rejects([&]{ rules.award(c,123,100000000000LL); });
    require(c == before);
    for (auto p : {TradeProgress{-1,0},TradeProgress{3,0},TradeProgress{0,10},TradeProgress{1,-1}}) {
        c.trades[123] = p;
        rejects([&]{ rules.validate(c); });
    }
    c = before;
    c.trades[post] = {0,40};
    rejects([&]{ rules.validate(c); });
    f.execute("DELETE FROM ranks WHERE step=0");
    rejects([&]{ TradeSkills broken(f.path); });
    if (argc == 2) {
        TradeSkills data(argv[1]);
        for (auto s : {"Mining","Fishing","Logging","Harvesting","Skinning","Smelting"}) {
            require(data.name(tradeKey(s)) == s);
            require(data.known(tradeKey(std::string(s)+"_postcap")));
        }
    }
    std::cout << "Trade skill tests passed\n";
}
