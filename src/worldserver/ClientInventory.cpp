#include "worldserver/ClientInventory.hpp"
#include "worldserver/Gateway.hpp"
#include "worldserver/QuestCommands.hpp"
#include "game/Trades.hpp"
#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace everward {
namespace {
using Id = std::int64_t;
using Key = std::uint32_t;

void check(bool ok) {
    if (!ok) throw std::runtime_error("Invalid local character display data");
}

void require(bool ok) {
    if (!ok) throw std::invalid_argument("Invalid character request");
}

struct Row {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt{nullptr,sqlite3_finalize};
    Row(sqlite3* db, char const* sql) {
        sqlite3_stmt* raw{};
        int result = sqlite3_prepare_v2(db,sql,-1,&raw,nullptr);
        stmt.reset(raw);
        check(result==SQLITE_OK);
    }
    void bind(int i, std::string_view s) {
        check(sqlite3_bind_text(stmt.get(),i,s.data(),static_cast<int>(s.size()),SQLITE_TRANSIENT)==SQLITE_OK);
    }
    void integer(int i, Id n) { check(sqlite3_bind_int64(stmt.get(),i,n)==SQLITE_OK); }
    bool next() {
        auto rc = sqlite3_step(stmt.get());
        check(rc==SQLITE_ROW || rc==SQLITE_DONE);
        return rc==SQLITE_ROW;
    }
    int type(int i) const { return sqlite3_column_type(stmt.get(),i); }
    Id number(int i) const { return sqlite3_column_int64(stmt.get(),i); }
    double real(int i) const { return sqlite3_column_double(stmt.get(),i); }
    std::string text(int i) const {
        auto* s = reinterpret_cast<char const*>(sqlite3_column_text(stmt.get(),i));
        return s ? std::string(s,static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(),i))) : "";
    }
};

void store(sqlite3* db, Id id, std::string_view name, std::string const& json) {
    Row row(db,R"sql(
        INSERT INTO character_state(character_id,system,data,updated_at)
        VALUES(?1,?2,json(?3),CURRENT_TIMESTAMP)
        ON CONFLICT(character_id,system) DO UPDATE SET data=excluded.data,updated_at=excluded.updated_at
    )sql");
    row.integer(1,id);
    row.bind(2,name);
    row.bind(3,json);
    check(!row.next());
}

std::string list(auto const& values) {
    std::string result = "[";
    for (auto n : values) {
        if (result.size()>1) result += ',';
        result += std::to_string(n);
    }
    return result + ']';
}

void add(std::string& object, Id key, std::string const& value) {
    if (object.size()>1) object += ',';
    object += '"' + std::to_string(key) + "\":" + value;
}

std::string progress(Character const& c, Combat const& combat) {
    auto& levels = combat.levels();
    auto next = levels.nextExperience(c);
    auto rank = levels.level(c);
    auto points = levels.effective(c);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << std::boolalpha << R"({"level":)" << rank-1 << R"(,"xp":)" << c.xp
        << R"(,"rested":)" << c.rested << R"(,"next":)" << (next ? std::to_string(*next) : "null")
        << R"(,"house_milestones":)" << ((rank>=15)+(rank>=35)+(rank>=55))
        << R"(,"unspent":)" << levels.unspent(c) << R"(,"reset":)" << c.reset
        << R"(,"reset_cost":)" << levels.respecCost(c)
        << R"(,"base_health":)" << combat.damage().baseHealth(rank,points[0]) << R"(,"attributes":[)";
    for (std::size_t i=0; i<points.size(); ++i) out << (i?",":"") << c.spent[i]+5;
    out << R"(],"attribute_bonuses":[)";
    bool first = true;
    for (std::size_t i=0; i<points.size(); ++i) {
        auto bonus = points[i]-c.spent[i]-5;
        if (!bonus) continue;
        out << (first?"":",") << '[' << i << ',' << bonus << ']';
        first = false;
    }
    return out.str()+"]}";
}

