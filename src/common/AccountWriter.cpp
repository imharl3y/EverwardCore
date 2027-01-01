#include "common/AccountWriter.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <chrono>
#include <cstdlib>
#include <stdexcept>

#ifdef EVERWARD_MYSQL
#include <mysql.h>
#include <array>
#include <charconv>
#include <fstream>
#endif

namespace everward::auth {
namespace {
using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Query = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

void require(bool success) {
    if (!success) throw std::runtime_error("Account authorization failed");
}

Query prepare(sqlite3* db, std::string const& sql) {
    sqlite3_stmt* raw = nullptr;
    char const* tail = nullptr;
    auto rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, &tail);
    Query statement(raw, sqlite3_finalize);
    require(rc == SQLITE_OK && raw && tail == sql.data() + sql.size());
    return statement;
}

#ifdef EVERWARD_MYSQL
using Login = std::unique_ptr<MYSQL, decltype(&mysql_close)>;

// The login role lives in a separate operator-owned file. Do not pass its
// password to the world connection, shell, command line or game client.
struct LocalSettings {
    int port;
    std::string password;
};
LocalSettings readSettings(std::filesystem::path const& path, char const* schema, char const* role) {
    std::ifstream file(path, std::ios::binary);
    std::array<char, 8192> buffer{};
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    require(file.eof() && !file.bad() && file.gcount() > 0);
    std::string_view data(buffer.data(), static_cast<std::size_t>(file.gcount()));
    if (data.starts_with("\xef\xbb\xbf")) data.remove_prefix(3);
    require(data.find('\0') == data.npos);

    sqlite3* raw = nullptr;
    auto rc = sqlite3_open(":memory:", &raw);
    Connection parser(raw, sqlite3_close);
    require(rc == SQLITE_OK);
    auto query = prepare(raw, R"sql(
        SELECT json_extract(?1,'$.port'), json_extract(?1,'$.password')
        WHERE json_valid(?1) AND (SELECT count(*) FROM json_each(?1)) = 5
          AND json_extract(?1,'$.host') = '127.0.0.1'
          AND json_extract(?1,'$.database') = ?2
          AND json_extract(?1,'$.user') = ?3
          AND json_type(?1,'$.port') = 'integer' AND json_type(?1,'$.password') = 'text'
    )sql");
    require(sqlite3_bind_text(query.get(), 1, data.data(), static_cast<int>(data.size()), SQLITE_STATIC) == SQLITE_OK &&
            sqlite3_bind_text(query.get(), 2, schema, -1, SQLITE_STATIC)==SQLITE_OK &&
            sqlite3_bind_text(query.get(), 3, role, -1, SQLITE_STATIC)==SQLITE_OK &&
            sqlite3_step(query.get()) == SQLITE_ROW);
    auto number = sqlite3_column_int64(query.get(), 0);
    auto password = reinterpret_cast<char const*>(sqlite3_column_text(query.get(), 1));
    require(number > 0 && number <= 65535 && password && *password &&
            std::string_view(password).size() == static_cast<std::size_t>(sqlite3_column_bytes(query.get(), 1)));

    return {static_cast<int>(number),password};
}

Login loginConnection() {
    auto directory = std::getenv("EVERWARD_AUTH_DIRECTORY");
    auto host = std::getenv("EVERWARD_MYSQL_HOST");
    auto port = std::getenv("EVERWARD_MYSQL_PORT");
    require(directory && *directory && host && std::string_view(host) == "127.0.0.1" && port);
    auto settings=readSettings(std::filesystem::path(directory)/"auth.local.json","everward_auth","everward_login");
    require(std::to_string(settings.port)==port);
    Login connection(mysql_init(nullptr), mysql_close);
    unsigned timeout = 5;
    require(connection && mysql_options(connection.get(), MYSQL_OPT_CONNECT_TIMEOUT, &timeout) == 0 &&
            mysql_options(connection.get(), MYSQL_OPT_READ_TIMEOUT, &timeout) == 0 &&
            mysql_options(connection.get(), MYSQL_OPT_WRITE_TIMEOUT, &timeout) == 0 &&
            mysql_real_connect(connection.get(), host, "everward_login", settings.password.c_str(), "everward_auth",
                               static_cast<unsigned>(settings.port), nullptr, CLIENT_FOUND_ROWS));
    return connection;
}
#endif
} // namespace

#if defined(EVERWARD_MYSQL) && defined(EVERWARD_NATIVE_TRANSPORT)
std::filesystem::path loadLocalWorld(std::filesystem::path const& directory) {
    namespace fs=std::filesystem;
    require(fs::is_regular_file(directory/"domains.enabled"));
    auto world=readSettings(directory/"connection.local.json","everward_world","everward_world");
    auto login=readSettings(directory/"auth.local.json","everward_auth","everward_login");
    require(login.port==world.port);
    auto index=(directory/"index.sqlite").u8string();
    sqlite3* raw{};
    int status=sqlite3_open_v2(reinterpret_cast<char const*>(index.c_str()),&raw,SQLITE_OPEN_READONLY,nullptr);
    Connection db(raw,sqlite3_close);
    require(status==SQLITE_OK);
    auto slot=prepare(raw,"SELECT slot FROM active WHERE id=1");
    require(sqlite3_step(slot.get())==SQLITE_ROW && sqlite3_column_type(slot.get(),0)==SQLITE_INTEGER);
    auto id=sqlite3_column_int64(slot.get(),0);
    require((id==0 || id==1) && sqlite3_step(slot.get())==SQLITE_DONE);
    auto profile=directory/(id==0?"profile-0.sqlite":"profile-1.sqlite");
    require(fs::is_regular_file(profile));

    auto set=[](char const* name,std::string const& value) {
#ifdef _WIN32
        require(_putenv_s(name,value.c_str())==0);
#else
        require(setenv(name,value.c_str(),1)==0);
#endif
    };
    set("EVERWARD_MYSQL_HOST","127.0.0.1");
    set("EVERWARD_MYSQL_PORT",std::to_string(world.port));
    set("EVERWARD_MYSQL_DATABASE","everward_world");
    set("EVERWARD_MYSQL_USER","everward_world");
    set("EVERWARD_MYSQL_PASSWORD",world.password);
    set("EVERWARD_MYSQL_SPLIT","1");
    set("EVERWARD_AUTH_DIRECTORY",directory.string());
    // Confirm both local roles before publishing a login listener.
    auto connection=loginConnection();
    require(mysql_query(connection.get(),"SELECT account,playtime FROM account_policy LIMIT 0")==0);
    mysql_free_result(mysql_store_result(connection.get()));
    return fs::canonical(profile);
}
#endif

