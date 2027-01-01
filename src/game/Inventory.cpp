#include "game/Inventory.hpp"
#ifdef EVERWARD_NATIVE_TRANSPORT
#include "game/NativePerks.hpp"
#endif

#ifdef EVERWARD_WINSQLITE
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

#include <algorithm>
#include <charconv>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace everward {
namespace {

constexpr int bagSize = 501, slotCount = 50, maxHandle = 65535;
constexpr int maxDefinition = (1 << 20) - 1, maxCount = 10000, maxDurability = 8000;
constexpr std::string_view emptyId = "00000000-0000-0000-0000-000000000000";

void require(bool valid, char const* error = "Invalid inventory or equipment document") {
    if (!valid) throw std::invalid_argument(error);
}

struct Row {
    sqlite3_stmt* stmt;

    int integer(int col, int low = 0, int high = std::numeric_limits<int>::max()) const {
        require(sqlite3_column_type(stmt, col) == SQLITE_INTEGER);
        auto n = sqlite3_column_int64(stmt, col);
        require(low <= n && n <= high);
        return static_cast<int>(n);
    }

    std::string text(int col) const {
        require(sqlite3_column_type(stmt, col) == SQLITE_TEXT);
        auto data = reinterpret_cast<char const*>(sqlite3_column_text(stmt, col));
        if (!data) throw std::bad_alloc();
        return {data, static_cast<std::size_t>(sqlite3_column_bytes(stmt, col))};
    }

    int key(int col, int low, int high) const {
        auto s = text(col);
        int n = 0;
        auto [p, ec] = std::from_chars(s.data(), s.data()+s.size(), n);
        require(ec == std::errc{} && p == s.data()+s.size() && low <= n && n <= high && std::to_string(n) == s);
        return n;
    }
};

// Reuse the SQLite JSON functions already required by the world importer.
// No asset path, item, or JSON document is interpolated into the SQL.
class Json {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
public:
    Json() {
        sqlite3* raw = nullptr;
        int rc = sqlite3_open(":memory:", &raw);
        db_.reset(raw);
        if (rc != SQLITE_OK) throw std::runtime_error("Cannot open inventory parser");
    }
    void rows(std::string const& json, char const* sql, auto visit) const {
        require(json.size() <= 32 * 1024 * 1024 && json.find('\0') == json.npos);
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error("Inventory parsing requires SQLite JSON support");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> cleanup(stmt, sqlite3_finalize);
        require(sqlite3_bind_text(stmt, 1, json.data(), static_cast<int>(json.size()), SQLITE_STATIC) == SQLITE_OK);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) visit(Row{stmt});
        require(rc == SQLITE_DONE);
    }
    void document(std::string const& json, bool catalog = false, bool crafting = false) const {
        rows(json, R"sql(
            SELECT json_valid(?1) AND json_type(?1)='object'
                AND NOT EXISTS (SELECT key FROM json_each(?1) GROUP BY key HAVING COUNT(*)>1),
                json_type(?1,'$.version')='integer' AND json_extract(?1,'$.version')=1,
                json_type(?1,'$.format')='integer' AND json_type(?1,'$.items')='object',
                json_extract(?1,'$.format')
        )sql", [&](Row r) {
            require(r.integer(0) == 1);
            if (catalog) {
                require(r.integer(2) == 1);
                (void)r.integer(3, 1, crafting ? 2 : 1);
            } else {
                require(r.integer(1) == 1);
            }
        });
    }
};

std::string readFile(std::filesystem::path const& path) {
    auto size = std::filesystem::file_size(path);
    require(size && size <= 32 * 1024 * 1024, "Invalid equipment catalog size");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream file(path, std::ios::binary);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(size)))
        throw std::runtime_error("Cannot read equipment catalog");
    return bytes;
}