void progression(sqlite3* db, Character const& c, Combat const& combat) {
    std::string attrs="{", bought="{", bars="{", skills="{";
    std::vector<Key> chosen;
    for (std::size_t i=0; i<c.spent.size(); ++i)
        if (c.spent[i]) add(attrs,static_cast<Id>(i),std::to_string(c.spent[i]));
    for (auto const& [pool,m] : c.mastery) {
        add(skills,pool,list(std::array<Id,2>{m.rank,m.xp}));
        if (!m.bought.empty()) {
            add(bought,pool,list(m.bought));
            add(bars,pool,list(m.slots));
            chosen.push_back(pool);
        }
    }
    for (auto const& [id,s] : c.trades) add(skills,id,list(std::array<Id,2>{s.rank,s.xp}));
    add(skills,tradeKey("azoth_currency"),list(std::array<Id,2>{0,c.quests.azoth}));
    store(db,c.id,"attributes",R"({"spent":)"+attrs+R"(},"reset":)"+(c.reset?"true":"false")+"}");
    store(db,c.id,"abilities",R"({"version":1,"bought":)"+bought+R"(},"slots":)"+bars+
          R"(},"chosen":)"+list(chosen)+"}");
    // Keep unknown legacy skill keys, replacing every native trade and weapon rank.
    Row row(db,R"sql(
        UPDATE character_state SET data=json_set(data,
            '$.progress',json_patch(coalesce(json_extract(data,'$.progress'),'{}'),?2),
            '$.xp',json_object('level',?3,'experiencePoints',?4,'restedExp',?5))
        WHERE character_id=?1 AND system='tradeskill'
    )sql");
    row.integer(1,c.id);
    row.bind(2,skills+"}");
    row.integer(3,combat.level(c.id)-1);
    row.integer(4,c.xp);
    row.integer(5,c.rested);
    check(!row.next() && sqlite3_changes(db)==1);
}

struct Metadata {
    int handle{-1}, slot{-1}, code{17};
    Id stamp{};
    std::string gems{"[0,0,0,0]"}, skin{"[0,0,0,0]"};
};

// Recreate the host's application document for login. Keep only auxiliary
// appearance fields from the same instance. Missing bag slots stay empty.
std::string itemDocument(Item const& item, int slot, Metadata const& meta, Id& stamp, EquipmentRules const& rules) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    int code = slot<0 ? 17 : (meta.slot==slot ? meta.code : 5);
    // The packed field is the maximum. The first vector entry is the
    // current value, including after the item spent time outside the bag.
    auto maximum=rules.durabilityLimit(item);
    auto packed = ((((static_cast<Id>(item.count)*64+code)*502+(slot<0?501:slot))*1048576+
                   item.definition)*8001)+maximum;
    out << R"({"packed":)" << packed << R"(,"e8001":)" << maximum << R"(,"f20":)" << item.definition
        << R"(,"c502":)" << slot << R"(,"b6":)" << code << R"(,"top":)" << item.count
        << R"(,"v":[)" << item.durability
        << ',' << (slot>=0 && slot!=meta.slot ? ++stamp : meta.stamp)
        << ',' << item.score;
    for (auto perk : item.perks) out << ',' << perk;
    out << R"(],"b":)" << meta.gems << R"(,"instance":")" << item.instance
        << R"(","tail":)" << item.flags << R"(,"x32":)" << item.x32 << R"(,"xb":)" << meta.skin << '}';
    return out.str();
}

