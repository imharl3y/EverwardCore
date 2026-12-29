#include "database/Driver.hpp"
#if defined(EVERWARD_WINSQLITE)
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <limits>

namespace everward::db {
namespace {

void check(sqlite3* connection, int code) {
    if (code != SQLITE_OK)
        throw std::runtime_error(std::string("SQLite: ") +
                                 (connection ? sqlite3_errmsg(connection) : "open failed"));
}

using Handle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Handle openFile(std::string const& path, int flags) {
    sqlite3* raw = nullptr;
    int result = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    Handle connection(raw, sqlite3_close);
    check(raw, result);
    check(raw, sqlite3_busy_timeout(raw, 5000));
    return connection;
}

class SqliteStatement final : public Statement {
    sqlite3* db_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, sqlite3_finalize};

public:
    SqliteStatement(sqlite3* db, char const* text) : db_(db) {
        sqlite3_stmt* raw = nullptr;
        check(db_, sqlite3_prepare_v2(db_, text, -1, &raw, nullptr));
        stmt_.reset(raw);
    }

    void execute(Row const& params) override {
        auto* stmt = stmt_.get();
        if (params.size() != static_cast<std::size_t>(sqlite3_bind_parameter_count(stmt)))
            throw std::logic_error("Incorrect SQLite parameter count");
        check(db_, sqlite3_reset(stmt));
        int index = 1;
        for (auto const& param : params) {
            if (auto n = std::get_if<std::int64_t>(&param))
                check(db_, sqlite3_bind_int64(stmt, index, *n));
            else if (auto d = std::get_if<double>(&param))
                check(db_, sqlite3_bind_double(stmt, index, *d));
            else {
                auto const& s = std::get<std::string>(param);
                if (s.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()))
                    throw std::length_error("Oversized SQLite value");
                check(db_, sqlite3_bind_text(stmt, index, s.data(), static_cast<int>(s.size()), SQLITE_TRANSIENT));
            }
            ++index;
        }
        int code = sqlite3_step(stmt);
        if (code != SQLITE_DONE) check(db_, code);
    }

    Rows read() {
        auto* stmt = stmt_.get();
        Rows rows;
        int code;
        while ((code = sqlite3_step(stmt)) == SQLITE_ROW) {
            auto& row = rows.emplace_back();
            for (int i = 0; i < sqlite3_column_count(stmt); ++i) {
                switch (sqlite3_column_type(stmt, i)) {
                case SQLITE_INTEGER: row.emplace_back(static_cast<std::int64_t>(sqlite3_column_int64(stmt, i))); break;
                case SQLITE_FLOAT: row.emplace_back(sqlite3_column_double(stmt, i)); break;
                case SQLITE_TEXT: {
                    auto text = reinterpret_cast<char const*>(sqlite3_column_text(stmt, i));
                    if (!text) throw std::bad_alloc();
                    row.emplace_back(std::string(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, i))));
                    break;
                }
                default: throw std::runtime_error("Unexpected SQLite column type");
                }
            }
        }
        if (code != SQLITE_DONE) check(db_, code);
        return rows;
    }
};

class Sqlite final : public Driver {
    Handle db_{nullptr, sqlite3_close};

public:
    explicit Sqlite(std::filesystem::path const& file) {
        if (file.empty()) throw std::invalid_argument("Empty database path");
        auto bytes = file.u8string();
        std::string name(bytes.begin(), bytes.end());
        if (name.find('\0') != std::string::npos) throw std::invalid_argument("Invalid database path");
        if (name != ":memory:" && std::filesystem::exists(file)) {
            if (!std::filesystem::is_regular_file(file)) throw std::runtime_error("Expected SQLite file");
            db_ = openFile(name, SQLITE_OPEN_READONLY);
            verifyOwnership();
            db_.reset();
        }
        db_ = openFile(name, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        exec("PRAGMA synchronous = FULL");
        exec("PRAGMA foreign_keys = ON");
    }

    bool mysql() const override { return false; }
    void verifyOwnership() override {
        checkTables(query("SELECT name FROM sqlite_master WHERE name NOT GLOB 'sqlite_*'"));
    }
    void exec(std::string const& sql) override {
        check(db_.get(), sqlite3_exec(db_.get(), sql.c_str(), nullptr, nullptr, nullptr));
    }
    Rows query(std::string const& sql) override {
        return SqliteStatement(db_.get(), sql.c_str()).read();
    }
    std::unique_ptr<Statement> prepare(char const* sql) override {
        return std::make_unique<SqliteStatement>(db_.get(), sql);
    }
};

} // namespace

std::unique_ptr<Driver> sqlite(std::filesystem::path const& file) {
    return std::make_unique<Sqlite>(file);
}

} // namespace everward::db