void readItems(Json const& parser, Inventory& inv, std::string const& json) {
    parser.document(json);
    parser.rows(json, R"sql(
        SELECT json_type(?1,'$.bag')='array' AND json_array_length(?1,'$.bag')<=501
           AND json_type(?1,'$.owned')='object'
    )sql", [](Row r) { require(r.integer(0) == 1); });
    parser.rows(json, R"sql(
        WITH entries(bag,idx,item,kind) AS (
            SELECT 1,key,value,type FROM json_each(?1,'$.bag') UNION ALL
            SELECT 0,key,value,type FROM json_each(?1,'$.owned'))
        SELECT bag,idx,json_extract(item,'$.instance'),json_extract(item,'$.f20'),
            json_extract(item,'$.top'),json_extract(item,'$.e8001'),json_extract(item,'$.tail'),
            json_extract(item,'$.v[2]'),json_extract(item,'$.v[3]'),json_extract(item,'$.v[4]'),
            json_extract(item,'$.v[5]'),json_extract(item,'$.v[6]'),json_extract(item,'$.v[7]'),
            coalesce(json_extract(item,'$.x32'),0),json_extract(item,'$.c502'),
            kind='object' AND json_type(item,'$.v')='array' AND json_array_length(item,'$.v')=8
            AND NOT EXISTS (SELECT 1 FROM json_each(item,'$.v') WHERE type!='integer')
            AND NOT EXISTS (SELECT 1 FROM json_each(item)
                            WHERE key IN ('f20','top','e8001','tail','x32','c502') AND type!='integer')
            AND NOT EXISTS (SELECT key FROM json_each(item) GROUP BY key HAVING COUNT(*)>1)
        FROM entries
    )sql", [&](Row r) {
        require(r.integer(15) == 1);
        bool bag = r.integer(0) == 1;
        int index = bag ? r.integer(1, 0, bagSize-1) : r.key(1, 0, maxHandle);
        auto id = r.text(2);
        if (id == emptyId) {
            require(bag && r.integer(3) == 0 && r.integer(4) == 0, "Invalid empty bag slot");
            return;
        }
        require(r.integer(14, -1, bagSize-1) == (bag ? index : -1), "Item position mismatch");
        Item item{std::move(id), r.integer(3), r.integer(4), r.integer(5), r.integer(7), r.integer(6)};
        for (int i = 0; i < 5; ++i) item.perks[static_cast<std::size_t>(i)] = r.integer(8+i);
        require(sqlite3_column_type(r.stmt, 13) == SQLITE_INTEGER);
        item.x32 = sqlite3_column_int64(r.stmt, 13);
        require((bag ? inv.bag : inv.reserve).emplace(index, std::move(item)).second, "Duplicate item slot");
    });
}

Item const& source(std::map<int, Item> const& items, int index, std::string const& expected) {
    auto found = items.find(index);
    require(found != items.end() && found->second.instance == expected, "Item is no longer there");
    return found->second;
}

int freeSlot(Inventory const& inv) {
    for (int i = 0; i < bagSize; ++i)
        if (!inv.bag.contains(i)) return i;
    throw std::invalid_argument("No remaining bag slots");
}

int artifactKind(int slot) {
    if (slot < 5) return 0;
    if (slot < 8) return 1;
    if (slot == 24 || slot == 25) return 2;
    if (slot == 27) return 3;
    throw std::invalid_argument("Unknown artifact category");
}

bool alike(Item const& a, Item const& b) {
    return std::tie(a.definition,a.durability,a.score,a.flags,a.perks,a.x32) ==
           std::tie(b.definition,b.durability,b.score,b.flags,b.perks,b.x32);
}

} // namespace

void validateInventory(Inventory const& inv) {
    std::set<std::string_view> ids;
    auto check = [&](auto const& items, int last) {
        for (auto const& [pos, item] : items) {
            require(pos >= 0 && pos <= last, "Invalid item location");
            require(validUuid(item.instance) && ids.insert(item.instance).second, "Invalid or duplicate item instance");
            require(item.definition > 0 && item.definition <= maxDefinition && item.count > 0 &&
                    item.count <= maxCount && item.durability >= 0 && item.durability <= maxDurability &&
                    item.score >= 0 && item.flags >= 0 && item.x32 >= 0 && item.x32 <= UINT32_MAX &&
                    std::ranges::all_of(item.perks, [](int n) { return n >= 0; }), "Invalid inventory item");
        }
    };
    check(inv.bag, bagSize-1);
    check(inv.worn, slotCount-1);
    check(inv.reserve, maxHandle);
}

