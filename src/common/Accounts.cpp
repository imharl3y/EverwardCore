#include "common/Accounts.hpp"
#include "common/AccountWriter.hpp"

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
#include <openssl/rand.h>
#endif

#include <array>
#include <charconv>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <cstdlib>
#ifdef EVERWARD_MYSQL
#include <mysql.h>
#endif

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

Digest hashBytes(std::string_view token) {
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

Digest digest(std::string_view token) {
    // The service issues URL-safe tokens and stores SHA-256 of their UTF-8 bytes.
    require(identifier(token, 256));
    return hashBytes(token);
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

#ifdef EVERWARD_MYSQL
// One connection per simulation thread, using autocommit so a policy
// change is visible on the next check. The world role cannot read salts
// or password hashes. All token material stays in digest form in SQL.
std::string hex(Digest const& bytes) {
    return auth::hex({reinterpret_cast<char const*>(bytes.data()), bytes.size()});
}

std::string lookup(std::string const& sql) {
    thread_local std::unique_ptr<MYSQL,decltype(&mysql_close)> connection(nullptr,mysql_close);
    if (!connection) {
        auto setting=[](char const* key) {
            auto value=std::getenv(key);
            require(value && *value);
            return value;
        };
        std::unique_ptr<MYSQL,decltype(&mysql_close)> local(mysql_init(nullptr),mysql_close);
        auto port=std::stoul(setting("EVERWARD_MYSQL_PORT"));
        unsigned seconds=4;
        require(local && port>0 && port<=65535 &&
            mysql_options(local.get(),MYSQL_OPT_CONNECT_TIMEOUT,&seconds)==0 &&
            mysql_real_connect(local.get(),setting("EVERWARD_MYSQL_HOST"),setting("EVERWARD_MYSQL_USER"),
                setting("EVERWARD_MYSQL_PASSWORD"),"everward_auth",static_cast<unsigned>(port),nullptr,0));
        connection=std::move(local);
    }
    require(mysql_query(connection.get(),sql.c_str())==0);
    std::unique_ptr<MYSQL_RES,decltype(&mysql_free_result)> rows(mysql_store_result(connection.get()),mysql_free_result);
    require(rows && mysql_num_fields(rows.get())==1 && mysql_num_rows(rows.get())<=1);
    auto row=mysql_fetch_row(rows.get());
    return row && row[0] ? row[0] : "";
}

constexpr auto active=" AND p.banned=0 AND (p.suspended_until IS NULL OR p.suspended_until<=UNIX_TIMESTAMP()) "
                      "AND t.expires_at>UNIX_TIMESTAMP() AND p.rank BETWEEN 0 AND 3";
#endif

// All token values in SQL are fixed-size hex digests. The login writer
// serializes with the launcher and policy editor across processes.
std::string leaseKey(std::string_view token, std::string_view lease) {
    return "token=X'" + auth::digestHex(token) + "' AND lease=X'" + auth::digestHex(lease) + "'";
}

std::string activeAccount(auth::Writer const& db, std::string_view token) {
    auto hash = "X'" + auth::digestHex(token) + "'";
    auto now = std::to_string(db.now());
    auto sql = "SELECT a.id,a.owner FROM accounts a JOIN tokens t ON t.account=a.id "
               "JOIN account_policy p ON p.account=a.id WHERE t.hash=" + hash +
               " AND a.id>0 AND t.expires_at>" + now + " AND p.banned=0 AND p.rank BETWEEN 0 AND 3 "
               "AND (p.suspended_until IS NULL OR p.suspended_until<=" + now + ")";
    if (!db.mysql()) {
        sql += " AND typeof(a.id)='integer' AND typeof(a.owner)='text' AND typeof(t.account)='integer'"
               " AND typeof(t.expires_at)='integer' AND typeof(p.account)='integer'"
               " AND typeof(p.banned)='integer' AND typeof(p.rank)='integer'"
               " AND typeof(p.suspended_until) IN ('null','integer')"
               " AND (SELECT count(*) FROM tokens WHERE hash=" + hash + ")=1"
               " AND (SELECT count(*) FROM accounts WHERE id=a.id)=1"
               " AND (SELECT count(*) FROM accounts WHERE owner COLLATE BINARY=a.owner)=1"
               " AND (SELECT count(*) FROM account_policy WHERE account=a.id)=1";
    }
    auto rows = db.query(sql + " LIMIT 2");
    require(rows.size() == 1 && rows[0].size() == 2 && identifier(rows[0][1], 32));
    auto const& number = rows[0][0];
    std::int64_t id{};
    auto end = number.data() + number.size();
    auto result = std::from_chars(number.data(), end, id);
    require(result.ec == std::errc{} && result.ptr == end && id > 0);
    return std::to_string(id);
}

// Only account for time after a playing signal, bounded to two missed
// five-second reports. Expired leases never contribute additional time.
void creditPlaytime(auth::Writer const& db, std::string const& key) {
    auto now = std::to_string(db.now());
    auto condition = " FROM game_leases WHERE " + key + " AND expires_at>" + now +
                     " AND playing_since IS NOT NULL AND playing_since<" + now;
    if (!db.mysql())
        condition += " AND typeof(expires_at) IN ('real','integer') AND typeof(playing_since) IN ('real','integer')";
    db.exec("UPDATE account_policy SET playtime=playtime+(SELECT CASE WHEN " + now +
            "-playing_since>10 THEN 10 ELSE " + now + "-playing_since END" + condition +
            ") WHERE account=(SELECT account" + condition + ")");
}
} // namespace

std::string auth::hex(std::string_view bytes) {
    static constexpr char digits[]="0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (unsigned char b : bytes) { result += digits[b >> 4]; result += digits[b & 15]; }
    return result;
}

std::string auth::digestHex(std::string_view token) {
    auto hash = digest(token);
    return auth::hex({reinterpret_cast<char const*>(hash.data()), hash.size()});
}

std::string auth::nameDigestHex(std::string_view key) {
    // Malformed names share the launcher's empty-key throttle bucket.
    require(key.empty() || identifier(key, 20));
    auto hash = hashBytes(key.empty() ? std::string_view("") : key);
    return auth::hex({reinterpret_cast<char const*>(hash.data()), hash.size()});
}

std::string auth::newToken() {
    Digest bytes{};
#ifdef _WIN32
    require(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
#else
    require(RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) == 1);
#endif
    return auth::hex({reinterpret_cast<char const*>(bytes.data()), bytes.size()});
}

Accounts::Accounts(std::filesystem::path const& path) {
    require(!path.empty() && path.native().find(std::filesystem::path::value_type{}) == path.native().npos);
    path_ = std::filesystem::absolute(path);
    if (auto flag=std::getenv("EVERWARD_MYSQL_SPLIT"); flag && std::string_view(flag)=="1") {
#ifdef EVERWARD_MYSQL
        split_=true;
#else
        require(false);
#endif
    }
}

void Accounts::requireOwner(std::string const& owner) const {
    (void)binding(owner);
}

std::string Accounts::acquireLease(std::string_view sessionToken) const {
    auth::Writer db(path_);
    require(db.mysql() == split_);
    auto id = activeAccount(db, sessionToken);
    auto now = std::to_string(db.now());
    db.exec("DELETE FROM tokens WHERE expires_at<=" + now);
    db.exec("DELETE FROM game_leases WHERE expires_at<=" + now);
    require(db.query("SELECT 1 FROM game_leases WHERE account=" + id + " LIMIT 1").empty());
    auto lease = auth::newToken();
    require(db.exec("INSERT INTO game_leases(account,token,lease,expires_at,playing_since) VALUES(" +
                    id + ",X'" + auth::digestHex(sessionToken) + "',X'" + auth::digestHex(lease) + "'," +
                    std::to_string(db.now() + 45) + ",NULL)") == 1);
    if (db.mysql()) db.exec("INSERT INTO everward_logs.account_events(event) VALUES('lease_acquired')");
    db.commit();
    return lease;
}

void Accounts::heartbeat(std::string_view sessionToken, std::string_view lease, bool playing) const {
    auto key = leaseKey(sessionToken, lease);
    auth::Writer db(path_);
    require(db.mysql() == split_);
    auto now = std::to_string(db.now());
    key += " AND account=" + activeAccount(db, sessionToken) + " AND expires_at>" + now;
    if (!db.mysql()) key += " AND typeof(expires_at) IN ('real','integer')";
    creditPlaytime(db, key);
    require(db.exec("UPDATE game_leases SET expires_at=" + std::to_string(db.now() + 45) +
                    ",playing_since=" + (playing ? now : "NULL") + " WHERE " + key) == 1);
    db.commit();
}

void Accounts::releaseLease(std::string_view sessionToken, std::string_view lease) const {
    auto key = leaseKey(sessionToken, lease);
    auth::Writer db(path_);
    require(db.mysql() == split_);
    creditPlaytime(db, key);
    auto removed = db.exec("DELETE FROM game_leases WHERE " + key);
    require(removed <= 1);
    if (removed && db.mysql()) db.exec("INSERT INTO everward_logs.account_events(event) VALUES('lease_released')");
    db.commit();
}

bool Accounts::leased(std::string_view sessionToken, std::string_view lease, int minimumRank) const {
    if (!identifier(lease,256)) return false;
    require(minimumRank>=0 && minimumRank<=3);
    auto tokenHash = digest(sessionToken), leaseHash = digest(lease);
#ifdef EVERWARD_MYSQL
    if (split_) {
        return lookup("SELECT 1 FROM game_leases g JOIN tokens t ON g.token=t.hash AND g.account=t.account "
            "JOIN account_policy p ON p.account=g.account WHERE g.token=UNHEX('"+hex(tokenHash)+
            "') AND g.lease=UNHEX('"+hex(leaseHash)+"') AND g.expires_at>UNIX_TIMESTAMP(NOW(6)) "
            "AND p.rank>="+std::to_string(minimumRank)+active)=="1";
    }
#endif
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
#ifdef EVERWARD_MYSQL
    if (split_) {
        // identifier() above admits only ASCII alphanumerics, '_' and '-'.
        auto value=lookup("SELECT CONCAT(id,':',created_at) FROM accounts WHERE id>0 AND created_at>=0 AND "
                          "BINARY owner='"+owner+"'");
        require(!value.empty());
        return value;
    }
#endif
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
#ifdef EVERWARD_MYSQL
    if (split_) {
        auto owner=lookup("SELECT a.owner FROM accounts a JOIN tokens t ON t.account=a.id JOIN account_policy p "
            "ON p.account=a.id WHERE t.hash=UNHEX('"+hex(hash)+"')"+active+(requireAdmin?" AND p.rank=3":""));
        require(identifier(owner,32));
        return owner;
    }
#endif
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
