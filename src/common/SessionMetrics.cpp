#include "common/SessionMetrics.hpp"
#include "common/WorldDashboard.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <locale>
#include <sstream>
#include <thread>
#include <utility>

namespace everward {
namespace {
using namespace std::chrono_literals;
using Frame=SessionMetrics::Frame;
using Number=SessionMetrics::Number;
constexpr std::string_view prefix="EWCORE/2 ",legacyPrefix="EWCORE/1 ";
constexpr std::array<std::string_view,SessionMetrics::features> actions{
    "World entry","Movement","Weapon actions","Storage views","Transfers","Gathering",
    "Crafting stations","Craft orders","NPC dialogue","Quest requests","GM commands"};
struct Check { std::string_view key, backend, task; };
constexpr std::array<Check,13> checks{{
    {"entry","Session link","Enter the world and move without a correction"},
    {"stairs","Surface support","Climb and descend the stairs without sinking"},
    {"fence","Vault handling","Vault the fence and stay on the far side"},
    {"lock","Target tracking","Keep the camera locked through a weapon swap"},
    {"combat","Hit resolution","Check that a visible hit and damage agree"},
    {"ai","NPC pursuit","Watch a pursuing creature for abrupt jumps"},
    {"shed","Local shed","See both panels on the first interaction"},
    {"town","Shed directory","Check the town name and switch settlements"},
    {"icons","Item metadata","See the same item and durability after a transfer"},
    {"save","Checkpoints","Relog and check inventory and position"},
    {"craft","Crafting","Verify materials, output and skill progress"},
    {"journal","Quests","Talk, accept, advance and check the reward"},
    {"gm","Administration","Confirm the private .gps reply"}
}};
constexpr std::array<std::string_view,3> verdict{"UNTESTED","PASS","FAIL"};
constexpr std::array<std::string_view,SessionMetrics::stages> names{
    "Tick","Combat","Trades","View","Save"};
Number unixNow() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}
template<class F,class Visitor>
void fields(F& f,Visitor visit,bool legacy=false) {
    for (auto p:{&f.at,&f.tick,&f.active,&f.actors,&f.regions,&f.hz100,&f.dropped,&f.blocked,
                &f.climbs,&f.vaults,&f.saves,&f.deferred,&f.lastSave,&f.territory}) visit(*p);
    for (auto& v:f.peakUs) visit(v);
    for (std::size_t i=0;i<(legacy?6:f.accepted.size());++i) visit(f.accepted[i]);
    for (std::size_t i=0;i<(legacy?6:f.refused.size());++i) visit(f.refused[i]);
    for (std::size_t i=0;i<(legacy?10:f.observations.size());++i) visit(f.observations[i]);
}
} // namespace

void SessionMetrics::start(Number tick) {
    *this=SessionMetrics{};
    startTick_=tick;
    frame.active=1;
}

void SessionMetrics::note(std::string_view action,bool success) {
    Feature feature;
    if (action=="link-enter") feature=entry;
    else if (action=="walk" || action=="track" || action=="jump") feature=motion;
    else if (action=="swing" || action=="ability" || action=="attack" || action=="strike" ||
             action=="wield" || action=="engage") feature=abilities;
    else if (action=="storage-open" || action=="storage-view") feature=storage;
    else if (action=="deposit" || action=="withdraw" || action=="deposit-class" || action=="withdraw-class") feature=transfer;
    else if (action=="gather") feature=gathering;
    else if (action=="station") feature=station;
    else if (action=="craft") feature=craft;
    else if (action=="dialogue") feature=dialogue;
    else if (action=="objective") feature=quest;
    else if (action=="gm") feature=commands;
    else return;
    ++(success ? frame.accepted : frame.refused)[feature];
}

void SessionMetrics::observeTime(Stage stage,Clock::time_point started) {
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-started).count();
    peaks_[stage]=std::max(peaks_[stage],static_cast<Number>(std::max<std::int64_t>(0,us)));
}

void SessionMetrics::observeTick(std::chrono::nanoseconds elapsed) {
    if (elapsed.count()<0) return;
    auto ns=static_cast<Number>(elapsed.count());
    tickNs_[recorded_++%tickNs_.size()]=ns;
    peaks_[simulation]=std::max(peaks_[simulation],ns/1000);
}