Inventory readInventory(std::string const& inventoryJson, std::string const& loadoutsJson) {
    Inventory inv;
    Json parser;
    if (!inventoryJson.empty()) readItems(parser, inv, inventoryJson);
    if (!loadoutsJson.empty()) {
        parser.document(loadoutsJson);
        parser.rows(loadoutsJson, R"sql(
            SELECT json_type(?1,'$.loadouts')='object'
                AND (SELECT count(*) FROM json_each(?1,'$.loadouts') WHERE key='0')<=1
                AND (json_type(?1,'$.loadouts."0"') IS NULL OR
                     json_type(?1,'$.loadouts."0"[1].a')='array')
        )sql", [](Row r) { require(r.integer(0) == 1); });
        parser.rows(loadoutsJson, R"sql(
            SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),
                   type='array' AND json_array_length(value)=2
                   AND json_type(value,'$[0]')='integer' AND json_type(value,'$[1]')='integer'
            FROM json_each(?1,'$.loadouts."0"[1].a')
        )sql", [&](Row r) {
            require(r.integer(2) == 1);
            int slot = r.integer(0, 0, slotCount-1);
            int handle = r.integer(1, 0, maxHandle);
            auto owned = inv.reserve.extract(handle);
            require(!owned.empty(), "Unresolved or reused equipment handle");
            require(inv.worn.emplace(slot, std::move(owned.mapped())).second, "Duplicate worn slot");
        });
    }
    validateInventory(inv);
    return inv;
}

EquipmentRules::EquipmentRules(std::filesystem::path const& file) {
    Json parser;
    auto json = readFile(file);
    parser.document(json, true);
    parser.rows(json, R"sql(
        SELECT i.key, json_extract(i.value,'$.stack'), json_extract(i.value,'$.durability'),
               json_extract(i.value,'$.binds'), json_extract(i.value,'$.artifact'), slot.value,
               i.type='object' AND json_type(i.value,'$.slots')='array' AND slot.type='integer'
                 AND json_type(i.value,'$.stack')='integer' AND json_type(i.value,'$.durability')='integer'
                 AND json_type(i.value,'$.binds') IN ('true','false')
                 AND json_type(i.value,'$.artifact') IN ('true','false')
                 AND NOT EXISTS (SELECT key FROM json_each(i.value) GROUP BY key HAVING COUNT(*)>1),
               slot.key
        FROM json_each(?1,'$.items') i LEFT JOIN json_each(i.value,'$.slots') slot ON true
    )sql", [&](Row r) {
        require(r.integer(6) == 1);
        int id = r.key(0, 1, maxDefinition);
        auto [entry, inserted] = rules_.try_emplace(id);
        auto& rule = entry->second;
        require(inserted == (r.integer(7) == 0), "Duplicate equipment definition");
        if (inserted) {
            rule.stack = r.integer(1, 1, maxCount);
            rule.durability = r.integer(2, 0, maxDurability);
            rule.binds = r.integer(3) != 0;
            rule.artifact = r.integer(4) != 0;
        }
        auto slot = static_cast<std::size_t>(r.integer(5, 0, slotCount-1));
        require(!rule.slots.test(slot), "Duplicate equipment slot rule");
        rule.slots.set(slot);
    });
    require(!rules_.empty(), "Empty equipment catalog");

    // Non-equipment catalogs supply stack limits, never equip permissions.
    auto addStack = [&](int id, int stack) {
        auto& rule = rules_[id];
        require(!rule.stack || rule.stack == stack, "Conflicting stack limits");
        rule.stack = stack;
    };
    for (auto filename : {"loot.json", "gathering-items.json", "fishing-items.json", "quest-items.json"}) {
        auto path = file.parent_path() / filename;
        if (!std::filesystem::exists(path)) continue;
        auto drops = readFile(path);
        parser.document(drops);
        std::set<int> seen;
        parser.rows(drops, R"sql(
            SELECT json_extract(value,'$.index'),json_extract(value,'$.stack'),
                   type='object' AND json_type(value,'$.index')='integer' AND json_type(value,'$.stack')='integer'
                   AND json_type(?1,'$.items')='array' FROM json_each(?1,'$.items')
        )sql", [&](Row r) {
            require(r.integer(2) == 1);
            auto id = r.integer(0, 1, maxDefinition);
            require(seen.insert(id).second, "Duplicate material definition");
            addStack(id, r.integer(1, 1, maxCount));
        });
        require(!seen.empty(), "Empty material catalog");
    }
    auto crafting = file.parent_path() / "crafting.json";
    if (!std::filesystem::exists(crafting)) return;
    auto materials = readFile(crafting);
    parser.document(materials, true, true);
    std::set<int> seen;
    parser.rows(materials, R"sql(
        SELECT key,json_extract(value,'$.stack'),type='object' AND json_type(value,'$.stack')='integer'
        FROM json_each(?1,'$.items')
    )sql", [&](Row r) {
        require(r.integer(2) == 1);
        auto id = r.key(0, 1, maxDefinition);
        require(seen.insert(id).second, "Duplicate crafting definition");
        addStack(id, r.integer(1, 1, maxCount));
    });
}

