#include "game/NativeActors.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Combat.hpp"
#include "game/CreatureMotion.hpp"
#include "game/ShedStream.hpp"

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <boost/crc.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <mutex>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace everward {
namespace {
using Ref=NativeActors::Ref;
using Tree=boost::property_tree::ptree;
using Id=CombatId;
constexpr Id hz=World::ticksPerSecond;
constexpr std::uint64_t epoch=946684800000000000ULL;

void require(bool valid) {
    if (!valid) throw std::runtime_error("Invalid creature catalog");
}

struct Writer {
    std::vector<std::uint8_t> data;
    void byte(std::uint64_t value) { data.push_back(static_cast<std::uint8_t>(value)); }
    void fixed(std::uint64_t value,unsigned count) { while (count) byte(value>>(8*--count)); }
    void real(double value) { fixed(std::bit_cast<std::uint32_t>(static_cast<float>(value)),4); }
    void raw(std::span<std::uint8_t const> bytes) { data.insert(data.end(),bytes.begin(),bytes.end()); }
    void vlq(std::uint64_t value) {
        unsigned extra{};
        while (extra<8 && value>=(1ULL<<(7*(extra+1)))) ++extra;
        unsigned bits=extra<7 ? 7-extra : 0;
        byte((0xffu<<(8-extra))|(value&((1u<<bits)-1)));
        value>>=bits;
        for (unsigned i=0;i<extra;++i,value>>=8) byte(value);
    }
    Writer()=default;
    Writer(unsigned slot,unsigned type) { vlq(slot); vlq(type); byte(1); }
};

// Corpse timers and additive animation clocks are nonnegative and bounded.
std::uint16_t half(double seconds) {
    if (seconds<0x1p-14) return static_cast<std::uint16_t>(std::nearbyint(seconds*0x1p24));
    int exponent{};
    auto mantissa=std::frexp(seconds,&exponent);
    return static_cast<std::uint16_t>((exponent+13)*1024+std::nearbyint(mantissa*2048));
}

struct Timer { std::uint16_t slot; double start,duration; };
struct Animation { unsigned fragment{},action{}; };
using Tags=std::array<std::uint8_t,12>;
struct Tag {
    unsigned first{},width{},value{};
    void apply(Tags& tags) const {
        for (unsigned i=0;i<width;++i) {
            auto& octet=tags[(first+i)/8];
            unsigned mask=1u<<((first+i)%8);
            octet=static_cast<std::uint8_t>((octet&~mask)|((value>>i)&1 ? mask : 0));
        }
    }
};

// Each controller numbers its scopes and action fragments independently.
// A hit overlay may occupy another scope even while a strike is running.
struct Reaction {
    Tag alerted,stunned;
    unsigned scope{},action{},staggerAction{};
    std::array<unsigned,6> flinch{};
    std::set<std::string> light,heavy;
    struct Level { unsigned fragment{},rank{}; };
    std::map<std::string,std::array<Level,6>> levels;
};

Reaction readReaction(Tree const& row) {
    Reaction out;
    auto tag=[&](char const* key) {
        auto field=row.get_child_optional(key);
        if (!field) return Tag{};
        require(field->size()==3);
        Tag result{field->front().second.get_value<unsigned>(),
                   std::next(field->begin())->second.get_value<unsigned>(),
                   field->back().second.get_value<unsigned>()};
        require(result.width<=8 && result.first<=96-result.width && result.value<(1u<<result.width));
        return result;
    };
    out.alerted=tag("alerted");
    out.stunned=tag("tag");
    out.staggerAction=row.get<unsigned>("stagger.action",0);
    if (auto hit=row.get_child_optional("hit")) {
        out.scope=hit->get<unsigned>("bit");
        require(out.scope>0 && out.scope<32);
        out.action=hit->get<unsigned>("action");
        unsigned n{};
        for (auto side:{"F","R","R","B","L","L"}) out.flinch[n++]=hit->get<unsigned>(side);
    }
    for (auto kind:{"light","heavy"}) {
        auto list=row.get_child_optional(std::string("stagger.")+kind);
        if (list) for (auto const& entry:*list)
            (kind==std::string_view("light") ? out.light : out.heavy).insert(entry.second.data());
    }
    if (auto levels=row.get_child_optional("stagger.levels")) for (auto const& [power,entries]:*levels) {
        if (entries.size()!=1 && entries.size()!=6) continue;
        auto& sectors=out.levels[power]; // Keep explicit nulls distinct from an absent power.
        unsigned direction{};
        for (auto const& entry:entries) {
            auto const& values=entry.second;
            if (values.size()==2) {
                Reaction::Level level{values.front().second.get_value<unsigned>(),values.back().second.get_value<unsigned>()};
                if (entries.size()==1) sectors.fill(level);
                else sectors[direction]=level;
            }
            ++direction;
        }
    }
    return out;
}

struct Slice {
    Ref asset{};
    std::vector<std::pair<std::uint16_t,unsigned>> fragments;
    Tags tags{};
    Reaction reaction;
    std::map<std::string,Animation,std::less<>> animations;
    std::vector<Timer> timers;
    int attackTicks{45};
};

Slice readSlice(Tree const& row) {
    Slice out;
    auto const& asset=row.get_child("asset");
    require(asset.size()==2 && asset.back().second.get_value<int>()==2);
    auto const& text=asset.front().second.data();
    require(text.size()==32);
    for (std::size_t i=0;i<16;++i) {
        auto p=text.data()+2*i;
        require(std::from_chars(p,p+2,out.asset[i],16).ptr==p+2);
    }
    for (auto const& entry:row.get_child("fragments")) {
        auto const& pair=entry.second;
        require(pair.size()==2);
        out.fragments.emplace_back(pair.front().second.get_value<std::uint16_t>(),pair.back().second.get_value<unsigned>());
    }
    require(!out.fragments.empty() && out.fragments.front().second==10 && out.fragments.size()<=255);
    if (auto anim=row.get_child_optional("anim")) {
        // Authored tag masks can exceed 64 bits. Preserve every decimal digit.
        for (auto ch:anim->get<std::string>("tags","0")) {
            require(ch>='0' && ch<='9');
            unsigned carry=ch-'0';
            for (auto& octet:out.tags) {
                carry+=octet*10u;
                octet=static_cast<std::uint8_t>(carry);
                carry>>=8;
            }
            require(!carry);
        }
        for (auto const& [name,pair]:*anim) if (pair.size()==2)
            out.animations.emplace(name,Animation{pair.front().second.get_value<unsigned>(),
                                                  pair.back().second.get_value<unsigned>()});
        auto windup=anim->get<double>("windup",0);
        require(windup>=0 && windup<3600);
        out.attackTicks=std::max(45,int(std::nearbyint(windup*hz))+15);
    }
    if (auto timers=row.get_child_optional("timers")) for (auto const& entry:*timers) {
        auto const& timer=entry.second;
        require(timer.size()==3);
        auto start=std::next(timer.begin())->second.get_value<double>();
        auto length=timer.back().second.get_value<double>();
        require(start>=0 && length>=0 && start+length<=65504);
        out.timers.push_back({timer.front().second.get_value<std::uint16_t>(),start,length});
    }
    return out;
}

void query(std::filesystem::path const& path,char const* sql,auto read) {
    sqlite3* db{};
    auto rc=sqlite3_open_v2(path.string().c_str(),&db,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> handle(db,sqlite3_close);
    require(rc==SQLITE_OK);
    sqlite3_stmt* statement{};
    rc=sqlite3_prepare_v2(db,sql,-1,&statement,nullptr);
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> rows(statement,sqlite3_finalize);
    require(rc==SQLITE_OK);
    while ((rc=sqlite3_step(statement))==SQLITE_ROW) read(sqlite3_column_int64(statement,0),statement);
    require(rc==SQLITE_DONE);
}

struct Template {
    Slice const* slice{};
    std::string creatureType;
    std::string title;
    std::uint32_t name{},category{};
    bool skin{};
};

struct Catalog {
    std::map<std::string,Slice> slices;
    std::map<Id,Template> choices;
    struct Response {
        std::string power;
        std::uint32_t shake{},critical{};
        bool silent{};
    };
    std::map<std::pair<std::string,std::string>,Response> responses;

    Response const* response(std::string_view weapon,std::string_view kind) const {
        std::string name(weapon);
        for (char& c:name) if (c>='A' && c<='Z') c=static_cast<char>(c+'a'-'A');
        auto it=responses.find({name,std::string(kind)});
        return it==responses.end() ? nullptr : &it->second;
    }

    explicit Catalog(std::filesystem::path const& folder) {
        Tree catalog;
        std::ifstream file(folder/"creatures.json");
        boost::property_tree::read_json(file,catalog);
        require(catalog.get<int>("format")==1);
        for (auto const& [path,row]:catalog.get_child("slices"))
            slices.emplace(path,readSlice(row));
        std::map<std::string,std::string> types;
        if (std::ifstream reactions(folder/"reactions.json"); reactions) {
            try {
                Tree rules;
                boost::property_tree::read_json(reactions,rules);
                require(rules.get<int>("format")==1);
                for (auto const& [path,row]:rules.get_child("slices")) {
                    auto found=slices.find(path);
                    if (found==slices.end()) continue;
                    auto& slice=found->second;
                    slice.reaction=readReaction(row);
                }
                for (auto const& [name,entry]:rules.get_child("creatures"))
                    if (!entry.empty()) types[name]=entry.front().second.data();
                for (auto const& [name,attacks]:rules.get_child("attacks"))
                    for (auto const& [kind,power]:attacks) responses[{name,kind}].power=power.data();
                for (auto const& [name,weapons]:rules.get_child("weapons"))
                    for (auto const& [kind,data]:weapons) {
                        auto& response=responses[{name,kind}];
                        response.silent=data.get<bool>("silent",false);
                        response.shake=tradeKey(data.get<std::string>("shake",""));
                        response.critical=tradeKey(data.get<std::string>("critical",""));
                    }
            } catch (std::exception const&) {
                for (auto& item:slices) item.second.reaction={};
                types.clear(); responses.clear();
                std::cerr<<"Native creature reaction catalog unavailable\n";
            }
        }
        for (auto const& [key,options]:catalog.get_child("spawns")) {
            Id id{};
            auto end=key.data()+key.size();
            require(std::from_chars(key.data(),end,id).ptr==end && id>0 && !options.empty());
            auto selected=std::next(options.begin(),id%options.size());
            choices[id].slice=&slices.at(selected->second.data());
        }
        query(folder/"population.sqlite",
              "SELECT id,archetype,trim(substr(categories,1,instr(categories||',',',')-1)) FROM spawns WHERE kind='creature'",
              [&](Id id,sqlite3_stmt* row) {
                  auto it=choices.find(id);
                  if (it==choices.end()) return;
                  auto name=reinterpret_cast<char const*>(sqlite3_column_text(row,1));
                  auto category=reinterpret_cast<char const*>(sqlite3_column_text(row,2));
                  require(name && *name);
                  it->second.name=tradeKey(name);
                  if (auto type=types.find(name);type!=types.end()) it->second.creatureType=type->second;
                  it->second.category=category && *category ? tradeKey(category) : it->second.name;
              });
        std::erase_if(choices,[](auto const& item){return !item.second.name;});
        try {
            query(folder/"population.sqlite","SELECT id,name FROM spawns WHERE kind='creature'",[&](Id id,sqlite3_stmt* row) {
                auto title=reinterpret_cast<char const*>(sqlite3_column_text(row,1));
                if (auto it=choices.find(id);it!=choices.end() && title) it->second.title=title;
            });
        } catch (std::exception const&) { std::cerr<<"Native creature names unavailable\n"; }
        if (std::filesystem::exists(folder/"wild.sqlite"))
            query(folder/"wild.sqlite","SELECT spawn FROM carcasses",[&](Id id,sqlite3_stmt*) {
                if (auto it=choices.find(id);it!=choices.end()) it->second.skin=true;
            });
    }
};

Ref lifeRef(std::string const& world,Id spawn,std::uint64_t born) {
    auto text="creature "+world+" "+std::to_string(spawn)+" "+std::to_string(born);
    std::array<unsigned char,32> digest{};
    unsigned size{};
    require(EVP_Digest(text.data(),text.size(),digest.data(),&size,EVP_sha256(),nullptr)==1 && size==digest.size());
    Ref ref;
    std::copy_n(digest.begin(),ref.size(),ref.begin());
    ref[0]&=0xf8;
    return ref;
}

std::uint64_t entityOf(Ref const& ref) {
    std::uint64_t value{};
    for (unsigned i=0;i<8;++i) value|=std::uint64_t(ref[i])<<(i*8);
    return value;
}

void rotation(Writer& out,double yaw) {
    double z=std::sin(yaw/2),w=std::cos(yaw/2);
    bool keepZ=std::abs(w)>=std::abs(z);
    auto small=keepZ ? z : w;
    if ((keepZ ? w : z)<0) small=-small;
    out.byte(keepZ ? 0x66 : 0x46);
    out.byte(static_cast<unsigned>(std::nearbyint(std::clamp((small*std::numbers::sqrt2+1.)*127.5,0.,255.))));
}

struct Actor {
    enum class Birth { queued, inFlight, delivered } birth{Birth::queued};
    Template const* info{};
    std::uint16_t interest{},sequence{};
    Ref ref{};
    Id spawn{},last{},anchor{},began{},attackReady{},attacking{},died{-1},expires{},skinned{-1};
    std::uint64_t born{};
    Vec3 position{};
    double yaw{};
    int health{};
    bool engaged{},resync{},wasMoving{};
    std::string_view playing{};
    Animation body{},strike{},overlay{},stagger{};
    std::uint16_t bodySequence{},overlaySequence{};
    Id attackStart{},flinchStart{},stunnedUntil{};
    std::optional<unsigned> pendingSector;
    unsigned pendingStagger{};
    std::vector<Timer> timers;
    std::map<std::uint16_t,int> stages;

    // A scope is restarted only on a state transition or a new windup.
    std::string_view animation(Intent mode,bool moving,Id tick) const {
        auto const& clips=info->slice->animations;
        auto has=[&](std::string_view name){return clips.contains(name);};
        if (died>=0) return has("death") ? "death" : std::string_view{};
        if (stunnedUntil>tick && stagger.fragment) return "stagger";
        if (attacking>tick && (strike.fragment || has("attack"))) return "attack";
        if (mode==Intent::alert && has("alert")) return "alert";
        if (moving) {
            if (mode==Intent::flee && has("flee")) return "flee";
            if ((mode==Intent::chase || mode==Intent::returning || mode==Intent::flee) && has("chase"))
                return "chase";
            if (has("move")) return "move";
            if (has("chase")) return "chase";
        }
        return has("idle") ? "idle" : std::string_view{};
    }

    void appendScope(Writer& entry,Animation clip,std::uint16_t started) const {
        auto seed=std::to_string(spawn)+" "+std::to_string(started);
        boost::crc_32_type crc;
        crc.process_bytes(seed.data(),seed.size());
        entry.fixed(started,2);
        entry.vlq(clip.fragment);
        entry.vlq(clip.action);
        entry.fixed(0,2);
        entry.byte(crc.checksum());
    }

    void scope(Writer& out) const {
        Writer entry;
        unsigned mask{};
        if (!playing.empty()) {
            mask=1;
            appendScope(entry,body,bodySequence);
        }
        if (overlay.fragment) {
            mask|=1u<<info->slice->reaction.scope;
            appendScope(entry,overlay,overlaySequence);
        }
        out.vlq(mask);
        out.vlq(entry.data.size());
        out.raw(entry.data);
    }

    void pose(Writer& out,Id tick,Vec3 point,Brain const& brain,bool alert,bool attack,bool initial,
              std::uint64_t sampleTime) {
        ++sequence;
        bool reset=initial || resync || tick-anchor>=hz*60;
        if (reset) anchor=tick;
        auto ms=static_cast<unsigned>(std::nearbyint(double(tick-anchor)*1000/hz));
        bool translated=!initial && point!=position;
        // Match the existing host's walking classifier. A vertical correction,
        // sub-centimetre jitter or relocation still needs the true position,
        // but must not interrupt a strike or kick off a run animation.
        bool stride=false;
        if (translated && tick>last) {
            auto horizontal=std::hypot(point.x-position.x,point.y-position.y);
            auto speed=std::hypot(horizontal,point.z-position.z)*hz/(tick-last);
            stride=horizontal>.01 && speed>.3 && speed<=25.;
        }
        // Include the current position and facing with the hit pose, even
        // when the last step of pursuit was already sent. A position
        // refresh alone must not start the running animation.
        bool refresh=reset || attack || pendingSector || alert!=engaged || (wasMoving && !translated);
        bool moved=refresh || translated;
        bool turned=refresh || std::abs(std::remainder(brain.yaw-yaw,2*std::numbers::pi))>.005;
        if (stride && !attack && (brain.mode==Intent::chase || brain.mode==Intent::returning ||
                                 brain.mode==Intent::flee)) attacking=0;
        auto const& reaction=info->slice->reaction;
        bool hadOverlay=overlay.fragment!=0;
        // Ten ticks is the measured additive lifetime (FINDINGS, 1224 samples).
        // The main action keeps its original id, seed and clock throughout.
        // Only the initiating blow is consumed by the full-body reaction.
        // Later hits can flinch on top of it without extending the stun.
        bool startsStagger=pendingStagger && stunnedUntil>tick;
        if (tick-flinchStart>=10 || died>=0 || startsStagger) overlay={};
        bool newOverlay=pendingSector && died<0 && !startsStagger && reaction.scope;
        if (newOverlay) {
            overlay={reaction.flinch[*pendingSector],reaction.action};
            overlaySequence=sequence;
            flinchStart=tick;
        }
        if (pendingSector && died<0) {
            std::cerr<<"Native creature reaction queued tick="<<tick<<" spawn="<<spawn
                     <<" sector="<<*pendingSector<<" scope="<<(newOverlay ? reaction.scope : 0)
                     <<" flinch="<<(newOverlay ? overlay.fragment : 0)
                     <<" stagger="<<(startsStagger ? pendingStagger : 0)<<'\n';
        }
        pendingSector.reset();
        pendingStagger=0;
        bool changedOverlay=newOverlay || (hadOverlay && !overlay.fragment);
        bool extended=reaction.scope>1 && (hadOverlay || overlay.fragment);
        bool second=reaction.scope==1 && overlay.fragment;
        auto flinchTicks=overlay.fragment ? tick-flinchStart+1 : 0;
        auto clip=animation(brain.mode,stride,tick);
        bool changeStagger=(playing=="stagger")!=(clip=="stagger");
        bool transition=initial || playing!=clip || (attack && clip=="attack");
        if (transition) {
            playing=clip;
            // A delayed observer joins an existing windup at its current
            // simulation time, keeping the visible contact on the right tick.
            began=clip=="attack" ? attackStart : tick;
            bodySequence=sequence;
            if (clip=="stagger") body=stagger;
            else if (clip=="attack" && strike.fragment) body=strike;
            else if (!clip.empty()) body=info->slice->animations.find(clip)->second;
        }
        bool timed=!playing.empty();
        auto elapsed=std::clamp<Id>(tick-began,0,65535);
        bool changeAlert=initial || alert!=engaged;
        bool changeTags=initial || (changeAlert && reaction.alerted.width) || (changeStagger && reaction.stunned.width);

        // Type 11 has one VLQ bit mask. The absolute position and both
        // halves of each id and clock always refer to this exact sample.
        constexpr auto bit=[](int n){return 1ULL<<n;};
        std::uint64_t mask=bit(0)|bit(1)|bit(25)|bit(26);
        if (moved) mask|=bit(10)|bit(27);
        if (turned) mask|=bit(11);
        if (initial) mask|=bit(12)|bit(29)|bit(31)|bit(34)|bit(35)|bit(36)|bit(37)|bit(41)|
                           bit(43)|bit(44)|bit(45)|bit(46)|bit(47)|bit(53);
        if (timed) mask|=bit(28)|bit(38);
        if (extended) mask|=bit(29);
        if (second) mask|=bit(30)|bit(39);
        if (second && newOverlay) mask|=bit(51)|bit(52);
        if (transition || changedOverlay) mask|=bit(32)|bit(33);
        if (changeTags) mask|=bit(34);
        if (transition && timed) mask|=bit(49)|bit(50);
        if (reset) mask|=bit(40);
        if (changeAlert) mask|=bit(42);
        out.vlq(mask);
        out.byte(sequence); out.byte(ms);
        if (moved) out.fixed(0xffffff,3);
        if (turned) { rotation(out,brain.yaw); yaw=brain.yaw; }
        if (initial) out.byte(58);
        out.byte(sequence>>8); out.byte(ms>>8);
        if (moved) {
            out.real(point.x); out.real(point.y);
            out.fixed(static_cast<unsigned>(std::nearbyint(std::clamp((point.z+100.)/1100.,0.,1.)*65535.)),2);
            position=point;
        }
        if (timed) out.byte(elapsed);
        if (extended && overlay.fragment) {
            out.vlq(2);
            out.fixed(half(double(flinchTicks)/hz),2);
        } else if (extended || initial) out.vlq(0);
        if (second) out.byte(flinchTicks);
        if (initial) out.byte(1);
        if (transition || changedOverlay) scope(out);
        if (changeTags) {
            auto tags=info->slice->tags;
            if (alert) reaction.alerted.apply(tags);
            if (playing=="stagger") reaction.stunned.apply(tags);
            out.raw(tags);
        }
        if (initial) out.fixed(0,8);
        if (timed) out.byte(elapsed>>8);
        if (second) out.byte(flinchTicks>>8);
        if (reset) out.fixed(sampleTime/1000,8);
        if (initial) out.byte(211);
        if (changeAlert) out.byte(alert ? 51 : 19);
        if (initial) {
            out.byte(0); out.byte(11); out.byte(0);
            out.vlq(400634847); out.byte(0);
        }
        if (transition && timed) out.fixed(0,2);
        if (second && newOverlay) out.fixed(0,2);
        if (initial) out.real(2);
        resync=false;
        wasMoving=translated;
        engaged=alert;
        last=tick;
    }

    static std::uint64_t clockNow() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count()-epoch;
    }

    void vitals(Writer& out,Enemy const& foe,int maximum,bool initial) const {
        bool dead=foe.health<=0,hit=foe.health<health;
        out.byte(initial ? 255 : 1|(dead ? 4 : 0)|(hit ? 8 : 0));
        out.real(foe.health);
        if (initial) out.real(0);
        if (initial || dead) {
            out.byte(dead);
            out.fixed(born,8); out.fixed(0,8); out.byte(255);
        }
        if (initial || hit) out.byte(hit ? 3 : 0);
        if (initial) {
            out.real(maximum); out.fixed(0,2); out.real(1);
            out.byte(0x4f); out.fixed(0,2);
            out.fixed(info->name,4); out.fixed(info->category,4);
            out.fixed(foe.level,4); out.fixed(std::min(maximum,65535),2);
        }
    }

    void death(Id now,Id respawn) {
        died=now;
        double limit=info->skin ? std::clamp(respawn ? double(respawn-now)/hz-5. : 120.,10.,120.) : 45.;
        timers=info->slice->timers;
        double end=0;
        for (auto t:timers) end=std::max(end,t.start+t.duration);
        if (end>limit) {
            auto excess=end-limit;
            auto longest=std::ranges::find_if(timers,[&](Timer t){return t.duration>excess;});
            if (longest==timers.end()) std::erase_if(timers,[&](Timer t){return t.start+t.duration>limit;});
            else {
                for (auto& t:timers) if (t.start>=longest->start+longest->duration) t.start-=excess;
                longest->duration-=excess;
            }
        }
        end=timers.empty() ? (info->skin ? limit : 10.) : 0.;
        for (auto t:timers) end=std::max(end,t.start+t.duration);
        expires=now+static_cast<Id>(std::ceil(end*hz));
    }

    void send(WorldUpdates& updates,Id tick,Enemy const& foe,Brain const& brain,Vec3 point,
              int maximum,Vec3 player,bool harvested,Id stunEnd,std::uint64_t sampleTime) {
        bool initial=sequence==0 && !health && died<0;
        bool killed=died<0 && foe.health<=0;
        if (killed) death(tick,foe.respawn);
        bool depleted=died>=0 && harvested && skinned<0;
        if (depleted) { skinned=tick; expires=std::min(expires,tick+2*hz); }
        // A newly visible creature may already be winding up. An existing
        // cooldown by itself (e.g. a restored sleeper) is not an attack.
        // A queued pose can span the entire windup. Contact clears due but
        // retains began. Join the remaining animation at its real phase
        // without inventing a second attack or replaying an expired one.
        bool missedStart=!initial && brain.began>last && brain.began<=tick;
        bool attack=brain.mode==Intent::attack && (brain.due>tick || missedStart) &&
                    (initial || foe.attackReady>attackReady);
        if (attack) {
            int duration=info->slice->attackTicks;
            strike={};
            attackStart=brain.began>0 && brain.began<=tick ? brain.began : tick;
            if (brain.finisher.fragment) {
                strike={brain.finisher.fragment,brain.finisher.action};
                duration=static_cast<int>(std::max<Id>(1,foe.attackReady-attackStart));
            } else if (auto selected=creatureAttack(foe.base,brain.action)) {
                if (selected->fragment && selected->action) strike={selected->fragment,selected->action};
                if (selected->duration>0) duration=selected->duration;
            }
            attacking=std::max(brain.due,attackStart+duration);
            attack=attacking>tick;
        }
        if (!foe.target || stunEnd>tick) attacking=0;
        if (pendingStagger && stunEnd>tick)
            stagger={pendingStagger,info->slice->reaction.staggerAction};
        if (stunEnd<=tick) stagger={};
        stunnedUntil=stunEnd;
        attackReady=foe.attackReady;
        bool alert=died>=0 ? engaged : foe.target!=0;
        auto dx=point.x-player.x,dy=point.y-player.y,dz=point.z-player.z;
        auto dist2=dx*dx+dy*dy+dz*dz;
        int period=alert ? (dist2<=30*30 ? 1 : dist2<=85*85 ? 2 : 3) :
                   point!=position ? (dist2<=15*15 ? 1 : dist2<=40*40 ? 2 : dist2<=85*85 ? 3 : 6) :
                                     (dist2<=5*5 ? 1 : dist2<=15*15 ? 3 : dist2<=30*30 ? 6 : 10);
        // Do not downgrade a mover to the idle send rate until its final
        // position and animation have actually been sent. Otherwise the
        // client can extrapolate past a corner for up to ten ticks.
        bool motionChanged=wasMoving!=(point!=position);
        bool reacting=pendingSector || overlay.fragment || ((playing=="stagger")!=(stagger.fragment!=0));
        bool move=initial || attack || killed || alert!=engaged || resync || (died<0 && (motionChanged || reacting)) ||
                  (died<0 && ((tick-interest)%period==0 || tick-last>=period));
        // A distant, unchanged resident has no work this tick. Preserve
        // off-cadence health changes and service corpse timers separately.
        if (!move && health==foe.health && died<0) return;
        for (auto [slot,type]:info->slice->fragments) {
            if (!initial && !(type==11 && move) && !(type==15 && health!=foe.health) &&
                !(type==12 && depleted)) continue;
            Writer out(slot,type);
            switch (type) {
            case 10: out.byte(3); out.raw(info->slice->asset); out.fixed(2,4); out.raw(ref); break;
            case 11: pose(out,tick,point,brain,alert,attack,initial,sampleTime); break;
            case 12: out.byte(1); out.byte(depleted ? 8 : 4); break;
            case 15: vitals(out,foe,maximum,initial); break;
            case 1528: out.byte(3); out.byte(0); out.fixed(32,4); break;
            case 2850: out.byte(1); out.byte(1); break;
            case 3139: out.byte(3); out.fixed(0,3); break;
            default: continue;
            }
            updates.set(interest,slot,std::move(out.data));
        }
        health=foe.health;
        if (died<0) return;
        double seconds=double(tick-died)/hz;
        for (auto t:timers) {
            int stage=seconds>=t.start+t.duration ? 2 : seconds>=t.start ? 1 : 0;
            if (stage==stages[t.slot]) continue;
            Writer out(t.slot,3139);
            out.byte(3); out.fixed(stage==1 ? half(t.duration) : 0,2); out.byte(stage==2);
            updates.set(interest,t.slot,std::move(out.data));
            stages[t.slot]=stage;
        }
    }
};
} // namespace

struct NativeActors::Impl {
    std::shared_ptr<Catalog const> catalog; // the same one for every player
    std::map<Id,Actor> active;
    std::set<std::uint16_t> used;
    std::set<Id> queued,inFlight,queuedReactions;
    Id tick{-1};
    std::chrono::steady_clock::time_point base{};
    bool late{};
    std::uint64_t sync(Id now,std::chrono::steady_clock::time_point received) {
        using namespace std::chrono;
        // World::advance drops excess catch-up ticks after a stall. Otherwise
        // actor timestamps can remain behind the world clock until the next
        // 60-second anchor. Ignore a single moderately delayed sample.
        auto observed=received-duration_cast<steady_clock::duration>(duration<Id,std::ratio<1,hz>>(now));
        auto lag=observed-base;
        bool delayed=tick>=0 && lag>milliseconds(100);
        if (tick>=0 && (now<tick || lag>milliseconds(500) || (late && delayed))) {
            for (auto& [id,actor]:active) if (actor.died<0) actor.resync=true;
            std::cerr<<"Native creature clock reset tick="<<now<<" lag_ms="
                     <<duration_cast<milliseconds>(lag).count()<<" actors="<<active.size()<<'\n';
            base=observed;
            delayed=false;
        }
        if (tick<0 || observed<base) base=observed;
        else base=std::min(observed,base+milliseconds(2));
        late=delayed;
        tick=now;
        // One anchor for every actor at this world tick. A late sender
        // must not shift the entire next minute of animation into the future.
        auto age=duration_cast<nanoseconds>(observed-base).count();
        return Actor::clockNow()-static_cast<std::uint64_t>(age);
    }
    std::uint16_t nextInterest(ShedStream const& stream) const {
        // The local player is interest 1. Interest 2 is the persistent
        // world services entity, including the land claim manager.
        for (std::uint16_t i=3;i<32768;++i) if (!used.contains(i) && !stream.retiring(i)) return i;
        return 0;
    }
};

NativeActors::NativeActors() : impl_(std::make_unique<Impl>()) {}
NativeActors::~NativeActors()=default;

std::size_t NativeActors::placements() const {
    return impl_->catalog ? impl_->catalog->choices.size() : 0;
}

bool NativeActors::submitted(ShedStream const& stream) {
    auto& state=*impl_;
    // Track the actual bounded take separately from creation ACKs. Poses
    // remain pipelined and being submitted is not evidence of rendering.
    std::erase_if(state.queuedReactions,[&](Id id) {
        auto const& actor=state.active.at(id);
        if (stream.updates.contains(actor.interest)) return false;
        std::cerr<<"Native creature reaction submitted tick="<<actor.last<<" spawn="<<actor.spawn
                 <<" interest="<<actor.interest<<" seq="<<actor.sequence
                 <<" body="<<actor.body.fragment<<" overlay="<<actor.overlay.fragment
                 <<" action="<<actor.overlay.action<<" hp="<<actor.health<<'\n';
        return true;
    });
    // A bounded take() can leave some records for the next packet. Only
    // protect the creations actually consumed by this bundle's sender.
    std::erase_if(state.queued,[&](Id id) {
        auto& actor=state.active.at(id);
        if (stream.updates.contains(actor.interest)) return false;
        actor.birth=Actor::Birth::inFlight;
        state.inFlight.insert(id);
        return true;
    });
    return !state.inFlight.empty();
}

void NativeActors::acknowledge() {
    for (auto id:impl_->inFlight) impl_->active.at(id).birth=Actor::Birth::delivered;
    impl_->inFlight.clear();
}

bool NativeActors::delivered(Id id) const {
    auto it=impl_->active.find(id);
    return it!=impl_->active.end() && it->second.birth==Actor::Birth::delivered && it->second.died<0;
}

void NativeActors::struck(Id id,Vec3 attacker,std::optional<Vec3> victim,std::optional<double> victimYaw) {
    auto it=impl_->active.find(id);
    if (it==impl_->active.end()) return;
    auto& actor=it->second;
    if (actor.died>=0 || actor.pendingStagger) return;
    // Reaction table sectors run front, right-front, right-back, back,
    // left-back, left-front. Positive yaw faces towards negative X.
    constexpr auto pi=std::numbers::pi;
    // The last submitted pose can predate contact by several movement
    // steps. Select the sector from the same instant as the damage.
    auto point=victim.value_or(actor.position);
    auto off=std::remainder(std::atan2(point.x-attacker.x,attacker.y-point.y)-victimYaw.value_or(actor.yaw),2*pi);
    auto angle=std::abs(off);
    actor.pendingSector=angle<=pi/4 ? 0 : angle>=3*pi/4 ? 3 :
        angle<pi/2 ? (off>0 ? 5 : 1) : (off>0 ? 4 : 2);
}

std::uint32_t NativeActors::hitShake(std::string_view weapon,std::string_view kind,bool critical) const {
    auto response=impl_->catalog ? impl_->catalog->response(weapon,kind) : nullptr;
    if (!response || response->silent) return 0;
    return critical ? response->critical : response->shake;
}

int NativeActors::staggerTicks(Id id,std::string_view kind,std::string_view weapon) {
    auto it=impl_->active.find(id);
    if (it==impl_->active.end()) return 0;
    auto& actor=it->second;
    if (!actor.pendingSector || actor.pendingStagger) return 0;
    auto response=impl_->catalog->response(weapon,kind);
    if (!response) return 0;
    if (response->silent) {
        actor.pendingSector.reset();
        return 0;
    }
    if (actor.stunnedUntil>impl_->tick) return 0;
    auto const& rule=actor.info->slice->reaction;
    if (!rule.staggerAction || !rule.stunned.width) return 0;
    if (kind=="light") {
        if (actor.engaged || !rule.light.contains(actor.info->creatureType)) return 0;
    } else if ((kind!="heavy" && kind!="charged") || !rule.heavy.contains(actor.info->creatureType)) return 0;
    if (response->power.empty()) return 0;
    auto row=rule.levels.find(response->power);
    if (row==rule.levels.end()) row=rule.levels.find("*");
    if (row==rule.levels.end()) return 0;
    auto level=row->second[*actor.pendingSector];
    // Measured R1..R4 medians at 30 Hz, as documented in FINDINGS.
    constexpr std::array ticks{0,15,28,30,69};
    if (!level.fragment || !level.rank || level.rank>=ticks.size()) return 0;
    actor.pendingStagger=level.fragment;
    return ticks[level.rank];
}

void NativeActors::load(std::filesystem::path const& directory) {
    if (impl_->catalog || directory.empty()) return;
    try {
        auto geometry=directory.lexically_normal();
        // The phase 9 export stores simulation placements, while the sibling
        // geometry import owns the corresponding client slices and categories.
        if (geometry.filename()=="phase9-rules" && !std::filesystem::exists(geometry/"creatures.json")) {
            auto imported=std::filesystem::absolute(geometry)/"../../../data/local/geometry";
            if (std::filesystem::exists(imported/"creatures.json")) geometry=imported.lexically_normal();
        }
        if (!std::filesystem::exists(geometry/"creatures.json") ||
            !std::filesystem::exists(geometry/"population.sqlite")) return;
        // Only read once made, so players share it for as long as one has it
        // and the files stay as they are.
        std::vector<std::filesystem::file_time_type> made;
        for (auto file:{"creatures.json","reactions.json","population.sqlite","wild.sqlite"}) {
            std::error_code missing;
            made.push_back(std::filesystem::last_write_time(geometry/file,missing));
        }
        auto key=std::pair{geometry,std::move(made)};
        static std::mutex guard;
        static std::map<decltype(key),std::weak_ptr<Catalog const>> known;
        {
            std::scoped_lock lock(guard);
            impl_->catalog=known[key].lock();
        }
        if (!impl_->catalog) {
            impl_->catalog=std::make_shared<Catalog const>(geometry);
            std::scoped_lock lock(guard);
            known[key]=impl_->catalog;
        }
        std::cerr<<"Native creature placements loaded="<<impl_->catalog->choices.size()<<'\n';
    } catch (std::exception const&) {
        std::cerr<<"Native creature catalog unavailable\n";
    }
}

void NativeActors::update(ShedStream& stream,World const& world,Combat& combat,Battle const& battle,
                          Id player,std::string const& worldId) {
    update(stream,world,battle,player,worldId,[&](Enemy const& foe) {
        return combat.damage().enemyHealth(foe.base,foe.level);
    },std::chrono::steady_clock::now(),[&](Id actor){return combat.encounters().stunned(actor);});
}

void NativeActors::update(ShedStream& stream,World const& world,Battle const& battle,
                          Id player,std::string const& worldId,std::function<int(Enemy const&)> const& maximumHealth,
                          std::chrono::steady_clock::time_point received,std::function<Id(Id)> const& stunnedUntil) {
    auto& state=*impl_;
    Id now=static_cast<Id>(world.tick());
    if (!state.catalog || state.tick==now) return;
    auto sampleTime=state.sync(now,received);
    auto const& placements=state.catalog->choices;
    auto const& active=battle.population.active;
    auto const& observer=world.entity(player);
    // Somebody else may be far away with creatures of their own. Creatures
    // wake within 192 m, so one's own are always inside this.
    auto within=[&](Id actor,Enemy const& foe,double reach) {
        auto const& at=world.entity(actor);
        return foe.target==player || std::hypot(at.x-observer.x,at.y-observer.y)<=reach;
    };
    std::erase_if(state.active,[&](auto const& pair) {
        auto const& [actor,old]=pair;
        auto foe=battle.enemies.find(actor);
        if (active.contains(actor) && foe!=battle.enemies.end() && within(actor,foe->second,260) &&
            (old.died<0 || (foe->second.health<=0 && now<old.expires))) return false;
        stream.remove(old.interest);
        state.used.erase(old.interest);
        state.queued.erase(actor);
        state.queuedReactions.erase(actor);
        state.inFlight.erase(actor);
        return true;
    });
    for (auto const& [actor,brain]:active) {
        auto enemy=battle.enemies.find(actor);
        if (enemy==battle.enemies.end()) continue; // NPCs are local level entities.
        auto const& foe=enemy->second;
        auto it=state.active.find(actor);
        auto spawn=actor-spawnBase;
        bool fresh=it==state.active.end();
        if (fresh) {
            auto model=placements.find(spawn);
            if (foe.health<=0 || model==placements.end() || !within(actor,foe,240)) continue;
            auto interest=state.nextInterest(stream);
            if (!interest) continue;
            it=state.active.try_emplace(actor).first;
            auto& resident=it->second;
            resident.info=&model->second;
            resident.spawn=spawn;
            resident.interest=interest;
            resident.born=sampleTime;
            resident.ref=lifeRef(worldId,spawn,resident.born);
            state.used.insert(interest);
            state.queued.insert(actor);
        }
        auto& resident=it->second;
        if (stream.updates.contains(resident.interest)) continue;
        auto const& point=world.entity(actor);
        auto maximum=fresh ? maximumHealth(foe) : 0;
        if (resident.pendingSector && foe.health>0) state.queuedReactions.insert(actor);
        resident.send(stream.updates,now,foe,brain,{point.x,point.y,point.z},maximum,
                      {observer.x,observer.y,observer.z},battle.work.depleted.contains((Id{1}<<41)+spawn),
                      stunnedUntil ? stunnedUntil(actor) : 0,sampleTime);
    }
}

NativeActors::Ref NativeActors::reference(Id actor) const {
    auto it=impl_->active.find(actor);
    return it==impl_->active.end() ? Ref{} : it->second.ref;
}

std::uint64_t NativeActors::entity(Id actor) const { return entityOf(reference(actor)); }

std::string NativeActors::title(Id actor) const {
    if (!impl_->catalog || actor<=spawnBase) return {};
    auto it=impl_->catalog->choices.find(actor-spawnBase);
    return it==impl_->catalog->choices.end() ? std::string{} : it->second.title;
}

Id NativeActors::actor(std::uint64_t entity) const {
    if (entity) for (auto const& [id,actor]:impl_->active) if (entityOf(actor.ref)==entity) return id;
    return 0;
}

Id NativeActors::marked(std::span<std::uint8_t const> mark) const {
    if (mark.size()>=16) for (auto const& [id,actor]:impl_->active)
        if (std::ranges::equal(actor.ref,mark.first(16))) return id;
    return 0;
}
} // namespace everward
#endif
