#include "game/WorldEntry.hpp"
#include "game/PlayerShow.hpp"

#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/Inventory.hpp"
#include "game/BundledContent.hpp"
#include "game/Damage.hpp"
#include "game/Levels.hpp"
#include "game/ShedStream.hpp"
#include "game/StateWriter.hpp"
#include "game/Storage.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iostream>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <boost/crc.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace everward {
namespace {
using Bytes=std::vector<std::uint8_t>;
using Id=std::array<std::uint8_t,16>;
using Position=std::array<double,3>;

Id identifier(std::string const& value) {
    if (!validUuid(value)) throw std::invalid_argument("Invalid world entry identifier");
    constexpr std::string_view digits="0123456789abcdef";
    Id result{};
    unsigned i{};
    for (char c:value) if (c!='-') {
        auto& b=result[i++/2];
        b=static_cast<std::uint8_t>((b<<4)|digits.find(c));
    }
    return result;
}

Id randomId() {
    Id id{};
    if (RAND_bytes(id.data(),static_cast<int>(id.size()))!=1)
        throw std::runtime_error("Cannot generate world entry identifier");
    return id;
}

Id reference(std::string_view prefix, Id const& value, std::string_view suffix={}) {
    std::string data(prefix);
    data.append(reinterpret_cast<char const*>(value.data()),value.size());
    data.append(suffix);
    std::array<unsigned char,32> hash{};
    if (EVP_Digest(data.data(),data.size(),hash.data(),nullptr,EVP_sha256(),nullptr)!=1)
        throw std::runtime_error("Cannot derive world entry identifier");
    Id result{};
    std::copy_n(hash.begin(),result.size(),result.begin());
    return result;
}

std::string sessionText(Id const& id) {
    constexpr char hex[]="0123456789ABCDEF";
    std::string text;
    for (auto b:id) { text+=hex[b>>4]; text+=hex[b&15]; }
    return text;
}

std::uint32_t nodeOf(Id const& ref) {
    return (std::uint32_t(ref[0])<<24)|(ref[1]<<16)|(ref[2]<<8)|ref[3];
}

std::uint64_t entityOf(Id const& ref) {
    std::uint64_t value{};
    for (unsigned i=0;i<8;++i) value|=std::uint64_t(ref[i])<<(8*i);
    return value;
}

using Writer=StateWriter;

Writer body(unsigned type) {
    Writer result;
    result.fields({0,1});
    result.vlq(type);
    return result;
}

// The movement fragment quantizes heights of -100 to 1000 m to 16 bits.
constexpr double lowest=-100., heights=1100.;
std::uint64_t height(double z) {
    return static_cast<std::uint64_t>(std::nearbyint(std::clamp((z-lowest)/heights,0.,1.)*65535.));
}

// player_entity.movement, with a standing idle state and a new time anchor.
// Spawn with the same clearance as standalone_server.
void movement(Writer& out, Position const& position, std::uint64_t serverTime) {
    out.vlq(16); out.vlq(11); out.byte(3);
    constexpr auto all=(1ULL<<54)-1;
    constexpr auto omitted=(1ULL<<28)|(1ULL<<30)|(3ULL<<38)|(15ULL<<49);
    out.vlq(all&~omitted);
    out.fields({2,8});
    for (int i=0;i<4;++i) out.fields({127,0,0});
    out.fields({127,127,127,102,128,58});
    for (unsigned state:{31,45,0,0}) {
        out.vlq(state); out.fixed(state!=0,2); out.vlq(state==31 ? 1081 : 0);
    }
    out.fields({0,0});
    out.real(position[0]); out.real(position[1]);
    out.fixed(height(position[2]+1.7),2);
    out.fields({0,1,0,0}); // scope blob, migration id, scope data, info blob
    out.zeros(12);
    out.real(0); out.fixed(0x4a20,2); out.fixed(0,2); // binary16 stance 12.25, motion 0
    out.fixed(serverTime/1000,8);
    out.fields({243,83,0,20,0});
    out.vlq(0xefb636fb); out.fields({4,0});
    out.real(2);
    out.vlq(127); out.zeros(7);
}

void item(Writer& out, Item const* instance, EquipmentRules const& rules, int slot=-1, int place=-1) {
    static Item const empty{};
    auto& row=instance ? *instance : empty;
    if (row.flags>255) throw std::invalid_argument("Item flags outside world entry format");
    if (place<0) place=instance ? 17 : (slot<0 ? 5 : 4);
    auto location=!instance || slot<0 ? 501 : slot;
    auto [maximum,current]=instance ? rules.condition(row) : std::pair{0,0};
    auto packed=(((std::uint64_t(row.count)*64+place)*502+location)*1048576+row.definition)*8001+maximum;
    out.fixed(packed,8);
    out.vlq(current); out.vlq(0); out.vlq(row.score);
    for (int perk:rules.visiblePerks(row)) out.vlq(perk);
    out.zeros(4);
    if (instance) out.raw(identifier(row.instance));
    else out.zeros(16);
    out.byte(row.flags); out.fixed(row.x32,4); out.zeros(4);
}

Item const* lookup(std::map<int,Item> const& items,int slot) {
    auto it=items.find(slot);
    return it==items.end() ? nullptr : &it->second;
}

int freeHandle(Inventory const& inv,std::map<int,int> const& handles) {
    int id=0;
    while (inv.reserve.contains(id) || std::ranges::any_of(handles,[id](auto pair){return pair.second==id;})) ++id;
    if (id>65535) throw std::invalid_argument("Exhausted equipment handles");
    return id;
}

void layout(Inventory const& inv,std::vector<int>& visible,std::vector<int>& hidden,std::map<int,int>& handles) {
    visible={0,1,2,3,4,24,25,27,9};
    hidden={5,6,7,12,13,14,15,16,17};
    for (int i=30;i<=43;++i) hidden.push_back(i);
    hidden.push_back(45);
    if (inv.worn.contains(48)) visible.push_back(48);
    if (inv.worn.contains(46)) hidden.push_back(46);
    for (auto const& pair:inv.worn) handles.emplace(pair.first,freeHandle(inv,handles));
}

int bagLength(Inventory const& inv) {
    return inv.bag.empty() ? 5 : std::max(5,inv.bag.rbegin()->first+1);
}

std::uint64_t selectedHands(Inventory const& inv,int slot) {
    if ((slot!=24 && slot!=25) || !inv.worn.contains(slot)) return 0;
    // The paperdoll selects the equipped offhand with either weapon.
    // Whether it leaves the belt is a separate decision. A two-hander
    // in slot 25 can have active bits 25 + 27 but only 25 attached.
    return (1ULL<<slot)|(inv.worn.contains(27) ? 1ULL<<27 : 0ULL);
}

void equipment(Writer& out, Inventory const& inv, WorldEntryOptions const& options, std::uint64_t now) {
    auto const& rules=*options.equipment;
    rules.validate(inv);
    std::vector<int> visible,hidden;
    std::map<int,int> handles;
    layout(inv,visible,hidden,handles);
    std::map<int,Item const*> owned;
    for (auto const& [handle,row]:inv.reserve) owned.emplace(handle,&row);
    for (auto const& [slot,row]:inv.worn) owned.emplace(handles.at(slot),&row);
    out.fragment(2,5437,2,1);
    out.full(owned.size());
    for (auto [id,row]:owned) { out.fixed(id,2); item(out,row,rules); }

    auto slots=[&](auto const& list) {
        out.full(list.size());
        for (int slot:list) out.fixed(slot,4);
    };
    auto durability=[&](auto const& list) {
        out.full(list.size());
        for (int slot:list) {
            auto row=lookup(inv.worn,slot);
            out.fixed(row ? rules.condition(*row).first : 0,4);
        }
    };
    out.fragment(62,3183,6,0xff);
    durability(visible);
    for (auto list:{&visible,&hidden}) {
        out.full(list->size());
        for (int slot:*list) item(out,lookup(inv.worn,slot),rules);
    }
    slots(hidden); durability(hidden);
    out.fixed(0,2); out.byte(1); // local player
    out.byte(0x1f); out.byte(0);
    for (int i=0;i<2;++i) { out.byte(0); out.fixed(now,8); }
    out.full(1); out.text("@lo_name 0"); out.vlq(handles.size());
    for (auto [slot,id]:handles) { out.fixed(slot,4); out.fixed(id,2); }
    out.fields({0,0});
    out.full(1); out.fixed(0,4); out.byte(0);
    out.byte(0x1f);
    out.fields({0,2,0,63,0,0,0}); out.zeros(7);
    auto active=selectedHands(inv,options.weaponSlot);
    for (int i=0;i<7;++i) out.byte(active>>(i*8));
    slots(visible); out.full(visible.size());
    for (int slot:visible) {
        auto row=lookup(inv.worn,slot);
        out.vlq(row ? row->definition : 0); out.byte(0);
        out.fixed(row ? row->x32 : 0,4); out.zeros(4);
    }
    out.fragment(61,1755,1,0x15);
    auto size=bagLength(inv);
    out.full(size);
    for (int i=0;i<size;++i) item(out,lookup(inv.bag,i),rules,i);
    // A login snapshot is not an empty-container transition, even when
    // the player has no stacks. This flag belongs to the bag (slot 61).
    out.fixed(options.carryBonus,4); out.byte(0);
}

constexpr std::uint64_t epoch=946684800000000000ULL;
std::uint64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr std::string_view tradeNames[]{"Fishing","Cooking","Camping","Leatherworking","SeasonPass","Woodworking",
    "Smelting","Weaving","Stonecutting","Weaponsmithing","Armoring","Engineering",
    "Arcana","Jewelcrafting","Furnishing","Mining","Logging","Harvesting","Skinning"};

void progression(Writer& out,Character const& c,bool barOnly=false,TradeProgress riding={}) {
    // Keep the action bar, point pool and rank vectors aligned by pool ID.
    // Only purchased nodes and the saved active slots are sent.
    constexpr std::string_view trees[]={
        "Flail","Blunderbuss","LifeMagic","Hatchet","FireMagic","Spear","Greatsword",
        "Items","Global","IceMagic","AttributeThreshold","EquipmentSetBonuses","AI",
        "WarHammer","AIAbilityTable_IsleOfNight","VoidGauntlet","Dagger","InfixPerks",
        "Musket","GreatAxe","Rapier","Rune","GemPerks","SeasonalItems","Perks",
        "Bow","Artifacts","Sword","2025Perks"
    };
    constexpr std::string_view weapons[]={
        "VoidGauntlet","Greatsword","GreatAxe","FireMagic","Spear","Rapier","Flail",
        "Hatchet","Bow","LifeMagic","Musket","IceMagic","Dagger","WarHammer","Sword","Blunderbuss"
    };
    auto key=[](std::string_view name) {
        return name.contains("AbilityTable") ? tradeKey(name) : tradeKey(std::string(name)+"AbilityTable");
    };
    std::map<std::uint32_t,MasteryState> pools=c.mastery;
    for (auto name:weapons) pools.try_emplace(key(name));

    out.fragment(46,185,1,1);
    out.vlq(std::size(trees));
    for (auto name:trees) {
        auto id=key(name);
        out.fixed(id,4); out.vlq(3);
        auto found=pools.find(id);
        unsigned slot=0;
        for (int mapping:{402,115,139}) {
            out.fixed(found==pools.end() ? 0 : found->second.slots[slot],4);
            out.fixed(mapping,4);
            ++slot;
        }
    }
    out.vlq(std::size(weapons));
    for (auto name:weapons) { out.fixed(key(name),4); out.fixed(0,4); }
    if (barOnly) return;

    std::size_t purchases{};
    out.fragment(67,3681,1,15);
    out.full(pools.size());
    for (auto const& [pool,state]:pools) out.fixed(pool,4);
    out.full(pools.size());
    for (auto const& [pool,state]:pools) {
        if (!std::in_range<std::uint16_t>(state.rank) || state.bought.size()>std::size_t(state.rank))
            throw std::invalid_argument("Invalid weapon progress");
        out.fixed(state.rank-state.bought.size(),2);
        purchases+=state.bought.size();
    }
    out.full(pools.size());
    for (std::size_t i=0;i<pools.size();++i) out.byte(1);
    out.full(purchases);
    for (auto const& [pool,state]:pools) for (auto node:state.bought) {
        out.fixed(pool,4); out.fixed(node,4); out.fixed(1,2);
    }
    std::vector<std::pair<std::uint32_t,TradeProgress>> skills;
    for (auto name:tradeNames) {
        auto id=tradeKey(name);
        auto it=c.trades.find(id);
        skills.emplace_back(id,it==c.trades.end() ? TradeProgress{} : it->second);
    }
    // Riding is held separately from the native crafting catalog. Append
    // it without moving any of the indices used for crafting updates.
    if (riding.rank>0 && std::in_range<std::uint16_t>(riding.rank) && riding.xp>=0)
        skills.emplace_back(tradeKey("Riding"),riding);
    for (auto const& [pool,state]:pools) skills.emplace_back(pool,TradeProgress{state.rank,state.xp});
    out.fragment(65,911,1,7);
    out.full(skills.size());
    for (auto const& [pool,state]:skills) out.fixed(pool,4);
    out.full(skills.size());
    for (auto const& [pool,state]:skills) out.fixed(state.rank,2);
    out.full(skills.size());
    for (auto const& [pool,state]:skills) out.fixed(state.xp,8);
}

void attributes(Writer& out,Character const& c,Levels const& levels,unsigned sequence=3) {
    auto effective=levels.effective(c);
    std::map<unsigned,int> bonuses;
    out.fragment(27,129,1,15);
    out.vlq(5);
    for (int k=4;k>=0;--k) {
        auto value=5+c.spent[k];
        out.fixed(k,4); out.fixed(value,4);
        if (effective[k]>value) bonuses[k]=effective[k]-value;
    }
    out.full(bonuses.size(),sequence);
    for (auto [key,value]:bonuses) { out.fixed(key,4); out.fixed(value,4); }
    out.full(5,sequence); out.zeros(20);
    out.fixed(levels.unspent(c),4); out.byte(c.reset); out.byte(0);
    out.vlq(std::ranges::count_if(c.spent,[](int v){return v>0;}));
    for (unsigned k=0;k<c.spent.size();++k) if (c.spent[k]) {
        out.fixed(k,4); out.fixed(c.spent[k],4);
    }
    out.fixed(5,4);
}

// AbilityID keys of javelindata_cooldowns_player, in table order.
constexpr std::uint32_t cooldownKeys[]={
    0xb1786463,0x0ed6b966,0x27181aa0,0x6c2e4693,0xe11bc12f,0xe6e1d678,0x1e1f30f4,0x737f440b,
    0xf7b9e044,0x851836ef,0xade1dc59,0xa3ebd08c,0xb032f1bc,0x7429ed69,0xfd3c4928,0x18823441,
    0xfe6fd80b,0x3c306f1d,0x6322f425,0xa2457341,0x8a0ad9a6,0xe1797c68,0xfa6ff2f6,0xf1684193,
    0x1e1153dd,0x72bec789,0x2de66d8b,0x44143521,0x0a50785c,0xdc5523c1,0x426cc5cf,0xbce47f51,
    0xd146f910,0x40e33290,0x3b48a512,0x3080700c,0x1f129a51,0x509ecd28,0xa585c50b,0x8338359f,
    0x4691c94a,0xc423f54f,0xe6ee4330,0x31c1ff7b,0x02f858fb,0xe035fca7,0xdf46432c,0xc3297e4d,
    0xa9083dbf,0xd3392a9c,0x08fc116f,0xef526b2c,0xdcc85ef4,0x4d993d58,0x210830c9,0x24cd973d,
    0x0e6ae5a9,0xaa35c6fa,0xb5eac45a,0x92d6b655,0xb5909778,0xc8141cb6,0xa8cb546d,0x0ac4f946,
    0xaabf3c2b,0x34a01b4c,0x7922759f,0xb4885352,0x65dd6ce5,0x9d35d4b6,0x11930fb8,0xae8a49b0,
    0x087a4f63,0xf4cbc362,0xa4f1ef53,0x2038205d,0x1b0fa511,0x473ac2ed,0x2e5700f5,0x6a07a110,
    0x697e3033,0x2edf28be,0xc46a886e,0xa29eb774,0x3c1702f3,0xe2ddb844,0xf7dfaf0d,0x72ed7857,
    0x419c7d6b,0x44560db5,0xd76fff1f,0x2cb2e8d3,0xa92b0fc1,0x0ed10b55,0x5ecf3ad2,0x32647ed9,
    0x87c03f10,0x26987395
};

// MountBuff_StaminaRechargeT1 -> PerkId_Mount_StaminaRegen1 ->
// Affix_Mount_StaminaRegen1.MountStaminaRate in the installed item tables.
double mountRefill(Inventory const& inv) {
    for (int slot:{46,47}) {
        auto item=lookup(inv.worn,slot);
        if (item && item->definition==2670) return 1.3;
    }
    return 1.;
}

// The same way from MountBuff_StaminaOffroadT1-3 and MountBuff_StaminaOnroadT1-3
// to MountOffRoadDashSpeedMod and MountOnRoadDashSpeedMod.
Riding::Charms mountCharms(Inventory const& inv) {
    Riding::Charms c;
    for (int slot:{46,47}) if (auto item=lookup(inv.worn,slot)) switch (item->definition) {
        case 2667: c.offRoad=1.10; break;
        case 2668: c.offRoad=1.12; break;
        case 2669: c.offRoad=1.14; break;
        case 2664: c.onRoad=1.06; break;
        case 2665: c.onRoad=1.08; break;
        case 2666: c.onRoad=1.10; break;
        default: break;
    }
    return c;
}

// Every remaining fragment of the installed player slice, for a character
// without a guild, faction, titles or prior rewards. The client builds
// these components from the first record. Field layouts are in
// docs/schema/snapshot_layouts.md, with values from player_entity.fragments.
unsigned baseline(Writer& out,Id const& character,double health,double top,std::uint64_t now,
                  WorldEntryOptions const& options,Character const& profile) {
    constexpr std::string_view fixed[]={
        "06902b011a000103000000",                       // housing, no owned house or plot
        "0ab53b010800",                                 // community goals
        "388b310280040000000000000000",                 // company
        "319031064100000a0000",                         // faction and PvP flags
        "2c8c4202030001030000010300",                   // regular and lightweight local effects
        "0d9b09010100",                                 // scripted joints
        "44b10701030001030000010300",                   // game events and daily bonuses
        "22b14c040100010300",                           // rolled rewards
        "1f871e01ff000100000000ffffffff00000000000000000000000000000000000000000000030000", // hit reaction
        "379041030300000000004000010300",               // title, pronoun and blocks
        "01a76c010700000000000000000000000000000000",
        "16913c021a000103000001030000010300",           // objectives
        "399e18010100010300",                           // chat mutes
        "308952010100",                                 // charge
        "1d9a61010c0001030000010300",                   // spawned entities and timers
        "208f2d01030000000000000000",                   // channel state
    };
    unsigned count=static_cast<unsigned>(std::size(fixed));
    for (auto text:fixed) out.hex(text);
    if (!options.storageCounts) {
        out.hex("4dba2d010c0001030000010300"); // no storage counts
        ++count;
    }
    auto fragment=[&](unsigned slot,unsigned type,unsigned groups,unsigned mask) {
        ++count;
        out.fragment(slot,type,groups,mask);
    };
    // The selected mount and riding progression must exist before the
    // first summon. Never restore mounted state, a pending whistle or timers.
    auto horse=options.ownedMount(profile);
    auto ready=horse && options.riding.valid();
    auto capacity=ready ? options.riding.capacity : 100.;
    fragment(39,5620,6,0xdf);
    out.zeros(20); // on foot, clear cooldown, no walk/exclusion/authorization
    out.real(capacity);
    out.byte(0x3f);
    out.real(capacity); out.real(0);
    out.real(ready ? options.riding.regen : 1.);
    out.real(ready ? options.riding.drain : 1.);
    out.real(1.); out.real(horse ? mountRefill(profile.inventory) : 1.);
    out.byte(1); out.fixed(horse,4);
    constexpr std::uint64_t day=86400ULL*1000000000ULL;
    auto tomorrow=(now/day+1)*day, nextWeek=(now/day+7)*day;
    // The native player's bundled gameplay content is rebuilt at login.
    // Publish the one included expansion, leaving balances untouched.
    fragment(19,3133,1,5);
    out.full(BundledContent::bundled.size());
    out.raw(BundledContent::bundled);
    out.byte(1); // entitlementsReceived
    fragment(66,3210,1,1);
    out.full(options.achievements.size()); out.raw(options.achievements);
    fragment(45,2932,1,0x6f);
    for (int i=0;i<3;++i) {
        out.full(std::size(cooldownKeys));
        for (auto key:cooldownKeys) { out.fixed(key,4); out.fixed(1,8); out.fixed(1,8); }
    }
    out.full(0); // consumable cooldowns
    out.fixed(tomorrow,8); out.fixed(nextWeek,8);
    fragment(4,2406,1,0x80); // expedition limit resets
    out.byte(0x38);
    out.fixed(tomorrow,8); out.fixed(nextWeek,8); out.fixed(tomorrow,8);
    fragment(33,982,1,0x11);
    out.full(0); out.full(1); out.fixed(3028307097U,4); out.byte(0); out.fixed(now,8); out.zeros(3);
    fragment(43,1525,2,7); // multipliers in ten thousandths, the first for health
    constexpr unsigned multipliers=84;
    out.full(multipliers);
    for (unsigned key=1;key<=multipliers;++key) {
        auto value=10000.;
        if (key==1) {
            value=top/health*10000.;
            value=std::abs(value-std::round(value))<1e-3 ? std::round(value) : std::floor(value);
        }
        out.byte(key); out.fixed(static_cast<std::uint64_t>(value),4);
        out.byte(key==1 || key==8 || key==10 || key==12 || key==49 || key==61);
    }
    out.full(0); out.full(0);
    fragment(51,1994,2,0x80);
    out.byte(2);
    out.raw(reference("invite ",character)); out.byte(5); out.raw(character); out.fixed(now,8);
    fragment(74,5691,1,0x1f); // default appearances are owned, none captured
    auto bits=[&](unsigned words,std::uint64_t value,std::uint64_t last) {
        out.full(words);
        for (unsigned i=0;i<words;++i) out.fixed(i+1==words ? last : value,8);
    };
    bits(57,0,0); bits(1,0,0);
    bits(60,~0ULL,0x1fff); bits(52,~0ULL,0x1ffffffffffffULL);
    out.byte(options.equipment!=nullptr); // inventoryServicesReady, independent of remote storage
    return count;
}

std::string homeName(std::uint64_t id) { return "["+std::to_string(id)+"]0"; }

void writeHome(Writer& out,SettlementHomes::Point const& p) {
    // GdeRef has a little-endian actor ID, the two scalar IDs are network
    // order. The second names the actor's own component. It is known for
    // towns. For shrines it follows no simple rule and the client takes any.
    // For inns it fits both recorded ones.
    using Kind=SettlementHomes::Point::Kind;
    struct Shape { std::uint64_t component; std::string_view name; std::uint64_t every; unsigned type; };
    auto shape=[&]() -> Shape {
        auto other=p.id^0x5265737061776eULL;
        switch (p.kind) {
        case Kind::shrine: return {other,"@ui_spirit_shrine",0,11};
        case Kind::inn: return {(p.id^0x400000000ULL)+0x2fbc1895c8e389fcULL,p.name,900,6};
        case Kind::camp: return {other,p.name,1,9};
        default: return {(p.id^0xf400000000ULL)+0xb6a30dc6741268e3ULL,"@Respawn_OutpostName",30,7};
        }
    }();
    out.fixed(std::byteswap(p.id),8); out.fixed(p.rest,8);
    out.fixed(p.id,8);
    out.fixed(shape.component,8);
    out.text(shape.name);
    out.real(p.place.x); out.real(p.place.y); out.real(p.place.z);
    out.fixed(shape.every*1'000'000'000ULL,8); // how soon again
    out.fixed(p.used,8);
    out.fixed(shape.type,4); out.zeros(2);
    out.text(homeName(p.id)); out.zeros(4);
}

void writeHomes(Writer& out,SettlementHomes const& homes,std::uint32_t sequence) {
    out.fragment(20,3652,1,1);
    out.fields({0,1}); out.vlq(sequence); out.vlq(homes.points().size());
    for (auto const& p:homes.points()) writeHome(out,p);
}

// Without a saved look, use the same archetype as character selection.
std::array<std::uint8_t,12> appearanceOf(WorldEntryOptions const& options) {
    return options.hasAppearance ? options.appearance : std::array<std::uint8_t,12>{0,26,4,40,0,19,19,4,3,1,0,0};
}

Writer playerRecord(Character const& c,std::string const& name,Id const& world,Id const& player,
                    Position const& pos,double health,double top,WorldEntryOptions const& options,
                    std::uint64_t now) {
    Writer out;
    auto serverTime=now-epoch;
    out.fields({1,0}); // interest, fragment count
    auto fragment=[&](unsigned slot,unsigned type,unsigned groups,unsigned mask) {
        ++out.data[1];
        out.fragment(slot,type,groups,mask);
    };
    fragment(0,10,1,3);
    out.raw(identifier("a660eeeb-ebc7-5cb7-be6b-ab11eb831731")); out.fixed(2,4);
    out.raw(player);
    fragment(9,3935,6,0xcc);
    out.fields({0,0}); out.fixed(now,8);
    out.byte(0xd9); out.fixed(serverTime,8); out.fields({0,0}); out.fixed(0,8);
    out.byte(0x82); out.byte(1); out.byte(1); out.fixed(options.backstory,4);
    out.byte(0x9f); out.byte(5); out.raw(identifier(c.uuid)); out.text(name);
    out.byte(5); out.raw(world); out.fields({1,0}); // connected, lookingThroughLoadout
    out.byte(3); out.fixed(options.account,8); out.byte(1);
    fragment(5,3290,1,7);
    out.fixed(serverTime,8); out.fixed(options.playedNs,8); out.fixed(options.playedNs,8);
    fragment(60,3786,1,1); out.fixed(c.currency,8);
    auto const look=appearanceOf(options);
    fragment(12,1195,1,0xff);
    out.raw(std::span(look).first(7));
    out.byte(0x7f); out.raw(std::span(look).subspan(7));
    for (int part:{0,1,2,3,5,4,6}) out.byte(look[part]); // portrait
    out.fields({0,0,0}); // its background, then no change in progress
    // The XP document and the initial fragment must agree. Rank one
    // omits the optional level field. Character selection stays one-based.
    auto levelIndex=options.level>1 ? options.level-1 : 0;
    fragment(70,899,levelIndex ? 3 : 2,levelIndex ? 1 : 3);
    if (levelIndex) { out.fixed(levelIndex,4); out.byte(3); }
    out.fixed(c.xp,4); out.fixed(c.rested,4);

    fragment(41,15,3,0xff);
    out.real(health); out.real(100); out.byte(health<=0);
    out.fixed(serverTime,8); out.fixed(0,8); out.fields({255,0});
    out.real(options.baseHealth>0 ? options.baseHealth : top);
    out.fixed(0,2); out.real(100);
    out.byte(0x43); out.fixed(0x5100,2); // binary16 40.0
    out.fixed(tradeKey("Player"),4);
    out.fixed(static_cast<unsigned>(std::ceil(top)),2);
    out.byte(0x1f); out.real(100); out.full(0); out.full(0); out.real(100); out.fixed(0,2);
    fragment(14,1528,1,3); out.byte(0); out.fixed(32,4);
    fragment(47,1652,1,15); out.real(100); out.real(100); out.real(0); out.real(1);
    fragment(42,4297,1,63);
    for (int v:{100,100,0,0,1,1}) out.real(v);
    // Initialize the same closed view that exists between two opens.
    // The client chooses a screen before the server sees the interaction.
    // No actor is committed and no transfer is authorized at login.
    // The interactor's enabled flag is in group 1, separate from the
    // committed target in group 0. This only initializes the UI. The
    // gateway still checks control, life and proximity on each action.
    fragment(26,3752,3,1); out.fixed(0xffffffffULL,8);
    out.fields({1,static_cast<std::uint8_t>(health>0)});
    fragment(76,1755,1,0x1d);
    out.full(0); // empty slot vector at sequence 3, first live layout is 4
    out.zeros(6); // bonus, transfer disabled, no emptying transition
    writeHomes(out,options.homes,3);
    ++out.data[1];
    if (options.equipment) {
        equipment(out,c.inventory,options,now);
        out.data[1]+=3;
    }
    if (options.levels) {
        attributes(out,c,*options.levels);
        ++out.data[1];
    }
    progression(out,c,false,options.ridingSkill);
    out.data[1]+=3;
    movement(out,pos,serverTime);
    ++out.data[1];
    auto more=baseline(out,identifier(c.uuid),options.baseHealth>0 ? options.baseHealth : top,top,now,options,c);
    if (options.storageCounts && !options.initialStorage.empty()) {
        out.raw(options.initialStorage);
        ++more;
    }
    out.data[1]=static_cast<std::uint8_t>(out.data[1]+more);
    return out;
}

std::array<int,2> cellFor(double x,double y) {
    auto low=[](double value) { return std::max(0,static_cast<int>(std::floor(value/256.-.5))); };
    return {low(y-16),low(x-2048)};
}

void cellEntries(Writer& out,std::array<int,2> cell,std::uint32_t phase,std::uint32_t node,std::uint32_t start) {
    out.vlq(phase ? 5 : 4);
    auto owner=[&] { out.fixed(node,4); out.fixed(start,4); out.zeros(4); };
    for (int row:{0,1}) for (int col:{0,1}) {
        out.byte(2); out.fixed(cell[0]+row,2); out.fixed(cell[1]+col,2);
        owner();
    }
    if (phase) { out.byte(1); out.fixed(phase,4); owner(); }
}
} // namespace

bool SettlementHomes::visit(Storage const& storage,SettlementPhases const& phases,
                            std::set<std::uint32_t> const& visited) {
    // SharedDataStrm settlement slices, capital transform composed with
    // their type-7 RespawnPoint component. Landmark 19 is a different
    // transform. Outposts and towns using other components are omitted.
    struct Site { std::string_view name; Vec3 position; };
    static constexpr Site sites[]={
        {"@BrimstoneSands_Settlement_01",{6338.603054,8388.133670,169.0}},
        {"@Edengrove_Settlement_01",{10933.692600,7783.601929,155.854475}},
        {"@Brightwood_Settlement_01",{9664.771247,6355.684231,252.186771}},
        {"@MonarchsBluffs_Settlement_01",{7359.359719,3792.735132,117.079765}},
        {"@RestlessShores_Settlement_01",{13079.561979,4423.526222,76.162262}},
        {"@Mourningdale_Settlement_01",{13226.955771,6960.606521,149.067795}},
        {"@Everfall_Settlement_01",{8976.994291,4215.463237,150.057693}},
        {"@Reekwater_Settlement_01",{10892.040024,3312.031528,76.159676}},
        {"@Windsward_Settlement_01",{9342.281371,2664.481798,82.661957}},
        {"@CutlassKeys_Settlement_01",{7859.614798,1951.507247,112.902502}},
        {"@WeaversFen_Settlement_01",{11459.452108,5394.013840,41.765717}}
    };
    auto size=points_.size();
    for (auto const& [key,place]:storage.destinations()) {
        auto site=std::ranges::find(sites,storage.name(key),&Site::name);
        if (site==std::end(sites) || key.size()!=32 || key.substr(16)!="0000000000000000") continue;
        auto phase=phases.at(site->position);
        if (!phase || !visited.contains(phase)) continue;
        std::uint64_t prefix{};
        auto result=std::from_chars(key.data(),key.data()+16,prefix,16);
        if (result.ec!=std::errc{} || result.ptr!=key.data()+16) continue;
        auto actor=std::byteswap(prefix);
        if (!actor || std::ranges::any_of(points_,[&](auto const& v){return v.id==actor;})) continue;
        points_.push_back({actor,site->position});
    }
    return size!=points_.size();
}

bool SettlementHomes::shrine(std::uint64_t id,Vec3 place) {
    if (!id || std::ranges::contains(points_,id,&Point::id)) return false;
    points_.push_back({id,place,Point::Kind::shrine});
    return true;
}

std::size_t SettlementHomes::only(Point point) {
    auto it=std::ranges::find(points_,point.kind,&Point::kind);
    if (it==points_.end()) it=points_.insert(it,std::move(point));
    else *it=std::move(point);
    return static_cast<std::size_t>(it-points_.begin());
}

static std::uint64_t half(HomeRef const& ref,std::size_t from) {
    std::uint64_t n{};
    for (std::size_t i=0;i<8;++i) n=(n<<8)|ref[from+i];
    return n;
}

std::size_t SettlementHomes::inn(HomeRef const& ref,Vec3 place,std::string name,std::uint64_t used) {
    return only({std::byteswap(half(ref,0)),place,Point::Kind::inn,used,half(ref,8),std::move(name)});
}

std::size_t SettlementHomes::camp(Camp const& camp,Vec3 place) {
    return only({camp.id(),place,Point::Kind::camp,camp.made,half(camp.ref,8),
                 "@CampT"+std::to_string(camp.tier)+"_MasterName"});
}

std::optional<std::size_t> SettlementHomes::noCamp() {
    auto it=std::ranges::find(points_,Point::Kind::camp,&Point::kind);
    if (it==points_.end()) return {};
    auto gap=static_cast<std::size_t>(it-points_.begin());
    if (gap+1<points_.size()) *it=std::move(points_.back());
    points_.pop_back();
    return gap;
}

std::optional<std::size_t> SettlementHomes::find(std::string_view name) const {
    for (std::size_t i=0;i<points_.size();++i) if (homeName(points_[i].id)==name) return i;
    return {};
}

void SettlementHomes::use(std::size_t index) { points_.at(index).used=nowNs(); }

// As recorded when a shrine was found and when somebody returned at one. The
// whole list would not fit one packet.
void WorldEntry::homePoint(SettlementHomes const& homes,std::size_t index,bool chosen) {
    auto const& point=homes.points().at(index);
    Writer out;
    out.fragment(20,3652,1,chosen ? 3 : 1);
    out.fields({1,1}); out.vlq(index); out.byte(1); out.vlq(++homeSequence_);
    writeHome(out,point);
    if (chosen) out.text(homeName(point.id));
    homeChanges_.push_back(std::move(out.data));
}

void WorldEntry::campPlaced(CampOrder const& order) {
    auto out=body(441); // SyncPlacementRequestResults
    out.fixed(order.component,8); out.fixed(entity(),8); out.zeros(5);
    campAnswer_=out.bundle();
}

void WorldEntry::campPacked(SettlementHomes const& homes,std::size_t gap) {
    auto const& points=homes.points();
    Writer out;
    out.fragment(20,3652,1,1);
    // A change with a value puts it there, one without takes the place away.
    if (gap<points.size()) {
        out.fields({2,1}); out.vlq(gap); out.byte(1); out.vlq(++homeSequence_);
        writeHome(out,points[gap]);
    } else out.fields({1,0});
    out.vlq(points.size()); out.byte(1); out.vlq(++homeSequence_);
    homeChanges_.push_back(std::move(out.data));
    Writer none; // the original's name for nothing
    none.fragment(25,1292,1,1);
    none.fixed(0xffffffff00000000ULL,8); none.fixed(0,8); none.fixed(0xffffffffULL,8);
    campRef_=std::move(none.data);
    campStands_=false;
}

void WorldEntry::ownCamp(Camp const& camp,std::uint64_t until) {
    campStands_=true;
    Writer out;
    out.fragment(25,1292,1,until ? 9 : 1);
    out.raw(camp.ref); out.fixed(camp.id(),8);
    if (until) out.fixed(until,8);
    campRef_=std::move(out.data);
}

WorldEntryOptions WorldEntryOptions::fromCharacter(Character const& character,Levels const& levels,
                                                  Damage const& damage,EquipmentRules const& equipment) {
    WorldEntryOptions options;
    options.levels=&levels;
    options.equipment=&equipment;
    options.carryBonus=equipment.carryBonus(character.inventory);
    options.damage=&damage;
    options.level=levels.level(character);
    options.baseHealth=damage.baseHealth(options.level,levels.effective(character)[0]);
    return options;
}

static std::uint32_t starterHorse(Character const& c,int level,std::uint32_t mountId) {
    // The starter horse is a quest reward. Mounts and MountTypes define
    // separate achievement requirements. Skill rank alone grants neither.
    constexpr auto horse=tradeKey("Mount_Horse_1");
    static_assert(horse==3841850784u);
    if (level<20 || (mountId && mountId!=horse) ||
        !c.quests.achievements.contains("mounttype_unlock_horse") ||
        !c.quests.achievements.contains("awardachievement_mount_horse_1")) return 0;
    return horse;
}

std::uint32_t WorldEntryOptions::ownedMount(Character const& c) const {
    return starterHorse(c,level,mountId);
}

WorldEntry::WorldEntry(std::string const& worldUuid,Character const& character,std::string const& name,
                       Position position,double health,double maxHealth,std::uint8_t context,
                       std::uint32_t started,std::uint32_t settlement,WorldEntryOptions const& options) {
    if (!context || !started || name.empty() || name.size()>255 ||
        !std::isfinite(health) || !std::isfinite(maxHealth) || health<0 || health>maxHealth ||
        maxHealth<=0 || maxHealth>65535 || character.currency<0 || !std::in_range<std::uint32_t>(character.xp) ||
        !std::in_range<std::uint32_t>(character.rested) || options.level<0 ||
        std::ranges::any_of(position,[](double x){return !std::isfinite(x) || std::abs(x)>1000000.;}))
        throw std::invalid_argument("Invalid world entry state");
    auto world=identifier(worldUuid), characterId=identifier(character.uuid);
    auto player=reference("player entity ",characterId);
    player[0]=(player[0]&0xe8)|4;
    player[3]&=0x7e;
    player[7]&=0xfb;
    player_=player;
    characterUuid_=character.uuid;
    bornDead_=health<=0;
    cutlassModal_=options.cutlassModal;
    achievements_=options.achievements;
    currency_=character.currency;
    trades_=character.trades;
    mountId_=options.ownedMount(character);
    preferredMount_=options.mountId;
    ridingLevel_=options.level;
    ride.configure(options.riding);
    ride.charms=mountCharms(character.inventory);
    if (mountId_) ride.refillScale(mountRefill(character.inventory),false);
    damage_=options.damage;
    levels_=options.levels;
    food_=character.foodBonus;
    spent_=character.spent;
    statXp_=character.xp;
    baseHp_=options.baseHealth;
    topHp_=maxHealth;
    sentActive_=selectedHands(character.inventory,options.weaponSlot);
    if (sentActive_) sentWeaponInstance_=character.inventory.worn.at(options.weaponSlot).instance;
    layout(character.inventory,visible_,hidden_,handles_);
    bagSize_=bagLength(character.inventory);
    sentCarry_=options.carryBonus;
    look_.body=player; look_.character=characterId; look_.world=world;
    look_.name=name;
    look_.account=options.account;
    look_.appearance=appearanceOf(options);
    context_=context;
    auto session=randomId();
    auto node=nodeOf(reference("",world));
    auto now=nowNs();
    auto serverTime=now-epoch;
    life_=serverTime;
    auto actor=[&](Writer& out,std::string_view role,std::string const& type) {
        out.fixed(node,4); out.raw(reference("",world,role)); out.raw(identifier(type));
        out.fixed(nodeOf(session)&0x7fffffffu,4); out.raw(session);
        out.raw(identifier("2970e283-fcf3-4b6f-8f07-86d68bf3ae45"));
    };
    auto queue=[&](Writer const& w) { messages_.push_back({0,w.bundle()}); };
    auto registration=body(3);
    registration.zeros(4); registration.fixed(serverTime,8); registration.text(sessionText(session));
    registration.text("[RETAIL].Javelin.1.365.6031.6012284");
    registration.fields({1,0,0,1});
    queue(registration);
    auto hub=body(1034);
    actor(hub,"hub","912907e2-7720-4e2d-8081-8aa27c952bc9"); queue(hub);
    auto gateway=body(446);
    actor(gateway,"gateway","826dfb5c-061e-438d-89a2-97fe582d944c"); queue(gateway);

    auto map=body(1628); map.byte(5); map.raw(characterId);
    actor(map,"partition","38a737ff-6cad-4792-a2f9-324736e0ee02");
    map.zeros(36); map.fixed(56,4); map.vlq(56*56); map.zeros(4*56*56);
    map.zeros(10); map.byte(5); map.raw(world);
    queue(map); queue(body(1617));
    auto entity=body(164); entity.raw(player); queue(entity); queue(entity);

    auto level=body(1635);
    level.text("NewWorld_VitaeEterna"); level.text("coatlicue/NewWorld_VitaeEterna");
    for (int value:{2048,16,12272,10250}) level.real(value);
    level.zeros(8);
    std::uint8_t cells=settlement ? 5 : 4;
    cell_=cellFor(position[0],position[1]);
    node_=node; started_=started; settlement_=settlement;
    cellEntries(level,cell_,settlement_,node_,started_);
    level.fields({1,context,1,0}); level.fixed(serverTime/1000000,8);
    queue(level);
    auto time=body(335); time.fixed(serverTime,8); queue(time);
    lastClock_=Clock::now();

    auto payload=playerRecord(character,name,world,player,position,health,maxHealth,options,now);
    auto record=[&](Writer state) {
        state.fields({1,8,1,1,context,cells,1,1,0,0});
        state.vlq(payload.data.size()); state.raw(payload.data);
        return state.bundle();
    };
    Writer first,repeat;
    first.byte(3); first.raw(randomId());
    repeat.byte(0);
    record_=record(std::move(first));
    repeat_=record(std::move(repeat));
}

void WorldEntry::bindTerritoryManager(WorldUpdates& updates,std::string const& worldUuid) {
    // The world service has its own stable identity. Never use the nearby
    // settlement, the player's entity or an ID from another server.
    Writer transform,identity;
    transform.fragment(4,13,1,1);
    transform.real(7168); transform.real(7168); transform.fixed(4119,2);
    identity.fragment(0,10,1,3);
    identity.raw(identifier("f1855f94-8894-55d7-a6b0-d003ec278126"));
    identity.fixed(2,4);
    identity.raw(reference("world services ",identifier(worldUuid)));
    updates.set(2,4,std::move(transform.data));
    updates.set(2,0,std::move(identity.data));
}

WorldEntry::Message WorldEntry::phase(Vec3 feet,std::uint32_t settlement) {
    auto cell=cellFor(feet.x,feet.y);
    if (cell==cell_ && settlement==settlement_) return {};
    cell_=cell;
    settlement_=settlement;
    auto event=body(6310);
    event.fixed(entity()+0x3946bc0c0a4083daULL,8);
    event.fixed(entity(),8);
    cellEntries(event,cell_,settlement_,node_,started_);
    phaseSequence_=static_cast<std::uint8_t>(phaseSequence_%255+1);
    event.fields({2,phaseSequence_});
    return {0,event.bundle()};
}

WorldEntry::Message WorldEntry::next(bool pingAnswered,Clock::time_point now) {
    if (index_>0 && (ping_.empty() || now-lastPing_>=std::chrono::seconds(1))) {
        Writer ping;
        ping.fields({0,1,0x9d,5,0,8});
        ping.fixed(std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(),6);
        lastPing_=now;
        previousPing_=std::move(ping_);
        ping_=ping.bundle();
        return {0,ping_};
    }
    if (finished() || (index_>=3 && !pingAnswered)) return {};
    if (index_<messages_.size()) {
        auto message=std::move(messages_[index_++]);
        if (index_==messages_.size()) nextCopy_=now+std::chrono::milliseconds(250);
        return message;
    }
    return copy(now);
}

// The game drops a player record that arrives while it unloads the menu level.
// Like the original server, send it again: three times to finish the entry and
// then every two seconds until the game speaks for its player.
WorldEntry::Message WorldEntry::copy(Clock::time_point now) {
    if (now<nextCopy_ || copies_==8) return {};
    ++copies_;
    nextCopy_=now+(finished() ? std::chrono::milliseconds(2000) : std::chrono::milliseconds(300));
    if (copies_==1) return {1,std::move(record_)};
    return {1,repeat_};
}

namespace {
struct InvalidInput {};
struct Reader {
    std::span<std::uint8_t const> wire;
    void skip(std::uint64_t n) {
        if (n>wire.size()) throw InvalidInput{};
        wire=wire.subspan(static_cast<std::size_t>(n));
    }
    std::uint64_t fixed(unsigned width=1) {
        if (width>wire.size()) throw InvalidInput{};
        std::uint64_t value{};
        for (auto b:wire.first(width)) value=(value<<8)|b;
        skip(width);
        return value;
    }
    std::uint64_t vlq() {
        auto head=static_cast<std::uint8_t>(fixed());
        int n=std::countl_one(head), bits=std::max(0,7-n);
        std::uint64_t value=head&((1u<<bits)-1);
        for (int i=0;i<n;++i) value|=fixed()<<(bits+8*i);
        return value;
    }
    void numbers(unsigned count) { while (count--) vlq(); }
    void reference(std::array<std::uint8_t,32>& value) {
        auto bytes=wire;
        skip(value.size());
        std::copy_n(bytes.begin(),value.size(),value.begin());
    }
    std::optional<NativeInteraction> action() {
        if (!fixed()) return {};
        NativeInteraction action;
        reference(action.key);
        action.kind=static_cast<unsigned>(fixed());
        skip(9);
        action.crc=static_cast<std::uint32_t>(fixed(4));
        skip(vlq()); skip(8);
        auto number=[&] { return static_cast<double>(std::bit_cast<float>(static_cast<std::uint32_t>(fixed(4)))); };
        action.numbers[0]=number(); skip(1);
        auto length=vlq();
        auto text=wire;
        skip(length);
        if (length && length<=512)
            action.label.assign(reinterpret_cast<char const*>(text.data()),static_cast<std::size_t>(length));
        for (int i=0;i<3;++i) skip(vlq());
        action.numbers[1]=number();
        if (fixed()) skip(24);
        skip(26); vlq(); skip(4); vlq(); skip(vlq());
        skip(10); skip(vlq()); skip(17);
        return action;
    }
};

// The camera view, movement keys and sequence of one input frame. Callers
// must treat the view as a request. The simulation decides where it leads.
struct Frame : NativeInput {
    bool positioned{};
    std::optional<NativeInteraction> interaction;

