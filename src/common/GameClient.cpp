#include "common/GameClient.hpp"

#if defined(EVERWARD_NATIVE_TRANSPORT) && defined(_WIN32)
#include <atomic>
#include <chrono>
#include <cwctype>
#include <ctime>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

#include <openssl/crypto.h>
#include <windows.h>
#pragma comment(lib,"advapi32.lib")

namespace everward {
namespace {
namespace fs=std::filesystem;
using namespace std::chrono_literals;

[[noreturn]] void missing(std::string const& what) { throw std::runtime_error("Cannot start the game: "+what); }

std::string contents(fs::path const& path) {
    std::ifstream file(path,std::ios::binary);
    if (!file) missing(path.filename().string()+" is missing");
    return {std::istreambuf_iterator<char>(file),{}};
}

std::string withoutReturns(std::string text) {
    std::erase(text,'\r');
    std::erase(text,'\0');
    while (!text.empty() && text.back()=='\n') text.pop_back();
    return text;
}

fs::path known(wchar_t const* variable) {
    wchar_t buffer[MAX_PATH];
    auto size=GetEnvironmentVariableW(variable,buffer,MAX_PATH);
    return size && size<MAX_PATH ? fs::path(buffer) : fs::path{};
}

// The two changes that keep this client local (tools/patch_ca.py and
// tools/winshim): it trusts the project's own certificate, and its web
// library forwards every request to a port on this computer.
void requireLocal(fs::path const& folder) {
    constexpr std::streamoff slot=0x8590900;
    constexpr std::size_t slotSize=1349;
    auto shim=contents(folder/"Bin64"/"winhttp.dll");
    if (shim.find("NW_HTTPS_PORT")==shim.npos) missing("the local network library is not installed in the test client");
    std::ifstream exe(folder/"Bin64"/"NewWorld.exe",std::ios::binary);
    std::string authority(slotSize,'\0');
    if (!exe || !exe.seekg(slot) || !exe.read(authority.data(),static_cast<std::streamsize>(authority.size())))
        missing("NewWorld.exe is missing or is not the supported build");
    if (withoutReturns(authority)!=withoutReturns(contents(folder.parent_path()/"certs"/"ca.pem")))
        missing("the test client does not trust the local certificate");
    for (auto name:{"EOSSDK-Win64-Shipping.dll","Settings.json"}) {
        std::error_code error;
        if (!fs::file_size(folder/"EasyAntiCheat"/name,error) || error) missing(std::string(name)+" is missing");
    }
    std::ifstream paks(folder/"PaksList.lst");
    if (!paks) missing("PaksList.lst is missing");
    for (std::string line;std::getline(paks,line);) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        if (!line.ends_with(".pak") && !line.ends_with(".PAK")) continue;
        std::error_code error;
        if (!fs::file_size(folder/line,error) || error) missing("game data is missing: "+line);
    }
}

// No server setting may reach the game: it gets the environment this program
// was started with, less everything of ours, and its own four values.
std::wstring environment(std::map<std::wstring,std::wstring> const& own) {
    struct Before {
        bool operator()(std::wstring const& a,std::wstring const& b) const {
            return _wcsicmp(a.c_str(),b.c_str())<0;
        }
    };
    std::map<std::wstring,std::wstring,Before> values;
    std::wstring path;
    auto block=std::unique_ptr<wchar_t,decltype(&FreeEnvironmentStringsW)>(GetEnvironmentStringsW(),FreeEnvironmentStringsW);
    if (!block) missing("its environment is unavailable");
    for (auto entry=block.get();*entry;entry+=wcslen(entry)+1) {
        std::wstring_view text(entry);
        auto split=text.find(L'=',1);
        if (split==text.npos) continue;
        std::wstring name(text.substr(0,split)), upper=name;
        for (auto& ch:upper) ch=static_cast<wchar_t>(std::towupper(ch));
        if (upper==L"EVERWARD_ORIGINAL_PATH") path=text.substr(split+1);
        if (upper.starts_with(L"EVERWARD_") || upper.starts_with(L"NW_") || upper.starts_with(L"MYSQL")) continue;
        values[name]=text.substr(split+1);
    }
    if (!path.empty()) values[L"PATH"]=path;
    for (auto const& [name,value]:own) values[name]=value;
    std::wstring result;
    for (auto const& [name,value]:values) { result+=name+L'='+value; result+=L'\0'; }
    result+=L'\0';
    return result;
}

// Everything written to the error stream also goes to the run's log.
class Tee : public std::streambuf {
public:
    Tee(std::streambuf* screen,fs::path const& path) : screen_(screen),file_(path,std::ios::binary) {}
protected:
    int overflow(int ch) override {
        if (ch==traits_type::eof()) return 0;
        file_.put(static_cast<char>(ch));
        if (ch=='\n') file_.flush();
        return screen_->sputc(static_cast<char>(ch));
    }
    // A console takes about as long for one character as for a whole line.
    std::streamsize xsputn(char const* text,std::streamsize size) override {
        file_.write(text,size);
        if (std::string_view(text,static_cast<std::size_t>(size)).contains('\n')) file_.flush();
        return screen_->sputn(text,size);
    }
    int sync() override { file_.flush(); return screen_->pubsync(); }
private:
    std::streambuf* screen_;
    std::ofstream file_;
};

fs::path newFolder(fs::path const& logs) {
    auto now=std::time(nullptr);
    std::tm parts{};
    localtime_s(&parts,&now);
    char name[32];
    std::strftime(name,sizeof name,"%Y%m%d-%H%M%S-native",&parts);
    fs::create_directories(logs/name);
    return logs/name;
}
} // namespace