void equipment(sqlite3* db, Character const& c, EquipmentRules const& rules) {
    std::map<std::string,Metadata> metadata;
    std::set<int> taken;
    Id stamp{},seq{};
    {
        Row old(db,R"sql(
            SELECT coalesce(json_extract(data,'$.stamp'),0),coalesce(json_extract(data,'$.seq'),0)
            FROM character_state WHERE character_id=?1 AND system='inventory'
        )sql");
        old.integer(1,c.id);
        check(old.next());
        stamp=old.number(0);
        seq=old.number(1);
        Row rows(db,R"sql(
            WITH doc AS (SELECT data FROM character_state WHERE character_id=?1 AND system='inventory'),
            raw AS (SELECT key AS slot,-1 AS handle,value AS it FROM doc,json_each(data,'$.bag')
                UNION ALL SELECT -1,CAST(key AS INTEGER),value FROM doc,json_each(data,'$.owned'))
            SELECT json_extract(it,'$.instance'),handle,slot,json_extract(it,'$.b6'),
                json_extract(it,'$.v[1]'),json_extract(it,'$.b'),json_extract(it,'$.xb')
            FROM raw WHERE json_extract(it,'$.top')>0
        )sql");
        rows.integer(1,c.id);
        while (rows.next()) {
            auto& meta=metadata[rows.text(0)];
            meta.handle=static_cast<int>(rows.number(1));
            meta.slot=static_cast<int>(rows.number(2));
            meta.code=static_cast<int>(rows.number(3));
            meta.stamp=rows.number(4);
            if (rows.type(5)==SQLITE_TEXT) meta.gems=rows.text(5);
            if (rows.type(6)==SQLITE_TEXT) meta.skin=rows.text(6);
            if (meta.handle>=0) taken.insert(meta.handle);
            stamp=std::max(stamp,meta.stamp);
        }
    }
    check(stamp>=0 && stamp<std::numeric_limits<Id>::max()-501);
    std::map<int,Item const*> handles;
    for (auto const& [handle,item] : c.inventory.reserve) {
        handles.emplace(handle,&item);
        taken.insert(handle);
    }
    std::string refs="[";
    for (auto const& [slot,item] : c.inventory.worn) {
        int handle=metadata[item.instance].handle;
        if (handle<0 || handles.contains(handle)) {
            handle=0;
            while (taken.contains(handle)) ++handle;
            check(handle<=65535);
        }
        taken.insert(handle);
        handles.emplace(handle,&item);
        if (refs.size()>1) refs+=',';
        refs+=list(std::array{slot,handle});
    }
    refs+=']';
    std::string owned="{", bag="[";
    for (auto const& [handle,item] : handles)
        add(owned,handle,itemDocument(*item,-1,metadata[item->instance],stamp,rules));
    Item blank{"00000000-0000-0000-0000-000000000000"};
    int next=0;
    for (auto const& [slot,item] : c.inventory.bag) {
        while (next<slot) {
            if (next++) bag+=',';
            bag+=itemDocument(blank,-1,Metadata{},stamp,rules);
        }
        if (next++) bag+=',';
        bag+=itemDocument(item,slot,metadata[item.instance],stamp,rules);
    }
    // The host migrates unmarked documents from legacy item numbering.
    // Native item definitions already use the current catalog.
    store(db,c.id,"inventory",R"({"version":1,"item_index":"current","currency":)"+std::to_string(c.currency)+
          R"(,"bag":)"+bag+R"(],"owned":)"+owned+R"(},"seq":)"+std::to_string(seq)+
          R"(,"stamp":)"+std::to_string(stamp)+"}");
    // Only loadout zero is worn. Other sets keep references to items still
    // owned, so a freed handle cannot attach a future item to an old set.
    Row sets(db,R"sql(
        WITH docs AS (SELECT data FROM character_state WHERE character_id=?1 AND system='inventory'),
        entries AS (SELECT key AS idx,value AS data FROM character_state,json_each(data,'$.loadouts')
                     WHERE character_id=?1 AND system='loadouts'),
        retained AS (SELECT idx,json_set(data,'$[1].a',json((
                        SELECT json_group_array(json(r.value)) FROM json_each(data,'$[1].a') r
                        WHERE EXISTS(SELECT 1 FROM docs,json_each(docs.data,'$.owned') o
                                     WHERE CAST(o.key AS INTEGER)=json_extract(r.value,'$[1]'))
                     ))) AS updated FROM entries WHERE idx<>'0')
        UPDATE character_state SET data=json_set(data,'$.version',1,'$.loadouts',
            json_set((SELECT json_group_object(idx,json(updated)) FROM retained),'$."0"',
              json_set(coalesce(json_extract(data,'$.loadouts."0"'),'["@lo_name 0",{"flag":0,"b":[]}]'),
                       '$[1].a',json(?2))))
        WHERE character_id=?1 AND system='loadouts'
    )sql");
    sets.integer(1,c.id);
    sets.bind(2,refs);
    check(!sets.next() && sqlite3_changes(db)==1);
}