int EquipmentRules::durabilityLimit(Item const& item) const {
    auto it=rules_.find(item.definition);
    if (it==rules_.end()) return item.durability;
    auto const& rule=it->second;
    // Legacy gear with no durability field uses the host's unset convention.
    // Gathering tools and fishing poles, however, can be broken in the
    // simulation. Advertise their limit even when the remaining amount is 0.
    if (!item.durability && !rule.slots[33] && !rule.slots[34] && !rule.slots[35] &&
        !rule.slots[36] && !rule.slots[37]) return 0;
    return std::max(item.durability,rule.durability);
}

// Current master-item indices joined to ItemStatsRef and the armor table's
// Encumbrance and EncumbrancePerGS fields, as in server/carry.py. Only rows
// that the loaded equipment catalog accepts in a bag slot can contribute.
std::uint32_t EquipmentRules::carryBonus(Inventory const& inventory) const {
    std::uint64_t total{};
    for (int slot=30;slot<=32;++slot) {
        auto it=inventory.worn.find(slot);
        if (it==inventory.worn.end()) continue;
        auto const& bag=it->second;
        auto rule=rules_.find(bag.definition);
        if (rule==rules_.end() || !rule->second.slots[slot]) continue;
        auto extra=static_cast<std::uint64_t>(std::max(0,bag.score-500));
        switch (bag.definition) {
        case 5579: total+=500; break;                                         // BagAT1
        case 5580: case 39247: case 39297: total+=1000+2*extra; break;         // BagAT2
        case 5581: total+=1500+3*extra; break;                                 // BagAT3
        case 1480: case 5582: total+=2250+4*extra; break;                      // BagAT4
        case 5583: case 5593: case 5620: case 39525: case 39563: case 39694:
            total+=3000+6*extra; break;                                        // BagAT5
        case 5584: case 33269: total+=1250+2*extra; break;                     // BagBT2
        case 5585: case 33270: case 38896: total+=1750+3*extra; break;         // BagBT3
        case 5586: case 33271: total+=2500+4*extra; break;                     // BagBT4
        case 5077: case 5587: case 29066: case 33272: total+=3500+6*extra; break; // BagBT5
        default: continue;
        }
        // PerkID_Bags_WeightAdd, Affix_Bags_WeightAdd. Truncate each
        // individual effect before adding the next one.
        for (int perk:bag.perks) if (perk==1570)
            total+=static_cast<std::uint32_t>(500*(1+std::max(0,bag.score-100)*1.8181818181818182E-3));
    }
    require(std::in_range<std::uint32_t>(total),"Inventory bonus exceeds client range");
    return static_cast<std::uint32_t>(total);
}

