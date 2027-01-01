#pragma once

#include "database/Database.hpp"
#include "game/Inventory.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <locale>
#include <ostream>
#include <span>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace everward::market {
inline constexpr std::string_view usage =
    "--market ID list [DEF] | mine | sell SLOT ITEM_UUID QTY UNIT_COPPER DAYS | bid DEF QTY UNIT_COPPER DAYS | "
    "buy ORDER_UUID QTY | fill ORDER_UUID SLOT ITEM_UUID QTY | cancel ORDER_UUID | collect";

namespace detail {
using I = std::int64_t;
using Args = std::span<char* const>;
inline void require(bool ok, char const* message = "Invalid market order") {
    if (!ok) throw std::invalid_argument(message);
}

template<class T> T number(std::string_view s) {
    T n{};
    auto end = s.data()+s.size();
    auto result = std::from_chars(s.data(), end, n);
    require(result.ec == std::errc{} && result.ptr == end && n >= 0, "Expected an unsigned decimal number");
    return n;
}

inline I total(int count, I unit) {
    require(count > 0 && count <= 10000 && unit > 0 && unit <= std::numeric_limits<I>::max()/count,
            "Invalid market quantity or price");
    return count*unit;
}

inline void credit(Character& c, I copper) {
    require(c.currency >= 0 && c.currency <= std::numeric_limits<I>::max()-copper, "Coin overflow");
    c.currency += copper;
}

// Each sell order owns an exact detached item. An empty instance denotes
// a commodity bid whose remaining count * unit is already out of the purse.
struct Order {
    std::string key;
    I unit{}, expires{};
    Item item{};
    bool bid() const { return item.instance.empty(); }
};
using Orders = std::vector<Order>;
inline constexpr std::size_t maxOrders = 100; // bounded local document

inline bool commodity(Item const& item) {
    return item.score == 0 && item.durability == 0 && item.flags == 0 && item.x32 == 0 &&
           item.perks == std::array<int,5>{};
}

inline std::string encode(Orders const& orders) {
    std::ostringstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.imbue(std::locale::classic());
    out << "M1 " << orders.size() << '\n';
    for (auto const& order : orders) {
        auto const& item = order.item;
        out << order.key << ' ' << order.unit << ' ' << order.expires << ' '
            << (order.bid() ? "-" : item.instance) << ' ' << item.definition << ' ' << item.count
            << ' ' << item.durability << ' ' << item.score << ' ' << item.x32;
        for (int perk : item.perks) out << ' ' << perk;
        out << '\n';
    }
    return out.str();
}

inline Orders read(Character const& owner) {
    auto found = owner.extensions.find("market");
    if (found == owner.extensions.end()) return {};
    require(found->second.size() <= 32768, "Market document too large");
    std::istringstream input(found->second);
    input.imbue(std::locale::classic());
    std::string version;
    std::size_t count{};
    require(input >> version >> count && version == "M1" && count && count <= maxOrders);
    Orders orders(count);
    Inventory detached;
    for (auto& order : orders) {
        auto& item = order.item;
        input >> order.key >> order.unit >> order.expires >> item.instance >> item.definition >> item.count
              >> item.durability >> item.score >> item.x32;
        for (auto& perk : item.perks) input >> perk;
        require(input && validUuid(order.key) && order.expires > 0 && item.definition > 0 && item.definition < (1<<20));
        total(item.count, order.unit);
        if (item.instance == "-") {
            item.instance.clear();
            require(commodity(item));
        } else detached.bag.emplace(static_cast<int>(detached.bag.size()), item);
    }
    validateInventory(detached);
    require(encode(orders) == found->second, "Noncanonical market document");
    return orders;
}

inline void store(Character& owner, Orders const& orders) {
    if (orders.empty()) owner.extensions.erase("market");
    else {
        require(orders.size() <= maxOrders, "Collect or cancel outstanding orders first");
        owner.extensions["market"] = encode(orders);
    }
}

inline Item take(Character& c, int slot, std::string_view expected, int count, EquipmentRules const& rules) {
    auto& bag = c.inventory.bag;
    auto it = bag.find(slot);
    require(it != bag.end() && it->second.instance == expected, "Bag slot or item changed");
    auto& src = it->second;
    require(!src.flags && !src.unsetCondition, "Bound, locked or unresolved item");
    require(count > 0 && count <= src.count && src.count <= rules.stack(src.definition), "Invalid market stack");
    auto item = src;
    if (count == src.count) bag.erase(it);
    else {
        src.count -= count;
        item.count = count;
        item.instance = newUuid();
    }
    return item;
}

inline void give(Character& c, Item item, EquipmentRules const& rules) {
    auto cap = rules.stack(item.definition);
    require(cap >= item.count, "Unknown item or invalid stack");
    auto& bag = c.inventory.bag;
    for (auto& [slot, existing] : bag) {
        if (existing.definition != item.definition || existing.flags || existing.unsetCondition ||
            existing.durability != item.durability || existing.score != item.score ||
            existing.perks != item.perks || existing.x32 != item.x32) continue;
        auto amount = std::min(cap-existing.count, item.count);
        require(amount >= 0);
        existing.count += amount;
        item.count -= amount;
        if (!item.count) return;
    }
    for (int slot = 0; slot < 501; ++slot) {
        if (bag.try_emplace(slot, std::move(item)).second) return;
    }
    throw std::invalid_argument("No free bag slot for market transfer");
}

inline void refund(Character& owner, Order const& order, EquipmentRules const& rules) {
    if (order.bid()) credit(owner, total(order.item.count,order.unit));
    else give(owner, order.item, rules);
}

inline void display(std::ostream& out, Order const& order, bool mine, I now) {
    auto const& item = order.item;
    out << "order=" << order.key << " side=" << (order.bid() ? "bid" : "sell")
        << " def=" << item.definition << " qty=" << item.count << " unit_copper=" << order.unit
        << " expires=" << order.expires << " expired=" << (now >= order.expires) << " mine=" << mine;
    if (!order.bid()) {
        out << " score=" << item.score << " durability=" << item.durability << " appearance=" << item.x32 << " perks=";
        for (std::size_t i=0;i<item.perks.size();++i) out << (i ? "," : "") << item.perks[i];
    }
    out << '\n';
}

// The caller authenticates the actor first and saves both sides in one
// revision-checked world transaction. Never trust a caller-supplied seller.
inline bool run(Profiles& profiles, I actor, Args args, EquipmentRules const& rules, std::ostream& out, I now) {
    require(!args.empty(), "Missing market command");
    auto const op = std::string_view(args.front());
    auto& current = profiles.at(actor);
    require(current.id == actor);
    if (op == "list" || op == "mine") {
        require(args.size() == 1 || (op == "list" && args.size() == 2));
        auto filter = args.size() == 2 ? number<int>(args[1]) : 0;
        std::vector<std::pair<Order,bool>> rows;
        for (auto const& [id, player] : profiles) {
            if (op == "mine" && id != actor) continue;
            for (auto& order : read(player)) {
                if ((filter && filter != order.item.definition) || (op == "list" && now >= order.expires)) continue;
                rows.emplace_back(std::move(order), id == actor);
            }
        }
        std::ranges::sort(rows, {}, [](auto const& row) {
            auto const& o = row.first;
            return std::tuple{o.item.definition,o.bid(),o.bid() ? -o.unit : o.unit,std::string_view(o.key)};
        });
        for (auto const& [order,mine] : rows) display(out,order,mine,now);
        out << "orders=" << rows.size() << '\n';
        return false;
    }
    auto me = current;
    if (op == "sell" || op == "bid") {
        bool bid = op == "bid";
        require(args.size() == (bid ? 5 : 6));
        auto qty = number<int>(args[args.size()-3]);
        auto unit = number<I>(args[args.size()-2]);
        auto days = number<int>(args.back());
        auto cost = total(qty, unit);
        require(days == 1 || days == 3 || days == 7 || days == 14, "Order duration must be 1, 3, 7 or 14 days");
        auto mine = read(me);
        Order order{newUuid(),unit,now+days*86400};
        if (bid) {
            order.item.definition = number<int>(args[1]);
            order.item.count = qty;
            require(rules.stack(order.item.definition) > 1, "Bids require a known stackable item");
            require(me.currency >= cost, "Insufficient copper");
            me.currency -= cost;
        } else order.item = take(me,number<int>(args[1]),args[2],qty,rules);
        mine.push_back(order);
        store(me,mine);
        display(out,order,true,now);
    } else if (op == "cancel" || op == "collect") {
        bool collect = op == "collect";
        require(args.size() == (collect ? 1 : 2));
        auto mine = read(me);
        auto returned = std::erase_if(mine,[&](Order const& order) {
            if (collect ? now < order.expires : order.key != args[1]) return false;
            refund(me,order,rules);
            return true;
        });
        if (!collect) require(returned == 1, "Order missing or not yours");
        out << "returned=" << returned << '\n';
        if (!returned) return false;
        store(me,mine);
    } else {
        bool bid = op == "fill";
        require((bid && args.size() == 5) || (op == "buy" && args.size() == 3));
        auto qty = number<int>(args.back());
        Character* maker = nullptr;
        Orders orders;
        for (auto& [id,p] : profiles) {
            auto book = read(p);
            for (auto const& order : book) if (order.key == args[1]) {
                require(!maker && p.id == id && p.owner != current.owner && id != actor, "Repeated or own order");
                maker = &p;
                orders = book;
            }
        }
        require(maker != nullptr, "Unknown or already filled order");
        auto other = *maker;
        auto it = std::ranges::find(orders,args[1],&Order::key);
        require(it->bid() == bid && now < it->expires && qty <= it->item.count, "Wrong side, expired or insufficient stock");
        auto cost = total(qty,it->unit);
        if (bid) {
            auto sold = take(me,number<int>(args[2]),args[3],qty,rules);
            require(sold.definition == it->item.definition && commodity(sold) && rules.stack(sold.definition)>1,
                    "Bid requires matching unmodified commodity");
            give(other,std::move(sold),rules);
            credit(me,cost);
        } else {
            require(me.currency >= cost, "Insufficient copper");
            auto bought = it->item;
            if (qty < bought.count) bought.instance = newUuid();
            bought.count = qty;
            give(me,std::move(bought),rules);
            me.currency -= cost;
            credit(other,cost);
        }
        it->item.count -= qty;
        if (!it->item.count) orders.erase(it);
        store(other,orders);
        rules.validate(other.inventory);
        rules.validate(me.inventory);
        out << "filled=" << qty << " copper=" << cost << " order=" << args[1] << '\n';
        *maker = std::move(other);
        current = std::move(me);
        return true;
    }
    rules.validate(me.inventory);
    current = std::move(me);
    return true;
}
} // namespace detail

inline bool execute(Profiles& profiles, std::int64_t actor, std::span<char* const> args,
                    EquipmentRules const& rules, std::ostream& out) {
    return detail::run(profiles,actor,args,rules,out,
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}
} // namespace everward::market
