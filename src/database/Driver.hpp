#pragma once

#include "database/Database.hpp"
#include <stdexcept>
#include <variant>

namespace everward::db {

using Value = std::variant<std::int64_t, double, std::string>;
using Row = std::vector<Value>;
using Rows = std::vector<Row>;

struct Statement {
    virtual ~Statement() = default;
    virtual void execute(Row const& parameters) = 0;
};

struct Driver {
    virtual ~Driver() = default;
    // Only fixed statements and trusted migration files use direct SQL.
    virtual void exec(std::string const& sql) = 0;
    virtual Rows query(std::string const& sql) = 0;
    virtual std::unique_ptr<Statement> prepare(char const* sql) = 0;
    virtual void verifyOwnership() = 0;
    virtual bool mysql() const = 0;
    virtual void checkpoint(std::int64_t, std::int64_t, std::int64_t) {}
};

void checkTables(Rows const& tables);
std::unique_ptr<Driver> sqlite(std::filesystem::path const& file);
std::unique_ptr<Driver> mysql(MySqlOptions const& opts);

} // namespace everward::db