std::string SessionMetrics::recentTicks() const {
    auto values=tickNs_;
    auto n=std::min<Number>(recorded_,values.size());
    if (!n) return "No ticks measured";
    std::sort(values.begin(),values.begin()+n);
    auto over=std::count_if(values.begin(),values.begin()+n,[](Number ns){return ns>1000000000/30;});
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<std::fixed<<std::setprecision(2)<<"p95 "<<values[(n*95-1)/100]/1e6
       <<" ms, over budget "<<over<<"/"<<n;
    return out.str();
}

void SessionMetrics::saved(bool success,Number tick) {
    if (success) { ++frame.saves; frame.lastSave=tick; }
    else ++frame.deferred;
    dirty_=true;
}

std::optional<std::string> SessionMetrics::mark(std::string_view args) {
    auto cut=args.find(' ');
    if (cut==args.npos) return {};
    auto key=args.substr(0,cut), result=args.substr(cut+1);
    if (result!="pass" && result!="fail" && result!="reset") return {};
    for (std::size_t i=0;i<checks.size();++i) if (key==checks[i].key) {
        auto code=result=="pass" ? 1 : result=="fail" ? 2 : 0;
        frame.observations[i]=code;
        dirty_=true;
        return "Client observation "+std::string(key)+" "+std::string(verdict[code]);
    }
    return {};
}

void SessionMetrics::publish(Number tick,Number actors,Number regions,Number territory,bool active,bool force) {
    using namespace std::chrono;
    auto now=Clock::now();
    auto ms=duration_cast<milliseconds>(now-since_).count();
    if (!force && !dirty_ && ms<5000) return;
    frame.tick=tick;
    frame.active=active;
    frame.actors=actors;
    frame.regions=regions;
    frame.territory=territory;
    frame.at=unixNow();
    frame.peakUs=peaks_;
    if (ms>=500 && tick>=startTick_) frame.hz100=(tick-startTick_)*100000/static_cast<Number>(ms);
    if (ms>=5000) {
        startTick_=tick;
        since_=now;
        peaks_={};
    }
    dirty_=false;
    std::cerr<<frame.line()+'\n';
}

std::string Frame::line() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<prefix;
    fields(*this,[&](Number n){out<<n<<' ';});
    out<<"end";
    return out.str();
}

std::optional<Frame> Frame::parse(std::string const& line) {
    bool legacy=line.starts_with(legacyPrefix);
    if ((!legacy && !line.starts_with(prefix)) || line.size()>1536 ||
        line.find_first_not_of("0123456789 end\r",prefix.size())!=line.npos) return {};
    std::istringstream in(line.substr(prefix.size()));
    in.imbue(std::locale::classic());
    Frame f;
    fields(f,[&](Number& n){ in>>n; },legacy);
    std::string end,extra;
    if (!(in>>end) || end!="end" || in>>extra || f.active>1 || f.territory>65535 ||
        std::ranges::any_of(f.observations,[](auto v){return v>=verdict.size();})) return {};
    return f;
}

std::string Frame::summary(std::string_view topic) const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<std::fixed<<std::setprecision(2);
    if (topic=="performance") {
        if (hz100) out<<double(hz100)/100<<" Hz";
        else out<<"Measuring tick rate";
        out<<"   dropped "<<dropped<<"   active NPCs "<<actors<<"   regions "<<regions;
    } else if (topic=="timing") {
        out<<"Peak ms";
        for (std::size_t i=0;i<names.size();++i) out<<"   "<<names[i]<<" "<<double(peakUs[i])/1000;
    } else if (topic=="storage") {
        if (territory) out<<"Territory "<<territory;
        else out<<"No selected territory";
        out<<"   views "<<accepted[storage]<<"   transfers "<<accepted[transfer]
           <<"   refused "<<refused[storage]+refused[transfer];
    } else if (topic=="saves") {
        out<<"Checkpoints "<<saves<<"   deferred "<<deferred;
        if (saves) out<<"   last saved tick "<<lastSave;
    } else if (topic=="checks") {
        for (std::size_t i=0;i<checks.size();++i)
            out<<(i?"  ":"")<<checks[i].key<<' '<<verdict[observations[i]];
    }
    return out.str();
}

