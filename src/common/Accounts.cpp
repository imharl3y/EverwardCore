#include "common/Accounts.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#endif

#include <array>
#include <chrono>
#include <memory>
#include <stdexcept>

namespace everward {
namespace {
using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Query = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using Digest = std::array<unsigned char, 32>;

void require(bool ok) {
    if (!ok) throw std::runtime_error("Account authorization failed");
}

bool identifier(std::string_view value, std::size_t limit) {
    constexpr auto allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    return !value.empty() && value.size() <= limit && value.find_first_not_of(allowed) == value.npos;
}

Digest digest(std::string_view token) {
    // The service issues URL-safe tokens and stores SHA-256 of their UTF-8 bytes.
    require(identifier(token, 256));
    Digest result{};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE provider{};
    require(BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0);
    auto status = BCryptHash(provider, nullptr, 0,
                             reinterpret_cast<PUCHAR>(const_cast<char*>(token.data())),
                             static_cast<ULONG>(token.size()), result.data(), static_cast<ULONG>(result.size()));
    BCryptCloseAlgorithmProvider(provider, 0);
    require(status == 0);
#else
    unsigned int length = 0;
    require(EVP_Digest(token.data(), token.size(), result.data(), &length, EVP_sha256(), nullptr) == 1 &&
            length == result.size());
#endif
    return result;
}

Connection readOnly(std::filesystem::path const& path) {
    std::error_code ec;
    require(std::filesystem::is_regular_file(path, ec));
    auto name = path.u8string();
    sqlite3* raw = nullptr;
    auto rc = sqlite3_open_v2(reinterpret_cast<char const*>(name.c_str()), &raw, SQLITE_OPEN_READONLY, nullptr);
    Connection db(raw, sqlite3_close);
    require(rc == SQLITE_OK && sqlite3_busy_timeout(raw, 200) == SQLITE_OK &&
            sqlite3_exec(raw, "PRAGMA trusted_schema=OFF", nullptr, nullptr, nullptr) == SQLITE_OK);
    return db;
}

Query prepare(Connection const& db, char const* sql) {
    sqlite3_stmt* raw = nullptr;
    int rc = sqlite3_prepare_v2(db.get(), sql, -1, &raw, nullptr);
    Query stmt(raw, sqlite3_finalize);
    require(rc == SQLITE_OK);
    return stmt;
}
} // namespace

Accounts::Accounts(std::filesystem::path const& path) {
    require(!path.empty() && path.native().find(std::filesystem::path::value_type{}) == path.native().npos);
    path_ = std::filesystem::absolute(path);
}

void Accounts::requireOwner(std::string const& owner) const {
    (void)binding(owner);
}

bool Accounts::leased(std::string_view sessionToken, std::string_view lease, int minimumRank) const {
    if (!identifier(lease,256)) return false;
    auto tokenHash = digest(sessionToken), leaseHash = digest(lease);
    auto db = readOnly(path_);
    auto query = prepare(db, R"sql(
        SELECT g.expires_at FROM game_leases g JOIN tokens t ON g.token=t.hash AND g.account=t.account
          JOIN account_policy p ON p.account=t.account
        WHERE g.token=?1 AND g.lease=?2 AND typeof(g.expires_at) IN ('real','integer')
          AND typeof(p.rank)='integer' AND p.rank BETWEEN ?3 AND 3 AND p.banned=0
          AND (p.suspended_until IS NULL OR p.suspended_until<=unixepoch())
          AND t.expires_at>unixepoch() LIMIT 2
    )sql");
    auto stmt = query.get();
    require(sqlite3_bind_blob(stmt,1,tokenHash.data(),32,SQLITE_TRANSIENT)==SQLITE_OK &&
            sqlite3_bind_blob(stmt,2,leaseHash.data(),32,SQLITE_TRANSIENT)==SQLITE_OK &&
            sqlite3_bind_int(stmt,3,minimumRank)==SQLITE_OK);
    auto result = sqlite3_step(stmt);
    if (result == SQLITE_DONE) return false;
    require(result == SQLITE_ROW);
    auto now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    return sqlite3_column_double(stmt,0)>now && sqlite3_step(stmt)==SQLITE_DONE;
}

std::string Accounts::binding(std::string const& owner) const {
    require(identifier(owner, 32));
    auto db = readOnly(path_);
    auto row = prepare(db, R"sql(
        SELECT a.id, a.created_at, (SELECT count(*) FROM accounts AS x WHERE x.id=a.id)
        FROM accounts AS a
        WHERE typeof(a.owner)='text' AND a.owner COLLATE BINARY = ?1
        LIMIT 2
    )sql");
    auto* stmt = row.get();
    require(sqlite3_bind_text(stmt, 1, owner.data(), static_cast<int>(owner.size()), SQLITE_TRANSIENT) == SQLITE_OK);
    require(sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) == SQLITE_INTEGER &&
            sqlite3_column_type(stmt, 1) == SQLITE_INTEGER && sqlite3_column_int64(stmt, 2) == 1);
    auto id = sqlite3_column_int64(stmt, 0);
    auto created = sqlite3_column_int64(stmt, 1);
    require(id > 0 && created >= 0 && sqlite3_step(stmt) == SQLITE_DONE);
    return std::to_string(id) + ":" + std::to_string(created);
}

std::string Accounts::authenticate(std::string_view sessionToken, bool requireAdmin) const {
    auto hash = digest(sessionToken);
    // One fresh snapshot per check, so a revocation or policy change takes
    // effect on the next call. Join before filtering to reject ambiguous rows.
    auto db = readOnly(path_);
    auto row = prepare(db, R"sql(
        SELECT a.owner,
            typeof(a.id)='integer' AND a.id > 0 AND typeof(t.account)='integer'
            AND typeof(t.expires_at)='integer' AND t.expires_at > unixepoch()
            AND typeof(p.account)='integer' AND typeof(p.banned)='integer' AND p.banned=0
            AND (p.suspended_until IS NULL OR
                 (typeof(p.suspended_until)='integer' AND p.suspended_until <= unixepoch()))
            AND typeof(p.rank)='integer' AND p.rank BETWEEN 0 AND 3 AND (?2=0 OR p.rank=3)
            AND (SELECT count(*) FROM accounts AS x WHERE x.owner COLLATE BINARY=a.owner)=1
        FROM tokens AS t LEFT JOIN accounts AS a ON a.id=t.account
        LEFT JOIN account_policy AS p ON p.account=a.id
        WHERE t.hash=?1 LIMIT 2
    )sql");
    auto* stmt = row.get();
    require(sqlite3_bind_blob(stmt, 1, hash.data(), static_cast<int>(hash.size()), SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_int(stmt, 2, requireAdmin ? 1 : 0) == SQLITE_OK);
    require(sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 1) == 1 &&
            sqlite3_column_type(stmt, 0) == SQLITE_TEXT);
    auto* text = reinterpret_cast<char const*>(sqlite3_column_text(stmt, 0));
    int size = sqlite3_column_bytes(stmt, 0);
    require(text && size > 0 && size <= 32);
    std::string owner(text, static_cast<std::size_t>(size));
    require(identifier(owner, 32) && sqlite3_step(stmt) == SQLITE_DONE);
    return owner;
}

} // namespace everward
