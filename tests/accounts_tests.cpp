#include "common/Accounts.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <random>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
constexpr std::string_view first = "unit-test-manual-sign-in";
constexpr std::string_view second = "unit-test-second-account";

void check(bool pass) {
    if (!pass) throw std::runtime_error("Account test assertion failed");
}

void refused(auto&& call) {
    try { call(); }
    catch (std::runtime_error const& ex) {
        check(std::string_view(ex.what()) == "Account authorization failed");
        return;
    }
    throw std::runtime_error("An unauthorized account request succeeded");
}

struct Fixture {
    fs::path folder = fs::temp_directory_path() / ("ew-accounts-" + std::to_string(std::random_device{}()));
    fs::path file = folder / "accounts.sqlite";
    Fixture() { check(fs::create_directory(folder)); }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(folder, ec);
    }

    void sql(char const* statement) {
        auto path = file.u8string();
        sqlite3* raw = nullptr;
        auto rc = sqlite3_open(reinterpret_cast<char const*>(path.c_str()), &raw);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        check(rc == SQLITE_OK);
        check(sqlite3_exec(raw, statement, nullptr, nullptr, nullptr) == SQLITE_OK);
    }

    std::string bytes() const {
        std::ifstream in(file, std::ios::binary);
        check(in.good());
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

void run() {
    Fixture store;
    everward::Accounts accounts(store.file);
    auto login = [&] { (void)accounts.authenticate(first); };
    auto admin = [&] { (void)accounts.authenticate(first, true); };
    auto host = [&] { accounts.requireOwner("local"); };
    refused(login);
    refused(host);
    check(!fs::exists(store.file));
    // Deliberately omit key constraints so malformed databases can be tested.
    // The two digests are from hashlib.sha256 of the synthetic strings above.
    store.sql(R"sql(
        CREATE TABLE accounts(id INTEGER, name TEXT, owner TEXT COLLATE NOCASE, created_at INTEGER);
        CREATE TABLE account_policy(account INTEGER, rank INTEGER, banned INTEGER, suspended_until INTEGER);
        CREATE TABLE tokens(hash BLOB, account INTEGER, expires_at INTEGER);
        INSERT INTO accounts VALUES (1,'Host','local',1700000001),(2,'User','p_012345678901234567890123456789',1700000002);
        INSERT INTO account_policy VALUES (1,3,0,NULL),(2,0,0,NULL);
        INSERT INTO tokens VALUES
            (X'79cf1a16efe50c84a1ff28b0a3b6a84d3461b3d851b8757f3bdb7c94e27517e4',1,unixepoch()+3600),
            (X'3e4bd48eb1539dea3e9c03e49e46f000ab8fbd3b4e0f0f355a3249161b9a47b7',2,unixepoch()+3600);
    )sql");
    auto before = store.bytes();
    host();
    check(accounts.binding("local") == "1:1700000001");
    accounts.requireOwner("p_012345678901234567890123456789");
    refused([&] { accounts.requireOwner("LOCAL"); });
    refused([&] { accounts.requireOwner("Host"); });
    refused([&] { accounts.requireOwner(""); });
    refused([&] { accounts.requireOwner("missing"); });
    check(accounts.authenticate(first, true) == "local");
    check(accounts.authenticate(second) == "p_012345678901234567890123456789");
    refused([&] { (void)accounts.authenticate(second, true); });
    refused([&] { (void)accounts.authenticate("unrecognized"); });
    refused([&] { (void)accounts.authenticate(""); });
    refused([&] { (void)accounts.authenticate(std::string(first) + '\0'); });
    refused([&] { (void)accounts.authenticate(std::string(257, 'x')); });
    check(store.bytes() == before);

    store.sql("UPDATE account_policy SET rank=2 WHERE account=1");
    login();
    refused(admin);
    store.sql("UPDATE account_policy SET rank=3,banned=1 WHERE account=1");
    refused(login);
    refused(admin);
    host();
    check(accounts.binding("local") == "1:1700000001");
    store.sql("UPDATE account_policy SET banned=0,suspended_until=unixepoch()+120 WHERE account=1");
    refused(login);
    host();
    store.sql("UPDATE account_policy SET suspended_until=unixepoch() WHERE account=1");
    admin();
    store.sql("UPDATE tokens SET expires_at=unixepoch() WHERE account=1");
    refused(login);
    store.sql("UPDATE tokens SET expires_at='invalid' WHERE account=1");
    refused(login);
    store.sql("UPDATE tokens SET expires_at=unixepoch()+1000 WHERE account=1");
    login();

    store.sql("UPDATE accounts SET created_at=1700000099 WHERE id=1");
    check(accounts.binding("local") == "1:1700000099");
    store.sql("UPDATE accounts SET created_at='bad' WHERE id=1");
    refused(host);
    store.sql("UPDATE accounts SET created_at=-1 WHERE id=1");
    refused(host);
    store.sql("UPDATE accounts SET created_at=1700000001 WHERE id=1; INSERT INTO accounts VALUES(1,'Alias','alias',0)");
    refused(host);
    refused(login);
    store.sql("DELETE FROM accounts WHERE owner='alias'; INSERT INTO accounts VALUES(3,'Other','local',0)");
    refused(host);
    refused(login);
    store.sql("DELETE FROM accounts WHERE id=3; INSERT INTO tokens SELECT hash,2,0 FROM tokens WHERE account=1");
    refused(login);
    store.sql("DELETE FROM tokens WHERE expires_at=0; UPDATE accounts SET owner='bad owner' WHERE id=1");
    refused(login);
    store.sql("UPDATE accounts SET owner='local' WHERE id=1; DELETE FROM account_policy WHERE account=1");
    refused(login);
    host();
    store.sql("INSERT INTO account_policy VALUES (1,3,0,NULL); DELETE FROM tokens WHERE account=1");
    refused(login);
    check(accounts.authenticate(second) == "p_012345678901234567890123456789");
    store.sql("DROP TABLE tokens");
    refused(login);
}
} // namespace

int main() {
    try {
        run();
        std::cout << "Read-only owner, account policy, revocation and session tests passed\n";
    } catch (std::exception const& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