// Imported items with *both* durability fields unset use catalog condition
// for presentation (player_entity.item). An explicit maximum and zero
// remainder means broken. Never infer this state from a zero counter alone.
void EquipmentRules::markUnsetCondition(Inventory& inv,std::string const& source) const {
    if (source.empty()) return;
    std::set<std::pair<std::string,int>> unset;
    Json{}.rows(source,R"sql(
        WITH rows(value) AS (SELECT value FROM json_each(?1,'$.owned') UNION ALL
                             SELECT value FROM json_each(?1,'$.bag'))
        SELECT json_extract(value,'$.instance'),json_extract(value,'$.f20') FROM rows
        WHERE json_extract(value,'$.top')=1 AND json_extract(value,'$.e8001')=0
          AND json_extract(value,'$.v[0]')=0
          AND json_type(value,'$.instance')='text' AND json_type(value,'$.f20')='integer'
    )sql",[&](Row r){ unset.emplace(r.text(0),r.integer(1)); });
    for (auto slots:{&inv.worn,&inv.bag,&inv.reserve}) for (auto& [slot,item]:*slots) {
        auto rule=rules_.find(item.definition);
        item.unsetCondition=item.count==1 && !item.durability && rule!=rules_.end() && rule->second.stack==1 &&
            rule->second.durability && !durabilityLimit(item) && unset.contains({item.instance,item.definition});
    }
}

std::array<int,5> EquipmentRules::visiblePerks(Item const& item) const {
    auto perks=item.perks;
#ifdef EVERWARD_NATIVE_TRANSPORT
    // Use the definition even for bags and sheds, where the container slot
    // has no relation to the equipment class. Never rewrite the saved roll.
    auto eligible=slots(item.definition);
    for (int slot:{0,1,2,3,4,5,6,7,24,25}) if (eligible.test(slot)) {
        for (auto& id:perks) id=NativePerks::resolve(id,slot);
        break;
    }
#endif
    return perks;
}

std::pair<int,int> EquipmentRules::condition(Item const& item) const {
    auto limit=durabilityLimit(item);
    if (!limit && !item.durability) {
        auto rule=rules_.find(item.definition);
        if (rule!=rules_.end()) return {rule->second.durability,item.unsetCondition ? rule->second.durability : 0};
    }
    return {limit,item.durability};
}

// player_entity.item treats an absent maximum as a new item. Only apply
// this convention to exact tool instances from the original import.
bool EquipmentRules::initializeLegacyTools(Inventory& inventory, std::string const& source) const {
    if (source.empty() || inventory.worn.empty()) return false;
    std::map<std::string,int> unset;
    Json parser;
    parser.rows(source, R"sql(
        SELECT json_extract(value,'$.instance'),json_extract(value,'$.f20')
        FROM json_each(?1,'$.owned')
        WHERE json_extract(value,'$.top')=1 AND json_extract(value,'$.e8001')=0
          AND json_extract(value,'$.v[0]')=0
    )sql", [&](Row row){ unset.emplace(row.text(0),row.integer(1)); });
    bool changed=false;
    for (auto& [slot,item]:inventory.worn) {
        if (slot<33 || slot>36 || item.durability || item.count!=1) continue;
        auto match=unset.find(item.instance);
        auto rule=rules_.find(item.definition);
        if (match==unset.end() || match->second!=item.definition || rule==rules_.end() ||
            !rule->second.slots.test(static_cast<std::size_t>(slot)) || !rule->second.durability) continue;
        item.durability=rule->second.durability;
        changed=true;
    }
    return changed;
}

void EquipmentRules::validate(Inventory const& inv) const {
    validateInventory(inv);
    std::set<int> artifacts;
    auto check = [&](auto const& items, bool worn) {
        for (auto const& [pos, item] : items) {
            auto rule = rules_.find(item.definition);
            // A legacy character can own items missing from the local catalog.
            // Keep them, but never infer new stack limits or equip permissions.
            if (rule == rules_.end()) continue;
            auto const& r = rule->second;
            require(item.count <= r.stack, "Stack limit exceeded");
            if (!worn) continue;
            if (r.slots.none()) {
                auto original=importedWorn_.find(item.instance);
                if (original!=importedWorn_.end() && original->second==std::pair{item.definition,pos})
                    continue;
            }
            require(r.slots.test(static_cast<std::size_t>(pos)), "Item does not fit that slot");
            if (r.artifact)
                require(artifacts.insert(artifactKind(pos)).second, "Another artifact of this kind is worn");
        }
    };
    check(inv.bag, false);
    check(inv.worn, true);
    check(inv.reserve, false);
}

void EquipmentRules::publish(Inventory& inventory, Inventory next) const {
    validate(next);
    inventory = std::move(next);
}