constexpr auto equipmentSql = R"sql(
WITH docs AS (
    SELECT i.data AS inv,l.data AS sets,s.data AS skills
    FROM character_state i, character_state l, character_state s
    WHERE i.character_id=?1 AND i.system='inventory'
      AND l.character_id=?1 AND l.system='loadouts'
      AND s.character_id=?1 AND s.system='tradeskill'
), raw AS (
    SELECT 0 AS worn,CAST(j.key AS INTEGER) AS handle,j.value AS it FROM docs,json_each(inv,'$.bag') j
    UNION ALL
    SELECT 1,CAST(j.key AS INTEGER),j.value FROM docs,json_each(inv,'$.owned') j
), items AS (
    SELECT worn,handle,json_object(
        CASE WHEN worn THEN 'handle' ELSE 'slot' END,handle,
        'item_index',json_extract(it,'$.f20'),'count',json_extract(it,'$.top'),
        'instance',json_extract(it,'$.instance'),'state',json((
            SELECT json_group_object(a.key,json(a.value)) FROM json_each(it) a
            WHERE a.key IN ('e8001','v','b','tail','x32','xb') AND
            CASE WHEN a.type='array' THEN EXISTS(SELECT 1 FROM json_each(a.value) WHERE value<>0)
            ELSE a.value<>0 END
        ))) AS summary
    FROM raw WHERE json_extract(it,'$.top')>0 AND trim(json_extract(it,'$.instance'),'0-')<>''
), sets AS (
    SELECT CAST(j.key AS INTEGER) AS idx,json_extract(j.value,'$[0]') AS name,
           json_extract(j.value,'$[1].a') AS refs FROM docs,json_each(docs.sets,'$.loadouts') j
), slots AS (
    SELECT s.idx,j.value AS ref,i.summary AS summary FROM sets s,json_each(s.refs) j
    JOIN items i ON i.worn=1 AND i.handle=json_extract(j.value,'$[1]')
)
SELECT json_object('currency',json_extract(inv,'$.currency'),
        'bag',json((SELECT json_group_array(json(summary)) FROM
                       (SELECT summary FROM items WHERE worn=0 ORDER BY handle))),
        'owned',json((SELECT json_group_array(json(summary)) FROM
                       (SELECT summary FROM items WHERE worn=1 ORDER BY handle)))),
    (SELECT json_group_array(json_object('index',idx,'name',name,'slots',json((
        SELECT json_group_array(json_set(summary,'$.slot',json_extract(ref,'$[0]'))) FROM
          (SELECT ref,summary FROM slots WHERE slots.idx=s.idx ORDER BY json_extract(ref,'$[0]'))
    )))) FROM (SELECT * FROM sets ORDER BY idx) s),
    (SELECT json_group_array(json_object('id',skill,'rank',json_extract(points,'$[0]'),
          'points',json_extract(points,'$[1]'))) FROM
          (SELECT CAST(j.key AS INTEGER) skill,j.value points FROM json_each(skills,'$.progress') j ORDER BY skill)),
    (SELECT min(json_extract(ref,'$[0]')) FROM slots WHERE idx=0 AND json_extract(ref,'$[0]') IN (24,25)),
    json_extract(inv,'$.currency'),coalesce(json_extract(skills,'$.xp.experiencePoints'),0),
    json_extract(docs.sets,'$.nativeWeaponSlot')
FROM docs
)sql";




struct Value {
    std::string type, text;
    Id number{};
    Key key() const {
        require(type=="integer" && number>=0 && number<=UINT32_MAX);
        return static_cast<Key>(number);
    }
    int index() const {
        require(key()<=static_cast<Key>(std::numeric_limits<int>::max()));
        return static_cast<int>(number);
    }
};
using Fields = std::map<std::string,Value>;

Fields fields(sqlite3* db, std::string const& json) {
    Row data(db,"SELECT key,type,value FROM json_each(?1)");
    data.bind(1,json);
    Fields result;
    while (data.next()) {
        require(data.type(0)==SQLITE_TEXT && result.size()<4);
        Value v{data.text(1),{},0};
        if (v.type=="integer") {
            require(data.type(2)==SQLITE_INTEGER);
            v.number=data.number(2);
        }
        v.text=data.text(2);
        require(result.emplace(data.text(0),std::move(v)).second);
    }
    return result;
}

void spend(sqlite3* db, Character& c, Levels const& levels, std::string const& json) {
    Row rows(db,"SELECT type,value FROM json_each(?1)");
    rows.bind(1,json);
    std::set<int> spent;
    while (rows.next()) {
        require(rows.text(0)=="array");
        Row pair(db,"SELECT type,value FROM json_each(?1)");
        pair.bind(1,rows.text(1));
        auto number=[&]{
            require(pair.next() && pair.text(0)=="integer" && pair.type(1)==SQLITE_INTEGER &&
                    pair.number(1)>=0 && pair.number(1)<=495);
            return static_cast<int>(pair.number(1));
        };
        int attribute=number();
        int points=number();
        require(!pair.next() && spent.insert(attribute).second);
        levels.spend(c,attribute,points);
    }
    require(!spent.empty());
}

