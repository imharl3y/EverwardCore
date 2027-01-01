#include "database/Driver.hpp"

#ifdef EVERWARD_MYSQL
#include <mysql.h>
#include <charconv>
#include <cstring>
#include <cstdlib>
#include <set>

namespace everward::db {
MySqlThread::MySqlThread() {
    if (!mysql_thread_safe() || mysql_thread_init())
        throw std::runtime_error("MySQL worker initialization failed");
}

MySqlThread::~MySqlThread() { mysql_thread_end(); }

namespace {
// The driver only receives repository SQL. Values still go through binds.
// Keep the original migration files byte-identical for existing installations.
std::set<std::string> const characters{
    "everward_characters","everward_items","everward_mastery","everward_vitals","everward_cooldowns",
    "everward_trades","everward_recipes","everward_storage","everward_journals","everward_quests",
    "everward_quest_tasks","everward_achievements","everward_standing","everward_extensions"
};

std::string route(std::string const& sql,bool worldDocuments) {
    std::string result;
    for (std::size_t i=0; i<sql.size();) {
        auto c=sql[i];
        if (c=='\'' || c=='"' || c=='`') {
            auto end=sql.find(c,i+1);
            if (end==sql.npos) throw std::runtime_error("Unterminated SQL literal");
            result.append(sql,i,end+1-i);
            i=end+1;
        } else if (sql.compare(i,9,"everward_")==0) {
            auto end=sql.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789",i);
            auto table=sql.substr(i,end-i);
            if (characters.contains(table) && !(worldDocuments && table=="everward_extensions"))
                result+="everward_characters.";
            result+=table;
            i+=table.size();
        } else result+=sql[i++];
    }
    return result;
}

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
    bool split_{};
    bool worldDocuments_{};

public:
    explicit MySql(MySqlOptions const& opt) {
        if (auto flag=std::getenv("EVERWARD_MYSQL_SPLIT"); flag && std::string_view(flag)=="1") {
            if (opt.database!="everward_world") throw std::runtime_error("Unexpected split database");
            split_=true;
        }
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
    bool hasExtensions() override {
        auto tables=query(split_ && !worldDocuments_ ? "SHOW TABLES FROM `everward_characters`" : "SHOW TABLES");
        for (auto const& row:tables)
            if (std::get<std::string>(row.at(0))=="everward_extensions") return true;
        return false;
    }
    void verifyOwnership() override {
        auto tables=query("SHOW TABLES");
        if (split_) {
            // The original split tool moves a fixed set of tables. Keep an
            // existing document table in place, never create two writers.
            worldDocuments_=false;
            for (auto const& row:tables) {
                auto const& table=std::get<std::string>(row[0]);
                if (table=="everward_extensions") worldDocuments_=true;
                else if (characters.contains(table))
                    throw std::runtime_error("Migrate character data before enabling split mode");
            }
            auto other=query("SHOW TABLES FROM `everward_characters`");
            for (auto const& row:other)
                if (!characters.contains(std::get<std::string>(row[0])) ||
                    (worldDocuments_ && std::get<std::string>(row[0])=="everward_extensions"))
                    throw std::runtime_error("Unexpected table in character schema");
            tables.insert(tables.end(),other.begin(),other.end());
            if (!query("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA='everward_characters' "
                       "AND (ENGINE IS NULL OR ENGINE <> 'InnoDB')").empty() ||
                !query("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA='everward_characters'").empty())
                throw std::runtime_error("Unexpected character storage");
            // The split writer inserts a checkpoint receipt in the very same
            // transaction. Refuse a missing or nontransactional log before
            // saving. The writer has INSERT only, so inspect metadata.
            if (query("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA='everward_logs' "
                      "AND TABLE_NAME='checkpoints' AND ENGINE='InnoDB'").size()!=1)
                throw std::runtime_error("Expected an InnoDB checkpoint log in everward_logs");
        }
        checkTables(tables);
        if (!query("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() "
                   "AND (ENGINE IS NULL OR ENGINE <> 'InnoDB')").empty() ||
            !query("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = DATABASE()").empty())
            throw std::runtime_error("Expected a dedicated InnoDB schema without triggers");
    }
    void exec(std::string const& sql) override {
        auto statement = split_ ? route(sql,worldDocuments_) : sql;
        check(db_.get(), mysql_query(db_.get(), statement.c_str()) != 0);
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
        auto statement = split_ ? route(sql,worldDocuments_) : std::string(sql);
        return std::make_unique<MySqlStatement>(db_.get(), statement.c_str());
    }
    void checkpoint(std::int64_t tick,std::int64_t revision,std::int64_t count) override {
        if (split_) prepare("INSERT INTO everward_logs.checkpoints(tick,revision,entities) VALUES (?,?,?)")
                       ->execute({tick,revision,count});
    }
};

} // namespace

std::unique_ptr<Driver> mysql(MySqlOptions const& opts) {
    return std::make_unique<MySql>(opts);
}

} // namespace everward::db
#else
namespace everward::db {
MySqlThread::MySqlThread() { throw std::runtime_error("MySQL support was not built"); }
MySqlThread::~MySqlThread() = default;

std::unique_ptr<Driver> mysql(MySqlOptions const&) {
    throw std::runtime_error("MySQL support was not built");
}
} // namespace everward::db
#endif