    void read(Reader& in) {
        auto mask=in.fixed();
        mask|=in.fixed()<<8;
        mask|=in.fixed()<<16;
        auto bit=[&](unsigned i){return mask&(1ULL<<i);};
        seq=static_cast<std::uint16_t>(in.fixed(2));
        if (bit(0)) flags=in.vlq();
        if (bit(1)) stance=static_cast<std::uint8_t>(in.fixed());
        for (unsigned i=2;i<=4;++i) if (bit(i)) in.skip(i==4 ? 2 : 1);
        auto real=[&] {
            auto value=std::bit_cast<float>(static_cast<std::uint32_t>(in.fixed(4)));
            if (!std::isfinite(value)) throw InvalidInput{};
            return static_cast<double>(value);
        };
        words={};
        auto count=in.fixed();
        for (std::uint64_t i=0;i<count;i+=2) {
            auto pair=in.vlq();
            if (i<words.size()) words[i]=static_cast<std::uint32_t>(pair);
            if (i+1<count && i+1<words.size()) words[i+1]=static_cast<std::uint32_t>(pair>>32);
        }
        auto axes=in.fixed(4);
        // Left stick X/Y are the first two bytes. Neutral is 128 on
        // both axes. A missing analog block in keyboard fixtures is zero.
        leftStick=axes!=0 && (axes>>16)!=0x8080;
        if (bit(5)) {
            auto length=std::bit_cast<float>(static_cast<std::uint32_t>(in.fixed(4)));
            seconds=length>0 && length<=.25f ? length : 0.;
        }
        if (bit(6)) { yaw=real(); pitch=real(); }
        if (bit(7)) {
            camera.x=real(); camera.y=real();
            camera.z=lowest+heights*static_cast<double>(in.fixed(2))/65535.;
            positioned=camera.x!=0 || camera.y!=0;
        }
        // InputRecord.after_position (BlightedEmu client_input.rs, 6d49659b).
        // Unlike the camera this group is not inherited by adjacent frames.
        auto kind=static_cast<unsigned>(in.fixed());
        traversal=kind!=3;
        ledge.reset();
        if (traversal) {
            auto action=static_cast<unsigned>(in.fixed());
            Vec3 point{real(),real(),lowest+heights*static_cast<double>(in.fixed(2))/65535.};
            // Lengths up to 4 m. The turn is half a circle when the body faces the obstacle.
            double length=4*static_cast<double>(in.fixed(2))/65535.;
            double turn=(2*static_cast<double>(in.fixed(2))/65535.-1)*std::numbers::pi;
            double rise=4*static_cast<double>(in.fixed(2))/65535.;
            if (kind<=2) ledge=Ledge{kind,action,point,length,turn,rise};
        }
        if (bit(8)) interaction=in.action();
        unsigned k=9;
        state=upper=0;
        sequence=upperSequence=0;
        if (flags&1) {
            auto pulse=in.vlq();
            auto encoded=in.vlq();
            auto second=in.vlq();
            if (pulse) {
                state=static_cast<std::uint16_t>(encoded);
                auto layer=static_cast<std::uint16_t>(encoded>>16);
                upper=layer==0xffff ? std::uint16_t{} : layer;
                sequence=static_cast<std::uint32_t>(pulse);
                upperSequence=static_cast<std::uint32_t>(second);
            }
        }
        if ((flags>>11)&1) { if (bit(k++)) in.skip(10); }
        if ((flags>>8)&1) {
            if (bit(k++)) in.skip(10);
            if (bit(k++)) in.skip(24);
        }
        if (bit(k++)) marked=in.fixed()!=0;
        if (marked) {
            if (bit(k++)) in.skip(10);
            if (bit(k++)) in.reference(target);
        }
        if ((flags>>14)&1) { if (bit(k++)) in.skip(8); }
        for (int width:{104,192,96}) {
            auto entries=in.vlq();
            if (entries>64) throw InvalidInput{};
            in.skip(entries*width);
        }
        if ((flags>>15)&1) { if (bit(k++)) in.skip(10); }
        if (bit(k)) in.skip(6);
        if ((flags>>16)&1) in.skip(8);
        if ((flags>>18)&1) in.skip(1);
        if (bit(k+1)) in.skip(1);
        if (bit(k+2)) in.skip(4);
        if ((flags&1) && bit(k+3)) in.skip(2);
    }
};
} // namespace

// Only classify an unhandled message for delivery acknowledgement. Gameplay
// handlers must still verify their specific type, component and arguments.
namespace {
// Everything the game sends has a checksum, a length and the entity it is for.
// Returns the message inside, or nothing if it is damaged or for another entity.
std::span<std::uint8_t const> opened(std::span<std::uint8_t const> bundle,std::span<std::uint8_t const,16> entity) {
    if (bundle.size()<=24 || bundle.size()>256*1024) return {};
    Reader in{bundle};
    auto checksum=in.fixed(4);
    auto length=in.fixed(4);
    if (length!=in.wire.size() || !std::ranges::equal(in.wire.first(16),entity)) return {};
    boost::crc_32_type crc;
    crc.process_bytes(in.wire.data(),in.wire.size());
    if (crc.checksum()!=checksum) return {};
    return in.wire.subspan(16);
}
} // namespace

bool WorldEntry::pong(std::span<std::uint8_t const> bundle) const {
    // The answer is our ping without its bundle length, for no entity. A
    // delayed one can cross the next one-second ping. Only match probes
    // generated for this connection.
    static constexpr std::array<std::uint8_t,16> nobody{};
    auto answer=opened(bundle,nobody);
    auto matches=[&](std::vector<std::uint8_t> const& ping) {
        return !ping.empty() && std::ranges::equal(answer,std::span(ping).subspan(1));
    };
    return !answer.empty() && (matches(ping_) || matches(previousPing_));
}

bool WorldEntry::addressed(std::span<std::uint8_t const> bundle) {
    if (!copies_) return false;
    try {
        Reader in{opened(bundle,player_)};
        if (in.fixed(2)!=1 || !in.vlq() || !in.fixed(8) || in.fixed(8)!=entityOf(player_)) return false;
        answered_=true;
        return true;
    } catch (InvalidInput const&) { return false; }
}

ClientView NativeInput::view() const {
    // ForwardNav also represents autorun without the physical forward key.
    // See BlightedEmu 6d49659b, client_input.rs, move_keys / left_stick.
    int forward=int(held(416)||held(14))-int(held(327));
    int right=int(held(540))-int(held(288));
    bool moving=forward || right || leftStick;
    bool action=traversal || state==7 || (held(24)&&held(322)&&held(541)&&held(547)) ||
                (held(168)&&held(555)) || held(402) || held(115) || held(139);
    return {camera,yaw,pitch,moving,forward,right,!moving && !action};
}

PlayerInputState NativeInput::player() const {
    PlayerInputState p;
    auto v=view();
    p.record=seq;
    p.seconds=seconds;
    p.camera=camera;
    p.yaw=yaw;
    p.pitch=pitch;
    p.forward=v.forward;
    p.right=v.right;
    p.stick=leftStick;
    p.stance=stance;
    p.sheathedView=held(344);
    p.menu=held(344) && held(5) && held(76);
    p.zoom=held(27);
    p.aimView=held(126)+held(466)+held(468)+held(490)+held(586)>=4;
    p.riding=(flags>>27)&1;
    // Shift is the dash of a mount, and no dodge then.
    p.dash=p.riding && held(67) && held(504);
    p.mount=held(26) && held(42) && held(129) && held(445) && held(528);
    p.dodge=(held(24)&&held(322)&&held(541)&&held(547)) || (!p.riding && (held(67) || held(504)));
    p.attack=(held(168)&&held(555)) || held(191) || held(359);
    p.ability=held(402) || held(115) || held(139);
    p.block=held(286);
    p.jump=startsJump();
    p.traversal=traversal;
    p.ledge=ledge;
    p.onGround=(flags>>25)&1;
    p.acting=flags&1;
    if (p.acting && sequence) p.named=PlayerInputState::Named{state,upper,sequence,upperSequence};
    return p;
}

bool WorldEntry::input(std::span<std::uint8_t const> bundle) {
    inputs_.clear();
    views_.clear();
    interactions_.clear();
    if (!finished() || !addressed(bundle)) return false;
    try {
        Reader in{bundle.subspan(26)};
        if (in.vlq()!=1589 || in.fixed(8)!=entityOf(player_)+0x3c591a4ea3c2ad75ULL) return false;
        in.skip(8);
        in.skip(4); in.numbers(3); in.skip(1);
        auto ack=in.fixed() ? in.vlq() : 0;
        auto history=in.fixed(8);
        in.skip(1); in.numbers(3); in.skip(1);
        auto pairs=in.vlq();
        if (pairs>16) return false;
        in.numbers(static_cast<unsigned>(2*pairs+4));
        auto count=in.fixed();
        if (!count) return false;
        // The newest frame is absolute. Earlier frames inherit omitted
        // fields from the frame immediately after them. Validate the entire
        // bundle before advancing keys, interaction state or movement.
        Frame decoded;
        std::vector<Frame> frames;
        for (std::uint64_t i=0;i<count;++i) {
            decoded.read(in);
            auto ahead=static_cast<std::uint16_t>(decoded.seq-sequence_);
            if (decoded.positioned && (!positioned_ || (ahead && ahead<0x8000)))
                frames.push_back(decoded);
        }
        if (!in.wire.empty()) return false;
        for (auto it=frames.rbegin();it!=frames.rend();++it) {
            auto& f=*it;
            auto ahead=static_cast<std::uint16_t>(f.seq-sequence_);
            if (positioned_ && (!ahead || ahead>=0x8000)) continue;
            for (std::size_t j=0;j<down_.size();++j) f.edges[j]=f.words[j]&~down_[j];
            down_=f.words;
            views_.push_back(f.view());
            inputs_.push_back(f);
            if (!f.interaction) lastInteraction_.reset();
            else if (lastInteraction_!=f.interaction->key) {
                lastInteraction_=f.interaction->key;
                interactions_.push_back(std::move(*f.interaction));
            }
            sequence_=f.seq;
            positioned_=true;
            // Somebody who is down gives up with the interact key. No
            // message of its own says so.
            if (fall_==Fall::down && f.interacts() &&
                std::ranges::any_of(f.interactBits,[&](auto b){ return f.pressed(b); })) giveUp_=true;
        }
        auto received=[&](std::uint32_t sequence) {
            auto delta=ack-sequence;
            return sequence && (!delta || (delta<=64 && ((history>>(delta-1))&1)));
        };
        if (received(releaseSequence_)) released_=true;
        if ((fall_==Fall::freed || fall_==Fall::up) && received(freeSequence_)) fall_=Fall::none;
        if (received(depthSequence_)) depthDue_=false;
        return true;
    } catch (InvalidInput const&) { return false; }
}

namespace {
Bytes searchNotification(std::uint64_t entity) {
    auto storage=body(7048);
    storage.fixed((entity^0x5aee2731f4323d04ULL)+0xfcf8f5029cc7d818ULL,8);
    storage.fixed(entity,8);
    storage.zeros(22);
    return storage.bundle();
}

// Each run of eight changes has its own presence bitmap. Removing an
// owned handle omits its value, clearing a vector slot writes an empty item.
void changes(Writer& out,std::vector<int> const& keys,unsigned width,std::uint32_t seq,
             auto present,auto write) {
    if (keys.empty()) return; // zero denotes a full snapshot
    out.vlq(keys.size());
    for (std::size_t i=0;i<keys.size();i+=8) {
        unsigned mask=0;
        auto end=std::min(keys.size(),i+8);
        for (auto j=i;j<end;++j) if (present(keys[j])) mask|=1u<<(j-i);
        out.byte(mask);
        for (auto j=i;j<end;++j) {
            int key=keys[j];
            if (width) out.fixed(key,width);
            else out.vlq(key);
            out.byte(1);
            out.vlq(seq);
            if (mask&(1u<<(j-i))) write(key);
        }
    }
}
} // namespace

std::optional<std::string> WorldEntry::respawnRequest(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return {};
    try {
        Reader in{bundle.subspan(26)};
        auto kind=in.vlq(), component=in.fixed(8), actor=in.fixed(8);
        if ((kind!=1938 && kind!=373) || actor!=entity() || component!=actor+0xdf0ce8c98d27619dULL) return {};
        if (kind==373) return std::string{}; // RequestRandomRespawn
        in.skip(1);
        auto size=in.vlq();
        if (size>32) return {};
        std::string name;
        while (size--) name.push_back(static_cast<char>(in.fixed()));
        return name;
    } catch (InvalidInput const&) { return {}; }
}

static constexpr std::uint64_t housing=0xb80e9a2519ef6be6ULL;

std::optional<bool> WorldEntry::recallRequest(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return {};
    try {
        Reader in{bundle.subspan(26)}; // ClientRequestFastTravelTerritoryLandmark
        auto kind=in.vlq(),component=in.fixed(8),actor=in.fixed(8);
        if (kind!=3713 || actor!=entity() || component!=actor+housing || in.wire.size()!=15) return {};
        in.skip(2);
        return in.fixed()==20; // then where it is, which the server knows itself
    } catch (InvalidInput const&) { return {}; }
}

bool WorldEntry::recallCancelled(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return false;
    try {
        Reader in{bundle.subspan(26)};
        auto kind=in.vlq(),component=in.fixed(8),actor=in.fixed(8);
        return (kind==6701 || kind==6782) && actor==entity() && component==actor+housing;
    } catch (InvalidInput const&) { return false; }
}

// Both parts in one update, as in every recorded journey.
void WorldEntry::channelling(ShedStream& stream,bool on,bool alive) {
    Writer bar;
    bar.fragment(6,2768,1,0x10); bar.byte(on);
    stream.updates.set(1,6,std::move(bar.data));
    if (!on && !alive) return; // the fall has switched it off, the return switches it on
    Writer interactions;
    interactions.fragment(26,3752,2,1); interactions.byte(!on);
    stream.updates.set(1,26,std::move(interactions.data));
}

void WorldEntry::recallEnded(bool arrived) {
    // FastTravelChannelingCompleted or FastTravelRequestFailed, both empty.
    auto out=body(arrived ? 3696 : 3042);
    out.fixed(entity()+housing,8); out.fixed(entity(),8);
    recallAnswer_=out.bundle();
}

// BuilderComponent.RequestPlaceStructure: place, turn, blueprint, character,
// entity, the component itself, two numbers and a flag.
std::optional<CampOrder> WorldEntry::campRequest(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return {};
    try {
        Reader in{bundle.subspan(26)};
        auto kind=in.vlq();
        CampOrder order;
        order.component=in.fixed(8);
        if (kind!=2236 || in.fixed(8)!=entity() || in.wire.size()!=73) return {};
        auto real=[&] { return static_cast<double>(std::bit_cast<float>(static_cast<std::uint32_t>(in.fixed(4)))); };
        order.at={real(),real(),real()};
        double x=real(),y=real(),z=real(),w=real();
        for (double v:{order.at.x,order.at.y,order.at.z,x,y,z,w}) if (!std::isfinite(v)) return {};
        order.turn=2*std::atan2(z,w);
        order.blueprint=static_cast<std::uint32_t>(in.fixed(4));
        in.skip(16);
        // No other player was recorded, so how this id comes from the entity's
        // is not known. The client says it twice.
        if (in.fixed(8)!=entity() || in.fixed(8)!=order.component) return {};
        return order;
    } catch (InvalidInput const&) { return {}; }
}

bool WorldEntry::campPacking(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return false;
    try {
        Reader in{bundle.subspan(26)};
        auto kind=in.vlq();
        in.fixed(8); // its component was never recorded
        return kind==721 && in.fixed(8)==entity() && in.wire.empty();
    } catch (InvalidInput const&) { return false; }
}

bool WorldEntry::areaEntered(std::span<std::uint8_t const> bundle) {
    if (!addressed(bundle)) return false;
    try {
        Reader in{bundle.subspan(26)}; // TerritoryDetector.AttemptTerritoryUnlock
        auto kind=in.vlq(), component=in.fixed(8), actor=in.fixed(8);
        return kind==2297 && actor==entity() && component==actor+0xb616b9a0a8d0e0e2ULL;
    } catch (InvalidInput const&) { return false; }
}

bool WorldEntry::milestone(std::span<std::uint8_t const> bundle,Character& c,ShedStream& stream) {
    if (!cutlassModal_ || c.uuid!=characterUuid_ || !finished() || bundle.size()!=48 ||
        (bundle[26]&0xc0)!=0x80 || !addressed(bundle)) return false;
    Reader in{bundle.subspan(26)};
    auto kind=in.vlq(), component=in.fixed(8), actor=in.fixed(8), screen=in.fixed(4);
    constexpr auto modal=tradeKey("CutlassKeysRetraction");
    if (kind==2617 && component==actor+0x588a5c029aec02acULL) { // Objectives.NotifyOpenUiScreen
        cutlassShown_=screen==modal;
        return false;
    }
    // Player.RequestUnlockMilestoneModal names a screen, never an arbitrary
    // achievement. Record only a matching request for the screen just shown.
    if (kind!=5929 || component!=actor+0xdf0ce8c98d27619dULL || screen!=modal ||
        !std::exchange(cutlassShown_,false)) return false;
    constexpr int index=WorldEntryOptions::cutlassAchievement;
    constexpr std::uint8_t bit=1u<<(index%8);
    if ((achievements_[index/8]&bit) || !c.quests.achievements.emplace(WorldEntryOptions::cutlassName).second)
        return false;
    progressUpdate(stream,c,std::array{index});
    return true;
}

void WorldEntry::progressUpdate(ShedStream& stream,Character const& c,std::span<int const> added,
                                std::span<int const> revoked) {
    Writer out;
    if (currency_!=c.currency) {
        out.fragment(60,3786,1,1);
        out.fixed(c.currency,8);
        stream.updates.set(1,60,std::exchange(out.data,{}));
        currency_=c.currency;
    }
    // Coalesced updates replace a whole fragment. Keep the union of changed
    // keys relative to login, so two rewards in one send cannot lose a bit.
    bool dirty=false;
    auto updateBit=[&](int index,bool enabled) {
        if (index<0 || static_cast<std::size_t>(index/8)>=achievements_.size()) return;
        if (!enabled && index==BundledContent::achievementIndex) return;
        auto mask=static_cast<std::uint8_t>(1u<<(index%8));
        auto& byte=achievements_[index/8];
        if (bool(byte&mask)==enabled) return;
        byte^=mask;
        changedAchievements_.insert(index/8);
        dirty=true;
    };
    // TaskLockAchievement can revoke a dialogue condition. Only touch those
    // bits the journal explicitly removed, preserving unrelated login flags.
    for (int index:revoked) updateBit(index,false);
    for (int index:added) updateBit(index,true);
    auto present=[](int){return true;};
    if (dirty) {
        out.fragment(66,3210,1,1);
        changes(out,{changedAchievements_.begin(),changedAchievements_.end()},0,++progressSeq_,
                present,[&](int k){out.byte(achievements_[k]);});
        stream.updates.set(1,66,std::exchange(out.data,{}));
    }
    const auto characterLevel=levels_ ? levels_->level(c) : ridingLevel_;
    if (dirty || characterLevel!=ridingLevel_) {
        ridingLevel_=characterLevel;
        auto selected=starterHorse(c,characterLevel,preferredMount_);
        if (selected!=mountId_) {
            const bool lostMount=mountId_!=0;
            mountId_=selected;
            ride.selectionChanged(lostMount);
            masksDirty_=true;
        }
    }
    ride.refillScale(mountId_ ? mountRefill(c.inventory) : 1.);
    ride.charms=mountCharms(c.inventory);
    if (trades_==c.trades) return;
    auto progress=[](auto const& all,int index) {
        auto it=all.find(tradeKey(tradeNames[index]));
        return it==all.end() ? TradeProgress{} : it->second;
    };
    for (int i=0;i<std::ssize(tradeNames);++i)
        if (progress(trades_,i)!=progress(c.trades,i)) changedTrades_.insert(i);
    trades_=c.trades;
    if (changedTrades_.empty()) return;
    auto seq=++progressSeq_;
    std::vector<int> keys(changedTrades_.begin(),changedTrades_.end());
    out.fragment(65,911,1,6);
    changes(out,keys,0,seq,present,[&](int k){out.fixed(progress(trades_,k).rank,2);});
    changes(out,keys,0,seq,present,[&](int k){out.fixed(progress(trades_,k).xp,8);});
    stream.updates.set(1,65,std::move(out.data));
}

// Mount messages follow the existing local server's mount handler. Only
// the matching player's completion may finish a pending whistle.
static constexpr std::uint64_t mountOffset=0x567b67ccf3f72cdfULL;
void WorldEntry::riderInput(NativeInput const& f,std::uint64_t tick,bool eligible) {
    if (gearEvents_.size()>=4096) return;
    bool key=f.held(26) && f.held(42) && f.held(129) && f.held(445) && f.held(528);
    if (key && !mountKey_ && (!mountId_ || !ride.rules().valid()))
        std::cerr<<"Native mount unavailable reason="<<(!mountId_ ? "no-eligible-selection" : "no-riding-row")
                 <<" tick="<<tick<<'\n';
    mountKey_=key;
    if (!mountId_) return;
    constexpr auto flags=(1ULL<<22)|(1ULL<<27);
    auto notice=ride.input(tick,key,f.held(67) && f.held(504),(f.flags&flags)==flags,eligible,
                           (f.flags&flags)!=0);
    using Notice=Riding::Notice;
    if (notice==Notice::none) return;
    auto msg=body(notice==Notice::pending ? 5747 : notice==Notice::cancel ? 5752 : 5937);
    msg.fixed(entity()+mountOffset,8);
    msg.fixed(entity(),8);
    if (notice==Notice::pending) msg.fixed(3000,4);
    else if (notice==Notice::cancel) msg.fields({1,0,1,0,0,0,0});
    else msg.byte(0);
    auto data=msg.bundle();
    gearEvents_.insert(gearEvents_.end(),data.begin(),data.end());
    if (notice==Notice::dismount) masksDirty_=true;
    std::cerr<<"Native mount "<<(notice==Notice::pending?"pending":notice==Notice::cancel?"cancelled":"off")
             <<" tick="<<tick<<'\n';
}

bool WorldEntry::completeRide(std::span<std::uint8_t const> bundle,std::uint64_t tick,bool eligible) {
    if (!finished() || bundle.size()<28 || !addressed(bundle)) return false;
    try {
        Reader in{bundle.subspan(26)};
        if (in.vlq()!=6068 || in.fixed(8)!=entity()+mountOffset ||
            in.fixed(8)!=entity() || !in.wire.empty()) return false;
        bool ok=ride.complete(tick,eligible && mountId_!=0);
        if (ok) masksDirty_=true;
        std::cerr<<"Native mount completion "<<(ok?"accepted":"refused")<<" tick="<<tick<<'\n';
        return true;
    } catch (InvalidInput const&) { return false; }
}

void WorldEntry::riderUpdate(ShedStream& stream,std::uint64_t tick) {
    auto mask=ride.dirty();
    if (!mask || stream.updates.contains(1,39)) return;
    auto expires=std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count()+ride.remaining(tick)*1000000000ULL/Riding::hz;
    Writer out;
    // 5620, group 1 has seven fields per mask byte. Group 2 holds
    // the selected and owned mount id.
    auto more=(mask>>7)&63;
    out.fragment(39,5620,(mask&Riding::mountId)?6:2,(mask&127)|(more?128:0));
    if (mask&Riding::state) out.byte(ride.mounted());
    if (mask&Riding::cooldown) out.fixed(expires,8);
    if (mask&Riding::permission) {
        bool ready=ride.phase()==Riding::Phase::ready;
        out.byte(ready); out.fixed(ready?expires:0,8);
    }
    if (mask&Riding::current) out.real(ride.stamina());
    if (more) out.byte(more);
    if (mask&Riding::maximum) out.real(ride.rules().capacity);
    if (mask&Riding::delay) out.real(ride.delaySeconds());
    if (mask&Riding::rates) { out.real(ride.rules().regen); out.real(ride.rules().drain); }
    if (mask&Riding::regenMultiplier) out.real(ride.refillScale());
    if (mask&Riding::mountId) { out.byte(1); out.fixed(mountId_,4); }
    stream.updates.set(1,39,std::move(out.data));
    ride.published();
}

std::optional<bool> WorldEntry::gear(std::span<std::uint8_t const> bundle,Character const& character,
                                     Order const& order) {
    if (!finished() || bundle.size()<28) return {};
    Reader in{bundle.subspan(26)};
    std::uint64_t kind;
    try { kind=in.vlq(); } catch (InvalidInput const&) { return {}; }
    constexpr unsigned equip=3895,unequip=3896,swap=3900;
    if (kind!=equip && kind!=unequip && kind!=swap) return {};
    if (!addressed(bundle)) return false;
    if (gearEvents_.size()>=4096) return false;
    auto target=in.fixed(8),entity=in.fixed(8);
    if (in.wire.size()!=(kind==equip ? 29u : kind==unequip ? 13u : 41u)) return false;
    auto first=in.fixed(4),second=in.fixed(4);
    auto slotId=kind==equip ? second : first;
    auto sourceId=kind==swap ? second : slotId;
    auto slot=slotId<50 ? int(slotId) : -1;
    auto source=sourceId<50 ? int(sourceId) : -1;
    auto bag=kind==equip && first<=500 ? int(first) : -1;
    auto const& inv=character.inventory;
    auto listed=[&](int s) { return std::ranges::find(visible_,s)!=visible_.end() ||
                                    std::ranges::find(hidden_,s)!=hidden_.end(); };
    auto matches=[&](Item const* row) {
        auto id=row ? identifier(row->instance) : Id{};
        bool same=std::ranges::equal(id,in.wire.first(16));
        in.skip(16);
        return same;
    };
    auto row=kind==equip ? lookup(inv.bag,bag) : lookup(inv.worn,source);
    bool valid=row && listed(slot) && listed(source);
    if (kind==swap) {
        valid=valid && matches(lookup(inv.worn,slot)) && matches(row) && in.fixed()==0;
    } else {
        auto count=in.fixed(4);
        valid=valid && count==static_cast<unsigned>(row->count) &&
              (kind!=equip || matches(row)) && in.fixed()<=1;
    }

    auto previous=lookup(inv.worn,slot);
    auto off=previous ? previous->instance : std::string{};
    bool accepted=false;
    if (valid) {
        auto value="{\"slot\":"+std::to_string(slot)+",\"instance\":\""+row->instance+"\"";
        if (kind==equip) value+=",\"bag\":"+std::to_string(bag);
        if (kind==swap) value+=",\"from\":"+std::to_string(source);
        accepted=order(kind==equip ? "equip" : kind==swap ? "swap" : "unequip",value+"}");
    }
    // The order may replace the entire character. Only use the fresh inventory
    // from here on. A refusal also repairs the client's predicted move.
    pairsDirty_=true;
    if (listed(slot)) dirtySlots_.insert(slot);
    if (listed(source)) dirtySlots_.insert(source);
    if (bag>=0 && bag<bagSize_) dirtyBag_.insert(bag);
    Bytes event;
    if (!accepted) {
        auto failure=body(3626);
        failure.fixed(target,8);
        failure.fixed(entity,8);
        failure.fixed(sourceId,4);
        event=failure.bundle();
    } else if (kind==swap) {
        if (handles_.contains(slot)) std::swap(handles_.at(slot),handles_.at(source));
        else {
            auto node=handles_.extract(source);
            node.key()=slot;
            handles_.insert(std::move(node));
        }
    } else {
        event=searchNotification(entity);
        if (!handles_.contains(slot)) handles_.emplace(slot,freeHandle(inv,handles_));
        dirtyHandles_.insert(handles_.at(slot));
        if (kind==unequip) handles_.erase(slot);
        if (bag>=0) {
            dirtyBag_.insert(bag);
            returned_.erase(bag);
        }
        if (!off.empty()) for (auto const& [i,it]:inv.bag) if (it.instance==off) {
            dirtyBag_.insert(i);
            returned_.insert(i);
            break;
        }
    }
    gearEvents_.insert(gearEvents_.end(),event.begin(),event.end());
    return true;
}

std::uint64_t WorldEntry::entity() const { return entityOf(player_); }

std::uint64_t WorldEntry::gameTime() { return nowNs()-epoch; }

PlayerLook const& WorldEntry::look(Character const& character,double health) {
    auto level=levels_ ? levels_->level(character) : ridingLevel_;
    look_.level=level>1 ? static_cast<unsigned>(level-1) : 0;
    look_.mount=mountId_;
    look_.health=health;
    look_.maxHealth=topHp_;
    look_.baseHealth=baseHp_>0 ? baseHp_ : topHp_;
    auto const& worn=character.inventory.worn;
    look_.worn.clear();
    for (int slot:visible_) {
        // A tool at work shows in slot 9, as in gearUpdate.
        auto row=toolSlot_!=-1 && slot==toolSlot_ ? nullptr : lookup(worn,slot==9 && toolSlot_!=-1 ? toolSlot_ : slot);
        look_.worn.push_back({slot,row ? row->definition : 0,row ? static_cast<std::uint32_t>(row->x32) : 0});
    }
    // As last sent to the player. The bits of a rider belong to showing rides.
    look_.sheathed=sentSheathed_;
    look_.attached=sentAttached_;
    look_.active=sentActive_;
    look_.riding=ride.mounted();
    return look_;
}

void WorldEntry::bagChanged(int slot) {
    if (slot<0 || slot>500) throw std::invalid_argument("Invalid bag slot");
    craftCodes_.erase(slot);
    dirtyBag_.insert(slot);
    returned_.erase(slot);
}

void WorldEntry::crafted(Inventory const& before,Inventory const& after) {
    for (auto const& [slot,item]:before.bag) {
        if (after.bag.contains(slot)) continue;
        bagChanged(slot);
        craftCodes_[slot]=2;
    }
    for (auto const& [slot,item]:after.bag) {
        auto old=lookup(before.bag,slot);
        if (old && *old==item) continue;
        bagChanged(slot);
        if (!old || item.definition!=old->definition || item.count>old->count) craftCodes_[slot]=3;
        else if (item.count<old->count) craftCodes_[slot]=2;
    }
}

void WorldEntry::wornChanged(int slot,bool removed) {
    if (auto handle=handles_.find(slot);handle!=handles_.end()) {
        dirtySlots_.insert(slot);
        dirtyHandles_.insert(handle->second);
        if (removed) handles_.erase(handle);
        pairsDirty_=true;
    }
}

void WorldEntry::draw() {
    stow_={};
    if (!drawn_) drawn_=masksDirty_=true;
}

void WorldEntry::sheathe() {
    if (drawn_) masksDirty_=true;
    drawn_=false;
    drawnSlot_=-1;
    stow_={};
    mainAttach_=shieldAttach_={};
}

void WorldEntry::holdTool(int slot) {
    // Gathering temporarily presents the tool in the visible hand. Preserve
    // its real slot and owned handle, including the order of the loadout.
    if (slot<33 || slot>36 || !handles_.contains(slot) || handles_.contains(9)) slot=-1;
    if (slot==toolSlot_) return;
    // The owned item remains in its actual slot. Refresh that same handle
    // alongside the visible slot 9 and loadout pair, in both directions
    // (FINDINGS-gathering, "Tool swap"). Never select a tool as a weapon.
    for (int changed:{toolSlot_,slot}) {
        if (changed==-1) continue;
        dirtySlots_.insert(changed);
        if (auto it=handles_.find(changed);it!=handles_.end()) dirtyHandles_.insert(it->second);
    }
    dirtySlots_.insert(9);
    toolSlot_=slot;
    mainAttach_=shieldAttach_=stow_={};
    pairsDirty_=true;
}

void WorldEntry::abilityAnimation(std::uint16_t seq,std::uint16_t sid) {
    ability_=sid;
    if (sid && animations_.size()<32) animations_.push_back({seq,sid});
}

// INFERRED from recorded blows. Guarded: 1438 standing, 1431 walking. Open: by
// the side of the body the blow comes from, 74 of 78. During a strike the front
// clip whatever the side, 167 of 171.
std::uint16_t WorldEntry::hitClip(Impact const& hit) {
    if (hit.blocked) return hit.moving ? recoilWalking : recoilStanding;
    double x=hit.attacker.x-hit.victim.x,y=hit.attacker.y-hit.victim.y;
    if (hit.striking || std::hypot(x,y)<1e-3) return flinchFront;
    constexpr auto pi=std::numbers::pi;
    auto off=std::remainder(std::atan2(-x,y)-hit.facing,2*pi);
    if (std::abs(off)<=pi/4) return flinchFront;
    if (std::abs(off)>=3*pi/4) return flinchBack;
    return off>0 ? flinchLeft : flinchRight;
}

void WorldEntry::impact(ShedStream& stream,Impact const& hit) {
    // Type 1927 uses seven fields per mask. Only a blow with the
    // guard flag names its source; 484 recorded ones without it never did. An open blow says "none"
    // each time, so a previous block's GDE cannot stay. A resolved block retains the attack row with its
    // separate block displacement. ClientCombat has already resolved the
    // generic recoil and any Grit suppression, including for unknown rows.
    auto half=[](double n) {
        auto magnitude=std::abs(n);
        unsigned sign=n<0 ? 0x8000 : 0;
        if (magnitude<0x1p-14) return sign|static_cast<unsigned>(std::nearbyint(magnitude*0x1p24));
        int exponent{};
        auto mantissa=std::frexp(magnitude,&exponent);
        return sign|static_cast<unsigned>((exponent+13)*1024+std::nearbyint(mantissa*2048));
    };
    double x=hit.victim.x-hit.attacker.x,y=hit.victim.y-hit.attacker.y,z=hit.victim.z-hit.attacker.z;
    double length=std::hypot(x,y,z);
    Writer out;
    out.fragment(31,1927,1,0xff);
    out.byte(hit.count);
    out.byte(1); out.fixed(hit.blocked ? hit.source : 0xffffffffULL,8);
    out.fixed(hit.table,4);
    out.fixed(hit.table ? hit.row : 0,2);
    for (auto axis:{x,y,z}) out.fixed(length>1e-6 ? half(axis/length) : 0,2);
    for (auto axis:hit.distance) out.fixed(half(axis),2);
    out.real(hit.table ? hit.stun : 0.);
    out.fields({3,static_cast<std::uint8_t>(hit.blocked ? 129 : 0),0}); // no attacker level, as in all 501 recorded
    stream.updates.set(1,31,std::move(out.data));
    if (hit.stun>0 && std::hypot(hit.distance[0],hit.distance[1],hit.distance[2])>.1)
        push_=std::min(1.,hit.stun);
    // Use the same local input clock as weapon actions. Persistent world
    // ticks may originate days before the current character was loaded.
    guardRecoil(true,sequence_,hitClip(hit));
}

void WorldEntry::settleImpact(ShedStream& stream) {
    Writer out;
    out.fragment(31,1927,1,0x41);
    out.byte(0); out.real(0);
    stream.updates.set(1,31,std::move(out.data));
    guardRecoil(false,sequence_);
}

void WorldEntry::guardRecoil(bool active,std::uint64_t tick,std::uint16_t clip) {
    if (!active && !recoil_) return;
    if (active) { recoilClip_=clip; recoilAt_=Clock::now(); }
    recoil_=active;
    recoilDirty_=true;
    // The input clock wraps at 16 bits. Compare elapsed frames with the
    // lead from multiple changes on one frame, never the raw timestamps.
    auto frame=static_cast<std::uint16_t>(tick);
    auto elapsed=static_cast<std::uint16_t>(frame-recoilFrame_);
    auto lead=static_cast<std::uint16_t>(recoilStarted_-recoilFrame_);
    recoilStarted_=elapsed>lead ? frame : static_cast<std::uint16_t>(recoilStarted_+1);
    recoilFrame_=frame;
}

ShownState::Hit WorldEntry::hitShown() const {
    if (!recoil_) return {0,recoilStarted_,0,0};
    return {hitState,recoilStarted_,recoilClip_,
            std::min(1.9f,std::chrono::duration<float>(Clock::now()-recoilAt_).count())};
}

void WorldEntry::mana(double value) {
    if (std::isfinite(value) && value>=0 && value!=sentMana_) mana_=value;
    else if (value==sentMana_) mana_.reset();
}

namespace {
int selectedSlot(Inventory const& inv,std::string_view hand) {
    if (hand=="25" && inv.worn.contains(25)) return 25;
    if (inv.worn.contains(24)) return 24;
    return inv.worn.contains(25) ? 25 : -1;
}

// Only use attachment markers verified in the local animation definitions
// (gear.NATIVE_DRAW_MARKERS). Other weapons attach on selection.
std::pair<int,int> drawMarkers(Damage const* damage,Item const& weapon) {
    if (!damage) return {};
    std::string row;
    try { row=damage->weapon(weapon); }
    catch (std::invalid_argument const&) { return {}; }
    if (row.empty() || row.back()<'1' || row.back()>'5') return {};
    auto tier=row.back();
    row.pop_back();
    if (row=="swordt") return {4,11};
    if (tier<'2') return {};
    if (row=="muskett") return {5,0};
    if (row=="bowt") return {6,0};
    if (row=="2haxet") return {11,0};
    return {};
}
} // namespace

// When the hand lets go: "sheathe_weapon" in the clips of Sheathe_UpperBody,
// player.adb. Recorded: 12 records for the sword, 22 for the great axe.
static std::chrono::milliseconds stowTime(Damage const* damage,Item const& weapon) {
    std::string row;
    try { if (damage) row=damage->weapon(weapon); }
    catch (std::invalid_argument const&) {}
    while (!row.empty() && row.back()>='1' && row.back()<='5') row.pop_back();
    constexpr std::pair<std::string_view,int> marks[]={
        {"swordt",400},{"flailt",400},{"rapiert",300},{"hatchett",300},{"daggert",300},{"bowt",533},{"bowbt",533},
        {"2hgreatswordt",833},{"speart",900},{"spearbt",900},{"voidgauntlett",200},{"1helementalgauntlet_icet",800}};
    for (auto [name,ms]:marks) if (row==name) return std::chrono::milliseconds(ms);
    return std::chrono::milliseconds(733); // the other weapons for two hands
}

std::string_view WorldEntry::locomotion(Character const& character) const {
    if (toolSlot_!=-1) return {};
    if (!drawn_) return "unarmed";
    auto const& worn=character.inventory.worn;
    auto weapon=worn.find(drawnSlot_);
    if (!damage_ || weapon==worn.end()) return {};
    std::string row;
    try {row=damage_->weapon(weapon->second);}
    catch (std::invalid_argument const&) {return {};}
    if (row.empty() || row.back()<'1' || row.back()>'5') return {};
    row.pop_back();
    if (row=="swordt") return drawnSlot_==24 && worn.contains(27) ? "shield" : "sword";
    if (row=="2haxet") return "greataxe";
    if (row=="2hgreatswordt") return "greatsword";
    return {};
}

std::string_view WorldEntry::family(Character const& character) const {
    if (toolSlot_!=-1 || !drawn_ || !damage_) return {};
    auto const& worn=character.inventory.worn;
    auto item=worn.find(drawnSlot_);
    if (item==worn.end()) return {};
    std::string row;
    try { row=damage_->weapon(item->second); }
    catch (std::invalid_argument const&) { return {}; }
    while (!row.empty() && row.back()>='1' && row.back()<='5') row.pop_back();
    if (bool sword=row=="swordt";sword || row=="flailt") {
        // A shield is held in the same cases as in locomotion(). The tower shield has clips of its own.
        if (drawnSlot_!=24 || !worn.contains(27)) return sword ? "sword" : "flail";
        if (damage_->towerShield(worn.at(27))) return sword ? "tower" : "flailtower";
        return sword ? "shield" : "flailshield";
    }
    constexpr std::pair<std::string_view,std::string_view> kinds[]={{"speart","spear"},{"spearbt","spear"},{"hatchett","hatchet"},
        {"bowt","bow"},{"bowbt","bow"},{"muskett","musket"},{"2haxet","greataxe"},{"2hgreatswordt","greatsword"},{"2hhammert","hammer"},
        {"rapiert","rapier"},{"daggert","daggers"},{"blunderbusst","blunderbuss"},{"firestafft","fire"},{"lifestafft","life"},
        {"1helementalgauntlet_icet","ice"},{"voidgauntlett","void"}};
    for (auto [name,kind]:kinds) if (row==name) return kind;
    return {};
}

PlayerHand WorldEntry::hand(Character const& character) const {
    using Strike=PlayerHand::Strike;
    if (toolSlot_!=-1 || !drawn_ || !damage_) return {};
    auto item=character.inventory.worn.find(drawnSlot_);
    if (item==character.inventory.worn.end()) return {};
    try {
        if (damage_->ranged(item->second)) return {false,true};
        auto row=damage_->weapon(item->second);
        if (row.empty() || row.back()<'1' || row.back()>'5') return {true};
        row.pop_back();
        return {true,false,row=="speart" ? Strike::spear : row=="2haxet" ? Strike::greataxe :
                           row=="swordt" ? Strike::sword : row=="2hgreatswordt" ? Strike::greatsword : Strike::none};
    } catch (std::invalid_argument const&) { return {}; }
    catch (std::out_of_range const&) { return {}; }
}

double WorldEntry::viewDistance(Character const& character) const {
    // Empty hands keep the wide camera, even before the client says so.
    if (toolSlot_==-1 && !drawn_) return PlayerMovement::sheathed;
    if (toolSlot_!=-1 || !damage_) return PlayerMovement::melee;
    auto const& worn=character.inventory.worn;
    auto item=worn.find(drawnSlot_);
    if (item==worn.end()) return PlayerMovement::melee;
    if (locomotion(character)=="greataxe") return PlayerMovement::sheathed;
    try { return damage_->ranged(item->second) ? PlayerMovement::ranged : PlayerMovement::melee; }
    catch (std::invalid_argument const&) { return PlayerMovement::melee; }
    catch (std::out_of_range const&) { return PlayerMovement::melee; }
}

void WorldEntry::weapon(NativeInput const& input,Character const& character,std::string const& hand,
                        std::function<bool(int)> const& wield) {
    if (holdingTool()) return;
    auto current=selectedSlot(character.inventory,hand);
    // The key selects a hand. It must never move an item between loadout
    // slots, which requires a separate, instance-checked swap request.
    int slot=input.pressed(40) ? 24 : input.pressed(306) ? 25 :
             input.pressed(218) ? (current==24 ? 25 : 24) : -1;
    if (slot!=-1 && character.inventory.worn.contains(slot) && wield(slot)) {
        draw();
        if (slot!=current) masksDirty_=true;
    } else if (current!=-1 && (input.pressed(286) ||
               (input.held(168) && input.held(555) && (input.pressed(168) || input.pressed(555))))) {
        draw();
    } else if (current!=-1 && input.pressed(428) && !input.player().acting && !ride.mounted()) {
        // The game's "sheathe" puts a weapon away and takes it out again. In
        // four of four recordings it is gone at the mark of the weapon's clip.
        // Taking it out with this key is only known from the action lists.
        if (!drawn_) draw();
        else if (stow_==Clock::time_point{})
            stow_=Clock::now()+stowTime(damage_,character.inventory.worn.at(current));
    }
}

WorldEntry::Message WorldEntry::gearUpdate(ShedStream& stream,Character const& character,
                                            EquipmentRules const& rules,std::string_view hand) {
    if (!gearEvents_.empty()) return {0,std::exchange(gearEvents_,Bytes{})};
    if (levels_ && damage_ && (pairsDirty_ || food_!=character.foodBonus ||
                              spent_!=character.spent || statXp_!=character.xp)) {
        food_=character.foodBonus;
        spent_=character.spent;
        statXp_=character.xp;
        auto effective=levels_->effective(character);
        Writer stats;
        attributes(stats,character,*levels_,++progressSeq_);
        stream.updates.set(1,27,std::exchange(stats.data,{}));
        auto base=damage_->baseHealth(levels_->level(character),effective[0]);
        auto top=damage_->maxHealth(character,*levels_);
        if (base!=baseHp_ || top!=topHp_) {
            baseHp_=base;
            topHp_=top;
            limitsDirty_=true;
            healthDirty_=true;
        }
    }
    if (healthDirty_ || paceDirty_) {
        // A fragment that still waits is replaced, so name its entries again.
        bool waits=stream.updates.contains(1,43);
        healthPending_=healthDirty_ || (waits && healthPending_);
        pacePending_=paceDirty_ || (waits && pacePending_);
        healthDirty_=paceDirty_=false;
        std::vector<int> keys;
        if (healthPending_) keys.push_back(1);
        if (pacePending_) keys.push_back(53);
        Writer stats;
        stats.fragment(43,1525,2,1);
        changes(stats,keys,1,++progressSeq_,[](int){return true;},[&](int key){
            auto ratio=key==1 ? topHp_/baseHp_*10000. : pace_;
            auto rounded=std::round(ratio);
            stats.fixed(static_cast<unsigned>(std::abs(ratio-rounded)<1e-3 ? rounded : std::floor(ratio)),4);
            stats.byte(key==1);
        });
        stream.updates.set(1,43,std::move(stats.data));
    }
    auto now=Clock::now();
    bool markerDue=false;
    for (auto due:{&mainAttach_,&shieldAttach_}) {
        if (*due!=Clock::time_point{} && now>=*due) {
            *due={};
            markerDue=true;
        }
    }
    if (stow_!=Clock::time_point{} && now>=stow_) sheathe();
    auto const& inv=character.inventory;
    auto bonus=rules.carryBonus(inv)+temporaryCarry_;
    auto slot=selectedSlot(inv,hand);
    auto active=selectedHands(inv,slot);
    if (ride.mounted()) active|=15ULL<<46;
    auto selected=slot==-1 ? std::string_view{} : std::string_view(inv.worn.at(slot).instance);
    bool selectionChanged=active!=sentActive_ || selected!=sentWeaponInstance_;
    if (!pairsDirty_ && !masksDirty_ && !selectionChanged && !markerDue && !barDirty_ &&
        dirtyBag_.empty() && sentCarry_==bonus) return {};
    Writer out;
    // Stage whole fragments once per send, after all pending slot edits.
    auto seq=++gearSequence_;
    auto always=[](int){return true;};
    if (!dirtyHandles_.empty()) {
        std::map<int,int> slots;
        for (auto [place,h]:handles_) slots.emplace(h,place);
        out.fragment(2,5437,2,1);
        changes(out,{dirtyHandles_.begin(),dirtyHandles_.end()},2,seq,
            [&](int h){return slots.contains(h);},
            [&](int h){item(out,&inv.worn.at(slots.at(h)),rules);});
        stream.updates.set(1,2,std::exchange(out.data,{}));
    }

    auto shown=[&](int place)->Item const* {
        if (toolSlot_!=-1 && place==toolSlot_) return nullptr;
        return lookup(inv.worn,place==9 && toolSlot_!=-1 ? toolSlot_ : place);
    };
    auto indices=[&](auto const& slots,bool occupied) {
        std::vector<int> result;
        for (int i=0;i<int(slots.size());++i)
            if (dirtySlots_.contains(slots[i]) && (!occupied || shown(slots[i]))) result.push_back(i);
        return result;
    };
    auto visible=indices(visible_,false),hidden=indices(hidden_,false);
    auto vd=indices(visible_,true),hd=indices(hidden_,true);
    auto durability=[&](auto const& slots,auto const& keys) {
        changes(out,keys,0,seq,always,[&](int i){out.fixed(rules.condition(*shown(slots[i])).first,4);});
    };
    auto fullItems=[&](auto const& slots,auto const& keys) {
        changes(out,keys,0,seq,always,[&](int i){
            auto row=shown(slots[i]);
            item(out,row,rules,-1,!row ? 5 : slots[i]==9 && toolSlot_!=-1 ? 47 : 4);
        });
    };
    bool primary=dirtySlots_.contains(24),secondary=dirtySlots_.contains(25);
    bool masks=masksDirty_ || selectionChanged || dirtySlots_.contains(27) || dirtySlots_.contains(9);
    bool shield=slot==24 && inv.worn.contains(27) &&
                (!damage_ || damage_->supportsShield(inv.worn.at(slot)));
    auto mainBit=slot==-1 ? 0ULL : 1ULL<<slot;
    auto offBit=shield ? 1ULL<<27 : 0ULL;
    if (masks || markerDue) {
        if (slot==-1) sheathe();
        if (drawn_ && toolSlot_==-1 && slot!=drawnSlot_) {
            auto [main,off]=drawMarkers(damage_,inv.worn.at(slot));
            auto marker=[&](int frames) {
                return frames ? now+std::chrono::nanoseconds(1'000'000'000LL*frames/30) : Clock::time_point{};
            };
            mainAttach_=marker(main);
            shieldAttach_=marker(shield ? off : 0);
            drawnSlot_=slot;
        } else if (selected!=sentWeaponInstance_) mainAttach_=shieldAttach_={};
        if (!shield) shieldAttach_={};
    }
    auto inHand=toolSlot_!=-1 ? 1ULL<<9 : drawn_ ? (mainBit|offBit) : 0ULL;
    auto attached=inHand;
    if (now<mainAttach_) attached&=~mainBit;
    if (now<shieldAttach_) attached&=~offBit;
    // Match the native gear handler. Re-selecting the hand on an animation
    // marker can restart the client's weapon profile while it is attaching.
    // Only a changed selection or a replacement weapon needs activeMap.
    // A repair, refused edit or change of the inactive weapon can dirty a
    // slot without changing the combat profile. Leave the active map alone.
    unsigned maskFields=masks ? (selectionChanged ? 5u : 1u) : 0u;
    // First draw from rest only moves the holster. Do not publish a
    // spurious detach at frame zero before the actual attachment marker.
    if ((masks || markerDue) && attached!=sentAttached_) maskFields|=2;
    unsigned visualMask=maskFields|(visible.empty() ? 0u : 16u);
    if (pairsDirty_) {
        out.fragment(62,3183,visualMask ? 6 : 2,128|(!vd.empty()?1:0)|(!visible.empty()?2:0)|
                 (!hidden.empty()?4:0)|(!hd.empty()?16:0));
        durability(visible_,vd);
        fullItems(visible_,visible);
        fullItems(hidden_,hidden);
        durability(hidden_,hd);
        out.byte(8|(primary?2:0)|(secondary?4:0));
        if (primary) out.zeros(9); // loaded ammunition count followed by a 64-bit timestamp
        if (secondary) out.zeros(9);
        changes(out,{0},1,seq,always,[&](int){
            out.text("@lo_name 0");
            out.vlq(handles_.size());
            for (auto [place,h]:handles_) { out.fixed(place==toolSlot_ ? 9 : place,4); out.fixed(h,2); }
            out.fields({0,0});
        });
        if (visualMask) out.byte(visualMask);
    } else if (maskFields) out.fragment(62,3183,4,visualMask);
    if (masks) masksDirty_=false;
    if (maskFields) {
        constexpr auto holsters=(1ULL<<9)|(63ULL<<24);
        if (maskFields&1)
            std::cerr<<"Native hands seq="<<seq<<" selected="<<slot<<" drawn="<<drawn_
                     <<" definition="<<(slot==-1 ? 0 : inv.worn.at(slot).definition)
                     <<" tool="<<toolSlot_<<" shield="<<shield<<" active-change="<<bool(maskFields&4)<<'\n';
        auto sheathed=holsters & ~inHand;
        // Include delayed attachment-only updates in the timeline. The
        // game reports camera warnings in UTC, independently of sim ticks.
        auto tool=toolSlot_==-1 ? nullptr : lookup(inv.worn,toolSlot_);
        std::cerr<<"Native attachment seq="<<seq<<" utc_ms="
                 <<std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch()).count()
                 <<" hand="<<slot<<" tool-def="<<(tool ? tool->definition : 0)
                 <<" active="<<active<<" attached="<<attached<<" fields="<<unsigned(maskFields)<<'\n';
        auto writeMask=[&](std::uint64_t bits) { for (int i=0;i<7;++i) out.byte(bits>>(i*8)); };
        if (maskFields&1) writeMask(sentSheathed_=sheathed);
        if (maskFields&2) {
            writeMask(attached);
            sentAttached_=attached;
        }
        if (maskFields&4) {
            writeMask(active);
            sentActive_=active;
            sentWeaponInstance_=selected;
        }
    }
    changes(out,visible,0,seq,always,[&](int i){
        auto row=shown(visible_[i]);
        out.vlq(row ? row->definition : 0);
        out.byte(0);
        out.fixed(row ? row->x32 : 0,4);
        out.zeros(4);
    });
    if (!out.data.empty()) stream.updates.set(1,62,std::exchange(out.data,{}));
    if (barDirty_) {
        // As in mastery._sync_native_bar, publish the complete mapping once
        // after control and on weapon changes, after the hand selection.
        progression(out,character,true);
        stream.updates.set(1,46,std::exchange(out.data,{}));
        barDirty_=false;
    }
    if (!dirtyBag_.empty() || sentCarry_!=bonus) {
        out.fragment(61,1755,1,(dirtyBag_.empty()?0:1)|(sentCarry_!=bonus?4:0));
        if (!dirtyBag_.empty()) {
            while (bagSize_<=*dirtyBag_.rbegin()) dirtyBag_.insert(bagSize_++);
            changes(out,{dirtyBag_.begin(),dirtyBag_.end()},0,seq,always,[&](int i){
                int code=craftCodes_.contains(i) ? craftCodes_.at(i) : (returned_.contains(i) ? 5 : -1);
                item(out,lookup(inv.bag,i),rules,i,code);
            });
        }
        if (sentCarry_!=bonus) {
            out.fixed(bonus,4);
            sentCarry_=bonus;
        }
        stream.updates.set(1,61,std::move(out.data));
    }
    dirtySlots_.clear();
    dirtyBag_.clear();
    craftCodes_.clear();
    dirtyHandles_.clear();
    returned_.clear();
    pairsDirty_=false;
    return {}; // tick batches these with any movement and vitals due now
}

WorldEntry::Message WorldEntry::teleportNotice() const {
    // PlayerComponentClientFacet_OnTeleportWithLoadingScreen(true).
    auto msg=body(3951);
    msg.fixed(entity()+0xdf0ce8c98d27619dULL,8);
    msg.fixed(entity(),8);
    msg.byte(1);
    return {0,msg.bundle()};
}

void WorldEntry::place(Vec3 position) {
    if (std::ranges::any_of(Position{position.x,position.y,position.z},
                            [](double x){return !std::isfinite(x) || std::abs(x)>1000000.;}))
        throw std::invalid_argument("Invalid position correction");
    correction_=position;
}

// As one own death was recorded from start to end, without the respawn screen:
// the fall, a second in which nothing hurts, and the return. The client holds
// the player until the place is loaded.
void WorldEntry::falls(ShedStream& stream,double health,Clock::time_point now) {
    using namespace std::chrono_literals;
    auto tell=[&](unsigned slot,unsigned type,unsigned groups,bool on) {
        Writer out;
        out.fragment(slot,type,groups,1); out.byte(on);
        stream.updates.set(1,static_cast<std::uint16_t>(slot),std::move(out.data));
    };
    auto respawnWait=[&](double seconds) { // before the screen lets the player choose, -1 for nobody dead
        Writer out;
        out.fragment(9,3935,2,0x80); out.byte(0x20); out.real(seconds);
        stream.updates.set(1,9,std::move(out.data));
    };
    auto enter=[&](Fall next) {
        fall_=next; fallAt_=now;
        poseStarted_=static_cast<std::uint16_t>(sequence_);
    };
    // How long this player has been lying before the game ends it, from the
    // game's own table. Giving up ends it at once.
    constexpr auto lasts=120s;
    if (health>0) outright_=false;
    if (health<=0 && std::exchange(bornDead_,false)) {
        enter(Fall::dead); // the login record already said so
        stateDue_=true;
    } else if (health<=0 && !outright_ && fall_!=Fall::down && fall_!=Fall::dead) {
        enter(Fall::down);
        giveUp_=helped_=false;
        spared_=stateDue_=sparedDue_=true;
        tell(26,3752,2,false); // no interactions
        tell(64,670,1,true);   // could be helped up
    } else if (health<=0 && fall_!=Fall::dead && (outright_ || (giveUp_ && now-fallAt_>=1s) || now-fallAt_>=lasts)) {
        if (fall_!=Fall::down) {
            // INFERRED: no such death was recorded. Both steps in one.
            giveUp_=helped_=false;
            tell(26,3752,2,false);
        }
        enter(Fall::dead);
        recapDue_=stateDue_=true;
        sparedDue_=sparedDue_ || std::exchange(spared_,false);
        tell(64,670,1,false);
        tell(78,2930,1,false); // nothing left to help up
        respawnWait(0);
    } else if (health>0 && helped_ && (fall_==Fall::down || fall_==Fall::dead)) {
        // As two recorded duels ended: the same life goes on, in the same
        // place, and there is nothing to load.
        if (fall_==Fall::dead) respawnWait(-1);
        enter(Fall::up);
        helped_=false;
        rises_=stateDue_=true;
        // INFERRED: no getting up was recorded. The same mark in the fall's
        // animation is what the client was told for that one second.
        spared_=sparedDue_=true;
        freeSequence_=0;
        tell(26,3752,2,true);
        tell(64,670,1,false);
        tell(78,2930,1,false);
    } else if (health>0 && (fall_==Fall::down || fall_==Fall::dead)) {
        if (fall_==Fall::dead) respawnWait(-1);
        enter(Fall::held);
        life_=nowNs()-epoch;
        sparedDue_=std::exchange(spared_,false);
        stateDue_=true;
        putDown_.reset();
        freeSequence_=0;
        tell(26,3752,2,true);
        tell(64,670,1,false);
    } else if (spared_ && now-fallAt_>=(health>0 ? 2s : 1s)) { // getting up takes 2 s
        spared_=false;
        sparedDue_=true;
    }
    if (fall_==Fall::held) {
        // The camera of somebody who still loads is elsewhere or missing.
        bool there=putDown_ && now-putDownAt_>=2s && std::ranges::any_of(views_,[&](ClientView const& v) {
            return std::hypot(v.camera.x-putDown_->x,v.camera.y-putDown_->y)<=30;
        });
        if (there || now-fallAt_>=30s) fall_=Fall::freed;
    }
}

// What the respawn screen says about the death. Only the killer and the
// times are known here. The rest is as empty as for a death without a killer.
WorldEntry::Message WorldEntry::recap() {
    auto lived=nowNs()-epoch-life_;
    longestLife_=std::max(longestLife_,lived);
    auto out=body(4299);
    out.fixed((entity()^0x38aac36806e02da2ULL)+0xf2effb82abafe4c2ULL,8);
    out.fixed(entity(),8);
    out.text(killer_); out.zeros(2); out.zeros(4); // no character, no stream, no viewers
    out.real(lived/1e9); out.real(longestLife_/1e9);
    out.byte(0);
    for (int crest=0;crest<2;++crest) { out.zeros(2); for (int i=0;i<4;++i) out.real(1); }
    out.zeros(19); // no portrait, no player, no war, no rank
    out.hex("0000000000000000000100ffffffff00000033000000000000"); // no weapon
    out.zeros(4);
    return {0,out.bundle()};
}

WorldEntry::Message WorldEntry::tick(ShedStream& stream,double health) {
    if (!finished() || !std::isfinite(health) || health<0) return {};
    if (health<=0) {
        sheathe();
        animations_.clear();
        guardRecoil(false,recoilStarted_);
    }
    auto now=Clock::now();
    if (released_) falls(stream,health,now);
    if (std::exchange(recapDue_,false)) return recap();
    if (!campAnswer_.empty()) return {0,std::exchange(campAnswer_,{})};
    if (!recallAnswer_.empty()) return {0,std::exchange(recallAnswer_,{})};
    if (!campRef_.empty() && released_) {
        stream.updates.set(1,25,std::exchange(campRef_,{}));
        Writer placed;
        placed.fragment(23,2270,2,1); placed.byte(campStands_); // one thing of theirs stands
        stream.updates.set(1,23,std::move(placed.data));
    }
    if (!homeChanges_.empty() && released_ && !stream.updates.contains(1,20)) {
        stream.updates.set(1,20,std::move(homeChanges_.front()));
        homeChanges_.pop_front();
    }
    if (!answered_ && stream.updates.empty())
        if (auto record=copy(now); !record.bytes.empty()) return record;
    if (correction_ && released_) {
        // The client accepts a position only with a new migration id.
        teleport_=static_cast<std::uint8_t>(teleport_%255+1);
        Writer payload;
        payload.fields({16,11,1});
        // After a place reply the client still holds a short offset and no
        // layers. Both would be applied to the body it puts down.
        payload.vlq((layersHidden_ ? 1ULL<<10 : 0)|(1ULL<<27)|(1ULL<<31)|(fall_==Fall::held ? 1ULL<<42 : 0)|
                    (layersHidden_ ? 1ULL<<47 : 0));
        if (layersHidden_) payload.fields({255,255,255});
        payload.real(correction_->x); payload.real(correction_->y);
        payload.fixed(height(correction_->z+1.),2); // clears the ground
        payload.byte(teleport_);
        if (fall_==Fall::held) {
            payload.byte(83); // loading
            putDown_=correction_; putDownAt_=now;
        }
        if (std::exchange(layersHidden_,false)) payload.byte(4);
        correction_.reset();
        reply_.reset(); // named before the player was put elsewhere
        // Keep actor births and other queued deltas out of the migration.
        WorldUpdates migration;
        migration.set(1,16,std::move(payload.data));
        return {1,stream.publish(migration)};
    }
    if (!stream.updates.contains(1) && released_ && !notified_) {
        // Same post-control ordering as opening.player_notifications.
        // Earlier calls can arrive before the client creates its components.
        auto entity=entityOf(player_);
        auto storage=searchNotification(entity);
        auto queue=body(4970);
        queue.fixed(entity+0x8de633590b8fbee0ULL,8); queue.fixed(entity,8); queue.fixed(1,8);
        Writer notification;
        for (int i=0;i<3;++i) notification.raw(storage);
        notification.raw(queue.bundle());
        notified_=true;
        return {0,std::move(notification.data)};
    }
    if (!stream.updates.contains(1) && now-lastClock_>=std::chrono::seconds(3)) {
        auto time=body(335); time.fixed(nowNs()-epoch,8);
        lastClock_=now;
        return {0,time.bundle()};
    }
    bool vitals=limitsDirty_ || stateDue_ || sparedDue_ || mana_ || health!=sentHealth_ || now-lastVitals_>=std::chrono::seconds(1);
    bool animate=released_ && !animations_.empty();
    // A guard hit is a held layer, not a one-frame pulse. Carry its same
    // start stamp on movement updates until settle, as the original host
    // does. Only a transition can force a packet ahead of the normal rate.
    bool recoil=released_ && (recoilDirty_ || recoil_);
    // Lying, held or getting up, the client takes the pose from every record.
    bool posed=fall_==Fall::down || fall_==Fall::dead || fall_==Fall::held || fall_==Fall::up;
    bool move=positioned_ && (animate || (released_ && recoilDirty_) || (posed && stateDue_) ||
                              now-lastMove_>=std::chrono::milliseconds(45));
    // One answer per record, as soon as it is there. A second one for the
    // same record could move the player twice.
    bool replies=released_ && reply_ && fall_==Fall::none;
    if (replies)
        move=positioned_ && now-lastMove_>=std::chrono::milliseconds(replied_==reply_->record ? 250 : 20);
    if (!move && !vitals && stream.updates.empty()) return {};
    Writer payload;
    auto seq=stream.nextSequence();
    if (vitals) {
        // Before or with every recorded loss the client is told that the
        // change is a hurt. A heal does not take that back.
        bool hurts=!hurt_ && sentHealth_>=0 && health<sentHealth_;
        unsigned more=(sparedDue_ ? 0x10u : 0u)|(limitsDirty_ ? 0x40u : 0u);
        bool gone=fall_==Fall::dead, back=stateDue_ && !gone && fall_!=Fall::down;
        payload.fragment(41,15,(mana_ ? 2 : 0)|1,1|(stateDue_ ? 4 : 0)|(back || hurts ? 8 : 0)|(limitsDirty_ ? 0x10 : 0)|(more ? 0x80 : 0));
        payload.real(health);
        if (stateDue_) { // with the two minutes of the fall, in ms, after giving up
            payload.byte(back ? 0 : gone ? 1 : 2); payload.fixed(life_,8);
            payload.fixed(gone ? 120000 : 0,8); payload.byte(255);
        }
        if (back) payload.byte(0); // no change to show as healing
        else if (hurts) payload.byte(3);
        hurt_=!back && (hurt_ || hurts);
        if (limitsDirty_) payload.real(baseHp_);
        if (more) payload.byte(more);
        if (sparedDue_) payload.byte(spared_);
        if (limitsDirty_) payload.fixed(static_cast<unsigned>(std::ceil(topHp_)),2);
        limitsDirty_=stateDue_=sparedDue_=false;
        sentHealth_=health;
        if (mana_) {
            payload.byte(1);
            payload.real(*mana_);
            sentMana_=*mana_;
            mana_.reset();
        }
        stream.updates.set(1,41,std::exchange(payload.data,{}));
        lastVitals_=now;
    }
    // Movement packets can get lost, so like the original each one repeats
    // the water depth until the client has it. It follows all other fields.
    bool deep=released_ && depthDue_;
    // The fourth state triplet is independent of the weapon's action
    // layer. Merge it into the movement record so neither replaces it. The
    // original names the time in the clip with every record while it plays.
    constexpr auto hitLayer=(1ULL<<8)|(7ULL<<22);
    auto hitTime=[&] {
        if (!recoil) return;
        double seconds=recoil_ ? std::min(1.9,std::chrono::duration<double>(now-recoilAt_).count()) : 0;
        payload.byte(static_cast<unsigned>((seconds+2)*63.75));
    };
    auto hitPose=[&] {
        if (!recoil) return;
        payload.vlq(recoil_ ? hitState : 0);
        payload.fixed(recoilStarted_&0xffff,2);
        payload.vlq(recoil_ ? recoilClip_ : 0);
        recoilDirty_=false;
    };
    auto depth=[&] {
        if (!deep) return;
        payload.fields({2,depth_});
        if (!depthSequence_ || seq-depthSequence_>=60) depthSequence_=seq;
    };
    if (move && replies) {
        // The record's own number and the place after it, always together. A
        // number alone would mean the last place sent. Without layers the
        // client compares no animation, which this server can't answer yet.
        payload.fields({16,11}); payload.byte(deep ? 3 : 1);
        payload.vlq(3ULL|(1ULL<<10)|(7ULL<<25)|(1ULL<<40)|(1ULL<<47)|(recoil ? hitLayer : 0));
        payload.byte(reply_->record&0xff); payload.byte(0);
        hitTime();
        payload.fields({255,255,255}); // no offset from the place below
        hitPose();
        payload.byte(reply_->record>>8); payload.byte(0);
        payload.real(reply_->place.x); payload.real(reply_->place.y);
        payload.fixed(height(reply_->place.z),2);
        payload.fixed((nowNs()-epoch)/1000,8);
        payload.byte(0);
        depth();
        layersHidden_=true;
        replied_=reply_->record;
        animations_.clear();
        stream.updates.set(1,16,std::move(payload.data));
        lastMove_=now;
    } else if (move) {
        auto old=sequence_/4;
        // After place replies the client compares any record it still has
        // with the last place. Name one it can't have.
        if (replied_ && static_cast<std::uint16_t>(sequence_-old)<128) old^=0x8000;
        payload.fields({16,11}); payload.byte(released_ && !deep ? 1 : 3);
        constexpr auto layers=(7ULL<<13)|(1ULL<<17);
        // State, clip and the time in it, for the body and the empty upper body.
        constexpr auto pose=(3ULL<<2)|(31ULL<<13);
        bool tells=!released_ || fall_==Fall::held || fall_==Fall::freed;
        if (posed) animate=false;
        payload.vlq(3ULL|(3ULL<<25)|(1ULL<<40)|(tells ? (1ULL<<42) : 0)|
                    (posed ? pose : animate ? layers : 0)|(recoil ? hitLayer : 0)|(layersHidden_ ? 1ULL<<47 : 0));
        payload.byte(old); payload.byte(0);
        if (posed) {
            // Getting up is named in one record, standing in all later ones.
            // INFERRED: 1515 is from the duels, the other get-up was never recorded.
            bool rises=fall_==Fall::up && std::exchange(rises_,false);
            bool down=rises || fall_==Fall::down || fall_==Fall::dead;
            payload.byte(127); payload.fixed(halfFloat(std::chrono::duration<double>(now-fallAt_).count()),2);
            hitTime();
            payload.vlq(down ? 1 : 31); payload.fixed(poseStarted_,2); payload.vlq(rises ? 1515 : fall_==Fall::dead ? 1509 : down ? 2128 : 1081);
            payload.vlq(down ? 0 : 45); payload.fixed(poseStarted_,2);
            if (fall_==Fall::up && !rises && (!freeSequence_ || seq-freeSequence_>=60)) freeSequence_=seq;
        }
        if (!posed) hitTime();
        if (animate) {
            auto [sequence,sid]=animations_.front();
            animations_.pop_front();
            payload.byte(8);
            payload.fixed(sequence,2);
            payload.vlq(sid);
            payload.fixed(sequence,2);
        }
        hitPose();
        payload.byte(old>>8); payload.byte(0);
        payload.fixed((nowNs()-epoch)/1000,8);
        if (!released_) {
            payload.fields({3,1,0});
            if (!releaseSequence_ || seq-releaseSequence_>=60) releaseSequence_=seq;
        } else if (tells) {
            payload.byte(fall_==Fall::held ? 83 : 3); // loading, or in control
            if (fall_==Fall::freed && (!freeSequence_ || seq-freeSequence_>=60)) freeSequence_=seq;
        }
        if (std::exchange(layersHidden_,false)) payload.byte(4);
        depth();
        stream.updates.set(1,16,std::move(payload.data));
        lastMove_=now;
    }
    return {1,ShedStream::envelope(stream.updates.take(),seq,context_)};
}
} // namespace everward
#endif