std::string learn(sqlite3* db, Character& c, Mastery const& rules, Fields const& data) {
    if (data.size()==1 && data.contains("respec")) {
        auto pool=data.at("respec").key();
        auto const& mastery=c.mastery.at(pool);
        auto returned=mastery.bought.size();
        auto cost=rules.refund(c,pool);
        return R"({"respec":)"+std::to_string(pool)+R"(,"back":)"+std::to_string(returned)+
            R"(,"left":)"+std::to_string(mastery.rank)+R"(,"rank":)"+std::to_string(mastery.rank)+
            R"(,"cost":)"+std::to_string(cost)+R"(,"azoth":)"+std::to_string(c.quests.azoth)+
            R"(,"slots":)"+list(mastery.slots)+"}";
    }
    if (data.size()==1 && data.contains("map")) {
        auto const& value=data.at("map");
        require(value.type=="object");
        auto m=fields(db,value.text);
        require(m.size()==3);
        auto pool=m.at("tree").key(), node=m.at("ability").key();
        auto slot=m.at("slot").index();
        auto before=c.mastery.at(pool).slots;
        rules.assign(c,pool,slot,node);
        auto after=c.mastery.at(pool).slots;
        return R"({"tree":)"+std::to_string(pool)+R"(,"slot":)"+std::to_string(slot)+
            R"(,"ability":)"+std::to_string(node)+R"(,"slots":)"+list(after)+
            R"(,"changed":)"+(before==after?"false":"true")+"}";
    }
    require(data.size()==3 && data.at("count").key()==1);
    auto pool=data.at("pool").key(), node=data.at("node").key();
    auto choices=rules.available(c,pool);
    auto choice=std::ranges::find_if(choices,[&](auto const& n){ return n.first==node; });
    require(choice!=choices.end());
    auto before=c.mastery.at(pool).slots;
    rules.buy(c,pool,node);
    auto const& m=c.mastery.at(pool);
    Row quote(db,"SELECT json_quote(?1)");
    quote.bind(1,choice->second);
    require(quote.next());
    return R"({"pool":)"+std::to_string(pool)+R"(,"node":)"+std::to_string(node)+
        R"(,"name":)"+quote.text(0)+R"(,"left":)"+std::to_string(rules.unspent(c,pool))+
        R"(,"bought":)"+std::to_string(m.bought.size())+R"(,"slots":)"+list(m.slots)+
        R"(,"slotted":)"+(before==m.slots?"false":"true")+"}";
}

