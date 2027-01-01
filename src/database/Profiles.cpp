#include "database/Profiles.hpp"

#include <set>
#include <utility>

namespace everward::db {
namespace {
using I = std::int64_t;
constexpr auto characters = "SELECT entity_id, character_uuid, owner_key, xp, rested_xp, copper, "
    "constitution, focus_points, strength_points, dexterity, intelligence, has_reset, account_ref FROM everward_characters";
constexpr auto items = "SELECT entity_id, location_kind, slot_id, instance_uuid, definition_id, quantity, "
    "durability, gear_score, item_flags, perk0, perk1, perk2, perk3, perk4, appearance FROM everward_items";

int number(Value const& field) {
    auto n = std::get<I>(field);
    if (!std::in_range<int>(n)) throw std::runtime_error("Saved character number out of range");
    return static_cast<int>(n);
}

constexpr std::array containers{&Inventory::bag, &Inventory::worn, &Inventory::reserve};
} // namespace

void verifyProfileSchema(Driver& driver) {
    driver.query(std::string(characters) + " WHERE 1=0");
    driver.query(std::string(items) + " WHERE 1=0");
}

Profiles readProfiles(Driver& driver) {
    Profiles result;
    for (auto const& row : driver.query(characters)) {
        Character c;
        c.id = std::get<I>(row[0]);
        c.uuid = std::get<std::string>(row[1]);
        c.owner = std::get<std::string>(row[2]);
        c.xp = std::get<I>(row[3]);
        c.rested = std::get<I>(row[4]);
        c.currency = std::get<I>(row[5]);
        for (std::size_t k = 0; k < c.spent.size(); ++k) c.spent[k] = number(row[6+k]);
        int flag = number(row[11]);
        if (flag < 0 || flag > 1) throw std::runtime_error("Invalid reset flag");
        c.reset = flag != 0;
        c.accountRef = std::get<std::string>(row[12]);
        if (!result.emplace(c.id, std::move(c)).second) throw std::runtime_error("Duplicate profile");
    }
    for (auto const& row : driver.query(items)) {
        auto& inv = result.at(std::get<I>(row[0])).inventory;
        auto& slots = inv.*containers.at(static_cast<std::size_t>(number(row[1])));
        Item item{std::get<std::string>(row[3]), number(row[4]), number(row[5]), number(row[6]),
                  number(row[7]), number(row[8])};
        for (std::size_t k = 0; k < item.perks.size(); ++k) item.perks[k] = number(row[9+k]);
        item.x32 = std::get<I>(row[14]);
        if (!slots.emplace(number(row[2]), std::move(item)).second) throw std::runtime_error("Duplicate item slot");
    }
    return result;
}

void checkProfiles(Checkpoint const& state, Profiles const& previous) {
    for (auto const& [id, old] : previous) {
        auto it = state.profiles.find(id);
        if (it == state.profiles.end() || it->second.owner != old.owner || it->second.uuid != old.uuid ||
            it->second.accountRef != old.accountRef)
            throw std::invalid_argument("Cannot discard or reassign a character");
    }
    if (state.profiles.empty()) return;
    std::set<I> ids;
    for (auto const& e : state.entities) ids.insert(e.id);
    for (auto const& [id, c] : state.profiles) {
        if (id != c.id || !ids.contains(id))
            throw std::invalid_argument("Character requires a matching world entity");
        validateCharacter(c);
    }
}

// The world transaction owns the revision lock. Do not rewrite bags during a
// movement checkpoint, and never update an existing owner's key or UUID.
void writeProfiles(Driver& driver, Profiles const& previous, Profiles const& current) {
    if (previous == current) return;
    auto create = driver.prepare("INSERT INTO everward_characters (entity_id, character_uuid, owner_key, account_ref, xp, "
        "rested_xp, copper, constitution, focus_points, strength_points, dexterity, intelligence, has_reset) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)");
    auto change = driver.prepare("UPDATE everward_characters SET xp=?, rested_xp=?, copper=?, constitution=?, "
        "focus_points=?, strength_points=?, dexterity=?, intelligence=?, has_reset=? WHERE entity_id=?");
    auto clear = driver.prepare("DELETE FROM everward_items WHERE entity_id=?");
    auto store = driver.prepare("INSERT INTO everward_items (entity_id, location_kind, slot_id, instance_uuid, "
        "definition_id, quantity, durability, gear_score, item_flags, perk0, perk1, perk2, perk3, perk4, appearance) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    // A UUID can move to a lower-numbered owner. Clear all changed owners
    // before any inserts, under the same world revision lock.
    for (auto const& [id, c] : current) {
        auto old=previous.find(id);
        if (old!=previous.end() && c.inventory!=old->second.inventory) clear->execute({id});
    }
    for (auto const& [id, c] : current) {
        auto old = previous.find(id);
        if (old != previous.end() && c == old->second) continue;
        Row data{c.xp, c.rested, c.currency};
        for (int points : c.spent) data.emplace_back(I{points});
        data.emplace_back(I{c.reset});
        if (old == previous.end()) {
            data.insert(data.begin(), {id, c.uuid, c.owner, c.accountRef});
            create->execute(data);
        } else {
            data.emplace_back(id);
            change->execute(data);
            if (c.inventory == old->second.inventory) continue;
        }
        for (std::size_t kind = 0; kind < containers.size(); ++kind) {
            for (auto const& [slot, item] : c.inventory.*containers[kind]) {
                Row fields{id, static_cast<I>(kind), I{slot}, item.instance, I{item.definition}, I{item.count},
                           I{item.durability}, I{item.score}, I{item.flags}};
                for (int perk : item.perks) fields.emplace_back(I{perk});
                fields.emplace_back(item.x32);
                store->execute(fields);
            }
        }
    }
}
} // namespace everward::db