struct Writer::Impl {
    Connection sqlite{nullptr, sqlite3_close};
#ifdef EVERWARD_MYSQL
    Login login{nullptr, mysql_close};
#endif
    double time{};
    bool committed{};
};

Writer::Writer(std::filesystem::path const& accountsPath) : db_(std::make_unique<Impl>()) {
    if (auto split = std::getenv("EVERWARD_MYSQL_SPLIT"); split && std::string_view(split) == "1") {
#ifdef EVERWARD_MYSQL
        db_->login = loginConnection();
        exec("START TRANSACTION");
        require(query("SELECT id FROM account_writer WHERE id=1 FOR UPDATE") == Rows{{"1"}});
        auto rows = query("SELECT UNIX_TIMESTAMP(NOW(6))");
        require(rows.size() == 1 && rows[0].size() == 1);
        auto const& value = rows[0][0];
        auto end = value.data() + value.size();
        auto result = std::from_chars(value.data(), end, db_->time);
        require(result.ec == std::errc{} && result.ptr == end && db_->time > 0);
        return;
#else
        require(false);
#endif
    }
    std::error_code ec;
    require(accountsPath.native().find(std::filesystem::path::value_type{}) == accountsPath.native().npos &&
            std::filesystem::is_regular_file(accountsPath, ec));
    auto path = accountsPath.u8string();
    sqlite3* raw = nullptr;
    auto rc = sqlite3_open_v2(reinterpret_cast<char const*>(path.c_str()), &raw, SQLITE_OPEN_READWRITE, nullptr);
    db_->sqlite.reset(raw);
    require(rc == SQLITE_OK && sqlite3_busy_timeout(raw, 2000) == SQLITE_OK);
    exec("PRAGMA trusted_schema=OFF");
    exec("PRAGMA foreign_keys=ON");
    exec("BEGIN IMMEDIATE");
    db_->time = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Both drivers roll back any uncommitted transaction when the dedicated
// connection closes, including during constructor failure.
Writer::~Writer() = default;
bool Writer::mysql() const { return !db_->sqlite; }
double Writer::now() const { return db_->time; }

Writer::Rows Writer::query(std::string const& sql) const {
    require(!db_->committed && sql.find('\0') == sql.npos);
    Rows result;
#ifdef EVERWARD_MYSQL
    if (auto db = db_->login.get()) {
        require(mysql_query(db, sql.c_str()) == 0);
        std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> rows(mysql_store_result(db), mysql_free_result);
        require(rows != nullptr);
        while (auto row = mysql_fetch_row(rows.get())) {
            auto lengths = mysql_fetch_lengths(rows.get());
            require(lengths != nullptr);
            auto& fields = result.emplace_back();
            for (unsigned i = 0; i < mysql_num_fields(rows.get()); ++i)
                fields.emplace_back(row[i] ? row[i] : "", lengths[i]);
        }
        require(mysql_errno(db) == 0);
        return result;
    }
#endif
    auto statement = prepare(db_->sqlite.get(), sql);
    auto stmt = statement.get();
    require(sqlite3_stmt_readonly(stmt) != 0);
    for (;;) {
        auto rc = sqlite3_step(stmt);
        if (rc == SQLITE_DONE) return result;
        require(rc == SQLITE_ROW);
        auto& fields = result.emplace_back();
        for (int i = 0; i < sqlite3_column_count(stmt); ++i) {
            auto bytes = static_cast<char const*>(sqlite3_column_blob(stmt, i));
            auto size = sqlite3_column_bytes(stmt, i);
            require(bytes || size == 0);
            fields.emplace_back(bytes ? bytes : "", static_cast<std::size_t>(size));
        }
    }
}

std::uint64_t Writer::exec(std::string const& sql) const {
    require(!db_->committed && sql.find('\0') == sql.npos);
#ifdef EVERWARD_MYSQL
    if (auto db = db_->login.get()) {
        require(mysql_query(db, sql.c_str()) == 0 && mysql_field_count(db) == 0);
        return mysql_affected_rows(db);
    }
#endif
    auto statement = prepare(db_->sqlite.get(), sql);
    require(sqlite3_step(statement.get()) == SQLITE_DONE);
    return static_cast<std::uint64_t>(sqlite3_changes(db_->sqlite.get()));
}

void Writer::commit() {
    exec("COMMIT");
    db_->committed = true;
}

} // namespace everward::auth