std::string salvage(sqlite3* db, Character& c, Fields const& data, bool group) {
    // Older/private queues may not have a catalog. Missing or unknown
    // rewards must never cause a destructive inventory edit.
    Row present(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='client_salvage'");
    require(present.next());
    int target=-1;
    std::string category;
    if (group) {
        auto const& value=data.at("class");
        require(data.size()==1 && value.type=="text" && !value.text.empty() &&
                value.text.find('\0')==std::string::npos);
        category=value.text;
    } else {
        auto const& instance=data.at("instance");
        target=data.at("bag").index();
        require(data.size()==2 && instance.type=="text" && c.inventory.bag.at(target).instance==instance.text);
    }
    Row rule(db,"SELECT coins FROM client_salvage WHERE definition=?1 AND (?2 OR category=?3 COLLATE NOCASE)");
    std::vector<int> slots;
    Id coins{};
    for (auto const& [slot,item] : c.inventory.bag) {
        if ((!group && slot!=target) || (item.flags&2) || item.count!=1) continue;
        check(sqlite3_reset(rule.stmt.get())==SQLITE_OK);
        rule.integer(1,item.definition);
        rule.integer(2,!group);
        rule.bind(3,category);
        if (!rule.next()) continue;
        auto price=rule.number(0);
        require(rule.type(0)==SQLITE_INTEGER && price>0 && !rule.next() &&
                price<=std::numeric_limits<Id>::max()-c.currency-coins);
        coins+=price;
        slots.push_back(slot);
    }
    require(!slots.empty());
    std::string reply=group ? "{" : R"({"item":)"+std::to_string(c.inventory.bag.at(target).definition)+",";
    for (auto slot : slots) c.inventory.bag.erase(slot);
    c.currency+=coins;
    return reply+R"("slots":)"+list(slots)+R"(,"coins":)"+std::to_string(coins)+"}";
}

std::string items(Character& c, Gateway& e, std::string_view action, Fields const& data, std::string const& json) {
    auto& inv=c.inventory;
    auto& rules=e.trades.storage().equipment();
    auto& levels=e.combat.levels();
    auto const& instance=data.at("instance");
    require(instance.type=="text" && validUuid(instance.text));
    auto const& uuid=instance.text;
    auto index=[&](char const* k){return data.at(k).index();};
    if (action=="bag-move") {
        require(data.size()==4);
        int from=index("from"), to=index("to"), count=index("count");
        auto item=inv.bag.at(from).definition;
        rules.move(inv,from,to,count,uuid);
        return R"({"item":)"+std::to_string(item)+R"(,"count":)"+std::to_string(count)+
               R"(,"slots":)"+list(std::array{from,to})+"}";
    }
    if (action=="discard" || action=="lock") {
        require(data.size()==3);
        int bag=index("bag");
        auto& item=inv.bag.at(bag);
        require(item.instance==uuid);
        std::string reply=R"({"item":)"+std::to_string(item.definition)+R"(,"slots":[)"+std::to_string(bag)+"]";
        if (action=="lock") {
            auto const& locked=data.at("locked").type;
            require(locked=="true" || locked=="false");
            item.flags = locked=="true" ? item.flags|2 : item.flags&~2;
            return reply+R"(,"locked":)"+locked+"}";
        }
        int count=index("count");
        require(count>0 && count<=item.count && !(item.flags&2));
        auto left=item.count-=count;
        if (!left) inv.bag.erase(bag);
        return reply+R"(,"count":)"+std::to_string(count)+R"(,"left":)"+std::to_string(left)+"}";
    }
    int slot=index("slot");
    auto checkSlot=[&](int i){
        require(i<50);
        if (i>=33 && i<=36) e.trades.requireIdle(e.id);
    };
    checkSlot(slot);
    if (action=="equip") {
        require(data.size()==3);
        int bag=index("bag");
        levels.require(c,inv.bag.at(bag),slot);
        rules.equip(inv,bag,slot,uuid);
    } else if (action=="unequip") {
        require(data.size()==2);
        rules.unequip(inv,slot,uuid);
    } else {
        require(action=="swap" && data.size()==3);
        int source=index("from");
        checkSlot(source);
        require(source!=slot && inv.worn.at(source).instance==uuid);
        auto allowed=[&](Item const& it,int where){
            require(rules.stack(it.definition)>0);
            levels.require(c,it,where);
        };
        allowed(inv.worn.at(source),slot);
        if (inv.worn.contains(slot)) {
            allowed(inv.worn.at(slot),source);
            std::swap(inv.worn.at(source),inv.worn.at(slot));
        } else {
            auto node=inv.worn.extract(source);
            node.key()=slot;
            inv.worn.insert(std::move(node));
        }
        rules.validate(inv);
    }
    return json;
}

} // namespace

std::string ClientInventory::summary(int slot, Item const& item, EquipmentRules const& rules) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << R"({"slot":)" << slot << R"(,"instance":")" << item.instance
        << R"(","item_index":)" << item.definition << R"(,"count":)" << item.count << R"(,"state":{)";
    bool first=true;
    auto field=[&](std::string_view k) {
        if (!first) out << ',';
        out << '"' << k << "\":";
        first=false;
    };
    if (auto maximum=rules.durabilityLimit(item)) { field("e8001"); out << maximum; }
    if (item.flags) { field("tail"); out << item.flags; }
    if (item.x32) { field("x32"); out << item.x32; }
    if (item.durability || item.score || std::ranges::any_of(item.perks,[](int n){return n!=0;})) {
        field("v");
        out << '[' << item.durability << ",0," << item.score;
        for (int perk : item.perks) out << ',' << perk;
        out << ']';
    }
    return out.str()+"}}";
}