struct GameClient::Impl {
    fs::path folder, logs;
    HANDLE process{};
    std::streambuf* screen{};
    std::unique_ptr<Tee> tee;
    std::atomic<bool> done{};
    std::thread dumps;

    // The game's crash handler may remove its reports at once.
    void keepDumps() {
        auto reports=known(L"LOCALAPPDATA")/"AGS"/"New World"/"CrashDB";
        auto each=[&](auto use) {
            std::error_code error;
            for (fs::recursive_directory_iterator it(reports,error),end;!error && it!=end;it.increment(error))
                if (it->path().extension()==".dmp") use(it->path());
        };
        std::set<fs::path> old;
        each([&](fs::path const& p){ old.insert(p); });
        std::map<fs::path,std::uintmax_t> seen;
        while (!done) {
            each([&](fs::path const& p) {
                std::error_code error;
                auto size=fs::file_size(p,error);
                if (old.contains(p) || error || !size || seen[p]==size) return;
                if (fs::copy_file(p,logs/p.filename(),fs::copy_options::overwrite_existing,error)) seen[p]=size;
            });
            std::this_thread::sleep_for(100ms);
        }
    }
};

GameClient::GameClient(fs::path folder,fs::path const& logs) : impl_(std::make_unique<Impl>()) {
    // Not resolved: the folder may be a link to another drive, and the
    // certificates are beside the link.
    impl_->folder=fs::absolute(folder).lexically_normal();
    if (!impl_->folder.has_filename()) impl_->folder=impl_->folder.parent_path();
    requireLocal(impl_->folder);
    impl_->logs=fs::canonical(newFolder(logs));
    impl_->tee=std::make_unique<Tee>(std::cerr.rdbuf(),impl_->logs/"native.log");
    impl_->screen=std::cerr.rdbuf(impl_->tee.get());
}

GameClient::~GameClient() {
    impl_->done=true;
    if (impl_->dumps.joinable()) impl_->dumps.join();
    if (impl_->process) {
        std::error_code error;
        fs::copy_file(known(L"LOCALAPPDATA")/"AGS"/"New World"/"Game.log",impl_->logs/"Game.log",
                      fs::copy_options::overwrite_existing,error);
        CloseHandle(impl_->process);
    }
    std::cerr.rdbuf(impl_->screen);
}