void EquipmentRules::equip(Inventory& inv, int bag, int slot, std::string const& expected) const {
    validate(inv);
    auto item = source(inv.bag, bag, expected);
    auto rule = rules_.find(item.definition);
    require(slot >= 0 && slot < slotCount && rule != rules_.end() &&
            rule->second.slots.test(static_cast<std::size_t>(slot)), "Item does not fit that slot");
    auto next = inv;
    next.bag.erase(bag);
    if (rule->second.binds) item.flags |= 1;
    if (auto old = next.worn.extract(slot); !old.empty())
        next.bag.emplace(freeSlot(next), std::move(old.mapped()));
    next.worn.emplace(slot, std::move(item));
    publish(inv, std::move(next));
}

void EquipmentRules::unequip(Inventory& inv, int slot, std::string const& expected) const {
    validate(inv);
    auto const& item = source(inv.worn, slot, expected);
    auto next = inv;
    next.bag.emplace(freeSlot(inv), item);
    next.worn.erase(slot);
    publish(inv, std::move(next));
}

void EquipmentRules::move(Inventory& inv, int from, int to, int count, std::string const& expected) const {
    validate(inv);
    require(to >= 0 && to < bagSize && from != to, "Invalid bag destination");
    auto const& src = source(inv.bag, from, expected);
    require(count > 0 && count <= src.count, "Invalid move count");
    auto rule = rules_.find(src.definition);
    int cap = rule == rules_.end() ? 0 : rule->second.stack;
    bool whole = count == src.count;
    auto next = inv;
    auto dest = next.bag.find(to);
    if (dest == next.bag.end()) {
        auto split = src;
        if (!whole) {
            require(cap > 1 && count <= cap, "Item cannot be split");
            split.instance = newUuid();
            split.count = count;
        }
        next.bag.emplace(to, std::move(split));
    } else if (cap > 1 && alike(src, dest->second)) {
        require(count <= cap - dest->second.count, "Target stack has no room");
        dest->second.count += count;
    } else {
        require(whole, "Only whole stacks can swap");
        std::swap(next.bag.at(from), dest->second);
        return publish(inv, std::move(next));
    }
    if (whole) next.bag.erase(from);
    else next.bag.at(from).count -= count;
    publish(inv, std::move(next));
}

void EquipmentRules::addStackRules(std::map<int,std::pair<int,int>> const& missing,
                                   std::map<std::int64_t,Character> const& loaded) {
    for (auto const& [id,values]:missing) {
        auto [cap,durability]=values;
        require(id>0 && id<=maxDefinition && cap>0 && cap<=maxCount &&
                durability>=0 && durability<=maxDurability,"Invalid supplemental item");
        require(!stack(id) || stack(id)==cap,"Conflicting supplemental stack size");
    }
    // An import can already be wearing items absent from equipment.json
    // (e.g. mount gear). A stack limit does not describe equip permissions.
    // Preserve only the original placement. Repeated catalog loads cannot
    // authorize another instance or slot once a definition is known.
    for (auto const& [id,c]:loaded)
        for (auto const& [slot,item]:c.inventory.worn)
            if (!rules_.contains(item.definition) && missing.contains(item.definition))
                importedWorn_.try_emplace(item.instance,item.definition,slot);
    for (auto const& [id,values]:missing)
        rules_.try_emplace(id,Rule{{},values.first,values.second,false,false});
}

void EquipmentRules::grant(Inventory& inv, int definition, int count,bool bound) const {
    validate(inv);
    auto rule = rules_.find(definition);
    require(rule != rules_.end(), "Unknown item definition");
    require(count > 0 && count <= maxCount, "Invalid grant count");
    int cap = rule->second.stack;
    Item added{"", definition, 0, rule->second.durability};
    if (bound) added.flags|=1;
    auto next = inv;
    for (auto& [slot, item] : next.bag) {
        if (!count) break;
        if (item.count >= cap || !alike(item, added)) continue;
        int amount = std::min(count, cap - item.count);
        count -= amount;
        item.count += amount;
    }
    while (count) {
        int slot = freeSlot(next);
        added.instance = newUuid();
        added.count = std::min(count, cap);
        count -= added.count;
        next.bag.emplace(slot, added);
    }
    publish(inv, std::move(next));
}

} // namespace everward