void ClientInventory::refresh(sqlite3* db, Gateway& engine, Presentation& result) {
    auto& c=engine.state.profiles.at(engine.id);
    if (!cache_) {
        if (engine.disposable || engine.publishProfile) {
            Row imported(db,"SELECT data FROM character_state WHERE character_id=?1 AND system='inventory'");
            imported.integer(1,c.id);
            if (imported.next())
                engine.trades.storage().equipment().markUnsetCondition(c.inventory,imported.text(0));
        }
        Row original(db,R"sql(
            SELECT data FROM character_state WHERE character_id=?1 AND system='inventory'
            AND NOT EXISTS(SELECT 1 FROM character_state WHERE character_id=?1 AND system='native_tool_import')
        )sql");
        original.integer(1,c.id);
        if (original.next()) {
            auto const& rules=engine.trades.storage().equipment();
            rules.initializeLegacyTools(c.inventory,original.text(0));
            store(db,c.id,"native_tool_import",R"({"version":1})");
        }
    }
    bool itemsChanged=!cache_ || cache_->currency!=c.currency || cache_->inventory!=c.inventory;
    bool progressChanged=!cache_ || cache_->xp!=c.xp || cache_->rested!=c.rested || cache_->quests.azoth!=c.quests.azoth ||
        cache_->spent!=c.spent || cache_->reset!=c.reset || cache_->mastery!=c.mastery || cache_->trades!=c.trades;
    bool bonusChanged=!cache_ || cache_->foodBonus!=c.foodBonus;
    if (!itemsChanged && !progressChanged && !bonusChanged) return;
    if (!cache_) {
        // A fresh private queue can lack some or all display documents. Seed
        // just the missing ones before preserving metadata from existing ones.
        Row initialize(db,R"sql(
            INSERT INTO character_state(character_id,system,data,updated_at)
            VALUES (?1,'inventory','{}',CURRENT_TIMESTAMP),
                   (?1,'loadouts','{}',CURRENT_TIMESTAMP),
                   (?1,'tradeskill','{}',CURRENT_TIMESTAMP)
            ON CONFLICT(character_id,system) DO NOTHING
        )sql");
        initialize.integer(1,c.id);
        check(!initialize.next());
    }
    if (itemsChanged) equipment(db,c,engine.trades.storage().equipment());
    if (progressChanged) progression(db,c,engine.combat);
    Row gear(db,equipmentSql);
    gear.integer(1,engine.id);
    check(gear.next() && gear.number(5)==c.xp && gear.number(4)==c.currency);
    if (!cache_ && gear.type(6)==SQLITE_INTEGER) {
        auto saved=gear.number(6);
        if ((saved==24 || saved==25) && c.inventory.worn.contains(static_cast<int>(saved)))
            result.hand=std::to_string(saved);
    }
    if (!(result.hand=="24" && c.inventory.worn.contains(24)) &&
        !(result.hand=="25" && c.inventory.worn.contains(25)))
        result.hand=gear.type(3)==SQLITE_NULL?"null":gear.text(3);
    result.fields=R"("inventory":)"+gear.text(0)+R"(,"loadouts":)"+gear.text(1)+
        R"(,"tradeskills":)"+gear.text(2)+R"(,"coins":)"+std::to_string(c.currency)+
        R"(,"progress":)"+progress(c,engine.combat);
    check(!gear.next());
    if (!cache_) cache_.emplace();
    cache_->foodBonus=c.foodBonus;
    if (itemsChanged) {
        cache_->inventory=c.inventory;
        cache_->currency=c.currency;
    }
    if (progressChanged) {
        cache_->xp=c.xp;
        cache_->rested=c.rested;
        cache_->quests.azoth=c.quests.azoth;
        cache_->spent=c.spent;
        cache_->reset=c.reset;
        cache_->mastery=c.mastery;
        cache_->trades=c.trades;
    }
}

