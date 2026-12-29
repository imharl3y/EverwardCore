#include "database/Driver.hpp"

#ifdef EVERWARD_MYSQL
#include <mysql.h>
#include <charconv>
#include <cstring>

namespace everward::db {
namespace {

void check(MYSQL* mysql, bool failed) {
    if (failed) throw std::runtime_error("MySQL operation failed (" + std::to_string(mysql_errno(mysql)) + ")");
}

template <typename T>
T number(char const* begin, unsigned long size) {
    T value{};
    auto result = std::from_chars(begin, begin + size, value);
    if (result.ec != std::errc{} || result.ptr != begin + size)
        throw std::runtime_error("Invalid MySQL numeric field");
    return value;
}

class MySqlStatement final : public Statement {
    std::unique_ptr<MYSQL_STMT, decltype(&mysql_stmt_close)> stmt_;
    void ensure(bool failed) {
        if (failed) throw std::runtime_error("MySQL statement failed (" +
                                             std::to_string(mysql_stmt_errno(stmt_.get())) + ")");
    }
public:
    MySqlStatement(MYSQL* db, char const* sql) : stmt_(mysql_stmt_init(db), mysql_stmt_close) {
        if (!stmt_) throw std::bad_alloc();
        ensure(mysql_stmt_prepare(stmt_.get(), sql, static_cast<unsigned long>(std::strlen(sql))) != 0);
    }
    void execute(Row const& params) override {
        if (params.size() != mysql_stmt_param_count(stmt_.get()))
            throw std::logic_error("Incorrect MySQL parameter count");
        std::vector<MYSQL_BIND> binds(params.size());
        // The C API takes void* even for input values.
        for (std::size_t i = 0; i < params.size(); ++i) {
            auto& b = binds[i];
            if (auto n = std::get_if<std::int64_t>(&params[i])) {
                b.buffer_type = MYSQL_TYPE_LONGLONG;
                b.buffer = const_cast<std::int64_t*>(n);
            } else if (auto d = std::get_if<double>(&params[i])) {
                b.buffer_type = MYSQL_TYPE_DOUBLE;
                b.buffer = const_cast<double*>(d);
            } else {
                auto const& text = std::get<std::string>(params[i]);
                b.buffer_type = MYSQL_TYPE_STRING;
                b.buffer = const_cast<char*>(text.data());
                b.buffer_length = static_cast<unsigned long>(text.size());
            }
        }
        ensure(mysql_stmt_bind_param(stmt_.get(), binds.data()) != 0);
        ensure(mysql_stmt_execute(stmt_.get()) != 0);
    }
};

class MySql final : public Driver {
    std::unique_ptr<MYSQL, decltype(&mysql_close)> db_{mysql_init(nullptr), mysql_close};

public:
    explicit MySql(MySqlOptions const& opt) {
        if (!db_) throw std::bad_alloc();
        if (opt.database.empty() || opt.host.empty() || opt.user.empty() || opt.port == 0 || opt.port > 65535)
            throw std::invalid_argument("Invalid MySQL connection settings");
        auto* db = db_.get();
        unsigned timeout = 5;
        check(db, mysql_options(db, MYSQL_OPT_CONNECT_TIMEOUT, &timeout) != 0);
        check(db, !mysql_real_connect(db, opt.host.c_str(), opt.user.c_str(), opt.password.c_str(),
                                      opt.database.c_str(), opt.port, nullptr, 0));
        check(db, mysql_set_character_set(db, "utf8mb4") != 0);
        exec("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ");
        exec("SET SESSION sql_mode = 'STRICT_ALL_TABLES'");
        verifyOwnership();
    }
    bool mysql() const override { return true; }
    void verifyOwnership() override {
        checkTables(query("SHOW TABLES"));
        if (!query("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() "
                   "AND (ENGINE IS NULL OR ENGINE <> 'InnoDB')").empty() ||
            !query("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE()").empty())
            throw std::runtime_error("Expected a dedicated InnoDB schema without triggers");
    }
    void exec(std::string const& sql) override {
        check(db_.get(), mysql_query(db_.get(), sql.c_str()) != 0);
    }
    Rows query(std::string const& sql) override {
        exec(sql);
        std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)> results(mysql_store_result(db_.get()), mysql_free_result);
        if (!results) throw std::runtime_error("MySQL query returned no result set");
        auto fields = mysql_fetch_fields(results.get());
        Rows rows;
        while (auto data = mysql_fetch_row(results.get())) {
            auto sizes = mysql_fetch_lengths(results.get());
            auto& row = rows.emplace_back();
            for (unsigned i = 0; i < mysql_num_fields(results.get()); ++i) {
                if (!data[i]) throw std::runtime_error("Unexpected MySQL NULL");
                switch (fields[i].type) {
                case MYSQL_TYPE_LONG:
                case MYSQL_TYPE_LONGLONG: row.emplace_back(number<std::int64_t>(data[i], sizes[i])); break;
                case MYSQL_TYPE_DOUBLE: row.emplace_back(number<double>(data[i], sizes[i])); break;
                default: row.emplace_back(std::string(data[i], sizes[i])); break;
                }
            }
        }
        check(db_.get(), mysql_errno(db_.get()) != 0);
        return rows;
    }
    std::unique_ptr<Statement> prepare(char const* sql) override {
        return std::make_unique<MySqlStatement>(db_.get(), sql);
    }
};

} // namespace

std::unique_ptr<Driver> mysql(MySqlOptions const& opts) {
    return std::make_unique<MySql>(opts);
}

} // namespace everward::db
#else
namespace everward::db {
std::unique_ptr<Driver> mysql(MySqlOptions const&) {
    throw std::runtime_error("MySQL support was not built");
}
} // namespace everward::db
#endif
