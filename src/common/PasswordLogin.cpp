#include "common/PasswordLogin.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "common/AccountWriter.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#ifdef _WIN32
#include <windows.h>
#pragma comment(lib,"normaliz.lib")
#endif

namespace everward::auth {
namespace {
std::string accountKey(std::string_view name) {
    auto first=name.find_first_not_of(" \t\n\r\f\v");
    if (first==name.npos) return {};
    name=name.substr(first,name.find_last_not_of(" \t\n\r\f\v")-first+1);
    if (name.size()<3 || name.size()>20) return {};
    std::string key;
    for (char ch:name) {
        if (ch>='A' && ch<='Z') ch=static_cast<char>(ch-'A'+'a');
        if (!(ch>='a' && ch<='z') && !(ch>='0' && ch<='9') && ch!='_' && ch!='-') return {};
        key+=ch;
    }
    return key;
}

// Match accounts.py NFC before running the existing scrypt verifier.
template<class T> struct Scratch {
    T data{};
    ~Scratch() { OPENSSL_cleanse(data.data(),sizeof(data)); }
};
bool verify(std::string_view password,std::string const& salt,std::string const& expected) {
    if (password.empty() || password.size()>2048 || salt.size()!=16 || expected.size()!=32) return false;
#ifdef _WIN32
    Scratch<std::array<wchar_t,2048>> input,normalized;
    Scratch<std::array<char,8192>> encoded;
    int wide=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,password.data(),static_cast<int>(password.size()),
                                 input.data.data(),2048);
    if (!wide) return false;
    int count=NormalizeString(NormalizationC,input.data.data(),wide,normalized.data.data(),2048);
    if (count<=0) return false;
    int bytes=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,normalized.data.data(),count,
                                  encoded.data.data(),8192,nullptr,nullptr);
    if (!bytes) return false;
    password={encoded.data.data(),static_cast<std::size_t>(bytes)};
#endif
    Scratch<std::array<unsigned char,32>> result;
    if (EVP_PBE_scrypt(password.data(),password.size(),reinterpret_cast<unsigned char const*>(salt.data()),
                       salt.size(),16384,8,5,64*1024*1024,result.data.data(),result.data.size())!=1)
        throw std::runtime_error("Password verifier unavailable");
    return CRYPTO_memcmp(expected.data(),result.data.data(),expected.size())==0;
}
}

std::string passwordLogin(std::filesystem::path const& accounts,std::string_view name,std::string_view password) {
    auto key=accountKey(name);
    auto attempt="X'"+nameDigestHex(key)+"'";
    std::string salt(16,'\0'), hash(32,'\0'), id;
    {
        // Serialize attempt reservation with every other login writer. Release
        // the transaction before the expensive password check.
        Writer db(accounts);
        auto now=std::to_string(db.now());
        db.exec("DELETE FROM login_attempts WHERE last_try <= "+now+"-30");
        auto attempts=db.query("SELECT tries FROM login_attempts WHERE name_hash="+attempt);
        auto tries=attempts.empty()?0:std::stoi(attempts.at(0).at(0));
        if (tries<0 || tries>=5) throw std::runtime_error("Sign-in throttled");
        if (attempts.empty())
            db.exec("INSERT INTO login_attempts(name_hash,tries,last_try) VALUES("+attempt+",1,"+now+")");
        else db.exec("UPDATE login_attempts SET tries=tries+1,last_try="+now+" WHERE name_hash="+attempt);
        auto rows=db.query("SELECT id,salt,hash FROM accounts WHERE name='"+key+"'");
        if (rows.size()==1 && !key.empty()) {
            id=rows[0].at(0);
            salt=rows[0].at(1);
            hash=rows[0].at(2);
        }
        db.commit();
    }
    if (!verify(password,salt,hash) || id.empty() || id.find_first_not_of("0123456789")!=id.npos)
        throw std::runtime_error("Sign-in denied");
    Writer db(accounts);
    auto now=std::to_string(static_cast<std::int64_t>(db.now()));
    if (db.query("SELECT 1 FROM accounts a JOIN account_policy p ON a.id=p.account WHERE a.id="+id+
                 " AND a.name='"+key+"' AND a.hash=X'"+hex(hash)+"' AND a.salt=X'"+hex(salt)+
                 "' AND p.banned=0 AND (p.suspended_until IS NULL OR p.suspended_until<="+now+")").size()!=1)
        throw std::runtime_error("Sign-in denied");
    auto token=newToken();
    db.exec("DELETE FROM login_attempts WHERE name_hash="+attempt);
    db.exec("DELETE FROM tokens WHERE expires_at<="+now);
    if (db.exec("INSERT INTO tokens(hash,account,expires_at) VALUES(X'"+digestHex(token)+"',"+id+","+now+"+3600)")!=1)
        throw std::runtime_error("Sign-in failed");
    if (db.mysql()) db.exec("INSERT INTO everward_logs.account_events(event) VALUES('login')");
    db.commit();
    return token;
}

void prolong(std::filesystem::path const& accounts,std::string_view token) {
    Writer db(accounts);
    auto now=std::to_string(static_cast<std::int64_t>(db.now()));
    db.exec("UPDATE tokens SET expires_at="+now+"+3600 WHERE hash=X'"+digestHex(token)+"' AND expires_at>"+now);
    db.commit();
}

void logout(std::filesystem::path const& accounts,std::string_view token) {
    Writer db(accounts);
    if (db.exec("DELETE FROM tokens WHERE hash=X'"+digestHex(token)+"'") && db.mysql())
        db.exec("INSERT INTO everward_logs.account_events(event) VALUES('logout')");
    db.commit();
}
} // namespace everward::auth
#endif