std::string ClientInventory::consume(sqlite3* db, Gateway& engine, std::string const& request) {
    auto data=fields(db,request);
    int slot=data.at("slot").index();
    require(data.size()==2 && slot>=14 && slot<=17 && data.at("instance").type=="text");
    auto& inv=engine.state.profiles.at(engine.id).inventory;
    auto& item=inv.worn.at(slot);
    require(item.count>0 && item.instance==data.at("instance").text);
    Row available(db,"SELECT count(*) FROM sqlite_master WHERE type='table' AND name IN ('client_potions','client_potion_perks')");
    require(available.next() && available.number(0)==2);
    Row rule(db,"SELECT item,cooldown_id,seconds,shared,health,percent,mana,json(effects),json(shown),share "
                "FROM client_potions WHERE definition=?1");
    rule.integer(1,item.definition);
    require(rule.next());
    auto group=rule.text(3);
    auto& v=engine.state.battle.players.at(engine.id);
    auto tick=static_cast<Id>(engine.world.tick());
    auto previous=waits_.find(group);
    double seconds=rule.real(2), share=rule.real(9);
    if (previous!=waits_.end() && previous->second.deaths==v.deaths) {
        auto const& prior=previous->second;
        require(tick>=(prior.item==item.definition ? prior.until :
                      prior.start+static_cast<Id>(std::nearbyint(seconds*share*World::ticksPerSecond))));
    }
    double modifier=0;
    for (auto const& [pos,gear] : inv.worn) if (pos>=0 && pos<8)
        for (auto perk : gear.perks) if (perk) {
            Row part(db,"SELECT part FROM client_potion_perks WHERE perk=?1 AND score=?2");
            part.integer(1,perk);
            part.integer(2,gear.score);
            if (part.next()) modifier+=part.real(0);
        }
    seconds*=std::max(.5,1.+modifier);
    auto duration=seconds*World::ticksPerSecond;
    auto ticks=static_cast<Id>(modifier ? std::floor(duration) : std::nearbyint(duration));
    auto maximum=static_cast<double>(engine.combat.maximum(engine.id));
    auto health=std::min(maximum,v.health+rule.real(4)+maximum*rule.real(5));
    auto mana=std::min(100.,v.mana+rule.real(6));
    require(health>=v.health && mana>=v.mana && seconds>=0 && share>=0 && share<=1);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out<<std::setprecision(17)<<R"({"item":)"<<item.definition<<R"(,"id":)"<<std::quoted(rule.text(0))
       <<R"(,"left":)"<<item.count-1<<R"(,"health":)"<<health<<R"(,"healed":)"<<health-v.health
       <<R"(,"mana":)"<<mana-v.mana<<R"(,"cooldown":{"id":)"<<std::quoted(rule.text(1))
       <<R"(,"ticks":)"<<ticks<<R"(},"effects":)"<<rule.text(7)<<R"(,"shown":)"<<rule.text(8)
       <<R"(,"waits":{"own":)"<<(ticks ? seconds : 0.)<<R"(,"group":true,"share":)"<<share
       <<R"(},"ended":[]})";
    if (ticks) waits_.insert_or_assign(group,Use{item.definition,tick,tick+ticks,v.deaths});
    v.health=health;
    v.mana=mana;
    auto used=item.definition;
    if (!--item.count) inv.worn.erase(slot);
    if (engine.quests) engine.quests->journal().event(engine.state.profiles.at(engine.id),QuestEvent::ItemUsed,used);
    return out.str();
}

bool ClientInventory::supports(std::string_view action) {
    return action=="consume" || action=="equip" || action=="unequip" || action=="swap" || action=="bag-move" ||
        action=="lock" || action=="discard" || action=="spend-points" || action=="reset-points" ||
        action=="mastery" || action=="salvage" || action=="salvage-class";
}

std::optional<std::string> ClientInventory::order(sqlite3* db, Gateway& engine, Presentation& display,
        std::string_view action, std::string_view type, std::string const& value) {
    if (!supports(action)) return {};
    auto& character=engine.state.profiles.at(engine.id);
    auto const& vitals=engine.state.battle.players.at(engine.id);
    if (vitals.health<=0) return {};
    auto next=character;
    auto& levels=engine.combat.levels();
    std::string reply;
    try {
        if (action=="consume") {
            require(type=="object");
            reply=consume(db,engine,value);
            refresh(db,engine,display);
            return reply;
        }
        if (action=="spend-points" || action=="reset-points") {
            if (action=="spend-points") {
                require(type=="array");
                spend(db,next,levels,value);
            } else {
                require(type=="null" && vitals.attackReady<=static_cast<Id>(engine.world.tick()));
                for (auto const& [id,enemy] : engine.state.battle.enemies)
                    require(!enemy.health || enemy.target!=engine.id);
                levels.respec(next);
            }
            reply=progress(next,engine.combat);
        } else {
            require(type=="object");
            auto data=fields(db,value);
            if (action=="mastery") reply=learn(db,next,engine.combat.mastery(),data);
            else if (action=="salvage" || action=="salvage-class")
                reply=salvage(db,next,data,action=="salvage-class");
            else reply=items(next,engine,action,data,value);
        }
        if (engine.quests && !next.quests.active.empty()) engine.quests->journal().refresh(next);
        levels.validate(next);
        validateCharacter(next);
        engine.combat.mastery().validate(next);
    } catch (std::invalid_argument const&) {
        return {};
    } catch (std::out_of_range const&) {
        return {};
    }
    auto maximum=engine.combat.maximum(engine.id);
    character=std::move(next);
    engine.combat.resize(engine.id,maximum);
    refresh(db,engine,display);
    return reply;
}

} // namespace everward
