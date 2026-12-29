#include "worldserver/TradeCommands.hpp"
#include "common/Logger.hpp"
#include <charconv>
#include <iomanip>
#include <sstream>

namespace everward {
namespace {
template<class T> T parse(std::string_view value) {
    T n{};
    auto end = value.data()+value.size();
    auto [p,ec] = std::from_chars(value.data(),end,n);
    if (ec!=std::errc{} || p!=end) throw std::invalid_argument("Invalid numeric argument");
    return n;
}

std::string location(Vec3 p) {
    std::ostringstream out;
    out << std::setprecision(17) << " x=" << p.x << " y=" << p.y << " z=" << p.z;
    return out.str();
}
}

bool tradeAction(std::string_view a, int n) {
    if (a=="--activity" || a=="--cancel" || a=="--trades" || a=="--waters") return n==1;
    if (a=="--resources" || a=="--gather" || a=="--stations" || a=="--recipes" || a=="--recipe" ||
        a=="--sheds" || a=="--storage") return n==2;
    if (a=="--fish") return n==3;
    if (a=="--deposit" || a=="--withdraw") return n==5;
    return a=="--craft" && n>=4;
}

bool tradeCommand(Trades& t, Characters& auth, Checkpoint& state, World const& world,
                  std::string_view a, std::span<char* const> args) {
    auto id = parse<CombatId>(args[0]);
    auth.requirePlayer(id);
    auto& c = state.profiles.at(id);
    auto& work = state.battle.work;
    auto& e = world.entity(id);
    Vec3 p{e.x,e.y,e.z};
    Logger output({});
    auto log = [&](std::string_view tag,auto&& write) {
        std::ostringstream s;
        s << "id=" << id;
        write(s);
        output.info(tag,s.str());
    };
    if (a=="--gather") t.gather(id,parse<CombatId>(args[1]));
    else if (a=="--fish") t.fish(id,parse<double>(args[1]),parse<double>(args[2]));
    else if (a=="--cancel") return t.cancel(id);
    else if (a=="--deposit" || a=="--withdraw") {
        t.transfer(id,a=="--deposit",args[1],parse<int>(args[2]),parse<int>(args[3]),args[4]);
    } else if (a=="--craft") {
        std::vector<int> choices;
        for (auto item : args.subspan(4)) choices.push_back(parse<int>(item));
        auto r = t.craft(id,args[1],parse<std::uint32_t>(args[2]),parse<int>(args[3]),choices);
        log("trade.crafted",[&](auto& s) {
            s << " definition=" << r.definition << " count=" << r.count << " fee=" << r.fee
              << " skill=" << r.skill << " xp=" << r.xp << " first=" << r.first << " unlock=" << r.unlock;
        });
    } else {
        if (a=="--activity") log("trade.activity",[&](auto& s) {
            if (!work.jobs.contains(id)) s << " idle";
            else {
                auto& j = work.jobs.at(id);
                s << " type=" << (j.fishing ? "fishing" : "gathering") << " node=" << j.node << " due=" << j.due
                  << " remaining=" << j.due-static_cast<CombatId>(world.tick());
            }
        });
        else if (a=="--trades") {
            for (auto& [skill,progress] : c.trades)
                log("trade.skill",[&](auto& s) {
                    s << " skill=" << skill << " name=" << std::quoted(t.skills().name(skill))
                      << " rank=" << progress.rank << " xp=" << progress.xp;
                });
            log("trade.summary",[&](auto& s) {
                s << " skills=" << c.trades.size() << " recipes=" << c.firstCrafts.size()
                  << " settlements=" << c.storage.size();
            });
        } else if (a=="--waters") {
            for (auto v : t.fishing().nearby(c)) log("trade.water",[&](auto& s){ s << location(v); });
        } else if (a=="--resources") {
            for (auto& r : t.gathering().nearby(p,parse<double>(args[1])))
                log("trade.resource",[&](auto& s) {
                    s << " node=" << r.id << " name=" << std::quoted(r.name) << location(r.position)
                      << " skill=" << std::quoted(t.skills().name(r.skill)) << " rank=" << r.rank << " slot=" << r.slot
                      << " ready=" << (work.depleted.contains(r.id) ? work.depleted.at(r.id) : 0)
                      << " reserved=" << t.reserved(r.id);
                });
        } else if (a=="--stations") {
            for (auto& r : t.crafting().nearby(p,parse<double>(args[1])))
                log("trade.station",[&](auto& s) {
                    s << " station=" << r.id << " type=" << r.type << " tier=" << r.tier
                      << " settlement=" << r.settlement << location(r.position);
                });
        } else if (a=="--recipe" || a=="--recipes") {
            auto book = a=="--recipe" ? std::vector{parse<std::uint32_t>(args[1])} : t.crafting().recipes(args[1]);
            for (auto key : book) {
                auto& r = t.crafting().recipe(key);
                log("trade.recipe",[&](auto& s) {
                    s << " recipe=" << key << " name=" << std::quoted(r.name) << " output=" << r.output
                      << " quantity=" << r.quantity << " fee=" << r.fee << " skill=" << t.skills().name(r.skill)
                      << " rank=" << r.level << " refining=" << r.refining << " gear=" << r.gear;
                });
                if (a=="--recipe") for (auto& input : r.ingredients)
                    log("trade.ingredient",[&](auto& s) {
                        s << " count=" << input.count << " category=" << std::quoted(input.category);
                        for (int d : input.choices) s << " " << d << "=" << std::quoted(t.crafting().itemName(d));
                    });
            }
        } else if (a=="--sheds") {
            for (auto& r : t.storage().nearby(p,parse<double>(args[1])))
                log("trade.shed",[&](auto& s) {
                    s << " settlement=" << r.key << " name=" << std::quoted(r.name) << location(r.position);
                });
        } else if (a=="--storage") {
            std::string key = args[1];
            log("trade.storage",[&](auto& s) {
                s << " name=" << std::quoted(t.storage().name(key)) << " stacks="
                  << (c.storage.contains(key) ? c.storage.at(key).size() : 0);
            });
            if (c.storage.contains(key)) for (auto& [slot,item] : c.storage.at(key))
                log("trade.item",[&](auto& s) {
                    s << " slot=" << slot << " uuid=" << item.instance << " definition=" << item.definition
                      << " count=" << item.count << " durability=" << item.durability << " score=" << item.score;
                });
        } else throw std::invalid_argument("Unknown trade command");
        return false;
    }
    return true;
}

} // namespace everward