std::string Frame::dashboard() const {
    std::ostringstream out;
    out<<"EVERWARDCORE    /    SESSION MONITOR                         Tick "<<tick<<"\n";
    if (!at) out<<"Waiting for a native session report\n";
    else if (!active) out<<"Session ended\n";
    else if (unixNow()>at+12 || at>unixNow()+2) out<<"Last report is stale\n";
    else out<<"Active session\n";
    out<<"\n"<<summary("performance")<<"\n"<<summary("timing")<<"\n"
       <<summary("saves")<<"\n"<<summary("storage")<<"\n"
       <<"Blocked ticks "<<blocked<<"   climbs "<<climbs<<"   vaults "<<vaults<<"\n\n";
    out<<std::left<<std::setw(24)<<"SERVER REQUESTS"<<std::right<<std::setw(12)<<"Accepted"<<std::setw(12)<<"Refused"<<"\n";
    for (std::size_t i=0;i<actions.size();++i)
        out<<std::left<<std::setw(24)<<actions[i]<<std::right<<std::setw(12)<<accepted[i]<<std::setw(12)<<refused[i]<<"\n";
    out<<"\nORIGINAL CLIENT    /    Manual observations for this session\n";
    out<<std::left<<std::setw(11)<<"Result"<<std::setw(10)<<"Key"<<std::setw(20)<<"Backend"<<"Check in game\n";
    for (std::size_t i=0;i<checks.size();++i)
        out<<std::left<<std::setw(11)<<verdict[observations[i]]<<std::setw(10)<<checks[i].key<<std::setw(20)<<checks[i].backend<<checks[i].task<<"\n";
    out<<"\nModerator command    .debug check <key> pass|fail|reset\n";
    return out.str();
}

int showDashboard(std::filesystem::path path,bool follow) {
    namespace fs=std::filesystem;
    if (path.empty()) {
        for (auto dir:{"logs","../logs","data/launcher/logs","../data/launcher/logs"}) {
            if (fs::is_directory(dir)) { path=dir; break; }
        }
    }
    auto directory=fs::is_directory(path);
    if (!directory && !fs::is_regular_file(path)) throw std::invalid_argument("Supply a launcher log or log directory");
    WorldDashboard dashboard;
    fs::path previous;
    std::uintmax_t offset{};
    std::string last;
    do {
        auto log=path;
        if (directory) {
            log.clear();
            std::error_code error;
            auto newest=fs::file_time_type::min();
            auto consider=[&](fs::path const& candidate) {
                if (!fs::is_regular_file(candidate,error) || fs::is_symlink(candidate,error)) return;
                auto timestamp=fs::last_write_time(candidate,error);
                if (!error && timestamp>newest) { log=candidate; newest=timestamp; }
            };
            consider(path/"native.log");
            for (auto const& file:fs::directory_iterator(path)) {
                auto name=file.path().filename().string();
                if (name.ends_with("-everward.log")) consider(file.path());
                else if (name.ends_with("-native") && !file.is_symlink(error)) consider(file.path()/"native.log");
            }
        }
        std::error_code ec;
        auto size=log.empty()?0:fs::file_size(log,ec);
        if (log!=previous || (!ec && size<offset)) {
            previous=log;
            dashboard={};
            offset=0;
        }
        if (!ec && size>offset) {
            std::ifstream file(log,std::ios::binary);
            file.seekg(static_cast<std::streamoff>(offset));
            std::string line;
            while (std::getline(file,line)) {
                if (file.eof() && follow) break; // partial line is still being written
                dashboard.consume(line);
                offset=file.eof()?size:static_cast<std::uintmax_t>(file.tellg());
            }
        }
        auto screen=dashboard.screen();
        if (screen!=last) {
            if (follow) std::cout<<"\033[2J\033[H";
            std::cout<<screen<<std::flush;
            last=std::move(screen);
        }
        if (follow) std::this_thread::sleep_for(std::chrono::seconds(1));
    } while (follow);
    return 0;
}
} // namespace everward