fs::path const& GameClient::logs() const { return impl_->logs; }

std::string GameClient::steamUser() {
    auto value=[](wchar_t const* name) {
        DWORD data{},size=sizeof data;
        return RegGetValueW(HKEY_CURRENT_USER,L"Software\\Valve\\Steam\\ActiveProcess",name,RRF_RT_REG_DWORD,
                            nullptr,&data,&size)==ERROR_SUCCESS ? data : 0;
    };
    auto account=value(L"ActiveUser"), pid=value(L"pid");
    DWORD code{};
    if (auto steam=pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid) : nullptr) {
        GetExitCodeProcess(steam,&code);
        CloseHandle(steam);
    }
    if (!account || code!=STILL_ACTIVE) missing("Steam is not running or nobody is signed in");
    return std::to_string(76561197960265728ULL+account);
}

void GameClient::start(unsigned short httpsPort) {
    // The Steam install shares these settings, and the game rewrites them.
    std::error_code error;
    auto settings=known(L"APPDATA")/"AGS"/"New World"/"savedata";
    if (fs::is_directory(settings,error)) {
        fs::copy(settings,impl_->logs/"savedata-before",fs::copy_options::recursive,error);
        if (error) missing("its settings could not be backed up");
    }
    auto exe=impl_->folder/"Bin64"/"NewWorld.exe", home=exe.parent_path();
    auto block=environment({{L"SteamAppId",L"1063730"},{L"SteamGameId",L"1063730"},
        {L"NW_HTTPS_PORT",std::to_wstring(httpsPort)},{L"NW_SHIM_LOG",(impl_->logs/"network.log").wstring()}});
    auto command=L'"'+exe.wstring()+L'"';
    STARTUPINFOW startup{};
    startup.cb=sizeof startup;
    PROCESS_INFORMATION started{};
    if (!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT,
                        block.data(),home.c_str(),&startup,&started)) missing("Windows refused to run NewWorld.exe");
    CloseHandle(started.hThread);
    impl_->process=started.hProcess;
    impl_->dumps=std::thread([this]{ impl_->keepDumps(); });
}

bool GameClient::running() const {
    return impl_->process && WaitForSingleObject(impl_->process,0)==WAIT_TIMEOUT;
}

bool inputClosed() {
    auto input=GetStdHandle(STD_INPUT_HANDLE);
    DWORD available{};
    return GetFileType(input)==FILE_TYPE_PIPE && !PeekNamedPipe(input,nullptr,0,nullptr,&available,nullptr);
}

SignIn askSignIn() {
    SignIn result;
    auto input=GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode{};
    if (!GetConsoleMode(input,&mode)) {
        std::getline(std::cin,result.name);
        std::getline(std::cin,result.password);
        for (auto text:{&result.name,&result.password}) if (text->ends_with('\r')) text->pop_back();
        return result;
    }
    auto line=[&](char const* prompt) {
        std::cout<<prompt<<std::flush;
        wchar_t wide[512];
        DWORD count{};
        std::string text;
        if (ReadConsoleW(input,wide,512,&count,nullptr)) {
            while (count && (wide[count-1]==L'\n' || wide[count-1]==L'\r')) --count;
            text.resize(count*3);
            text.resize(count ? static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8,0,wide,static_cast<int>(count),
                text.data(),static_cast<int>(text.size()),nullptr,nullptr)) : 0);
        }
        OPENSSL_cleanse(wide,sizeof wide);
        return text;
    };
    result.name=line("EverwardCore account name: ");
    SetConsoleMode(input,(mode|ENABLE_LINE_INPUT|ENABLE_PROCESSED_INPUT)&~static_cast<DWORD>(ENABLE_ECHO_INPUT));
    result.password=line("Password (not shown): ");
    SetConsoleMode(input,mode);
    std::cout<<std::endl;
    return result;
}
} // namespace everward
#endif
