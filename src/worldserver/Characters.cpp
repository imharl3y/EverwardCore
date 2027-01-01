#include "worldserver/Characters.hpp"

#include "common/Logger.hpp"
#include "game/Inventory.hpp"
#include "game/Levels.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace everward {
namespace {
using Id = std::int64_t;

[[noreturn]] void deny() { throw std::runtime_error("Account authorization failed"); }

std::string readToken() {
    // Require a pipe so a token can never be echoed by a terminal.
#ifdef _WIN32
    if (_isatty(_fileno(stdin)))
#else
    if (isatty(fileno(stdin)))
#endif
        throw std::runtime_error("Pass one launcher session token via standard input");
    char line[258]{};
    if (!std::cin.getline(line, sizeof line)) deny();
    auto n = static_cast<std::size_t>(std::cin.gcount());
    if (n && !std::cin.eof()) --n;
    if (n && line[n-1] == '\r') --n;
    return {line, n};
}

template<class T>
T numeric(std::string_view value) {
    T result{};
    auto end = value.data() + value.size();
    auto [last, code] = std::from_chars(value.data(), end, result);
    if (code != std::errc{} || last != end) throw std::invalid_argument("Invalid character argument");
    return result;
}

std::string folded(std::string_view name) {
    std::string result(name);
    for (char& ch : result)
        if ('A' <= ch && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return result;
}

void profile(Logger& output, Entity const& e, Character const& c, Levels const& levels) {
    auto attr = levels.effective(c);
    std::ostringstream s;
    s << "id=" << c.id << " name=" << std::quoted(e.name) << " uuid=" << c.uuid
      << " level=" << levels.level(c) << " xp=" << c.xp << " rested=" << c.rested
      << " copper=" << c.currency << " unspent=" << levels.unspent(c)
      << " reset_cost=" << levels.respecCost(c) << " bag=" << c.inventory.bag.size()
      << " worn=" << c.inventory.worn.size() << " reserve=" << c.inventory.reserve.size();
    constexpr std::array labels{"con","foc","str","dex","int"};
    for (std::size_t i = 0; i < labels.size(); ++i)
        s << " " << labels[i] << "=" << attr[i] << " spent_" << labels[i] << "=" << c.spent[i];
    output.info("character.profile", s.str());
}

void listItems(Logger& output, char const* kind, std::map<int,Item> const& slots) {
    for (auto const& [slot, item] : slots) {
        std::ostringstream s;
        s << "container=" << kind << " slot=" << slot << " instance=" << item.instance
          << " definition=" << item.definition << " count=" << item.count << " score=" << item.score
          << " durability=" << item.durability << " flags=" << item.flags;
        output.info("character.item", s.str());
    }
}
} // namespace

Characters::Characters(Config const& config, Profiles& profiles) : config_(config), profiles_(profiles) {
    if (!config.accounts.empty()) accounts_.emplace(config.accounts);
}

int Characters::arity(std::string_view action) {
    if (action == "--characters") return 0;
    if (action == "--profile" || action == "--inventory" || action == "--respec") return 1;
    if (action == "--grant-xp") return 2;
    if (action == "--unequip" || action == "--spend" || action == "--grant-item") return 3;
    if (action == "--create" || action == "--equip") return 4;
    if (action == "--bag-move") return 5;
    return -1;
}

Checkpoint Characters::importSnapshot(std::filesystem::path const& file, Combat const* combat, Trades const* trades,
                                      QuestRules const* quests) const {
    if (!accounts_) throw std::runtime_error("Character import requires account and rule files");
    Levels levels(config_.levels);
    EquipmentRules equipment(config_.equipment);
    ImportRules rules{*accounts_, levels, equipment, combat, trades, quests};
    return readSnapshot(file, &rules);
}

void Characters::validate() const {
    if (profiles_.empty()) return;
    if (!accounts_) deny();
    for (auto const& [id, c] : profiles_)
        if (accounts_->binding(c.owner) != c.accountRef) deny();
}

void Characters::login(std::string token) {
    // A Characters instance belongs to one login. Do not replace a session
    // while a world or a lease is bound to it.
    if (token.empty() || !token_.empty()) deny();
    token_ = std::move(token);
    authenticate();
}

void Characters::authenticate(bool admin) {
    if (!accounts_) deny();
    if (token_.empty()) token_ = readToken();
    admin_ |= admin;
    if (!owner_.empty()) {
        recheck();
        return;
    }
    auto owner = accounts_->authenticate(token_, admin_);
    binding_ = accounts_->binding(owner);
    owner_ = std::move(owner);
}

std::string Characters::acquireLease() {
    authenticate();
    return accounts_->acquireLease(token_);
}

void Characters::heartbeat(std::string_view lease, bool playing) {
    if (!accounts_ || owner_.empty()) deny();
    accounts_->heartbeat(token_, lease, playing);
}

void Characters::releaseLease(std::string_view lease) {
    // Revocation must not prevent cleanup of this session's own lease.
    if (!accounts_ || owner_.empty()) deny();
    accounts_->releaseLease(token_, lease);
}

std::vector<NativeCharacter> Characters::nativeRoster(World const& world, std::filesystem::path const& profile) {
    authenticate();
    auto roster = readNativeRoster(profile, world, profiles_, Levels(config_.levels), owner_, binding_);
    recheck();
    return roster;
}

Id Characters::selectNative(World const& world, std::filesystem::path const& profile, std::string_view uuid) {
    // Re-read both the account and the private profile at selection. A
    // previously displayed row is not a grant of world access.
    for (auto const& row : nativeRoster(world, profile)) {
        if (row.uuid != uuid) continue;
        requirePlayer(row.id);
        return row.id;
    }
    deny();
}

bool Characters::owns(Character const& c) const {
    return c.owner == owner_ && c.accountRef == binding_;
}

void Characters::authorize(Id id) {
    if (auto it = profiles_.find(id); it != profiles_.end()) {
        if (owner_.empty()) authenticate();
        if (!owns(it->second)) deny();
    }
}

void Characters::requirePlayer(Id id) {
    authorize(id);
    if (!profiles_.contains(id)) deny();
}

void Characters::recheck() const {
    if (!owner_.empty() && (accounts_->authenticate(token_, admin_) != owner_ ||
                            accounts_->binding(owner_) != binding_)) deny();
}

void Characters::filter(std::vector<Entity>& rows) {
    if (profiles_.empty()) return;
    authenticate();
    std::erase_if(rows, [&](Entity const& e) {
        auto it = profiles_.find(e.id);
        return it != profiles_.end() && !owns(it->second);
    });
}

void Characters::available(std::string_view name, World const& world) const {
    if (name.empty() || name.front() == ' ' || name.back() == ' ')
        throw std::invalid_argument("Character names cannot have outer spaces");
    auto key = folded(name);
    for (auto const& e : world.snapshot())
        if (key == folded(e.name)) throw std::invalid_argument("Name already in use");
}

bool Characters::execute(World& world, std::string_view action, std::span<char* const> args) {
    if (arity(action) != static_cast<int>(args.size())) throw std::invalid_argument("Invalid character action");
    authenticate(action == "--grant-item" || action == "--grant-xp");
    // Private response details are for the invoking console only.
    Logger output({});
    if (action == "--characters") {
        std::size_t count = 0;
        for (auto const& [id, c] : profiles_) {
            if (!owns(c)) continue;
            std::ostringstream s;
            s << "id=" << id << " name=" << std::quoted(world.entity(id).name);
            output.info("character.list", s.str());
            ++count;
        }
        output.info("character.count", "count=" + std::to_string(count));
        return false;
    }
    if (action == "--create") {
        available(args[0], world);
        auto all = world.snapshot();
        if (config_.population) std::erase_if(all,[](auto& e){ return e.id >= spawnBase; });
        if (!all.empty() && all.back().id == std::numeric_limits<Id>::max())
            throw std::overflow_error("No character IDs available");
        Character c;
        c.id = all.empty() ? 1 : all.back().id + 1;
        if (config_.population && c.id >= spawnBase) throw std::overflow_error("Character IDs exhausted");
        c.owner = owner_;
        c.accountRef = binding_;
        c.uuid = newUuid();
        world.spawn({c.id, args[0], numeric<double>(args[1]), numeric<double>(args[2]), numeric<double>(args[3])});
        if (!profiles_.emplace(c.id, std::move(c)).second) throw std::runtime_error("Character ID conflict");
        return true;
    }

    auto id = numeric<Id>(args[0]);
    auto it = profiles_.find(id);
    if (it == profiles_.end() || !owns(it->second)) deny();
    auto& c = it->second;
    auto& inv = c.inventory;
    auto arg = [&](std::size_t i) { return numeric<int>(args[i]); };
    if (action == "--inventory") {
        listItems(output, "bag", inv.bag);
        listItems(output, "worn", inv.worn);
        listItems(output, "reserve", inv.reserve);
        output.info("character.inventory", "copper=" + std::to_string(c.currency));
        return false;
    }
    Levels levels(config_.levels);
    levels.validate(c);
    if (action == "--profile") {
        profile(output, world.entity(id), c, levels);
        return false;
    }
    if (action == "--spend") levels.spend(c, arg(1), arg(2));
    else if (action == "--respec") levels.respec(c);
    else if (action == "--grant-xp") {
        if (!levels.award(c, numeric<Id>(args[1]))) throw std::invalid_argument("No XP awarded");
    } else {
        EquipmentRules rules(config_.equipment);
        if (action == "--grant-item") rules.grant(inv, arg(1), arg(2));
        else if (action == "--bag-move") rules.move(inv, arg(1), arg(2), arg(3), args[4]);
        else if (action == "--unequip") rules.unequip(inv, arg(1), args[2]);
        else if (action == "--equip") {
            auto item = inv.bag.find(arg(1));
            if (item == inv.bag.end()) throw std::invalid_argument("Bag slot is empty");
            levels.require(c, item->second, arg(2));
            rules.equip(inv, arg(1), arg(2), args[3]);
        } else throw std::logic_error("Unhandled character action");
    }
    levels.validate(c);
    return true;
}
} // namespace everward
